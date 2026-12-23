package api

// 久坐提醒与在场统计。策略（久坐阈值/休息阈值/开关）全部并入设备配置
// 整包，本文件只保留：BLE 配对命令、设备心跳切段、专注循环按当前配置
// 现算。循环规则：连续在场 ≥ 久坐阈值且紧随的离开段 ≥ 休息阈值记 1 个，
// 归入在场段所在日。改目标会重算（重绘）历史热力图，不做历史快照。
// IRK 只保存在设备本地，服务端不接收、不存储手机密钥。

import (
	"net/http"
	"regexp"
	"strings"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/models"
	"gorm.io/gorm/clause"
)

const (
	presenceEnrollTTL = 5 * time.Minute
	// 心跳间隔（设备端 60 秒）的 1.5 倍：超过即视为断网空洞，
	// 即使状态未变也切断一段，避免离线期被连成整段在场。
	presenceHeartbeatGap = 90 * time.Second
	// 最新段结束时刻距今超过该值视为设备离线（页面提示）。
	presenceOfflineAfter = 2 * time.Minute
)

const (
	presenceStatusPresent = "present"
	presenceStatusAbsent  = "absent"
)

/* ---------- 段聚合统计 ---------- */

// overlapSeconds 计算段与某一天 [day, day+24h) 的重叠秒数。
func overlapSeconds(start, end, day time.Time) int64 {
	dayEnd := day.AddDate(0, 0, 1)
	if end.Before(day) || start.After(dayEnd) {
		return 0
	}
	lo := start
	if lo.Before(day) {
		lo = day
	}
	hi := end
	if hi.After(dayEnd) {
		hi = dayEnd
	}
	seconds := int64(hi.Sub(lo).Seconds())
	if seconds < 0 {
		return 0
	}
	return seconds
}

/* ---------- 配对命令与回执 ---------- */

type presencePairingView struct {
	Enrolled        bool       `json:"enrolled"`
	Fingerprint     string     `json:"fingerprint"`
	EnrolledAt      *time.Time `json:"enrolled_at"`
	EnrollRequested bool       `json:"enroll_requested"`
	EnrollExpiresAt *time.Time `json:"enroll_expires_at"`
	ClearRequested  bool       `json:"clear_requested"`
}

// ensurePairing 首次访问时生成默认行；设备换绑到其他用户时整行重置，
// 不跨租户继承配对状态与命令。
func (s *Server) ensurePairing(device *models.Device) (models.DevicePresencePairing, error) {
	if device.UserID == nil {
		return models.DevicePresencePairing{}, errDeviceUnbound
	}
	var row models.DevicePresencePairing
	err := s.DB.Where("device_id = ?", device.DeviceID).Limit(1).Find(&row).Error
	if err != nil {
		return row, err
	}
	if row.DeviceID == "" {
		row = models.DevicePresencePairing{DeviceID: device.DeviceID, UserID: *device.UserID}
		return row, s.DB.Create(&row).Error
	}
	if row.UserID != *device.UserID {
		// 换绑整行重置：不跨租户继承配对状态与在场历史。
		if err := s.DB.Where("device_id = ?", device.DeviceID).
			Delete(&models.DevicePresenceSegment{}).Error; err != nil {
			return row, err
		}
		row = models.DevicePresencePairing{DeviceID: device.DeviceID, UserID: *device.UserID}
		err = s.DB.Model(&models.DevicePresencePairing{}).Where("device_id = ?", device.DeviceID).
			Updates(map[string]any{
				"user_id": row.UserID, "enrolled": false, "irk_fingerprint": "",
				"enrolled_at": nil, "enroll_nonce": "", "enroll_expires_at": nil,
				"clear_pairing": false, "updated_at": time.Now(),
			}).Error
		return row, err
	}
	return row, nil
}

