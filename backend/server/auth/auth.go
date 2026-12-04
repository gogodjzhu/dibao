// Package auth 负责用户/管理员口令、会话 Cookie、设备令牌与限流。
// 会话只保存随机 token 的 SHA-256，数据库泄露时不能直接重放。
package auth

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"net"
	"net/http"
	"net/url"
	"strings"
	"time"

	"dibao/backend/server/config"
	"dibao/backend/server/models"
	"golang.org/x/crypto/bcrypt"
	"gorm.io/gorm"
)

const (
	UserCookie  = "dibao_session"
	AdminCookie = "dibao_admin"
	userKind    = "user"
	adminKind   = "admin"
)

var (
	ErrUnauthorized = errors.New("未登录或会话已过期")
	ErrForbidden    = errors.New("无权访问")
)

type contextKey int

const (
	userContextKey contextKey = iota
	adminContextKey
)

type Manager struct {
	DB                *gorm.DB
	SessionDays       int
	CookieSecure      bool
	AdminUsername     string
	AdminPath         string
	adminPasswordHash []byte
}

func New(db *gorm.DB, cfg *config.Config) (*Manager, error) {
	hash := []byte(cfg.Admin.Password)
	if !strings.HasPrefix(cfg.Admin.Password, "$2") {
		var err error
		hash, err = bcrypt.GenerateFromPassword([]byte(cfg.Admin.Password), bcrypt.DefaultCost)
		if err != nil {
			return nil, err
		}
	}
	days := cfg.Auth.SessionDays
	if days < 1 {
		days = 30
	}
	return &Manager{
		DB:                db,
		SessionDays:       days,
		CookieSecure:      cfg.Server.CookieSecure,
		AdminUsername:     cfg.Admin.Username,
		AdminPath:         cfg.Admin.Path,
		adminPasswordHash: hash,
	}, nil
}

func HashPassword(password string) (string, error) {
	if len(password) < 8 || len(password) > 128 {
		return "", errors.New("密码长度必须为 8~128 位")
	}
	hash, err := bcrypt.GenerateFromPassword([]byte(password), bcrypt.DefaultCost)
	return string(hash), err
}

func CheckPassword(hash, password string) bool {
	return bcrypt.CompareHashAndPassword([]byte(hash), []byte(password)) == nil
}

func RandomToken(bytes int, prefix string) (raw, hash, short string, err error) {
	buf := make([]byte, bytes)
	if _, err = rand.Read(buf); err != nil {
		return
	}
	raw = prefix + base64.RawURLEncoding.EncodeToString(buf)
	sum := sha256.Sum256([]byte(raw))
	hash = hex.EncodeToString(sum[:])
	short = raw
	if len(short) > 12 {
		short = short[:12]
	}
	return
}

func TokenHash(raw string) string {
	sum := sha256.Sum256([]byte(raw))
	return hex.EncodeToString(sum[:])
}

// NewSession 创建会话并返回原始 token；调用方负责写入 Cookie。
func (m *Manager) NewSession(kind string, userID *uint, subject, ip, ua string) (string, error) {
	raw, hash, _, err := RandomToken(32, "")
	if err != nil {
		return "", err
	}
	now := time.Now()
	session := models.Session{
		TokenHash:  hash,
		UserID:     userID,
		Kind:       kind,
		Subject:    subject,
		ExpiresAt:  now.Add(time.Duration(m.SessionDays) * 24 * time.Hour),
		CreatedAt:  now,
		LastUsedAt: now,
		IP:         ip,
		UserAgent:  truncate(ua, 255),
	}
	if err := m.DB.Create(&session).Error; err != nil {
		return "", err
	}
	return raw, nil
}

func (m *Manager) SetUserCookie(w http.ResponseWriter, raw string) {
	m.setCookie(w, UserCookie, raw, "/", int((time.Duration(m.SessionDays)*24*time.Hour).Seconds()))
}

func (m *Manager) ClearUserCookie(w http.ResponseWriter) {
	m.setCookie(w, UserCookie, "", "/", -1)
}

func (m *Manager) SetAdminCookie(w http.ResponseWriter, raw string) {
	m.setCookie(w, AdminCookie, raw, m.AdminPath, int((time.Duration(m.SessionDays)*24*time.Hour).Seconds()))
}

func (m *Manager) ClearAdminCookie(w http.ResponseWriter) {
	m.setCookie(w, AdminCookie, "", m.AdminPath, -1)
}

