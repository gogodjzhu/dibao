package api

import (
	"context"
	"errors"
	"io"
	"net/http"
	"strings"
	"time"

	"dibao/backend/internal/protocol"
	"dibao/backend/server/auth"
	"dibao/backend/server/cover"
	"dibao/backend/server/database"
	"dibao/backend/server/interest"
	"dibao/backend/server/models"
	"gorm.io/gorm"
)

type feedView struct {
	ID                    uint       `json:"id"`
	SourceID              uint       `json:"source_id"`
	Name                  string     `json:"name"`
	SourceName            string     `json:"source_name"`
	Alias                 string     `json:"alias"`
	URL                   string     `json:"url"`
	SiteURL               string     `json:"site_url"`
	Description           string     `json:"description"`
	Enabled               bool       `json:"enabled"`
	SourceEnabled         bool       `json:"source_enabled"`
	InterestFilterEnabled bool       `json:"interest_filter_enabled"`
	CoverURL              string     `json:"cover_url"`
	CreatedAt             time.Time  `json:"created_at"`
	LastSuccessAt         *time.Time `json:"last_success_at"`
	LastErrorAt           *time.Time `json:"last_error_at"`
	LastError             string     `json:"last_error"`
	NextFetchAt           *time.Time `json:"next_fetch_at"`
	FetchState            string     `json:"fetch_state"`
	ItemCount             int64      `json:"item_count"`
	TodayCount            int64      `json:"today_count"`
}

func (s *Server) feedView(userID uint, sub models.Subscription, source models.Source, now time.Time) feedView {
	name := sub.Alias
	if name == "" {
		name = source.Name
	}
	view := feedView{
		ID: sub.ID, SourceID: source.ID, Name: name, SourceName: source.Name, Alias: sub.Alias,
		URL: source.URL, SiteURL: source.SiteURL, Description: source.Description,
		Enabled: sub.Enabled, SourceEnabled: source.Enabled,
		InterestFilterEnabled: sub.InterestFilterEnabled,
		CreatedAt:             sub.CreatedAt, LastSuccessAt: source.LastSuccessAt,
		LastErrorAt: source.LastErrorAt, LastError: source.LastError,
		NextFetchAt: source.NextFetchAt,
	}
	if sub.CoverKey != "" {
		view.CoverURL = "/image/cover/" + sub.CoverKey + ".jpg"
	} else if source.CoverKey != "" {
		view.CoverURL = "/image/cover/" + source.CoverKey + ".jpg"
	}
	view.FetchState = fetchState(&source)
	if !source.Enabled {
		view.FetchState = "disabled"
	}
	s.DB.Model(&models.Item{}).Where("source_id = ?", source.ID).Count(&view.ItemCount)
	dayStart := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, now.Location())
	s.DB.Model(&models.Item{}).Where("source_id = ? AND COALESCE(published_at, created_at) >= ?", source.ID, dayStart).Count(&view.TodayCount)
	return view
}

func fetchState(source *models.Source) string {
	if !source.Enabled {
		return "disabled"
	}
	if source.LastError != "" && (source.LastSuccessAt == nil || (source.LastErrorAt != nil && source.LastErrorAt.After(*source.LastSuccessAt))) {
		return "failed"
	}
	if source.NextFetchAt != nil && source.NextFetchAt.After(time.Now()) {
		return "scheduled"
	}
	if source.LastSuccessAt != nil {
		return "idle"
	}
	return "waiting"
}

func (s *Server) listFeeds(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	var subs []models.Subscription
	if err := s.DB.Where("user_id = ?", user.ID).Order("id").Find(&subs).Error; err != nil {
		internalError(w, err)
		return
	}
	now := time.Now()
	out := make([]feedView, 0, len(subs))
	for _, sub := range subs {
		var source models.Source
		if err := s.DB.First(&source, sub.SourceID).Error; err != nil {
			continue
		}
		out = append(out, s.feedView(user.ID, sub, source, now))
	}
	writeJSON(w, http.StatusOK, map[string]any{"feeds": out})
}

type feedInput struct {
	URL                   string `json:"url"`
	Name                  string `json:"name"`
	Alias                 string `json:"alias"`
	Enabled               *bool  `json:"enabled"`
	InterestFilterEnabled *bool  `json:"interest_filter_enabled"`
}

