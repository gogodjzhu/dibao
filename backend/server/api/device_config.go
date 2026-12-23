package api

import (
	"encoding/json"
	"net/http"
	"time"

	"dibao/backend/server/models"
	"gorm.io/gorm"
)

// 设备配置整包：服务端唯一权威。App 按组提交 → 服务端合并校验 →
// version+1 落整包；设备在 next/stocks 轮询中发现 version 变化后拉取、
// 应用并回报 ack。旧通道（pomodoro 策略、portal 展示配置）全部拆除。

type deviceConfigView struct {
	DeviceID string                    `json:"device_id"`
	Version  uint64                    `json:"version"`
	Applied  uint64                    `json:"applied"`
	Pending  bool                      `json:"pending"`
	Config   models.DeviceConfigPayload `json:"config"`
	UpdatedAt time.Time                `json:"updated_at"`
}

func configToView(row *models.DeviceConfig) deviceConfigView {
	var payload models.DeviceConfigPayload
	_ = json.Unmarshal([]byte(row.Payload), &payload)
	return deviceConfigView{
		DeviceID: row.DeviceID, Version: row.Version, Applied: row.Applied,
		Pending: row.Version > row.Applied, Config: payload, UpdatedAt: row.UpdatedAt,
	}
}

// ensureDeviceConfig 首次访问时生成默认整包；设备换绑到其他用户时
// 整行重置为默认（version 回到 1），不跨租户继承旧配置。
func (s *Server) ensureDeviceConfig(device *models.Device) (models.DeviceConfig, error) {
	if device.UserID == nil {
		return models.DeviceConfig{}, errDeviceUnbound
	}
	var row models.DeviceConfig
	err := s.DB.Where("device_id = ?", device.DeviceID).Limit(1).Find(&row).Error
	if err != nil {
		return row, err
	}
	defaults := models.DeviceConfig{
		DeviceID: device.DeviceID, UserID: *device.UserID, Version: 1, Applied: 0,
	}
	payload, _ := json.Marshal(models.DefaultDeviceConfigPayload())
	defaults.Payload = string(payload)
	if row.DeviceID == "" {
		return defaults, s.DB.Create(&defaults).Error
	}
	if row.UserID != *device.UserID {
		row = defaults
		err = s.DB.Model(&models.DeviceConfig{}).Where("device_id = ?", device.DeviceID).
			Updates(map[string]any{
				"user_id": defaults.UserID, "version": uint64(1), "applied": uint64(0),
				"payload": defaults.Payload, "updated_at": time.Now(),
			}).Error
		return row, err
	}
	return row, nil
}

// configPayloadOf 解析配置行内保存的整包 JSON。
func configPayloadOf(row *models.DeviceConfig) (models.DeviceConfigPayload, error) {
	var payload models.DeviceConfigPayload
	if err := json.Unmarshal([]byte(row.Payload), &payload); err != nil {
		return models.DefaultDeviceConfigPayload(), err
	}
	return payload, nil
}

func (s *Server) getDeviceConfig(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userDevice(w, r)
	if !ok {
		return
	}
	row, err := s.ensureDeviceConfig(device)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, configToView(&row))
}

func (s *Server) putDeviceConfig(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userDevice(w, r)
	if !ok {
		return
	}
	row, err := s.ensureDeviceConfig(device)
	if err != nil {
		internalError(w, err)
		return
	}
	var current models.DeviceConfigPayload
	if current, err = configPayloadOf(&row); err != nil {
		internalError(w, err)
		return
	}
	body, err := readBody(r)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "请求体不是合法 JSON")
		return
	}
	next, err := models.MergeSections(current, body)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_config", err.Error())
		return
	}
	payload, err := json.Marshal(next)
	if err != nil {
		internalError(w, err)
		return
	}
	row.Payload = string(payload)
	row.Version++
	row.UpdatedAt = time.Now()
	if err := s.DB.Model(&models.DeviceConfig{}).Where("device_id = ?", row.DeviceID).
		Updates(map[string]any{
			"version": row.Version, "payload": row.Payload, "updated_at": row.UpdatedAt,
		}).Error; err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, configToView(&row))
}

type deviceConfigResponse struct {
	Version uint64 `json:"version"`
	models.DeviceConfigPayload
}

func (s *Server) deviceConfigGet(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	row, err := s.ensureDeviceConfig(device)
	if err != nil {
		internalError(w, err)
		return
	}
	payload, err := configPayloadOf(&row)
	if err != nil {
		internalError(w, err)
		return
	}
	s.DB.Model(device).Update("last_seen", time.Now())
	writeJSON(w, http.StatusOK, deviceConfigResponse{Version: row.Version, DeviceConfigPayload: payload})
}

func (s *Server) deviceConfigAck(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	var req struct {
		Version uint64 `json:"version"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	if req.Version == 0 {
		writeError(w, http.StatusBadRequest, "invalid_version", "版本号不合法")
		return
	}
	row, err := s.ensureDeviceConfig(device)
	if err != nil {
		internalError(w, err)
		return
	}
	if req.Version > row.Version {
		writeError(w, http.StatusBadRequest, "invalid_version", "回报版本超过服务端版本")
		return
	}
	if req.Version <= row.Applied {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "applied": row.Applied})
		return
	}
	if err := s.DB.Model(&models.DeviceConfig{}).Where("device_id = ?", row.DeviceID).
		Update("applied", req.Version).Error; err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "applied": req.Version})
}

// deviceConfigVersion 返回设备当前配置版本；无配置行时为 0。
// 供 next/stocks 响应携带，让设备零成本发现配置变化。
func deviceConfigVersion(db *gorm.DB, deviceID string) uint64 {
	var row models.DeviceConfig
	if err := db.Select("version").Where("device_id = ?", deviceID).Limit(1).Find(&row).Error; err != nil {
		return 0
	}
	return row.Version
}
