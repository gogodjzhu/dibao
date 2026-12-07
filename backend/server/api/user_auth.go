package api

import (
	"errors"
	"net/http"
	"regexp"
	"strings"
	"time"

	"dibao/backend/internal/buildinfo"
	"dibao/backend/server/auth"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

var emailPattern = regexp.MustCompile(`^[^@\s]+@[^@\s]+\.[^@\s]+$`)

type authConfigResponse struct {
	RegistrationOpen bool `json:"registration_open"`
	InviteRequired   bool `json:"invite_required"`
}

func (s *Server) authConfig(w http.ResponseWriter, _ *http.Request) {
	settings, err := database.GetSettings(s.DB)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, authConfigResponse{RegistrationOpen: settings.RegistrationOpen, InviteRequired: settings.InviteRequired})
}

type registerRequest struct {
	InviteCode  string `json:"invite_code"`
	Email       string `json:"email"`
	Password    string `json:"password"`
	DisplayName string `json:"display_name"`
}

type userPayload struct {
	ID          uint   `json:"id"`
	Email       string `json:"email"`
	DisplayName string `json:"display_name"`
}

type sessionPayload struct {
	User     userPayload         `json:"user"`
	Settings models.UserSettings `json:"settings"`
	Build    buildinfo.Info      `json:"build"`
}

func (s *Server) register(w http.ResponseWriter, r *http.Request) {
	if !s.Limiter.Allow("register:"+auth.ClientIP(r), 10, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "注册过于频繁，请稍后再试")
		return
	}
	var req registerRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	email := strings.ToLower(strings.TrimSpace(req.Email))
	name := strings.TrimSpace(req.DisplayName)
	if !emailPattern.MatchString(email) || len(email) > 255 {
		writeError(w, http.StatusBadRequest, "invalid_email", "邮箱格式不正确")
		return
	}
	if len([]rune(name)) < 1 || len([]rune(name)) > 32 {
		writeError(w, http.StatusBadRequest, "invalid_name", "昵称长度必须为 1~32 个字符")
		return
	}
	hash, err := auth.HashPassword(req.Password)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_password", err.Error())
		return
	}
	settings, err := database.GetSettings(s.DB)
	if err != nil {
		internalError(w, err)
		return
	}
	if !settings.RegistrationOpen {
		writeError(w, http.StatusForbidden, "registration_closed", "当前未开放注册")
		return
	}
	var user models.User
	err = s.DB.Transaction(func(tx *gorm.DB) error {
		if settings.InviteRequired {
			if err := consumeInvite(tx, req.InviteCode); err != nil {
				return err
			}
		}
		user = models.User{Email: email, PasswordHash: hash, DisplayName: name, Status: "active"}
		if err := tx.Create(&user).Error; err != nil {
			return err
		}
		return tx.Create(&models.UserSettings{
			UserID: user.ID, InterestThreshold: settings.DefaultInterestThreshold,
			InterestRevision: 1, TranslationDisplay: true,
		}).Error
	})
	if err != nil {
		switch {
		case errors.Is(err, errInviteInvalid):
			writeError(w, http.StatusBadRequest, "invalid_invite", "邀请码无效、已过期或已用尽")
		case isDuplicate(err):
			writeError(w, http.StatusConflict, "email_exists", "该邮箱已注册")
		default:
			internalError(w, err)
		}
		return
	}
	raw, err := s.Auth.NewSession("user", &user.ID, "", auth.ClientIP(r), r.UserAgent())
	if err != nil {
		internalError(w, err)
		return
	}
	s.Auth.SetUserCookie(w, raw)
	userSettings, _ := database.GetUserSettings(s.DB, user.ID)
	writeJSON(w, http.StatusCreated, sessionPayload{User: toUserPayload(&user), Settings: userSettings, Build: buildinfo.Current()})
}

var errInviteInvalid = errors.New("邀请码无效")

func consumeInvite(tx *gorm.DB, rawCode string) error {
	code := strings.ToUpper(strings.TrimSpace(rawCode))
	if code == "" {
		return errInviteInvalid
	}
	var invite models.Invite
	if err := tx.Clauses(clause.Locking{Strength: "UPDATE"}).Where("code = ?", code).First(&invite).Error; err != nil {
		return errInviteInvalid
	}
	now := time.Now()
	if invite.RevokedAt != nil || (invite.ExpiresAt != nil && invite.ExpiresAt.Before(now)) || invite.UsedCount >= invite.MaxUses {
		return errInviteInvalid
	}
	return tx.Model(&invite).Update("used_count", gorm.Expr("used_count + 1")).Error
}

type loginRequest struct {
	Email    string `json:"email"`
	Password string `json:"password"`
}

func (s *Server) login(w http.ResponseWriter, r *http.Request) {
	ip := auth.ClientIP(r)
	if !s.Limiter.Allow("login-ip:"+ip, 30, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "登录过于频繁，请稍后再试")
		return
	}
	var req loginRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	email := strings.ToLower(strings.TrimSpace(req.Email))
	if !s.Limiter.Allow("login-email:"+email, 10, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "登录过于频繁，请稍后再试")
		return
	}
	var user models.User
	if err := s.DB.Where("email = ?", email).First(&user).Error; err != nil || !auth.CheckPassword(user.PasswordHash, req.Password) {
		writeError(w, http.StatusUnauthorized, "invalid_credentials", "邮箱或密码错误")
		return
	}
	if user.Status != "active" {
		writeError(w, http.StatusForbidden, "user_disabled", "账号已被停用")
		return
	}
	now := time.Now()
	s.DB.Model(&user).Update("last_login_at", now)
	raw, err := s.Auth.NewSession("user", &user.ID, "", ip, r.UserAgent())
	if err != nil {
		internalError(w, err)
		return
	}
	s.Auth.SetUserCookie(w, raw)
	userSettings, _ := database.GetUserSettings(s.DB, user.ID)
	writeJSON(w, http.StatusOK, sessionPayload{User: toUserPayload(&user), Settings: userSettings, Build: buildinfo.Current()})
}

func (s *Server) logout(w http.ResponseWriter, r *http.Request) {
	if cookie, err := r.Cookie(auth.UserCookie); err == nil && cookie.Value != "" {
		s.DB.Where("token_hash = ? AND kind = ?", auth.TokenHash(cookie.Value), "user").Delete(&models.Session{})
	}
	s.Auth.ClearUserCookie(w)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) me(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	settings, err := database.GetUserSettings(s.DB, user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, sessionPayload{User: toUserPayload(user), Settings: settings, Build: buildinfo.Current()})
}

type passwordRequest struct {
	CurrentPassword string `json:"current_password"`
	NewPassword     string `json:"new_password"`
}

func (s *Server) changePassword(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	var req passwordRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	if !auth.CheckPassword(user.PasswordHash, req.CurrentPassword) {
		writeError(w, http.StatusBadRequest, "invalid_password", "当前密码不正确")
		return
	}
	hash, err := auth.HashPassword(req.NewPassword)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_password", err.Error())
		return
	}
	if err := s.DB.Model(user).Update("password_hash", hash).Error; err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func toUserPayload(user *models.User) userPayload {
	return userPayload{ID: user.ID, Email: user.Email, DisplayName: user.DisplayName}
}

func isDuplicate(err error) bool {
	if err == nil {
		return false
	}
	text := strings.ToLower(err.Error())
	return strings.Contains(text, "unique constraint") || strings.Contains(text, "duplicate entry") || strings.Contains(text, "constraint failed")
}
