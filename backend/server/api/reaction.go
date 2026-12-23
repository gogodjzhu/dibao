package api

// 三元评价：喜欢 / 一般般 / 不喜欢。用户×条目唯一一条，重复提交覆盖写。
// App 撤销仅回滚上一张一次，次数约束由 App 保证；服务端 DELETE 幂等。
// 评价纯记录，不参与过滤与排序；来源字段区分 App 与设备。

import (
	"net/http"
	"strings"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/models"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

const (
	reactionLike    = "like"
	reactionNeutral = "neutral"
	reactionDislike = "dislike"
)

func validReactionValue(value string) bool {
	return value == reactionLike || value == reactionNeutral || value == reactionDislike
}

type reactionRequest struct {
	Value string `json:"value"`
}

func upsertReaction(db *gorm.DB, userID, itemID uint, value, source, deviceID string, now time.Time) error {
	return db.Clauses(clause.OnConflict{
		Columns: []clause.Column{{Name: "user_id"}, {Name: "item_id"}},
		DoUpdates: clause.Assignments(map[string]any{
			"value": value, "source": source, "device_id": deviceID, "updated_at": now,
		}),
	}).Create(&models.ItemReaction{
		UserID: userID, ItemID: itemID, Value: value, Source: source, DeviceID: deviceID,
		CreatedAt: now, UpdatedAt: now,
	}).Error
}

/* ---------- 用户端 ---------- */

// setItemReaction: POST /api/items/{id}/reaction
func (s *Server) setItemReaction(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "条目 ID 不合法")
		return
	}
	var req reactionRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	value := strings.TrimSpace(req.Value)
	if !validReactionValue(value) {
		writeError(w, http.StatusBadRequest, "invalid_value", "评价必须是 like / neutral / dislike")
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
	now := time.Now()
	if err := upsertReaction(s.DB, user.ID, item.ID, value, "app", "", now); err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"item_id": item.ID, "value": value, "source": "app",
	})
}

// deleteItemReaction: DELETE /api/items/{id}/reaction，幂等。
func (s *Server) deleteItemReaction(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "条目 ID 不合法")
		return
	}
	result := s.DB.Where("user_id = ? AND item_id = ?", user.ID, id).Delete(&models.ItemReaction{})
	if result.Error != nil {
		internalError(w, result.Error)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"item_id": id, "deleted": result.RowsAffected > 0,
	})
}

/* ---------- 设备端 ---------- */

type deviceReactionRequest struct {
	ItemID uint   `json:"item_id"`
	Value  string `json:"value"`
}

// deviceReaction: POST /v1/device/reaction，屏端按键评价，来源记 device。
func (s *Server) deviceReaction(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	var req deviceReactionRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	value := strings.TrimSpace(req.Value)
	if req.ItemID == 0 || !validReactionValue(value) {
		writeError(w, http.StatusBadRequest, "invalid_value", "评价必须是 like / neutral / dislike，条目 ID 不能为空")
		return
	}
	// 设备只评价自己展示过的条目：限定在所属用户订阅的源内。
	var count int64
	s.DB.Model(&models.Subscription{}).
		Joins("JOIN items ON items.source_id = subscriptions.source_id").
		Where("subscriptions.user_id = ? AND items.id = ?", *device.UserID, req.ItemID).
		Count(&count)
	if count == 0 {
		writeError(w, http.StatusNotFound, "item_not_found", "条目不存在")
		return
	}
	now := time.Now()
	if err := upsertReaction(s.DB, *device.UserID, req.ItemID, value, "device", device.DeviceID, now); err != nil {
		internalError(w, err)
		return
	}
	s.DB.Model(device).Update("last_seen", now)
	writeJSON(w, http.StatusOK, map[string]any{
		"item_id": req.ItemID, "value": value, "source": "device", "device_id": device.DeviceID,
	})
}
