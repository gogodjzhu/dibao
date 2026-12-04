package api

import (
	"context"
	"encoding/json"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"time"

	"dibao/backend/internal/buildinfo"
	"dibao/backend/server/auth"
	"dibao/backend/server/config"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
	"dibao/backend/server/translate"
	"gorm.io/gorm"
)

type adminLoginRequest struct {
	Username string `json:"username"`
	Password string `json:"password"`
}

func (s *Server) adminLogin(w http.ResponseWriter, r *http.Request) {
	if !s.Limiter.Allow("admin-login:"+auth.ClientIP(r), 10, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "登录过于频繁")
		return
	}
	var req adminLoginRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	if !strings.EqualFold(strings.TrimSpace(req.Username), s.Cfg.Admin.Username) || !s.Auth.CheckAdminPassword(req.Password) {
		writeError(w, http.StatusUnauthorized, "invalid_credentials", "管理员账号或密码错误")
		return
	}
	raw, err := s.Auth.NewSession("admin", nil, s.Cfg.Admin.Username, auth.ClientIP(r), r.UserAgent())
	if err != nil {
		internalError(w, err)
		return
	}
	s.Auth.SetAdminCookie(w, raw)
	writeJSON(w, http.StatusOK, map[string]any{"username": s.Cfg.Admin.Username, "admin_path": s.Cfg.Admin.Path})
}

func (s *Server) adminLogout(w http.ResponseWriter, r *http.Request) {
	if cookie, err := r.Cookie(auth.AdminCookie); err == nil && cookie.Value != "" {
		s.DB.Where("token_hash = ? AND kind = ?", auth.TokenHash(cookie.Value), "admin").Delete(&models.Session{})
	}
	s.Auth.ClearAdminCookie(w)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) adminMe(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"username": auth.AdminFrom(r), "admin_path": s.Cfg.Admin.Path})
}

type adminCounts struct {
	Users         int64 `json:"users"`
	Devices       int64 `json:"devices"`
	DevicesOnline int64 `json:"devices_online"`
	Sources       int64 `json:"sources"`
	SourcesActive int64 `json:"sources_active"`
	Subscriptions int64 `json:"subscriptions"`
	Items         int64 `json:"items"`
	ItemsToday    int64 `json:"items_today"`
	Ratings       int64 `json:"ratings"`
	NfcOpens      int64 `json:"nfc_opens"`
}

func (s *Server) adminOverview(w http.ResponseWriter, r *http.Request) {
	now := time.Now()
	dayStart := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, now.Location())
	var counts adminCounts
	s.DB.Model(&models.User{}).Count(&counts.Users)
	s.DB.Model(&models.Device{}).Where("status = ?", "active").Count(&counts.Devices)
	s.DB.Model(&models.Device{}).Where("status = ? AND last_seen >= ?", "active", now.Add(-2*time.Minute)).Count(&counts.DevicesOnline)
	s.DB.Model(&models.Source{}).Count(&counts.Sources)
	s.DB.Model(&models.Source{}).Where("enabled = ?", true).Count(&counts.SourcesActive)
	s.DB.Model(&models.Subscription{}).Count(&counts.Subscriptions)
	s.DB.Model(&models.Item{}).Count(&counts.Items)
	s.DB.Model(&models.Item{}).Where("COALESCE(published_at, created_at) >= ?", dayStart).Count(&counts.ItemsToday)
	s.DB.Model(&models.ItemRating{}).Count(&counts.Ratings)
	s.DB.Model(&models.ItemNfcOpen{}).Select("COALESCE(SUM(open_count),0)").Scan(&counts.NfcOpens)

	settings, _ := database.GetSettings(s.DB)
	var translationStatus translate.Status
	if s.Translate != nil {
		translationStatus, _ = s.Translate.Snapshot(r.Context())
	}
	interestStatus, _ := s.Interest.StatusAll()
	snapshot := s.Collector.Snapshot()

	type daily struct {
		Day   string `json:"day"`
		Count int64  `json:"count"`
	}
	var dailyRows []daily
	s.DB.Table("items").Select("DATE(created_at) AS day, COUNT(*) AS count").
		Where("created_at >= ?", now.AddDate(0, 0, -13)).
		Group("DATE(created_at)").Order("day").Scan(&dailyRows)

	writeJSON(w, http.StatusOK, map[string]any{
		"build": buildinfo.Current(), "time": now, "counts": counts,
		"settings": settings, "translation": translationStatus, "interest": interestStatus,
		"proxies": snapshot.Proxies, "items_by_day": dailyRows,
		"storage_bytes": dirSize(s.ImageDir),
	})
}

