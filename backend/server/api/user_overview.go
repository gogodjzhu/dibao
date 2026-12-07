package api

import (
	"net/http"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
)

type overviewCounts struct {
	Subscriptions int64 `json:"subscriptions"`
	Devices       int64 `json:"devices"`
	DevicesOnline int64 `json:"devices_online"`
	ItemsToday    int64 `json:"items_today"`
	Ratings       int64 `json:"ratings"`
	NfcOpens      int64 `json:"nfc_opens"`
}

type recentItem struct {
	ID          uint       `json:"id"`
	Title       string     `json:"title"`
	Source      string     `json:"source"`
	PublishedAt *time.Time `json:"published_at"`
	CreatedAt   time.Time  `json:"created_at"`
}

func (s *Server) overview(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	now := time.Now()
	dayStart := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, now.Location())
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

	var counts overviewCounts
	s.DB.Model(&models.Subscription{}).Where("user_id = ?", user.ID).Count(&counts.Subscriptions)
	s.DB.Model(&models.Device{}).Where("user_id = ?", user.ID).Count(&counts.Devices)
	s.DB.Model(&models.Device{}).Where("user_id = ? AND last_seen >= ?", user.ID, now.Add(-2*time.Minute)).Count(&counts.DevicesOnline)
	s.DB.Table("items").
		Joins("JOIN subscriptions sub ON sub.source_id = items.source_id AND sub.user_id = ? AND sub.enabled = ?", user.ID, true).
		Joins("JOIN sources s ON s.id = items.source_id AND s.enabled = ?", true).
		Where("COALESCE(items.published_at, items.created_at) >= ?", dayStart).
		Distinct("items.id").Count(&counts.ItemsToday)
	s.DB.Table("item_ratings r").
		Joins("JOIN devices d ON d.device_id = r.device_id AND d.user_id = ?", user.ID).
		Count(&counts.Ratings)
	s.DB.Table("item_nfc_opens o").
		Joins("JOIN devices d ON d.device_id = o.device_id AND d.user_id = ?", user.ID).
		Select("COALESCE(SUM(o.open_count), 0)").Scan(&counts.NfcOpens)

	var subs []models.Subscription
	s.DB.Where("user_id = ?", user.ID).Order("id").Limit(6).Find(&subs)
	feeds := make([]feedView, 0, len(subs))
	for _, sub := range subs {
		var source models.Source
		if err := s.DB.First(&source, sub.SourceID).Error; err == nil {
			feeds = append(feeds, s.feedView(user.ID, sub, source, now))
		}
	}
	var devices []models.Device
	s.DB.Where("user_id = ?", user.ID).Order("last_seen DESC, id DESC").Limit(6).Find(&devices)
	deviceViews := make([]deviceView, 0, len(devices))
	for i := range devices {
		deviceViews = append(deviceViews, deviceToView(s.DB, &devices[i], r))
	}

	type row struct {
		ID              uint
		Title           string
		TranslatedTitle string
		Alias           string
		SourceName      string
		PublishedAt     *time.Time
		CreatedAt       time.Time
	}
	var rows []row
	s.DB.Table("items").
		Select("items.id, items.title, items.translated_title, sub.alias, s.name AS source_name, items.published_at, items.created_at").
		Joins("JOIN subscriptions sub ON sub.source_id = items.source_id AND sub.user_id = ? AND sub.enabled = ?", user.ID, true).
		Joins("JOIN sources s ON s.id = items.source_id AND s.enabled = ?", true).
		Order("COALESCE(items.published_at, items.created_at) DESC, items.id DESC").
		Limit(8).Scan(&rows)
	recent := make([]recentItem, 0, len(rows))
	for _, row := range rows {
		title := row.Title
		if settings.TranslationEnabled && userSettings.TranslationDisplay && row.TranslatedTitle != "" {
			title = row.TranslatedTitle
		}
		name := row.Alias
		if name == "" {
			name = row.SourceName
		}
		recent = append(recent, recentItem{ID: row.ID, Title: title, Source: name, PublishedAt: row.PublishedAt, CreatedAt: row.CreatedAt})
	}

	interestStatus, err := s.Interest.StatusForUser(user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"user":        toUserPayload(user),
		"counts":      counts,
		"feeds":       feeds,
		"devices":     deviceViews,
		"recent":      recent,
		"interest":    interestStatus,
		"server_time": now,
	})
}