func (s *Server) createFeed(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	var req feedInput
	if !decodeJSON(w, r, &req) {
		return
	}
	rawURL, err := cleanFeedURL(req.URL, s.Cfg.RSS.AllowPrivate)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_url", err.Error())
		return
	}
	enabled := true
	if req.Enabled != nil {
		enabled = *req.Enabled
	}
	filter := false
	if req.InterestFilterEnabled != nil {
		filter = *req.InterestFilterEnabled
	}
	if filter && !s.interestReady(user.ID) {
		writeError(w, http.StatusBadRequest, "interest_unavailable", "请先在兴趣页填写偏好并确认后端已配置兴趣模型")
		return
	}
	name := strings.TrimSpace(req.Name)
	if name == "" {
		name = hostLabel(rawURL)
	}
	if len([]rune(name)) > 100 {
		writeError(w, http.StatusBadRequest, "invalid_name", "订阅名称过长")
		return
	}
	var sub models.Subscription
	var source models.Source
	err = s.DB.Transaction(func(tx *gorm.DB) error {
		err := tx.Where("url = ?", rawURL).First(&source).Error
		if errors.Is(err, gorm.ErrRecordNotFound) {
			now := time.Now()
			source = models.Source{
				URL: rawURL, Name: name, Enabled: enabled, Version: 1,
				NextFetchAt: &now, CoverKey: randomKey(16),
			}
			if err := tx.Create(&source).Error; err != nil {
				return err
			}
		} else if err != nil {
			return err
		}
		if source.CoverKey == "" {
			source.CoverKey = randomKey(16)
			if err := tx.Model(&models.Source{}).Where("id = ?", source.ID).Update("cover_key", source.CoverKey).Error; err != nil {
				return err
			}
		}
		sub = models.Subscription{
			UserID: user.ID, SourceID: source.ID, Alias: strings.TrimSpace(req.Alias),
			Enabled: enabled, InterestFilterEnabled: filter, CoverKey: randomKey(16),
		}
		if err := tx.Create(&sub).Error; err != nil {
			return err
		}
		if enabled && !source.Enabled {
			now := time.Now()
			if err := tx.Model(&models.Source{}).Where("id = ?", source.ID).Updates(map[string]any{"enabled": true, "next_fetch_at": now}).Error; err != nil {
				return err
			}
			source.Enabled = true
			source.NextFetchAt = &now
		}
		return nil
	})
	if err != nil {
		if isDuplicate(err) {
			writeError(w, http.StatusConflict, "already_subscribed", "你已经订阅了该源")
			return
		}
		internalError(w, err)
		return
	}
	s.Collector.Notify()
	writeJSON(w, http.StatusCreated, s.feedView(user.ID, sub, source, time.Now()))
}

func hostLabel(raw string) string {
	host := raw
	if i := strings.Index(host, "://"); i >= 0 {
		host = host[i+3:]
	}
	if i := strings.IndexAny(host, "/?#"); i >= 0 {
		host = host[:i]
	}
	if host == "" {
		return "RSS"
	}
	return host
}

func (s *Server) previewFeed(w http.ResponseWriter, r *http.Request) {
	var req struct {
		URL string `json:"url"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	rawURL, err := cleanFeedURL(req.URL, s.Cfg.RSS.AllowPrivate)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_url", err.Error())
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), 30*time.Second)
	defer cancel()
	preview, err := s.Collector.Preview(ctx, rawURL)
	if err != nil {
		writeCollectorError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, preview)
}

func (s *Server) updateFeed(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "订阅 ID 不合法")
		return
	}
	var req struct {
		Alias                 *string `json:"alias"`
		Enabled               *bool   `json:"enabled"`
		InterestFilterEnabled *bool   `json:"interest_filter_enabled"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	var sub models.Subscription
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).First(&sub).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "订阅不存在")
		return
	}
	if req.InterestFilterEnabled != nil && *req.InterestFilterEnabled && !s.interestReady(user.ID) {
		writeError(w, http.StatusBadRequest, "interest_unavailable", "请先在兴趣页填写偏好并确认后端已配置兴趣模型")
		return
	}
	updates := map[string]any{}
	if req.Alias != nil {
		alias := strings.TrimSpace(*req.Alias)
		if len([]rune(alias)) > 100 {
			writeError(w, http.StatusBadRequest, "invalid_name", "别名过长")
			return
		}
		updates["alias"] = alias
	}
	if req.Enabled != nil {
		updates["enabled"] = *req.Enabled
	}
	if req.InterestFilterEnabled != nil {
		updates["interest_filter_enabled"] = *req.InterestFilterEnabled
	}
	if len(updates) > 0 {
		if err := s.DB.Model(&sub).Updates(updates).Error; err != nil {
			internalError(w, err)
			return
		}
	}
	var source models.Source
	if err := s.DB.First(&source, sub.SourceID).Error; err != nil {
		internalError(w, err)
		return
	}
	if req.Enabled != nil {
		if err := database.RecomputeSourceEnabled(s.DB, sub.SourceID); err != nil {
			internalError(w, err)
			return
		}
		if *req.Enabled && !source.Enabled {
			now := time.Now()
			s.DB.Model(&models.Source{}).Where("id = ?", source.ID).Updates(map[string]any{"next_fetch_at": now})
			source.Enabled = true
			source.NextFetchAt = &now
			s.Collector.Notify()
		}
		// 重新读取以返回最新状态。
		s.DB.First(&source, sub.SourceID)
	}
	s.DB.First(&sub, sub.ID)
	writeJSON(w, http.StatusOK, s.feedView(user.ID, sub, source, time.Now()))
}

