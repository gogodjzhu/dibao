package api

// 阅读轨迹：全部 / 阅读过 / 被过滤 三个视图，按 item_id 倒序、游标分页。
// 「读过」= 有三元评价（不限时间窗）；「被过滤」= 当前订阅下未达兴趣
// 条件且在 30 天窗内的条目，按未评分 / 低于阈值区分原因。「全部」是
// 两者的并集，按条目去重后统一排序。

import (
	"net/http"
	"strconv"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/database"
	"dibao/backend/server/interest"
	"dibao/backend/server/models"
)

const (
	historyDefaultLimit = 30
	historyMaxLimit     = 100
	historyWindowDays   = 30
)

const historySelect = `
	SELECT items.id, items.title, items.translated_title, items.url, items.image_key,
	       items.source_id, items.published_at, items.created_at,
	       s.name AS source_name, COALESCE(sub.alias, '') AS alias,
	       COALESCE(r.value, '') AS reaction_value,
	       ui.score AS interest_score, COALESCE(ui.status, '') AS interest_status,
	       COALESCE(ui.policy, '') AS interest_policy,
	       (sub.id IS NOT NULL AND sub.enabled = 1 AND s.enabled = 1
	        AND sub.interest_filter_enabled = 1) AS filter_candidate,
	       (ui.status = 'succeeded' AND ui.policy = ? AND ui.score >= ? AND ui.score <= 5) AS pool_ok
	FROM items
	JOIN sources s ON s.id = items.source_id
	LEFT JOIN subscriptions sub ON sub.source_id = items.source_id AND sub.user_id = ?
	LEFT JOIN user_item_interests ui ON ui.item_id = items.id AND ui.user_id = ?
	LEFT JOIN item_reactions r ON r.item_id = items.id AND r.user_id = ?`

type historyRow struct {
	ID              uint
	Title           string
	TranslatedTitle string
	URL             string
	ImageKey        string
	SourceID        uint
	PublishedAt     *time.Time
	CreatedAt       time.Time
	SourceName      string `gorm:"column:source_name"`
	Alias           string
	ReactionValue   string `gorm:"column:reaction_value"`
	InterestScore   *float64 `gorm:"column:interest_score"`
	InterestStatus  string `gorm:"column:interest_status"`
	InterestPolicy  string `gorm:"column:interest_policy"`
	FilterCandidate bool   `gorm:"column:filter_candidate"`
	PoolOK          bool   `gorm:"column:pool_ok"`
}

type historyItemView struct {
	ItemID        uint       `json:"item_id"`
	Title         string     `json:"title"`
	Source        string     `json:"source"`
	URL           string     `json:"url"`
	ImageURL      string     `json:"image_url"`
	PublishedAt   *time.Time `json:"published_at"`
	Reaction      string     `json:"reaction,omitempty"`
	Filtered      bool       `json:"filtered"`
	FilterReason  string     `json:"filter_reason,omitempty"`
	InterestScore *float64   `json:"interest_score"`
}

type historyResponse struct {
	Filter     string            `json:"filter"`
	Items      []historyItemView `json:"items"`
	NextBefore *uint             `json:"next_before,omitempty"`
}

func (s *Server) listHistory(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	filter := r.URL.Query().Get("filter")
	switch filter {
	case "", "all", "read", "filtered":
	default:
		writeError(w, http.StatusBadRequest, "invalid_filter", "filter 必须是 all / read / filtered")
		return
	}
	if filter == "" {
		filter = "all"
	}

	limit := historyDefaultLimit
	if raw := r.URL.Query().Get("limit"); raw != "" {
		parsed, err := strconv.Atoi(raw)
		if err != nil || parsed < 1 || parsed > historyMaxLimit {
			writeError(w, http.StatusBadRequest, "invalid_limit", "limit 必须在 1~100")
			return
		}
		limit = parsed
	}
	var before uint
	if raw := r.URL.Query().Get("before"); raw != "" {
		parsed, err := strconv.ParseUint(raw, 10, 64)
		if err != nil || parsed == 0 {
			writeError(w, http.StatusBadRequest, "invalid_before", "before 必须是条目 ID")
			return
		}
		before = uint(parsed)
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

	args := []interface{}{policy, userSettings.InterestThreshold, user.ID, user.ID, user.ID}
	query := historySelect
	switch filter {
	case "read":
		query += " WHERE r.user_id = ?"
		args = append(args, user.ID)
	case "filtered":
		query += " WHERE (sub.id IS NOT NULL AND sub.enabled = 1 AND s.enabled = 1" +
			" AND sub.interest_filter_enabled = 1" +
			" AND NOT (ui.status = 'succeeded' AND ui.policy = ? AND ui.score >= ? AND ui.score <= 5))" +
			" AND COALESCE(items.published_at, items.created_at) > ?"
		args = append(args, policy, userSettings.InterestThreshold, time.Now().Add(-historyWindowDays*24*time.Hour))
	case "all":
		query += " WHERE r.user_id = ? OR (" +
			"sub.id IS NOT NULL AND sub.enabled = 1 AND s.enabled = 1" +
			" AND sub.interest_filter_enabled = 1" +
			" AND NOT (ui.status = 'succeeded' AND ui.policy = ? AND ui.score >= ? AND ui.score <= 5)" +
			" AND COALESCE(items.published_at, items.created_at) > ?)"
		args = append(args, user.ID, policy, userSettings.InterestThreshold,
			time.Now().Add(-historyWindowDays*24*time.Hour))
	}
	if before > 0 {
		query += " AND items.id < ?"
		args = append(args, before)
	}
	query += " ORDER BY items.id DESC LIMIT ?"
	args = append(args, limit+1)

	var rows []historyRow
	if err := s.DB.Raw(query, args...).Scan(&rows).Error; err != nil {
		internalError(w, err)
		return
	}

	hasMore := len(rows) > limit
	if hasMore {
		rows = rows[:limit]
	}
	resp := historyResponse{Filter: filter, Items: make([]historyItemView, 0, len(rows))}
	for _, row := range rows {
		imagePath := ""
		if row.ImageKey != "" {
			imagePath = "/image/" + row.ImageKey + ".jpg"
		}
		name := row.Alias
		if name == "" {
			name = row.SourceName
		}
		view := historyItemView{
			ItemID: row.ID,
			Title: displayTitle(settings, userSettings, &models.Item{
				Title: row.Title, TranslatedTitle: row.TranslatedTitle,
			}),
			Source: name, URL: row.URL, ImageURL: absoluteURL(r, imagePath),
			PublishedAt: row.PublishedAt, Reaction: row.ReactionValue,
			InterestScore: row.InterestScore,
		}
		if row.FilterCandidate && !row.PoolOK {
			view.Filtered = true
			if row.InterestStatus == "succeeded" && row.InterestPolicy == policy {
				view.FilterReason = "below_threshold"
			} else {
				view.FilterReason = "unscored"
			}
		}
		resp.Items = append(resp.Items, view)
	}
	if hasMore && len(rows) > 0 {
		last := rows[len(rows)-1].ID
		resp.NextBefore = &last
	}
	writeJSON(w, http.StatusOK, resp)
}
