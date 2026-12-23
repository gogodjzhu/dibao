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
	Phone       string `json:"phone"`
	AvatarURL   string `json:"avatar_url"`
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
			InterestRevision: 1, EditionSize: 20, TranslationDisplay: true,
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
	return userPayload{ID: user.ID, Email: user.Email, DisplayName: user.DisplayName, Phone: user.Phone, AvatarURL: user.AvatarURL}
}

/* ---------- 资料编辑与注销 ---------- */

type mePatchRequest struct {
	DisplayName *string `json:"display_name"`
	Phone       *string `json:"phone"`
	AvatarURL   *string `json:"avatar_url"`
}

// patchMe: PATCH /api/me，编辑资料；邮箱是登录凭证，不可修改。
func (s *Server) patchMe(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	var req mePatchRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	updates := map[string]any{}
	if req.DisplayName != nil {
		name := strings.TrimSpace(*req.DisplayName)
		if len([]rune(name)) < 1 || len([]rune(name)) > 32 {
			writeError(w, http.StatusBadRequest, "invalid_name", "昵称长度必须为 1~32 个字符")
			return
		}
		updates["display_name"] = name
	}
	if req.Phone != nil {
		phone := strings.TrimSpace(*req.Phone)
		if len(phone) > 32 {
			writeError(w, http.StatusBadRequest, "invalid_phone", "手机号过长")
			return
		}
		updates["phone"] = phone
	}
	if req.AvatarURL != nil {
		avatar := strings.TrimSpace(*req.AvatarURL)
		if len(avatar) > 2048 {
			writeError(w, http.StatusBadRequest, "invalid_avatar", "头像地址过长")
			return
		}
		updates["avatar_url"] = avatar
	}
	if len(updates) > 0 {
		if err := s.DB.Model(user).Updates(updates).Error; err != nil {
			internalError(w, err)
			return
		}
	}
	var fresh models.User
	if err := s.DB.First(&fresh, user.ID).Error; err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, toUserPayload(&fresh))
}

// deleteMe: DELETE /api/me，注销账号：解绑全部设备并删除全部个人数据。
// 共享源与条目保留；订阅封面/条目图片由后台 GC 按引用回收。
func (s *Server) deleteMe(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)

	// 设备先解绑：吊销令牌并清空设备侧子数据，设备端下次请求重新配对。
	var devices []models.Device
	if err := s.DB.Where("user_id = ?", user.ID).Find(&devices).Error; err != nil {
		internalError(w, err)
		return
	}
	for i := range devices {
		if err := s.revokeDevice(&devices[i]); err != nil {
			internalError(w, err)
			return
		}
	}

	err := s.DB.Transaction(func(tx *gorm.DB) error {
		// 订阅：删除后重算源启停，无人订阅的源停止抓取。
		var subs []models.Subscription
		if err := tx.Where("user_id = ?", user.ID).Find(&subs).Error; err != nil {
			return err
		}
		sourceIDs := make([]uint, 0, len(subs))
		for _, sub := range subs {
			sourceIDs = append(sourceIDs, sub.SourceID)
		}
		if err := tx.Where("user_id = ?", user.ID).Delete(&models.Subscription{}).Error; err != nil {
			return err
		}
		for _, sourceID := range sourceIDs {
			if err := database.RecomputeSourceEnabled(tx, sourceID); err != nil {
				return err
			}
			var remaining int64
			if err := tx.Model(&models.Subscription{}).Where("source_id = ?", sourceID).Count(&remaining).Error; err != nil {
				return err
			}
			if remaining == 0 {
				if err := tx.Model(&models.Source{}).Where("id = ?", sourceID).Update("next_fetch_at", nil).Error; err != nil {
					return err
				}
			}
		}

		// 定版条目没有 user_id，先按该用户的 editions 收集再删。
		var editionIDs []uint
		if err := tx.Model(&models.Edition{}).Where("user_id = ?", user.ID).Pluck("id", &editionIDs).Error; err != nil {
			return err
		}
		if len(editionIDs) > 0 {
			if err := tx.Where("edition_id IN ?", editionIDs).Delete(&models.EditionItem{}).Error; err != nil {
				return err
			}
		}
		if err := tx.Where("user_id = ?", user.ID).Delete(&models.Edition{}).Error; err != nil {
			return err
		}

		// 其余个人数据与账号本体。
		if err := tx.Where("user_id = ?", user.ID).Delete(&models.UserItemInterest{}).Error; err != nil {
			return err
		}
		if err := tx.Where("user_id = ?", user.ID).Delete(&models.ItemReaction{}).Error; err != nil {
			return err
		}
		if err := tx.Where("user_id = ?", user.ID).Delete(&models.UserSettings{}).Error; err != nil {
			return err
		}
		if err := tx.Where("user_id = ?", user.ID).Delete(&models.Session{}).Error; err != nil {
			return err
		}
		return tx.Delete(user).Error
	})
	if err != nil {
		internalError(w, err)
		return
	}
	s.Auth.ClearUserCookie(w)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func isDuplicate(err error) bool {
	if err == nil {
		return false
	}
	text := strings.ToLower(err.Error())
	return strings.Contains(text, "unique constraint") || strings.Contains(text, "duplicate entry") || strings.Contains(text, "constraint failed")
}
