package api

// 久坐提醒与在场统计：用户端配置、配对命令、设备端策略拉取与心跳。
// 心跳只携带当前在场状态，服务端按接收时刻切段；久坐提醒由设备端
// 本地触发，提醒次数从段表按「时长达到阈值的在场段数」推算。
// IRK 只保存在设备本地，服务端不接收、不存储手机密钥。

import (
	"net/http"
	"strings"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/models"
	"gorm.io/gorm/clause"
)

const (
	pomodoroEnrollTTL = 5 * time.Minute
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

/* ---------- 视图 ---------- */

type pomodoroSettingsView struct {
	Enabled            bool `json:"enabled"`
	SitReminderMinutes int  `json:"sit_minutes"`
	AwayTimeoutSeconds int  `json:"away_timeout_seconds"`
	RSSIThreshold      int  `json:"rssi_threshold"`
}

type pomodoroPairingView struct {
	Enrolled        bool       `json:"enrolled"`
	Fingerprint     string     `json:"fingerprint"`
	EnrolledAt      *time.Time `json:"enrolled_at"`
	EnrollRequested bool       `json:"enroll_requested"`
	EnrollExpiresAt *time.Time `json:"enroll_expires_at"`
	ClearRequested  bool       `json:"clear_requested"`
}

type presenceTodayStats struct {
	PresentSeconds int64 `json:"present_seconds"`
	AbsentSeconds  int64 `json:"absent_seconds"`
	Reminders      int   `json:"reminders"`
}

type presenceDayStats struct {
	Date          string `json:"date"`
	PresentSeconds int64 `json:"present_seconds"`
	AbsentSeconds  int64 `json:"absent_seconds"`
}

type presenceStateView struct {
	Status              string     `json:"status"` // present / absent / ""（无数据）
	Online              bool       `json:"online"`
	CurrentStreakSeconds int64     `json:"current_streak_seconds"`
	LastHeartbeatAt     *time.Time `json:"last_heartbeat_at"`
}

type presenceStatsView struct {
	Today presenceTodayStats `json:"today"`
	Week  []presenceDayStats `json:"week"`
}

type pomodoroOverview struct {
	Settings pomodoroSettingsView `json:"settings"`
	Pairing  pomodoroPairingView  `json:"pairing"`
	State    presenceStateView    `json:"state"`
	Stats    presenceStatsView    `json:"stats"`
}

func defaultPomodoroSettings(deviceID string, userID uint) models.DevicePomodoroSettings {
	return models.DevicePomodoroSettings{
		DeviceID:           deviceID,
		UserID:             userID,
		Enabled:            true,
		SitReminderMinutes: 45,
		AwayTimeoutSec:     60,
		RSSIThreshold:       -85,
	}
}

func settingsToView(settings *models.DevicePomodoroSettings) pomodoroSettingsView {
	return pomodoroSettingsView{
		Enabled:            settings.Enabled,
		SitReminderMinutes: settings.SitReminderMinutes,
		AwayTimeoutSeconds: settings.AwayTimeoutSec,
		RSSIThreshold:      settings.RSSIThreshold,
	}
}

// ensurePomodoroSettings 首次访问时生成默认配置；设备与用户共用同一行。
// 设备解绑后重新绑定到其他用户时，旧策略与配对命令必须重置，避免跨租户继承。
func (s *Server) ensurePomodoroSettings(device *models.Device) (models.DevicePomodoroSettings, error) {
	if device.UserID == nil {
		return models.DevicePomodoroSettings{}, errDeviceUnbound
	}
	var settings models.DevicePomodoroSettings
	err := s.DB.Where("device_id = ?", device.DeviceID).Limit(1).Find(&settings).Error
	if err != nil {
		return settings, err
	}
	if settings.DeviceID == "" {
		settings = defaultPomodoroSettings(device.DeviceID, *device.UserID)
		return settings, s.DB.Create(&settings).Error
	}
	if settings.UserID != *device.UserID {
		defaults := defaultPomodoroSettings(device.DeviceID, *device.UserID)
		err = s.DB.Model(&models.DevicePomodoroSettings{}).
			Where("device_id = ?", device.DeviceID).
			Updates(map[string]any{
				"user_id":              defaults.UserID,
				"enabled":              defaults.Enabled,
				"sit_reminder_minutes": defaults.SitReminderMinutes,
				"away_timeout_sec":     defaults.AwayTimeoutSec,
				"rssi_threshold":       defaults.RSSIThreshold,
				"enroll_nonce":         "",
				"enroll_expires_at":    nil,
				"clear_pairing":        false,
			}).Error
		if err != nil {
			return settings, err
		}
		return defaults, nil
	}
	return settings, nil
}

func pairingFrom(settings *models.DevicePomodoroSettings, state *models.DevicePomodoroState) pomodoroPairingView {
	now := time.Now()
	view := pomodoroPairingView{ClearRequested: settings.ClearPairing}
	if state != nil {
		view.Enrolled = state.Enrolled
		view.Fingerprint = state.IRKFingerprint
		view.EnrolledAt = state.EnrolledAt
	}
	if settings.EnrollNonce != "" && settings.EnrollExpiresAt != nil && settings.EnrollExpiresAt.After(now) {
		view.EnrollRequested = true
		view.EnrollExpiresAt = settings.EnrollExpiresAt
	}
	return view
}

func (s *Server) loadPomodoroState(deviceID string, userID uint) *models.DevicePomodoroState {
	var state models.DevicePomodoroState
	if err := s.DB.Where("device_id = ? AND user_id = ?", deviceID, userID).
		Limit(1).Find(&state).Error; err != nil {
		return nil
	}
	if state.DeviceID == "" {
		return nil
	}
	return &state
}

func (s *Server) userPomodoroDevice(w http.ResponseWriter, r *http.Request) (*models.Device, bool) {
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

/* ---------- 段聚合统计 ---------- */

// clampToDay 计算段与某一天 [day, day+24h) 的重叠秒数。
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

func (s *Server) presenceStats(device *models.Device, settings models.DevicePomodoroSettings) (presenceStatsView, presenceStateView, error) {
	now := time.Now()
	location := now.Location()
	dayStart := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, location)
	weekStart := dayStart.AddDate(0, 0, -6)

	// 载入最近 7 天内结束的全部段；进行中段因心跳持续推进也会命中。
	var segments []models.DevicePresenceSegment
	if err := s.DB.Where("device_id = ? AND user_id = ? AND ended_at >= ?",
		device.DeviceID, *device.UserID, weekStart).
		Order("started_at ASC").Find(&segments).Error; err != nil {
		return presenceStatsView{}, presenceStateView{}, err
	}

	week := make([]presenceDayStats, 0, 7)
	buckets := make(map[string]*presenceDayStats, 7)
	for i := 0; i < 7; i++ {
		day := dayStart.AddDate(0, 0, i-6)
		key := day.Format("2006-01-02")
		row := presenceDayStats{Date: key}
		week = append(week, row)
		buckets[key] = &week[i]
	}

	todayKey := dayStart.Format("2006-01-02")
	today := presenceTodayStats{}
	sitSeconds := int64(settings.SitReminderMinutes) * 60
	for i := range segments {
		segment := &segments[i]
		for d := 0; d < 7; d++ {
			day := dayStart.AddDate(0, 0, d-6)
			if segment.EndedAt.Before(day) {
				break
			}
			seconds := overlapSeconds(segment.StartedAt, segment.EndedAt, day)
			if seconds == 0 {
				continue
			}
			bucket := buckets[day.Format("2006-01-02")]
			if bucket == nil {
				continue
			}
			if segment.Status == presenceStatusPresent {
				bucket.PresentSeconds += seconds
				if day.Format("2006-01-02") == todayKey {
					today.PresentSeconds += seconds
					/* 「持续提醒直到走开」：一段在场达到阈值即一次提醒事件。 */
					if segment.EndedAt.Sub(segment.StartedAt) >= time.Duration(sitSeconds)*time.Second {
						today.Reminders++
					}
				}
			} else {
				bucket.AbsentSeconds += seconds
				if day.Format("2006-01-02") == todayKey {
					today.AbsentSeconds += seconds
				}
			}
		}
	}

	// 当前状态：最新一段；结束时刻距今超过两倍心跳视为设备离线。
	state := presenceStateView{}
	var latest models.DevicePresenceSegment
	if err := s.DB.Where("device_id = ? AND user_id = ?", device.DeviceID, *device.UserID).
		Order("started_at DESC").Limit(1).Find(&latest).Error; err != nil {
		return presenceStatsView{}, presenceStateView{}, err
	}
	if latest.ID != 0 {
		state.Status = latest.Status
		state.LastHeartbeatAt = &latest.EndedAt
		state.Online = now.Sub(latest.EndedAt) <= presenceOfflineAfter
		if latest.Status == presenceStatusPresent {
			streak := now.Sub(latest.StartedAt)
			if streak < 0 {
				streak = 0
			}
			state.CurrentStreakSeconds = int64(streak.Seconds())
		}
	}
	return presenceStatsView{Today: today, Week: week}, state, nil
}

func (s *Server) pomodoroOverview(device *models.Device, settings models.DevicePomodoroSettings) (pomodoroOverview, error) {
	state := s.loadPomodoroState(device.DeviceID, *device.UserID)
	stats, presence, err := s.presenceStats(device, settings)
	if err != nil {
		return pomodoroOverview{}, err
	}
	return pomodoroOverview{
		Settings: settingsToView(&settings),
		Pairing:  pairingFrom(&settings, state),
		State:    presence,
		Stats:    stats,
	}, nil
}

/* ---------- 用户端接口 ---------- */

func (s *Server) getUserPomodoro(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userPomodoroDevice(w, r)
	if !ok {
		return
	}
	settings, err := s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}
	overview, err := s.pomodoroOverview(device, settings)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, overview)
}