func dirSize(root string) int64 {
	var total int64
	filepath.WalkDir(root, func(_ string, entry os.DirEntry, err error) error {
		if err != nil || entry.IsDir() {
			return nil
		}
		if info, err := entry.Info(); err == nil {
			total += info.Size()
		}
		return nil
	})
	return total
}

type adminUserView struct {
	ID            uint       `json:"id"`
	Email         string     `json:"email"`
	DisplayName   string     `json:"display_name"`
	Status        string     `json:"status"`
	CreatedAt     time.Time  `json:"created_at"`
	LastLoginAt   *time.Time `json:"last_login_at"`
	Subscriptions int64      `json:"subscriptions"`
	Devices       int64      `json:"devices"`
}

func (s *Server) adminUsers(w http.ResponseWriter, r *http.Request) {
	q := strings.TrimSpace(r.URL.Query().Get("q"))
	db := s.DB.Model(&models.User{})
	if q != "" {
		like := "%" + strings.ToLower(q) + "%"
		db = db.Where("LOWER(email) LIKE ? OR LOWER(display_name) LIKE ?", like, like)
	}
	var users []models.User
	if err := db.Order("id DESC").Limit(500).Find(&users).Error; err != nil {
		internalError(w, err)
		return
	}
	out := make([]adminUserView, 0, len(users))
	for _, user := range users {
		view := adminUserView{
			ID: user.ID, Email: user.Email, DisplayName: user.DisplayName,
			Status: user.Status, CreatedAt: user.CreatedAt, LastLoginAt: user.LastLoginAt,
		}
		s.DB.Model(&models.Subscription{}).Where("user_id = ?", user.ID).Count(&view.Subscriptions)
		s.DB.Model(&models.Device{}).Where("user_id = ? AND status = ?", user.ID, "active").Count(&view.Devices)
		out = append(out, view)
	}
	writeJSON(w, http.StatusOK, map[string]any{"users": out})
}