func (s *Server) deleteFeed(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "订阅 ID 不合法")
		return
	}
	var sub models.Subscription
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).First(&sub).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "订阅不存在")
		return
	}
	if err := s.DB.Delete(&sub).Error; err != nil {
		internalError(w, err)
		return
	}
	if err := database.RecomputeSourceEnabled(s.DB, sub.SourceID); err != nil {
		internalError(w, err)
		return
	}
	var remaining int64
	s.DB.Model(&models.Subscription{}).Where("source_id = ?", sub.SourceID).Count(&remaining)
	if remaining == 0 {
		s.DB.Model(&models.Source{}).Where("id = ?", sub.SourceID).Update("next_fetch_at", nil)
	}
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Server) refreshFeed(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "订阅 ID 不合法")
		return
	}
	var sub models.Subscription
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).First(&sub).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "订阅不存在")
		return
	}
	if !sub.Enabled {
		writeError(w, http.StatusConflict, "feed_disabled", "订阅已停用")
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), 20*time.Second)
	defer cancel()
	if err := s.Collector.Refresh(ctx, sub.SourceID); err != nil {
		writeCollectorError(w, err)
		return
	}
	writeJSON(w, http.StatusAccepted, map[string]bool{"ok": true})
}

func writeCollectorError(w http.ResponseWriter, err error) {
	var perr *protocol.Error
	if errors.As(err, &perr) {
		writeError(w, perr.Status, "collector_error", perr.Message)
		return
	}
	if errors.Is(err, context.DeadlineExceeded) {
		writeError(w, http.StatusGatewayTimeout, "timeout", "采集代理响应超时")
		return
	}
	writeError(w, http.StatusServiceUnavailable, "collector_unavailable", "采集代理暂不可用")
}

type itemRow struct {
	ID                 uint       `json:"id"`
	Title              string     `json:"-"`
	TranslatedTitle    string     `json:"-"`
	URL                string     `json:"url"`
	PublishedAt        *time.Time `json:"published_at"`
	CreatedAt          time.Time  `json:"created_at"`
	ImageKey           string     `json:"-"`
	InterestScore      *float64   `json:"interest_score"`
	InterestStatus     string     `json:"interest_status"`
	InterestPolicy     string     `json:"-"`
	InterestModel      string     `json:"interest_model"`
	InterestConfidence *float64   `json:"interest_confidence"`
	InterestScoredAt   *time.Time `json:"interest_scored_at"`
	InterestError      string     `json:"interest_error"`
}