type pomodoroSettingsPatch struct {
	Enabled            *bool `json:"enabled"`
	SitReminderMinutes *int  `json:"sit_minutes"`
	AwayTimeoutSeconds *int  `json:"away_timeout_seconds"`
	RSSIThreshold      *int  `json:"rssi_threshold"`
}

func (s *Server) updateUserPomodoro(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userPomodoroDevice(w, r)
	if !ok {
		return
	}
	var patch pomodoroSettingsPatch
	if !decodeJSON(w, r, &patch) {
		return
	}
	settings, err := s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}

	if patch.SitReminderMinutes != nil {
		if *patch.SitReminderMinutes < 5 || *patch.SitReminderMinutes > 180 {
			writeError(w, http.StatusBadRequest, "invalid_sit_minutes", "久坐阈值必须在 5~180 分钟")
			return
		}
	}
	if patch.AwayTimeoutSeconds != nil {
		if *patch.AwayTimeoutSeconds < 10 || *patch.AwayTimeoutSeconds > 600 {
			writeError(w, http.StatusBadRequest, "invalid_away_timeout", "离场判定必须在 10~600 秒")
			return
		}
	}
	if patch.RSSIThreshold != nil {
		if *patch.RSSIThreshold < -100 || *patch.RSSIThreshold > -30 {
			writeError(w, http.StatusBadRequest, "invalid_rssi", "RSSI 阈值必须在 -100~-30 dBm")
			return
		}
	}

	updates := map[string]any{}
	if patch.Enabled != nil {
		updates["enabled"] = *patch.Enabled
	}
	if patch.SitReminderMinutes != nil {
		updates["sit_reminder_minutes"] = *patch.SitReminderMinutes
	}
	if patch.AwayTimeoutSeconds != nil {
		updates["away_timeout_sec"] = *patch.AwayTimeoutSeconds
	}
	if patch.RSSIThreshold != nil {
		updates["rssi_threshold"] = *patch.RSSIThreshold
	}
	if len(updates) > 0 {
		if err := s.DB.Model(&models.DevicePomodoroSettings{}).
			Where("device_id = ?", device.DeviceID).Updates(updates).Error; err != nil {
			internalError(w, err)
			return
		}
	}

	settings, err = s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}
	overview, err := s.pomodoroOverview(device, settings)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, overview)
}

