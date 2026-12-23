package api

import (
	"errors"
	"net/http"
	"strings"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/models"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

type deviceView struct {
	ID              uint       `json:"id"`
	DeviceID        string     `json:"device_id"`
	Name            string     `json:"name"`
	Model           string     `json:"model"`
	FirmwareVersion string     `json:"firmware_version"`
	Status          string     `json:"status"`
	Online          bool       `json:"online"`
	LastSeen        *time.Time `json:"last_seen"`
	BoundAt         *time.Time `json:"bound_at"`
	CreatedAt       time.Time  `json:"created_at"`
	NFCSlug         string     `json:"nfc_slug"`
	NFCURL          string     `json:"nfc_url"`
	CurrentItemID   *uint      `json:"current_item_id"`
	CurrentTitle    string     `json:"current_title"`
	ConfigVersion   uint64     `json:"config_version"`
	ConfigApplied   uint64     `json:"config_applied"`
	ConfigPending   bool       `json:"config_pending"`
}

func deviceToView(db *gorm.DB, device *models.Device, r *http.Request) deviceView {
	view := deviceView{
		ID: device.ID, DeviceID: device.DeviceID, Name: device.Name, Model: device.Model,
		FirmwareVersion: device.FirmwareVersion, Status: device.Status,
		LastSeen: device.LastSeen, BoundAt: device.BoundAt, CreatedAt: device.CreatedAt,
		NFCSlug: device.NFCSlug, NFCURL: absoluteURL(r, "/n/"+device.NFCSlug),
		CurrentItemID: device.CurrentItemID,
	}
	if device.LastSeen != nil && time.Since(*device.LastSeen) < 2*time.Minute {
		view.Online = true
	}
	if device.CurrentItemID != nil {
		var item models.Item
		if err := db.Select("title").First(&item, *device.CurrentItemID).Error; err == nil {
			view.CurrentTitle = item.Title
		}
	}
	// 配置行由 /api/devices/{id}/config 首次访问时创建；此处只读。
	var config models.DeviceConfig
	if err := db.Select("version", "applied").
		Where("device_id = ?", device.DeviceID).Limit(1).Find(&config).Error; err == nil && config.DeviceID != "" {
		view.ConfigVersion = config.Version
		view.ConfigApplied = config.Applied
		view.ConfigPending = config.Version > config.Applied
	}
	return view
}

func (s *Server) listDevices(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	var devices []models.Device
	if err := s.DB.Where("user_id = ?", user.ID).Order("last_seen DESC, id DESC").Find(&devices).Error; err != nil {
		internalError(w, err)
		return
	}
	out := make([]deviceView, 0, len(devices))
	for i := range devices {
		out = append(out, deviceToView(s.DB, &devices[i], r))
	}
	writeJSON(w, http.StatusOK, map[string]any{"devices": out})
}

type claimRequest struct {
	Code string `json:"code"`
	Name string `json:"name"`
}

func (s *Server) claimDevice(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	key := "claim:" + auth.ClientIP(r)
	if !s.Limiter.Allow(key, 20, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "绑定尝试过于频繁")
		return
	}
	var req claimRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	code := strings.ToUpper(strings.TrimSpace(req.Code))
	if len(code) != 6 {
		writeError(w, http.StatusBadRequest, "invalid_code", "请输入 6 位配对码")
		return
	}
	name := strings.TrimSpace(req.Name)
	if len([]rune(name)) > 32 {
		writeError(w, http.StatusBadRequest, "invalid_name", "设备名称最长 32 个字符")
		return
	}
	if name == "" {
		name = "我的设备"
	}
	now := time.Now()
	var device models.Device
	err := s.DB.Transaction(func(tx *gorm.DB) error {
		err := tx.Clauses(clause.Locking{Strength: "UPDATE"}).
			Where("pairing_code = ? AND status = ?", code, "pending").First(&device).Error
		if err != nil {
			return err
		}
		if device.PairingExpires == nil || device.PairingExpires.Before(now) {
			return errPairingExpired
		}
		device.UserID = &user.ID
		device.Name = name
		device.Status = "active"
		device.BoundAt = &now
		device.PairingCode = ""
		device.PairingExpires = nil
		return tx.Save(&device).Error
	})
	if errors.Is(err, gorm.ErrRecordNotFound) {
		writeError(w, http.StatusNotFound, "invalid_code", "配对码无效或已使用")
		return
	}
	if errors.Is(err, errPairingExpired) {
		writeError(w, http.StatusGone, "code_expired", "配对码已过期，请在设备上刷新")
		return
	}
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, deviceToView(s.DB, &device, r))
}

var errPairingExpired = errors.New("配对码已过期")

func (s *Server) updateDevice(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "设备 ID 不合法")
		return
	}
	var req struct {
		Name string `json:"name"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	name := strings.TrimSpace(req.Name)
	if len([]rune(name)) < 1 || len([]rune(name)) > 32 {
		writeError(w, http.StatusBadRequest, "invalid_name", "设备名称长度必须为 1~32 个字符")
		return
	}
	var device models.Device
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).First(&device).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "设备不存在")
		return
	}
	if err := s.DB.Model(&device).Update("name", name).Error; err != nil {
		internalError(w, err)
		return
	}
	device.Name = name
	writeJSON(w, http.StatusOK, deviceToView(s.DB, &device, r))
}

func (s *Server) unbindDevice(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "设备 ID 不合法")
		return
	}
	var device models.Device
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).First(&device).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "设备不存在")
		return
	}
	if err := s.revokeDevice(&device); err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

// revokeDevice 让旧 token 立即失效并清空该设备的全部子数据
// （行情关注、配置整包、配对命令、在场段、展示记录、NFC 记录），
// 设备下次请求会收到 401 并重新进入配对，下一个租户不继承任何数据。
func (s *Server) revokeDevice(device *models.Device) error {
	raw, hash, prefix, err := auth.RandomToken(32, "revoked_")
	_ = raw
	if err != nil {
		return err
	}
	return s.DB.Transaction(func(tx *gorm.DB) error {
		if err := tx.Model(device).Updates(map[string]any{
			"user_id": nil, "status": "revoked", "token_hash": hash, "token_prefix": prefix,
			"pairing_code": "", "pairing_expires": nil, "current_item_id": nil,
		}).Error; err != nil {
			return err
		}
		return deleteDeviceChildren(tx, device.DeviceID)
	})
}

// deleteDeviceChildren 删除单台设备的全部子表数据，解绑与注销共用。
func deleteDeviceChildren(tx *gorm.DB, deviceID string) error {
	for _, table := range []struct {
		model any
		scope string
	}{
		{&models.DeviceStock{}, "device_id = ?"},
		{&models.DeviceConfig{}, "device_id = ?"},
		{&models.DevicePresencePairing{}, "device_id = ?"},
		{&models.DevicePresenceSegment{}, "device_id = ?"},
		{&models.DeviceItemView{}, "device_id = ?"},
		{&models.ItemNfcOpen{}, "device_id = ?"},
	} {
		if err := tx.Where(table.scope, deviceID).Delete(table.model).Error; err != nil {
			return err
		}
	}
	return nil
}