func pairingView(row *models.DevicePresencePairing) presencePairingView {
	now := time.Now()
	view := presencePairingView{
		Enrolled: row.Enrolled, Fingerprint: row.IRKFingerprint, EnrolledAt: row.EnrolledAt,
		ClearRequested: row.ClearPairing,
	}
	if row.EnrollNonce != "" && row.EnrollExpiresAt != nil && row.EnrollExpiresAt.After(now) {
		view.EnrollRequested = true
		view.EnrollExpiresAt = row.EnrollExpiresAt
	}
	return view
}

// userDevice 校验设备属于当前用户（用户端单设备接口共用入口）。
func (s *Server) userDevice(w http.ResponseWriter, r *http.Request) (*models.Device, bool) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "设备 ID 不合法")
		return nil, false
	}
	var device models.Device
	if err := s.DB.Where("id = ? AND user_id = ?", id, user.ID).Limit(1).Find(&device).Error; err != nil {
		internalError(w, err)
		return nil, false
	}
	if device.ID == 0 {
		writeError(w, http.StatusNotFound, "not_found", "设备不存在")
		return nil, false
	}
	return &device, true
}

/* ---------- 用户端：配对命令 ---------- */

func (s *Server) startPresenceEnroll(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userDevice(w, r)
	if !ok {
		return
	}
	if !s.Limiter.Allow("presence-enroll:"+device.DeviceID, 10, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "配对操作过于频繁")
		return
	}
	row, err := s.ensurePairing(device)
	if err != nil {
		internalError(w, err)
		return
	}
	expires := time.Now().Add(presenceEnrollTTL)
	nonce := randomKey(16)
	if err := s.DB.Model(&models.DevicePresencePairing{}).Where("device_id = ?", device.DeviceID).
		Updates(map[string]any{
			"enroll_nonce": nonce, "enroll_expires_at": expires, "clear_pairing": false,
		}).Error; err != nil {
		internalError(w, err)
		return
	}
	row.EnrollNonce = nonce
	row.EnrollExpiresAt = &expires
	row.ClearPairing = false
	writeJSON(w, http.StatusOK, pairingView(&row))
}

func (s *Server) cancelPresenceEnroll(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userDevice(w, r)
	if !ok {
		return
	}
	row, err := s.ensurePairing(device)
	if err != nil {
		internalError(w, err)
		return
	}
	if err := s.DB.Model(&models.DevicePresencePairing{}).Where("device_id = ?", device.DeviceID).
		Updates(map[string]any{"enroll_nonce": "", "enroll_expires_at": nil}).Error; err != nil {
		internalError(w, err)
		return
	}
	row.EnrollNonce = ""
	row.EnrollExpiresAt = nil
	writeJSON(w, http.StatusOK, pairingView(&row))
}

func (s *Server) clearPresencePairing(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userDevice(w, r)
	if !ok {
		return
	}
	row, err := s.ensurePairing(device)
	if err != nil {
		internalError(w, err)
		return
	}
	if err := s.DB.Model(&models.DevicePresencePairing{}).Where("device_id = ?", device.DeviceID).
		Updates(map[string]any{"enroll_nonce": "", "enroll_expires_at": nil, "clear_pairing": true}).Error; err != nil {
		internalError(w, err)
		return
	}
	row.EnrollNonce = ""
	row.EnrollExpiresAt = nil
	row.ClearPairing = true
	writeJSON(w, http.StatusOK, pairingView(&row))
}

/* ---------- 用户端：专注循环（按当前配置现算） ---------- */

var focusMonthPattern = regexp.MustCompile(`^(19|20)\d{2}-(0[1-9]|1[0-2])$`)

type focusDayView struct {
	Day            string `json:"day"`
	Cycles         int    `json:"cycles"`
	PresentMinutes int    `json:"present_minutes"`
}

type focusTodayView struct {
	Status              string     `json:"status"` // present / absent / ""（无数据）
	Online              bool       `json:"online"`
	SegmentStartedAt    *time.Time `json:"segment_started_at"`
	SegmentSeconds      int64      `json:"segment_seconds"`
	LastHeartbeatAt     *time.Time `json:"last_heartbeat_at"`
	TodayCycles         int        `json:"today_cycles"`
	TodayPresentMinutes int        `json:"today_present_minutes"`
}