func (s *Server) startUserPomodoroEnroll(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userPomodoroDevice(w, r)
	if !ok {
		return
	}
	if !s.Limiter.Allow("pomodoro-enroll:"+device.DeviceID, 10, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "配对操作过于频繁")
		return
	}
	settings, err := s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}
	expires := time.Now().Add(pomodoroEnrollTTL)
	nonce := randomKey(16)
	if err := s.DB.Model(&models.DevicePomodoroSettings{}).Where("device_id = ?", device.DeviceID).
		Updates(map[string]any{
			"enroll_nonce": nonce, "enroll_expires_at": expires, "clear_pairing": false,
		}).Error; err != nil {
		internalError(w, err)
		return
	}
	settings.EnrollNonce = nonce
	settings.EnrollExpiresAt = &expires
	settings.ClearPairing = false
	state := s.loadPomodoroState(device.DeviceID, *device.UserID)
	writeJSON(w, http.StatusOK, pairingFrom(&settings, state))
}

func (s *Server) cancelUserPomodoroEnroll(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userPomodoroDevice(w, r)
	if !ok {
		return
	}
	settings, err := s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}
	if err := s.DB.Model(&models.DevicePomodoroSettings{}).Where("device_id = ?", device.DeviceID).
		Updates(map[string]any{"enroll_nonce": "", "enroll_expires_at": nil}).Error; err != nil {
		internalError(w, err)
		return
	}
	settings.EnrollNonce = ""
	settings.EnrollExpiresAt = nil
	state := s.loadPomodoroState(device.DeviceID, *device.UserID)
	writeJSON(w, http.StatusOK, pairingFrom(&settings, state))
}