func (m *Manager) setCookie(w http.ResponseWriter, name, value, path string, maxAge int) {
	http.SetCookie(w, &http.Cookie{
		Name:     name,
		Value:    value,
		Path:     path,
		HttpOnly: true,
		Secure:   m.CookieSecure,
		SameSite: http.SameSiteLaxMode,
		MaxAge:   maxAge,
	})
}

func (m *Manager) sessionFromRequest(r *http.Request, name, kind string) (*models.Session, error) {
	cookie, err := r.Cookie(name)
	if err != nil || cookie.Value == "" {
		return nil, ErrUnauthorized
	}
	var session models.Session
	if err := m.DB.Where("token_hash = ? AND kind = ?", TokenHash(cookie.Value), kind).First(&session).Error; err != nil {
		return nil, ErrUnauthorized
	}
	now := time.Now()
	if session.ExpiresAt.Before(now) {
		m.DB.Delete(&session)
		return nil, ErrUnauthorized
	}
	// 每小时最多刷新一次 last_used，避免每个请求都写库。
	if now.Sub(session.LastUsedAt) > time.Hour {
		m.DB.Model(&session).Update("last_used_at", now)
	}
	return &session, nil
}

// LookupUser 返回当前登录用户；禁用用户视为未登录。
func (m *Manager) LookupUser(r *http.Request) (*models.User, error) {
	session, err := m.sessionFromRequest(r, UserCookie, userKind)
	if err != nil || session.UserID == nil {
		return nil, ErrUnauthorized
	}
	var user models.User
	if err := m.DB.First(&user, *session.UserID).Error; err != nil {
		return nil, ErrUnauthorized
	}
	if user.Status != "active" {
		return nil, ErrForbidden
	}
	return &user, nil
}

func (m *Manager) LookupAdmin(r *http.Request) (string, error) {
	session, err := m.sessionFromRequest(r, AdminCookie, adminKind)
	if err != nil {
		return "", ErrUnauthorized
	}
	if !strings.EqualFold(session.Subject, m.AdminUsername) {
		return "", ErrUnauthorized
	}
	return session.Subject, nil
}

func (m *Manager) CheckAdminPassword(password string) bool {
	return bcrypt.CompareHashAndPassword(m.adminPasswordHash, []byte(password)) == nil
}

func (m *Manager) RequireUser(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		user, err := m.LookupUser(r)
		if err != nil {
			writeAuthError(w, err)
			return
		}
		next(w, r.WithContext(context.WithValue(r.Context(), userContextKey, user)))
	}
}

func (m *Manager) RequireAdmin(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		admin, err := m.LookupAdmin(r)
		if err != nil {
			writeAuthError(w, err)
			return
		}
		next(w, r.WithContext(context.WithValue(r.Context(), adminContextKey, admin)))
	}
}

func UserFrom(r *http.Request) *models.User {
	user, _ := r.Context().Value(userContextKey).(*models.User)
	return user
}

func AdminFrom(r *http.Request) string {
	name, _ := r.Context().Value(adminContextKey).(string)
	return name
}

func writeAuthError(w http.ResponseWriter, err error) {
	status := http.StatusUnauthorized
	code := "unauthorized"
	if errors.Is(err, ErrForbidden) {
		status = http.StatusForbidden
		code = "forbidden"
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	w.Write([]byte(`{"error":"` + code + `"}`))
}

// SameOrigin 拒绝跨站写请求。同源 fetch 在部分场景不会带 Origin，因此缺省放行，
// 浏览器跨站请求则一定带 Origin，二者可以区分。
func SameOrigin(r *http.Request) bool {
	origin := r.Header.Get("Origin")
	if origin == "" {
		return true
	}
	u, err := url.Parse(origin)
	if err != nil {
		return false
	}
	return strings.EqualFold(u.Host, r.Host)
}

// ClientIP 取 TCP 对端地址；反向代理部署时由其负责访问控制与限流前缀。
func ClientIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err == nil {
		return host
	}
	return r.RemoteAddr
}

func truncate(s string, n int) string {
	if len(s) <= n {
		return s
	}
	return s[:n]
}

// ConstantTimeEqual 用于配对码等短凭证比较，避免时间侧信道。
func ConstantTimeEqual(a, b string) bool {
	return subtle.ConstantTimeCompare([]byte(a), []byte(b)) == 1
}