type focusResponse struct {
	Month       string              `json:"month"`
	Goal        int                 `json:"goal"`
	SitMinutes  int                 `json:"sit_minutes"`
	RestMinutes int                 `json:"rest_minutes"`
	Enabled     bool                `json:"enabled"`
	Days        []focusDayView      `json:"days"`
	Today       focusTodayView      `json:"today"`
	Pairing     presencePairingView `json:"pairing"`
}

// segmentDuration 返回段时长；最新一段进行中时按当前时刻计。
func segmentDuration(segment *models.DevicePresenceSegment, latest bool, now time.Time) time.Duration {
	end := segment.EndedAt
	if latest && now.After(end) && now.Sub(end) <= presenceHeartbeatGap {
		end = now
	}
	if end.Before(segment.StartedAt) {
		end = segment.StartedAt
	}
	return end.Sub(segment.StartedAt)
}

// computeFocus 从段表现算循环与在场分钟。改配置即重算，无历史快照。
func computeFocus(segments []models.DevicePresenceSegment, sitMinutes, restMinutes int, now time.Time, location *time.Location) (map[string]int, map[string]int) {
	sitDuration := time.Duration(sitMinutes) * time.Minute
	restDuration := time.Duration(restMinutes) * time.Minute
	cycles := map[string]int{}
	presentMinutes := map[string]int{}

	for i := range segments {
		segment := &segments[i]
		if segment.Status != presenceStatusPresent {
			continue
		}
		day := segment.StartedAt.In(location).Format("2006-01-02")
		if segmentDuration(segment, i == len(segments)-1, now) >= sitDuration {
			if i+1 < len(segments) && segments[i+1].Status == presenceStatusAbsent &&
				segmentDuration(&segments[i+1], i+1 == len(segments)-1, now) >= restDuration {
				cycles[day]++
			}
		}
		// 在场分钟按与各天的重叠摊分，跨天段计入每一天。
		startDay := segment.StartedAt.In(location)
		startDay = time.Date(startDay.Year(), startDay.Month(), startDay.Day(), 0, 0, 0, 0, location)
		endDay := segment.EndedAt.In(location)
		endDay = time.Date(endDay.Year(), endDay.Month(), endDay.Day(), 0, 0, 0, 0, location)
		for day := startDay; !day.After(endDay); day = day.AddDate(0, 0, 1) {
			seconds := overlapSeconds(segment.StartedAt, segment.EndedAt, day)
			if seconds > 0 {
				presentMinutes[day.Format("2006-01-02")] += int(seconds / 60)
			}
		}
	}
	return cycles, presentMinutes
}