func (s *Server) adminUpdateUser(w http.ResponseWriter, r *http.Request) {
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "用户 ID 不合法")
		return
	}
	var req struct {
		Status        *string `json:"status"`
		PasswordReset bool    `json:"password_reset"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	var user models.User
	if err := s.DB.First(&user, id).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "用户不存在")
		return
	}
	updates := map[string]any{}
	if req.Status != nil {
		status := strings.TrimSpace(*req.Status)
		if status != "active" && status != "disabled" {
			writeError(w, http.StatusBadRequest, "invalid_status", "状态只能是 active 或 disabled")
			return
		}
		updates["status"] = status
	}
	var temporary string
	if req.PasswordReset {
		temporary = "db-" + randomKey(4)
		hash, err := auth.HashPassword(temporary)
		if err != nil {
			internalError(w, err)
			return
		}
		updates["password_hash"] = hash
		s.DB.Where("user_id = ? AND kind = ?", user.ID, "user").Delete(&models.Session{})
	}
	if len(updates) > 0 {
		if err := s.DB.Model(&user).Updates(updates).Error; err != nil {
			internalError(w, err)
			return
		}
	}
	s.audit(r, "user.update", user.Email, "")
	resp := map[string]any{"ok": true}
	if temporary != "" {
		resp["temporary_password"] = temporary
	}
	writeJSON(w, http.StatusOK, resp)
}

type adminInviteView struct {
	models.Invite
	Expired bool `json:"expired"`
	Full    bool `json:"full"`
}

func (s *Server) adminInvites(w http.ResponseWriter, r *http.Request) {
	var invites []models.Invite
	if err := s.DB.Order("id DESC").Limit(200).Find(&invites).Error; err != nil {
		internalError(w, err)
		return
	}
	now := time.Now()
	out := make([]adminInviteView, 0, len(invites))
	for _, invite := range invites {
		out = append(out, adminInviteView{
			Invite:  invite,
			Expired: invite.ExpiresAt != nil && invite.ExpiresAt.Before(now),
			Full:    invite.UsedCount >= invite.MaxUses,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"invites": out})
}

func (s *Server) adminCreateInvite(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Note       string `json:"note"`
		MaxUses    int    `json:"max_uses"`
		ExpiresDay int    `json:"expires_days"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	if req.MaxUses <= 0 {
		req.MaxUses = 1
	}
	if req.MaxUses > 1000 {
		writeError(w, http.StatusBadRequest, "invalid_uses", "最大使用次数不能超过 1000")
		return
	}
	code := newInviteCode()
	var expires *time.Time
	if req.ExpiresDay > 0 {
		t := time.Now().AddDate(0, 0, req.ExpiresDay)
		expires = &t
	}
	invite := models.Invite{
		Code: code, Note: strings.TrimSpace(req.Note), MaxUses: req.MaxUses,
		ExpiresAt: expires, CreatedBy: auth.AdminFrom(r),
	}
	if err := s.DB.Create(&invite).Error; err != nil {
		internalError(w, err)
		return
	}
	s.audit(r, "invite.create", code, "")
	writeJSON(w, http.StatusCreated, invite)
}

func newInviteCode() string {
	const alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
	raw := randomKey(8)
	out := make([]byte, 8)
	for i := 0; i < 8; i++ {
		out[i] = alphabet[int(raw[i])%len(alphabet)]
	}
	return string(out)
}

func (s *Server) adminRevokeInvite(w http.ResponseWriter, r *http.Request) {
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "邀请 ID 不合法")
		return
	}
	now := time.Now()
	res := s.DB.Model(&models.Invite{}).Where("id = ?", id).Update("revoked_at", now)
	if res.Error != nil {
		internalError(w, res.Error)
		return
	}
	s.audit(r, "invite.revoke", "", "")
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

type adminSourceView struct {
	ID            uint       `json:"id"`
	Name          string     `json:"name"`
	URL           string     `json:"url"`
	Enabled       bool       `json:"enabled"`
	Version       uint64     `json:"version"`
	CoverURL      string     `json:"cover_url"`
	Subscribers   int64      `json:"subscribers"`
	Items         int64      `json:"items"`
	ItemsToday    int64      `json:"items_today"`
	LastSuccessAt *time.Time `json:"last_success_at"`
	LastErrorAt   *time.Time `json:"last_error_at"`
	LastError     string     `json:"last_error"`
	NextFetchAt   *time.Time `json:"next_fetch_at"`
	FetchState    string     `json:"fetch_state"`
	LastProxyID   string     `json:"last_proxy_id"`
	ImageFailures int        `json:"image_failures"`
}

func (s *Server) adminSources(w http.ResponseWriter, r *http.Request) {
	q := strings.TrimSpace(r.URL.Query().Get("q"))
	db := s.DB.Model(&models.Source{})
	if q != "" {
		like := "%" + strings.ToLower(q) + "%"
		db = db.Where("LOWER(name) LIKE ? OR LOWER(url) LIKE ?", like, like)
	}
	var sources []models.Source
	if err := db.Order("id DESC").Limit(1000).Find(&sources).Error; err != nil {
		internalError(w, err)
		return
	}
	now := time.Now()
	dayStart := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, now.Location())
	out := make([]adminSourceView, 0, len(sources))
	for _, source := range sources {
		view := adminSourceView{
			ID: source.ID, Name: source.Name, URL: source.URL, Enabled: source.Enabled,
			Version: source.Version, LastSuccessAt: source.LastSuccessAt,
			LastErrorAt: source.LastErrorAt, LastError: source.LastError,
			NextFetchAt: source.NextFetchAt, LastProxyID: source.LastProxyID,
			ImageFailures: source.ImageFailures, FetchState: fetchState(&source),
		}
		if source.CoverKey != "" {
			view.CoverURL = "/image/cover/" + source.CoverKey + ".jpg"
		}
		s.DB.Model(&models.Subscription{}).Where("source_id = ?", source.ID).Count(&view.Subscribers)
		s.DB.Model(&models.Item{}).Where("source_id = ?", source.ID).Count(&view.Items)
		s.DB.Model(&models.Item{}).Where("source_id = ? AND COALESCE(published_at, created_at) >= ?", source.ID, dayStart).Count(&view.ItemsToday)
		out = append(out, view)
	}
	writeJSON(w, http.StatusOK, map[string]any{"sources": out})
}

