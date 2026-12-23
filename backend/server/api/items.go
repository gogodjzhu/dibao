package api

// 条目详情：App 文章页的数据源。访问控制在「已订阅该源或曾有评价」内，
// 覆盖定版、轨迹与 NFC 当前条目等全部入口；纯外部条目不允许读取。

import (
	"net/http"
	"time"
	"unicode/utf8"

	"dibao/backend/server/auth"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
	"gorm.io/gorm"
)

// readSecondsEstimate 是 v1 阅读时长估算：按标题字数 300 字/分钟折算，
// 正文管线上线后改为按正文字数重算。
func readSecondsEstimate(title string) int {
	runes := utf8.RuneCountInString(title)
	seconds := (runes + 4) / 5
	if seconds < 5 {
		seconds = 5
	}
	if seconds > 600 {
		seconds = 600
	}
	return seconds
}

// displayTitle 按全局开关与用户偏好选择展示标题（译文优先）。
func displayTitle(settings models.AppSettings, userSettings models.UserSettings, item *models.Item) string {
	if settings.TranslationEnabled && userSettings.TranslationDisplay && item.TranslatedTitle != "" {
		return item.TranslatedTitle
	}
	return item.Title
}

type itemDetailView struct {
	ID             uint       `json:"id"`
	Title          string     `json:"title"`
	OriginalTitle  string     `json:"original_title"`
	Source         string     `json:"source"`
	URL            string     `json:"url"`
	Content        string     `json:"content"`
	ImageURL       string     `json:"image_url"`
	PublishedAt    *time.Time `json:"published_at"`
	InterestScore  *float64   `json:"interest_score"`
	InterestStatus string     `json:"interest_status"`
	Reaction       string     `json:"reaction,omitempty"`
	ReadSeconds    int        `json:"read_seconds"`
}

// itemAccessible 判断用户能否读取该条目：源被订阅（不要求启用）或曾有评价。
func itemAccessible(db *gorm.DB, userID, itemID uint) bool {
	var count int64
	db.Model(&models.Subscription{}).
		Joins("JOIN items ON items.source_id = subscriptions.source_id").
		Where("subscriptions.user_id = ? AND items.id = ?", userID, itemID).
		Count(&count)
	if count > 0 {
		return true
	}
	db.Model(&models.ItemReaction{}).
		Where("user_id = ? AND item_id = ?", userID, itemID).
		Count(&count)
	return count > 0
}

// buildItemView 组装单条条目的完整视图（含兴趣评分与三元评价）。
func (s *Server) buildItemView(r *http.Request, user *models.User, item *models.Item) (itemDetailView, error) {
	settings, err := database.GetSettings(s.DB)
	if err != nil {
		return itemDetailView{}, err
	}
	userSettings, err := database.GetUserSettings(s.DB, user.ID)
	if err != nil {
		return itemDetailView{}, err
	}

	var source models.Source
	if err := s.DB.First(&source, item.SourceID).Error; err != nil {
		return itemDetailView{}, err
	}
	var sub models.Subscription
	s.DB.Where("user_id = ? AND source_id = ?", user.ID, item.SourceID).Limit(1).Find(&sub)
	var subPtr *models.Subscription
	if sub.ID != 0 {
		subPtr = &sub
	}

	var interest models.UserItemInterest
	s.DB.Where("user_id = ? AND item_id = ?", user.ID, item.ID).Limit(1).Find(&interest)

	var reaction models.ItemReaction
	s.DB.Where("user_id = ? AND item_id = ?", user.ID, item.ID).Limit(1).Find(&reaction)

	imagePath := coverURL(item, subPtr, &source)
	if imagePath == "" {
		imagePath = "/image/cover/" + source.CoverKey + ".jpg"
	}
	name := sub.Alias
	if name == "" {
		name = source.Name
	}

	view := itemDetailView{
		ID: item.ID, Title: displayTitle(settings, userSettings, item), OriginalTitle: item.Title,
		Source: name, URL: item.URL, Content: item.Content,
		ImageURL: absoluteURL(r, imagePath), PublishedAt: item.PublishedAt,
		ReadSeconds: readSecondsEstimate(item.Title),
	}
	if interest.ID != 0 {
		view.InterestScore = interest.Score
		view.InterestStatus = interest.Status
	}
	if reaction.ID != 0 {
		view.Reaction = reaction.Value
	}
	return view, nil
}

// getItemDetail 是文章页接口：GET /api/items/{id}。
func (s *Server) getItemDetail(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "条目 ID 不合法")
		return
	}
	var item models.Item
	if err := s.DB.First(&item, id).Error; err != nil {
		writeError(w, http.StatusNotFound, "item_not_found", "条目不存在")
		return
	}
	if !itemAccessible(s.DB, user.ID, item.ID) {
		writeError(w, http.StatusNotFound, "item_not_found", "条目不存在")
		return
	}
	view, err := s.buildItemView(r, user, &item)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, view)
}