// getDeviceFocus: GET /api/devices/{id}/focus?month=YYYY-MM
func (s *Server) getDeviceFocus(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userDevice(w, r)
	if !ok {
		return
	}
	now := time.Now()
	location := now.Location()
	month := r.URL.Query().Get("month")
	if month == "" {
		month = now.Format("2006-01")
	} else if !focusMonthPattern.MatchString(month) {
		writeError(w, http.StatusBadRequest, "invalid_month", "month 必须是 YYYY-MM")
		return
	}
	monthStart, err := time.ParseInLocation("2006-01", month, location)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_month", "month 必须是 YYYY-MM")
		return
	}
	monthEnd := monthStart.AddDate(0, 1, 0)

	// 目标与阈值按当前配置整包现算（配置由 /api/devices/{id}/config 修改）。
	// ensurePairing 放在段查询之前：换绑时它负责清空旧租户的历史段。
	configRow, err := s.ensureDeviceConfig(device)
	if err != nil {
		internalError(w, err)
		return
	}
	pairing, err := s.ensurePairing(device)
	if err != nil {
		internalError(w, err)
		return
	}
	payload, err := configPayloadOf(&configRow)
	if err != nil {
		internalError(w, err)
		return
	}

	var segments []models.DevicePresenceSegment
	if err := s.DB.Where("device_id = ? AND started_at < ? AND ended_at >= ?",
		device.DeviceID, monthEnd, monthStart).
		Order("started_at ASC").Find(&segments).Error; err != nil {
		internalError(w, err)
		return
	}
	cycles, presentMinutes := computeFocus(segments, payload.Focus.SitMinutes, payload.Focus.RestMinutes, now, location)

	resp := focusResponse{
		Month: month, Goal: payload.Focus.DailyGoal,
		SitMinutes: payload.Focus.SitMinutes, RestMinutes: payload.Focus.RestMinutes,
		Enabled: payload.Focus.Enabled, Days: []focusDayView{},
	}
	for day := monthStart; day.Before(monthEnd); day = day.AddDate(0, 0, 1) {
		key := day.Format("2006-01-02")
		if cycles[key] == 0 && presentMinutes[key] == 0 {
			continue
		}
		resp.Days = append(resp.Days, focusDayView{
			Day: key, Cycles: cycles[key], PresentMinutes: presentMinutes[key],
		})
	}

	// 当日实时状态 + 今日循环，用最近 48 小时的段单独算，覆盖跨月边界。
	var recent []models.DevicePresenceSegment
	if err := s.DB.Where("device_id = ? AND started_at >= ?", device.DeviceID, now.Add(-48*time.Hour)).
		Order("started_at ASC").Find(&recent).Error; err != nil {
		internalError(w, err)
		return
	}
	todayKey := now.In(location).Format("2006-01-02")
	todayCycles, todayMinutes := computeFocus(recent, payload.Focus.SitMinutes, payload.Focus.RestMinutes, now, location)
	resp.Today = focusTodayView{
		Status: "", TodayCycles: todayCycles[todayKey], TodayPresentMinutes: todayMinutes[todayKey],
	}
	if len(recent) > 0 {
		latest := &recent[len(recent)-1]
		resp.Today.Status = latest.Status
		resp.Today.Online = now.Sub(latest.EndedAt) <= presenceOfflineAfter
		started := latest.StartedAt
		resp.Today.SegmentStartedAt = &started
		resp.Today.LastHeartbeatAt = &latest.EndedAt
		resp.Today.SegmentSeconds = int64(segmentDuration(latest, true, now).Seconds())
	}

	resp.Pairing = pairingView(&pairing)
	writeJSON(w, http.StatusOK, resp)
}

/* ---------- 设备端：策略拉取（仅配对命令）与心跳 ---------- */

type devicePresenceConfigResponse struct {
	EnrollRequested bool       `json:"enroll_requested"`
	EnrollNonce     string     `json:"enroll_nonce,omitempty"`
	EnrollExpiresAt *time.Time `json:"enroll_expires_at,omitempty"`
	ClearPairing    bool       `json:"clear_pairing"`
	ServerTime      time.Time  `json:"server_time"`
}

// devicePresenceConfig: GET /v1/device/presence，只下发配对命令，
// 策略已并入 /v1/device/config 整包。
func (s *Server) devicePresenceConfig(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	row, err := s.ensurePairing(device)
	if err != nil {
		internalError(w, err)
		return
	}
	now := time.Now()
	if row.EnrollNonce != "" && row.EnrollExpiresAt != nil && row.EnrollExpiresAt.Before(now) {
		if err := s.DB.Model(&models.DevicePresencePairing{}).Where("device_id = ?", device.DeviceID).
			Updates(map[string]any{"enroll_nonce": "", "enroll_expires_at": nil}).Error; err != nil {
			internalError(w, err)
			return
		}
		row.EnrollNonce = ""
		row.EnrollExpiresAt = nil
	}
	resp := devicePresenceConfigResponse{ClearPairing: row.ClearPairing, ServerTime: now}
	if row.EnrollNonce != "" && row.EnrollExpiresAt != nil {
		resp.EnrollRequested = true
		resp.EnrollNonce = row.EnrollNonce
		resp.EnrollExpiresAt = row.EnrollExpiresAt
	}
	s.DB.Model(device).Update("last_seen", now)
	writeJSON(w, http.StatusOK, resp)
}