func (s *Server) adminUpdateSource(w http.ResponseWriter, r *http.Request) {
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "源 ID 不合法")
		return
	}
	var req struct {
		Name *string `json:"name"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	if req.Name != nil {
		name := strings.TrimSpace(*req.Name)
		if len([]rune(name)) < 1 || len([]rune(name)) > 100 {
			writeError(w, http.StatusBadRequest, "invalid_name", "名称长度必须为 1~100 个字符")
			return
		}
		if err := s.DB.Model(&models.Source{}).Where("id = ?", id).Update("name", name).Error; err != nil {
			internalError(w, err)
			return
		}
	}
	s.audit(r, "source.update", "", "")
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) adminRefreshSource(w http.ResponseWriter, r *http.Request) {
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "源 ID 不合法")
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), 20*time.Second)
	defer cancel()
	if err := s.Collector.Refresh(ctx, id); err != nil {
		writeCollectorError(w, err)
		return
	}
	writeJSON(w, http.StatusAccepted, map[string]bool{"ok": true})
}

func (s *Server) adminDeleteSource(w http.ResponseWriter, r *http.Request) {
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "源 ID 不合法")
		return
	}
	var subscribers int64
	s.DB.Model(&models.Subscription{}).Where("source_id = ?", id).Count(&subscribers)
	if subscribers > 0 && !queryBool(r, "force") {
		writeError(w, http.StatusConflict, "source_has_subscribers", "源仍有订阅用户，确认强制删除请带 force=true")
		return
	}
	err := s.DB.Transaction(func(tx *gorm.DB) error {
		var items []models.Item
		tx.Where("source_id = ?", id).Find(&items)
		ids := make([]uint, 0, len(items))
		for _, item := range items {
			ids = append(ids, item.ID)
		}
		if len(ids) > 0 {
			tx.Where("item_id IN ?", ids).Delete(&models.DeviceItemView{})
			tx.Where("item_id IN ?", ids).Delete(&models.ItemRating{})
			tx.Where("item_id IN ?", ids).Delete(&models.ItemNfcOpen{})
			tx.Where("item_id IN ?", ids).Delete(&models.UserItemInterest{})
			tx.Where("id IN ?", ids).Delete(&models.Item{})
		}
		tx.Where("source_id = ?", id).Delete(&models.Subscription{})
		return tx.Delete(&models.Source{}, id).Error
	})
	if err != nil {
		internalError(w, err)
		return
	}
	s.audit(r, "source.delete", "", "")
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) adminSourceItems(w http.ResponseWriter, r *http.Request) {
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "源 ID 不合法")
		return
	}
	limit := queryInt(r, "limit", 30, 1, 100)
	offset := queryInt(r, "offset", 0, 0, 1_000_000)
	q := strings.TrimSpace(r.URL.Query().Get("q"))
	db := s.DB.Model(&models.Item{}).Where("source_id = ?", id)
	if q != "" {
		like := "%" + strings.ToLower(q) + "%"
		db = db.Where("LOWER(title) LIKE ? OR LOWER(translated_title) LIKE ?", like, like)
	}
	var total int64
	db.Count(&total)
	var items []models.Item
	if err := db.Order("COALESCE(published_at, created_at) DESC, id DESC").Limit(limit).Offset(offset).Find(&items).Error; err != nil {
		internalError(w, err)
		return
	}
	out := make([]map[string]any, 0, len(items))
	for _, item := range items {
		out = append(out, map[string]any{
			"id": item.ID, "title": item.Title, "translated_title": item.TranslatedTitle,
			"url": item.URL, "published_at": item.PublishedAt, "created_at": item.CreatedAt,
			"translation_status": item.TranslationStatus,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out, "total": total, "has_more": int64(offset+len(items)) < total})
}

type adminConfigResponse struct {
	TranslationEnabled       bool                  `json:"translation_enabled"`
	RegistrationOpen         bool                  `json:"registration_open"`
	InviteRequired           bool                  `json:"invite_required"`
	DefaultInterestThreshold float64               `json:"default_interest_threshold"`
	FetchIntervalMinutes     int                   `json:"fetch_interval_minutes"`
	MaxAgeHours              int                   `json:"max_age_hours"`
	StocksEnabled            bool                  `json:"stocks_enabled"`
	StocksRefreshSeconds     int                   `json:"stocks_refresh_seconds"`
	Stocks                   []config.StockSymbol  `json:"stocks"`
	InterestModel            string                `json:"interest_model"`
	InterestConfigured       bool                  `json:"interest_configured"`
	APIKeyConfigured         bool                  `json:"api_key_configured"`
}

func (s *Server) adminConfigResponse() (adminConfigResponse, error) {
	settings, err := database.GetSettings(s.DB)
	if err != nil {
		return adminConfigResponse{}, err
	}
	var stocks []config.StockSymbol
	_ = json.Unmarshal([]byte(settings.StocksJSON), &stocks)
	if stocks == nil {
		stocks = []config.StockSymbol{}
	}
	return adminConfigResponse{
		TranslationEnabled: settings.TranslationEnabled, RegistrationOpen: settings.RegistrationOpen,
		InviteRequired: settings.InviteRequired, DefaultInterestThreshold: settings.DefaultInterestThreshold,
		FetchIntervalMinutes: settings.FetchIntervalMinutes, MaxAgeHours: settings.MaxAgeHours,
		StocksEnabled: settings.StocksEnabled, StocksRefreshSeconds: settings.StocksRefreshSeconds,
		Stocks: stocks, InterestModel: settings.InterestModel,
		InterestConfigured: s.Interest.Configured(), APIKeyConfigured: strings.TrimSpace(s.Cfg.Interest.APIKey) != "",
	}, nil
}

func (s *Server) adminGetConfig(w http.ResponseWriter, r *http.Request) {
	resp, err := s.adminConfigResponse()
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) adminPutConfig(w http.ResponseWriter, r *http.Request) {
	var req struct {
		TranslationEnabled       *bool                 `json:"translation_enabled"`
		RegistrationOpen         *bool                 `json:"registration_open"`
		InviteRequired           *bool                 `json:"invite_required"`
		DefaultInterestThreshold *float64              `json:"default_interest_threshold"`
		FetchIntervalMinutes     *int                  `json:"fetch_interval_minutes"`
		MaxAgeHours              *int                  `json:"max_age_hours"`
		StocksEnabled            *bool                 `json:"stocks_enabled"`
		StocksRefreshSeconds     *int                  `json:"stocks_refresh_seconds"`
		Stocks                   *[]config.StockSymbol `json:"stocks"`
		InterestModel            *string               `json:"interest_model"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	_, err := database.UpdateSettings(s.DB, database.GlobalPatch{
		TranslationEnabled: req.TranslationEnabled, RegistrationOpen: req.RegistrationOpen,
		InviteRequired: req.InviteRequired, DefaultInterestThreshold: req.DefaultInterestThreshold,
		FetchIntervalMinutes: req.FetchIntervalMinutes, MaxAgeHours: req.MaxAgeHours,
		StocksEnabled: req.StocksEnabled, StocksRefreshSeconds: req.StocksRefreshSeconds,
		Stocks: req.Stocks, InterestModel: req.InterestModel,
	})
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_settings", err.Error())
		return
	}
	if s.Translate != nil {
		s.Translate.ConfigChanged()
	}
	s.Interest.Notify()
	s.Collector.Notify()
	s.audit(r, "config.update", "", "")
	resp, err := s.adminConfigResponse()
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) adminProxies(w http.ResponseWriter, r *http.Request) {
	snapshot := s.Collector.Snapshot()
	writeJSON(w, http.StatusOK, map[string]any{"proxies": snapshot.Proxies})
}