func (s *Server) listFeedItems(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "订阅 ID 不合法")
		return
	}
	var sub models.Subscription
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).First(&sub).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "订阅不存在")
		return
	}
	var source models.Source
	if err := s.DB.First(&source, sub.SourceID).Error; err != nil {
		internalError(w, err)
		return
	}
	settings, err := database.GetSettings(s.DB)
	if err != nil {
		internalError(w, err)
		return
	}
	userSettings, err := database.GetUserSettings(s.DB, user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	policy := interest.CurrentPolicy(userSettings, settings.InterestModel)
	limit := queryInt(r, "limit", 30, 1, 100)
	offset := queryInt(r, "offset", 0, 0, 1_000_000)
	query := strings.TrimSpace(r.URL.Query().Get("q"))
	hideFiltered := queryBool(r, "hide_filtered") && sub.InterestFilterEnabled

	base := s.DB.Table("items").
		Joins("LEFT JOIN user_item_interests ui ON ui.item_id = items.id AND ui.user_id = ?", user.ID).
		Where("items.source_id = ?", sub.SourceID)
	if hideFiltered {
		base = base.Where("ui.status = ? AND ui.policy = ? AND ui.score >= ? AND ui.score <= 5", "succeeded", policy, userSettings.InterestThreshold)
	}
	if query != "" {
		like := "%" + strings.ToLower(query) + "%"
		base = base.Where("LOWER(items.title) LIKE ? OR LOWER(items.translated_title) LIKE ?", like, like)
	}
	var total int64
	if err := base.Session(&gorm.Session{}).Count(&total).Error; err != nil {
		internalError(w, err)
		return
	}
	var rows []itemRow
	if err := base.Select("items.id, items.title, items.translated_title, items.url, items.published_at, items.created_at, items.image_key, ui.score AS interest_score, ui.status AS interest_status, ui.policy AS interest_policy, ui.model AS interest_model, ui.confidence AS interest_confidence, ui.scored_at AS interest_scored_at, ui.error AS interest_error").
		Order("COALESCE(items.published_at, items.created_at) DESC, items.id DESC").
		Limit(limit).Offset(offset).Scan(&rows).Error; err != nil {
		internalError(w, err)
		return
	}
	showTranslation := settings.TranslationEnabled && userSettings.TranslationDisplay
	out := make([]map[string]any, 0, len(rows))
	for _, row := range rows {
		display := row.Title
		original := row.Title
		if showTranslation && row.TranslatedTitle != "" {
			display = row.TranslatedTitle
		}
		out = append(out, map[string]any{
			"id":               row.ID,
			"title":            display,
			"original_title":   original,
			"translated_title": row.TranslatedTitle,
			"url":              row.URL,
			"published_at":     row.PublishedAt,
			"created_at":       row.CreatedAt,
			"image_url": func() string {
				if row.ImageKey != "" {
					return "/image/" + row.ImageKey + ".jpg"
				}
				if sub.CoverKey != "" {
					return "/image/cover/" + sub.CoverKey + ".jpg"
				}
				return "/image/cover/" + source.CoverKey + ".jpg"
			}(),
			"interest_score":      row.InterestScore,
			"interest_status":     row.InterestStatus,
			"interest_stale":      row.InterestPolicy != policy && row.InterestStatus == "succeeded",
			"interest_model":      row.InterestModel,
			"interest_confidence": row.InterestConfidence,
			"interest_scored_at":  row.InterestScoredAt,
			"interest_error":      row.InterestError,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"items": out, "total": total, "has_more": int64(offset+len(rows)) < total,
		"policy": policy, "threshold": userSettings.InterestThreshold,
		"interest_filter_enabled": sub.InterestFilterEnabled,
	})
}

func (s *Server) uploadFeedCover(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "订阅 ID 不合法")
		return
	}
	var sub models.Subscription
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).First(&sub).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "订阅不存在")
		return
	}
	if err := r.ParseMultipartForm(3 << 20); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_form", "请上传 image 字段")
		return
	}
	file, _, err := r.FormFile("image")
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_form", "请上传 image 字段")
		return
	}
	defer file.Close()
	data, err := io.ReadAll(io.LimitReader(file, (2<<20)+1))
	if err != nil || len(data) == 0 || len(data) > 2<<20 {
		writeError(w, http.StatusBadRequest, "invalid_image", "图片最大 2MiB")
		return
	}
	rel, err := cover.SaveUpload(s.ImageDir, data)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_image", err.Error())
		return
	}
	if err := s.DB.Model(&sub).Updates(map[string]any{"cover_image_path": rel, "cover_key": randomKey(16)}).Error; err != nil {
		internalError(w, err)
		return
	}
	s.DB.First(&sub, sub.ID)
	var source models.Source
	s.DB.First(&source, sub.SourceID)
	writeJSON(w, http.StatusOK, s.feedView(user.ID, sub, source, time.Now()))
}

func (s *Server) deleteFeedCover(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "订阅 ID 不合法")
		return
	}
	var sub models.Subscription
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).First(&sub).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "订阅不存在")
		return
	}
	if err := s.DB.Model(&sub).Updates(map[string]any{"cover_image_path": "", "cover_key": randomKey(16)}).Error; err != nil {
		internalError(w, err)
		return
	}
	s.DB.First(&sub, sub.ID)
	var source models.Source
	s.DB.First(&source, sub.SourceID)
	writeJSON(w, http.StatusOK, s.feedView(user.ID, sub, source, time.Now()))
}

// interestReady 判断用户是否已经具备开启兴趣过滤的最低条件。
func (s *Server) interestReady(userID uint) bool {
	if s.Interest == nil || !s.Interest.Configured() {
		return false
	}
	settings, err := database.GetUserSettings(s.DB, userID)
	if err != nil {
		return false
	}
	return strings.TrimSpace(settings.InterestPreferences) != ""
}