type devicePresenceReportRequest struct {
	Status string `json:"status"`
	/* 配对回执字段：设备仅在等待确认时携带。 */
	Enrolled       bool   `json:"enrolled"`
	IRKFingerprint string `json:"irk_fingerprint"`
	EnrollNonce    string `json:"enroll_nonce"`
	EnrollResult   string `json:"enroll_result"`
	PairingCleared bool   `json:"pairing_cleared"`
}

// recordPresence 按心跳切段：状态变化或心跳断档超阈值开新段，
// 否则推进当前段结束时刻。服务端用接收时刻切段，与设备时钟零耦合。
func (s *Server) recordPresence(device *models.Device, status string, now time.Time) error {
	var latest models.DevicePresenceSegment
	if err := s.DB.Where("device_id = ?", device.DeviceID).
		Order("started_at DESC").Limit(1).Find(&latest).Error; err != nil {
		return err
	}
	if latest.ID != 0 && latest.Status == status && now.Sub(latest.EndedAt) <= presenceHeartbeatGap {
		return s.DB.Model(&models.DevicePresenceSegment{}).
			Where("id = ?", latest.ID).
			Update("ended_at", now).Error
	}
	segment := models.DevicePresenceSegment{
		DeviceID:  device.DeviceID,
		UserID:    *device.UserID,
		Status:    status,
		StartedAt: now,
		EndedAt:   now,
	}
	return s.DB.Create(&segment).Error
}

// devicePresenceReport: POST /v1/device/presence，心跳 + 配对回执。
func (s *Server) devicePresenceReport(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	var req devicePresenceReportRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	req.Status = strings.TrimSpace(req.Status)
	switch req.Status {
	case presenceStatusPresent, presenceStatusAbsent:
	default:
		writeError(w, http.StatusBadRequest, "invalid_status", "状态必须是 present 或 absent")
		return
	}

	now := time.Now()
	if err := s.recordPresence(device, req.Status, now); err != nil {
		internalError(w, err)
		return
	}
	pairing, err := s.ensurePairing(device)
	if err != nil {
		internalError(w, err)
		return
	}

	/* 配对回执：upsert 同一行 + 命令确认。回执心跳只在有内容时处理，
	 * 配对时刻以服务器接收时刻为准，设备端不维护时间戳。 */
	if req.EnrollNonce != "" || req.EnrollResult != "" || req.PairingCleared || req.IRKFingerprint != "" {
		fingerprint := strings.TrimSpace(req.IRKFingerprint)
		if len(fingerprint) > 32 {
			writeError(w, http.StatusBadRequest, "invalid_fingerprint", "IRK 指纹过长")
			return
		}
		updates := map[string]any{
			"user_id":         *device.UserID,
			"enrolled":        req.Enrolled,
			"irk_fingerprint": fingerprint,
			"updated_at":      now,
		}
		if req.EnrollResult == "enrolled" {
			updates["enrolled_at"] = now
		}
		if err := s.DB.Clauses(clause.OnConflict{
			Columns:   []clause.Column{{Name: "device_id"}},
			DoUpdates: clause.Assignments(updates),
		}).Create(&models.DevicePresencePairing{
			DeviceID: device.DeviceID, UserID: *device.UserID,
			Enrolled: req.Enrolled, IRKFingerprint: fingerprint, UpdatedAt: now,
		}).Error; err != nil {
			internalError(w, err)
			return
		}

		pairingUpdates := map[string]any{}
		if req.EnrollNonce != "" && req.EnrollNonce == pairing.EnrollNonce {
			pairingUpdates["enroll_nonce"] = ""
			pairingUpdates["enroll_expires_at"] = nil
		}
		// 设备确认已清除本地 IRK 后，结束“清除中”状态。
		if req.PairingCleared {
			pairingUpdates["clear_pairing"] = false
		}
		if len(pairingUpdates) > 0 {
			if err := s.DB.Model(&models.DevicePresencePairing{}).
				Where("device_id = ?", device.DeviceID).Updates(pairingUpdates).Error; err != nil {
				internalError(w, err)
				return
			}
		}
	}

	s.DB.Model(device).Update("last_seen", now)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}