func (s *Server) adminTranslationStatus(w http.ResponseWriter, r *http.Request) {
	if s.Translate == nil {
		writeJSON(w, http.StatusOK, translate.Status{})
		return
	}
	status, err := s.Translate.Snapshot(r.Context())
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, status)
}

func (s *Server) adminTranslationRetry(w http.ResponseWriter, r *http.Request) {
	if s.Translate == nil {
		writeError(w, http.StatusConflict, "translation_unavailable", "翻译服务未启用")
		return
	}
	if err := s.Translate.Retry(r.Context()); err != nil {
		writeError(w, http.StatusConflict, "translation_disabled", err.Error())
		return
	}
	status, _ := s.Translate.Snapshot(r.Context())
	writeJSON(w, http.StatusOK, status)
}

func (s *Server) adminInterestStatus(w http.ResponseWriter, r *http.Request) {
	status, err := s.Interest.StatusAll()
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, status)
}

func (s *Server) adminInterestRetry(w http.ResponseWriter, r *http.Request) {
	if err := s.Interest.RetryAll(); err != nil {
		internalError(w, err)
		return
	}
	status, _ := s.Interest.StatusAll()
	writeJSON(w, http.StatusOK, status)
}

func (s *Server) adminInterestRescore(w http.ResponseWriter, r *http.Request) {
	if err := s.Interest.RescoreAll(); err != nil {
		internalError(w, err)
		return
	}
	status, _ := s.Interest.StatusAll()
	writeJSON(w, http.StatusOK, status)
}