func (s *Server) clearUserPomodoroPairing(w http.ResponseWriter, r *http.Request) {
	device, ok := s.userPomodoroDevice(w, r)
	if !ok {
		return
	}
	settings, err := s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}
	if err := s.DB.Model(&models.DevicePomodoroSettings{}).Where("device_id = ?", device.DeviceID).
		Updates(map[string]any{"enroll_nonce": "", "enroll_expires_at": nil, "clear_pairing": true}).Error; err != nil {
		internalError(w, err)
		return
	}
	settings.EnrollNonce = ""
	settings.EnrollExpiresAt = nil
	settings.ClearPairing = true
	state := s.loadPomodoroState(device.DeviceID, *device.UserID)
	writeJSON(w, http.StatusOK, pairingFrom(&settings, state))
}

/* ---------- 设备接口 ---------- */

type devicePomodoroConfigResponse struct {
	Settings        pomodoroSettingsView `json:"settings"`
	EnrollRequested bool                 `json:"enroll_requested"`
	EnrollNonce     string               `json:"enroll_nonce,omitempty"`
	EnrollExpiresAt *time.Time           `json:"enroll_expires_at,omitempty"`
	ClearPairing    bool                 `json:"clear_pairing"`
	ServerTime      time.Time            `json:"server_time"`
}

func (s *Server) devicePomodoroConfig(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	settings, err := s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}
	now := time.Now()
	if settings.EnrollNonce != "" && settings.EnrollExpiresAt != nil && settings.EnrollExpiresAt.Before(now) {
		if err := s.DB.Model(&models.DevicePomodoroSettings{}).Where("device_id = ?", device.DeviceID).
			Updates(map[string]any{"enroll_nonce": "", "enroll_expires_at": nil}).Error; err != nil {
			internalError(w, err)
			return
		}
		settings.EnrollNonce = ""
		settings.EnrollExpiresAt = nil
	}
	resp := devicePomodoroConfigResponse{
		Settings:     settingsToView(&settings),
		ClearPairing: settings.ClearPairing,
		ServerTime:   now,
	}
	if settings.EnrollNonce != "" && settings.EnrollExpiresAt != nil {
		resp.EnrollRequested = true
		resp.EnrollNonce = settings.EnrollNonce
		resp.EnrollExpiresAt = settings.EnrollExpiresAt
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

	settings, err := s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}

	/* 配对回执：状态表 upsert + 命令确认。回执心跳只在有内容时处理，
	 * 配对时刻以服务器接收时刻为准，设备端不维护时间戳。 */
	if req.EnrollNonce != "" || req.EnrollResult != "" || req.PairingCleared || req.IRKFingerprint != "" {
		fingerprint := strings.TrimSpace(req.IRKFingerprint)
		if len(fingerprint) > 32 {
			writeError(w, http.StatusBadRequest, "invalid_fingerprint", "IRK 指纹过长")
			return
		}
		state := models.DevicePomodoroState{
			DeviceID:       device.DeviceID,
			UserID:         *device.UserID,
			Enrolled:       req.Enrolled,
			IRKFingerprint: fingerprint,
			UpdatedAt:      now,
		}
		if req.EnrollResult == "enrolled" {
			state.EnrolledAt = &now
		}
		updates := map[string]any{
			"user_id":         state.UserID,
			"enrolled":        state.Enrolled,
			"irk_fingerprint": state.IRKFingerprint,
			"updated_at":      state.UpdatedAt,
		}
		// 设备重启后可能暂时不知道配对时间；保留服务端已有的值。
		if state.EnrolledAt != nil {
			updates["enrolled_at"] = state.EnrolledAt
		}
		if err := s.DB.Clauses(clause.OnConflict{
			Columns:   []clause.Column{{Name: "device_id"}},
			DoUpdates: clause.Assignments(updates),
		}).Create(&state).Error; err != nil {
			internalError(w, err)
			return
		}

		settingsUpdates := map[string]any{}
		if req.EnrollNonce != "" && req.EnrollNonce == settings.EnrollNonce {
			settingsUpdates["enroll_nonce"] = ""
			settingsUpdates["enroll_expires_at"] = nil
		}
		// 设备确认已清除本地 IRK 后，结束“清除中”状态。
		if req.PairingCleared {
			settingsUpdates["clear_pairing"] = false
		}
		if len(settingsUpdates) > 0 {
			if err := s.DB.Model(&models.DevicePomodoroSettings{}).
				Where("device_id = ?", device.DeviceID).Updates(settingsUpdates).Error; err != nil {
				internalError(w, err)
				return
			}
		}
	}

	s.DB.Model(device).Update("last_seen", now)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}