type adminDeviceView struct {
	deviceView
	UserEmail string `json:"user_email"`
	UserName  string `json:"user_name"`
}

func (s *Server) adminDevices(w http.ResponseWriter, r *http.Request) {
	var devices []models.Device
	if err := s.DB.Order("last_seen DESC, id DESC").Limit(500).Find(&devices).Error; err != nil {
		internalError(w, err)
		return
	}
	out := make([]adminDeviceView, 0, len(devices))
	for i := range devices {
		view := adminDeviceView{deviceView: deviceToView(s.DB, &devices[i], r)}
		if devices[i].UserID != nil {
			var user models.User
			if err := s.DB.Select("email", "display_name").First(&user, *devices[i].UserID).Error; err == nil {
				view.UserEmail, view.UserName = user.Email, user.DisplayName
			}
		}
		out = append(out, view)
	}
	writeJSON(w, http.StatusOK, map[string]any{"devices": out})
}

func (s *Server) adminUnbindDevice(w http.ResponseWriter, r *http.Request) {
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "设备 ID 不合法")
		return
	}
	var device models.Device
	if err := s.DB.First(&device, id).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "设备不存在")
		return
	}
	if err := s.revokeDevice(&device); err != nil {
		internalError(w, err)
		return
	}
	s.audit(r, "device.unbind", device.DeviceID, "")
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) adminAudit(w http.ResponseWriter, r *http.Request) {
	var logs []models.AuditLog
	if err := s.DB.Order("id DESC").Limit(200).Find(&logs).Error; err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"logs": logs})
}

func (s *Server) adminJobs(w http.ResponseWriter, r *http.Request) {
	var jobs []models.FetchJob
	if err := s.DB.Order("created_at DESC").Limit(200).Find(&jobs).Error; err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"jobs": jobs})
}

func (s *Server) audit(r *http.Request, action, target, detail string) {
	_ = s.DB.Create(&models.AuditLog{
		Admin: auth.AdminFrom(r), Action: action, Target: target,
		Detail: detail, IP: auth.ClientIP(r), CreatedAt: time.Now(),
	}).Error
}
