package api

// 番茄专注：用户端配置、配对命令与设备端拉取/上报。
// IRK 只保存在设备本地，服务端不接收、不存储手机密钥。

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

const (
	pomodoroEnrollTTL     = 5 * time.Minute
	pomodoroMaxSessions   = 50
	pomodoroMaxSessionSec = 2 * 24 * 3600
)

type pomodoroSettingsView struct {
	Enabled            bool `json:"enabled"`
	FocusMinutes       int  `json:"focus_minutes"`
	BreakMinutes       int  `json:"break_minutes"`
	AwayTimeoutSeconds int  `json:"away_timeout_seconds"`
	RSSIThreshold      int  `json:"rssi_threshold"`
	MinFocusMinutes    int  `json:"min_focus_minutes"`
	ReportSessions     bool `json:"report_sessions"`
}

type pomodoroPairingView struct {
	Enrolled        bool       `json:"enrolled"`
	Fingerprint     string     `json:"fingerprint"`
	EnrolledAt      *time.Time `json:"enrolled_at"`
	EnrollRequested bool       `json:"enroll_requested"`
	EnrollExpiresAt *time.Time `json:"enroll_expires_at"`
	ClearRequested  bool       `json:"clear_requested"`
}

type pomodoroStateView struct {
	Present    bool       `json:"present"`
	State      string     `json:"state"`
	Since      *time.Time `json:"since"`
	LastSeenAt *time.Time `json:"last_seen_at"`
	RSSI       int        `json:"rssi"`
	UpdatedAt  time.Time  `json:"updated_at"`
}

type pomodoroTodayStats struct {
	WorkSeconds int64 `json:"work_seconds"`
	RestSeconds int64 `json:"rest_seconds"`
	Pomodoros   int   `json:"pomodoros"`
	Breaks      int   `json:"breaks"`
}

type pomodoroDayStats struct {
	Date        string `json:"date"`
	WorkSeconds int64  `json:"work_seconds"`
	RestSeconds int64  `json:"rest_seconds"`
	Pomodoros   int    `json:"pomodoros"`
	Breaks      int    `json:"breaks"`
}

type pomodoroSessionView struct {
	SessionID       string    `json:"session_id"`
	Kind            string    `json:"kind"`
	StartedAt       time.Time `json:"started_at"`
	EndedAt         time.Time `json:"ended_at"`
	DurationSeconds int       `json:"duration_seconds"`
	Pomodoros       int       `json:"pomodoros"`
	Completed       bool      `json:"completed"`
	Source          string    `json:"source"`
}

type pomodoroStatsView struct {
	Today  pomodoroTodayStats    `json:"today"`
	Week   []pomodoroDayStats    `json:"week"`
	Recent []pomodoroSessionView `json:"recent"`
}

type pomodoroOverview struct {
	Settings pomodoroSettingsView `json:"settings"`
	Pairing  pomodoroPairingView  `json:"pairing"`
	State    pomodoroStateView    `json:"state"`
	Stats    pomodoroStatsView    `json:"stats"`
}

func defaultPomodoroSettings(deviceID string, userID uint) models.DevicePomodoroSettings {
	return models.DevicePomodoroSettings{
		DeviceID:        deviceID,
		UserID:          userID,
		Enabled:         true,
		FocusMinutes:    25,
		BreakMinutes:    5,
		AwayTimeoutSec:  60,
		RSSIThreshold:   -85,
		MinFocusMinutes: 25,
		ReportSessions:  true,
	}
}

func settingsToView(settings *models.DevicePomodoroSettings) pomodoroSettingsView {
	return pomodoroSettingsView{
		Enabled:            settings.Enabled,
		FocusMinutes:       settings.FocusMinutes,
		BreakMinutes:       settings.BreakMinutes,
		AwayTimeoutSeconds: settings.AwayTimeoutSec,
		RSSIThreshold:      settings.RSSIThreshold,
		MinFocusMinutes:    settings.MinFocusMinutes,
		ReportSessions:     settings.ReportSessions,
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
				"user_id":           defaults.UserID,
				"enabled":           defaults.Enabled,
				"focus_minutes":     defaults.FocusMinutes,
				"break_minutes":     defaults.BreakMinutes,
				"away_timeout_sec":  defaults.AwayTimeoutSec,
				"rssi_threshold":    defaults.RSSIThreshold,
				"min_focus_minutes": defaults.MinFocusMinutes,
				"report_sessions":   defaults.ReportSessions,
				"enroll_nonce":      "",
				"enroll_expires_at": nil,
				"clear_pairing":     false,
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

func stateToView(state *models.DevicePomodoroState) pomodoroStateView {
	if state == nil {
		return pomodoroStateView{}
	}
	return pomodoroStateView{
		Present:    state.Present,
		State:      state.State,
		Since:      state.Since,
		LastSeenAt: state.LastSeenAt,
		RSSI:       state.RSSI,
		UpdatedAt:  state.UpdatedAt,
	}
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

func (s *Server) pomodoroStats(device *models.Device, settings models.DevicePomodoroSettings) (pomodoroStatsView, error) {
	now := time.Now()
	location := now.Location()
	dayStart := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, location)
	weekStart := dayStart.AddDate(0, 0, -6)
	weekStartOldest := weekStart // 保留清晰语义：最近 7 天包含今天

	var sessions []models.PomodoroSession
	if err := s.DB.Where("device_id = ? AND user_id = ? AND started_at >= ?",
		device.DeviceID, *device.UserID, weekStartOldest).
		Order("started_at ASC").Find(&sessions).Error; err != nil {
		return pomodoroStatsView{}, err
	}

	days := make(map[string]*pomodoroDayStats, 7)
	week := make([]pomodoroDayStats, 0, 7)
	for i := 0; i < 7; i++ {
		day := dayStart.AddDate(0, 0, i-6)
		key := day.Format("2006-01-02")
		week = append(week, pomodoroDayStats{Date: key})
	}
	for i := range week {
		days[week[i].Date] = &week[i]
	}

	todayKey := dayStart.Format("2006-01-02")
	today := pomodoroTodayStats{}
	for i := range sessions {
		session := &sessions[i]
		key := session.StartedAt.In(location).Format("2006-01-02")
		bucket := days[key]
		if bucket == nil {
			continue
		}
		switch session.Kind {
		case "work":
			pomodoros := session.Pomodoros
			if pomodoros == 0 && settings.FocusMinutes > 0 {
				pomodoros = session.DurationSec / (settings.FocusMinutes * 60)
			}
			bucket.WorkSeconds += int64(session.DurationSec)
			bucket.Pomodoros += pomodoros
			if key == todayKey {
				today.WorkSeconds += int64(session.DurationSec)
				today.Pomodoros += pomodoros
			}
		case "rest":
			bucket.RestSeconds += int64(session.DurationSec)
			if session.Completed {
				bucket.Breaks++
				if key == todayKey {
					today.Breaks++
				}
			}
			if key == todayKey {
				today.RestSeconds += int64(session.DurationSec)
			}
		}
	}

	var recentRows []models.PomodoroSession
	if err := s.DB.Where("device_id = ? AND user_id = ?", device.DeviceID, *device.UserID).
		Order("started_at DESC").Limit(20).Find(&recentRows).Error; err != nil {
		return pomodoroStatsView{}, err
	}
	recent := make([]pomodoroSessionView, 0, len(recentRows))
	for i := range recentRows {
		row := &recentRows[i]
		recent = append(recent, pomodoroSessionView{
			SessionID: row.SessionID, Kind: row.Kind, StartedAt: row.StartedAt,
			EndedAt: row.EndedAt, DurationSeconds: row.DurationSec, Pomodoros: row.Pomodoros,
			Completed: row.Completed, Source: row.Source,
		})
	}

	return pomodoroStatsView{Today: today, Week: week, Recent: recent}, nil
}

func (s *Server) pomodoroOverview(device *models.Device, settings models.DevicePomodoroSettings) (pomodoroOverview, error) {
	state := s.loadPomodoroState(device.DeviceID, *device.UserID)
	stats, err := s.pomodoroStats(device, settings)
	if err != nil {
		return pomodoroOverview{}, err
	}
	return pomodoroOverview{
		Settings: settingsToView(&settings),
		Pairing:  pairingFrom(&settings, state),
		State:    stateToView(state),
		Stats:    stats,
	}, nil
}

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
	FocusMinutes       *int  `json:"focus_minutes"`
	BreakMinutes       *int  `json:"break_minutes"`
	AwayTimeoutSeconds *int  `json:"away_timeout_seconds"`
	RSSIThreshold      *int  `json:"rssi_threshold"`
	MinFocusMinutes    *int  `json:"min_focus_minutes"`
	ReportSessions     *bool `json:"report_sessions"`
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

	if patch.FocusMinutes != nil {
		if *patch.FocusMinutes < 5 || *patch.FocusMinutes > 180 {
			writeError(w, http.StatusBadRequest, "invalid_focus", "专注时长必须在 5~180 分钟")
			return
		}
	}
	if patch.BreakMinutes != nil {
		if *patch.BreakMinutes < 1 || *patch.BreakMinutes > 60 {
			writeError(w, http.StatusBadRequest, "invalid_break", "休息时长必须在 1~60 分钟")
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
	minFocus := settings.MinFocusMinutes
	if patch.MinFocusMinutes != nil {
		minFocus = *patch.MinFocusMinutes
	}
	focus := settings.FocusMinutes
	if patch.FocusMinutes != nil {
		focus = *patch.FocusMinutes
	}
	if minFocus < 1 || minFocus > 180 {
		writeError(w, http.StatusBadRequest, "invalid_min_focus", "最短专注时长必须在 1~180 分钟")
		return
	}
	if minFocus > focus {
		writeError(w, http.StatusBadRequest, "invalid_min_focus", "最短专注时长不能超过专注时长")
		return
	}

	updates := map[string]any{}
	if patch.Enabled != nil {
		updates["enabled"] = *patch.Enabled
	}
	if patch.FocusMinutes != nil {
		updates["focus_minutes"] = *patch.FocusMinutes
	}
	if patch.BreakMinutes != nil {
		updates["break_minutes"] = *patch.BreakMinutes
	}
	if patch.AwayTimeoutSeconds != nil {
		updates["away_timeout_sec"] = *patch.AwayTimeoutSeconds
	}
	if patch.RSSIThreshold != nil {
		updates["rssi_threshold"] = *patch.RSSIThreshold
	}
	if patch.MinFocusMinutes != nil {
		updates["min_focus_minutes"] = *patch.MinFocusMinutes
	}
	if patch.ReportSessions != nil {
		updates["report_sessions"] = *patch.ReportSessions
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

type devicePomodoroStateRequest struct {
	Enrolled        bool   `json:"enrolled"`
	IRKFingerprint  string `json:"irk_fingerprint"`
	EnrolledAt      string `json:"enrolled_at"`
	Present         bool   `json:"present"`
	State           string `json:"state"`
	Since           string `json:"since"`
	LastSeenAt      string `json:"last_seen_at"`
	RSSI            int    `json:"rssi"`
	EnrollNonce     string `json:"enroll_nonce"`
	EnrollResult    string `json:"enroll_result"`
	PairingCleared  bool   `json:"pairing_cleared"`
}

func (s *Server) devicePomodoroState(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	var req devicePomodoroStateRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	req.State = strings.TrimSpace(req.State)
	switch req.State {
	case "", "work", "rest":
	default:
		writeError(w, http.StatusBadRequest, "invalid_state", "状态必须是 work、rest 或空")
		return
	}
	fingerprint := strings.TrimSpace(req.IRKFingerprint)
	if len(fingerprint) > 32 {
		writeError(w, http.StatusBadRequest, "invalid_fingerprint", "IRK 指纹过长")
		return
	}
	if req.RSSI < -120 || req.RSSI > 0 {
		req.RSSI = 0
	}

	now := time.Now()
	state := models.DevicePomodoroState{
		DeviceID:       device.DeviceID,
		UserID:         *device.UserID,
		Enrolled:       req.Enrolled,
		IRKFingerprint: fingerprint,
		EnrolledAt:     parseTimeString(req.EnrolledAt),
		Present:        req.Present,
		State:          req.State,
		Since:          parseTimeString(req.Since),
		LastSeenAt:     parseTimeString(req.LastSeenAt),
		RSSI:           req.RSSI,
		UpdatedAt:      now,
	}
	updates := map[string]any{
		"user_id":         state.UserID,
		"enrolled":        state.Enrolled,
		"irk_fingerprint": state.IRKFingerprint,
		"present":         state.Present,
		"state":           state.State,
		"since":           state.Since,
		"last_seen_at":    state.LastSeenAt,
		"rssi":            state.RSSI,
		"updated_at":      state.UpdatedAt,
	}
	// 设备重启后可能暂时不知道配对时间；保留服务端已有的值。
	if state.EnrolledAt != nil {
		updates["enrolled_at"] = state.EnrolledAt
	}
	err = s.DB.Clauses(clause.OnConflict{
		Columns:   []clause.Column{{Name: "device_id"}},
		DoUpdates: clause.Assignments(updates),
	}).Create(&state).Error
	if err != nil {
		internalError(w, err)
		return
	}

	settings, err := s.ensurePomodoroSettings(device)
	if err != nil {
		internalError(w, err)
		return
	}
	settingsUpdates := map[string]any{}
	if req.EnrollNonce != "" && req.EnrollNonce == settings.EnrollNonce {
		settingsUpdates["enroll_nonce"] = ""
		settingsUpdates["enroll_expires_at"] = nil
	}
	// 设备确认已经清除本地 IRK 后，结束“清除中”状态。
	// 即使设备随后立即重新配对，也以这次显式 ack 为准，避免再次误清。
	if req.PairingCleared || (!req.Enrolled && settings.ClearPairing && req.EnrollNonce == "" && req.EnrollResult == "") {
		settingsUpdates["clear_pairing"] = false
	}
	if len(settingsUpdates) > 0 {
		if err := s.DB.Model(&models.DevicePomodoroSettings{}).
			Where("device_id = ?", device.DeviceID).Updates(settingsUpdates).Error; err != nil {
			internalError(w, err)
			return
		}
	}
	s.DB.Model(device).Update("last_seen", now)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

type pomodoroSessionInput struct {
	SessionID       string `json:"session_id"`
	Kind            string `json:"kind"`
	StartedAt       string `json:"started_at"`
	EndedAt         string `json:"ended_at"`
	DurationSeconds int    `json:"duration_seconds"`
	Pomodoros       int    `json:"pomodoros"`
	Completed       bool   `json:"completed"`
	Source          string `json:"source"`
}

type devicePomodoroSessionsRequest struct {
	Sessions []pomodoroSessionInput `json:"sessions"`
}

type devicePomodoroSessionsResponse struct {
	Accepted int `json:"accepted"`
}

var errInvalidPomodoroSession = errors.New("会话不合法")

func (s *Server) devicePomodoroSessions(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	var req devicePomodoroSessionsRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	if len(req.Sessions) == 0 || len(req.Sessions) > pomodoroMaxSessions {
		writeError(w, http.StatusBadRequest, "invalid_sessions", "单次会话数量必须在 1~50 之间")
		return
	}

	now := time.Now()
	rows := make([]models.PomodoroSession, 0, len(req.Sessions))
	for _, input := range req.Sessions {
		row, err := buildPomodoroSession(device, input, now)
		if err != nil {
			writeError(w, http.StatusBadRequest, "invalid_session", err.Error())
			return
		}
		rows = append(rows, row)
	}

	accepted := 0
	err = s.DB.Transaction(func(tx *gorm.DB) error {
		for i := range rows {
			result := tx.Clauses(clause.OnConflict{DoNothing: true}).Create(&rows[i])
			if result.Error != nil {
				return result.Error
			}
			accepted += int(result.RowsAffected)
		}
		return nil
	})
	if err != nil {
		internalError(w, err)
		return
	}
	s.DB.Model(device).Update("last_seen", now)
	writeJSON(w, http.StatusOK, devicePomodoroSessionsResponse{Accepted: accepted})
}

func buildPomodoroSession(device *models.Device, input pomodoroSessionInput, now time.Time) (models.PomodoroSession, error) {
	sessionID := strings.TrimSpace(input.SessionID)
	if sessionID == "" || len(sessionID) > 96 {
		return models.PomodoroSession{}, errInvalidPomodoroSession
	}
	kind := strings.TrimSpace(input.Kind)
	if kind != "work" && kind != "rest" {
		return models.PomodoroSession{}, errInvalidPomodoroSession
	}
	started := parseTimeString(input.StartedAt)
	ended := parseTimeString(input.EndedAt)
	if started == nil || ended == nil || ended.Before(*started) {
		return models.PomodoroSession{}, errInvalidPomodoroSession
	}
	if started.After(now.Add(10 * time.Minute)) {
		return models.PomodoroSession{}, errInvalidPomodoroSession
	}
	duration := input.DurationSeconds
	computed := int(ended.Sub(*started).Seconds())
	// 设备时钟可能抖动；以时间窗口为基准，拒绝明显不一致的时长。
	if duration <= 0 || computed <= 0 || duration > computed+300 {
		duration = computed
	}
	if duration <= 0 || duration > pomodoroMaxSessionSec {
		return models.PomodoroSession{}, errInvalidPomodoroSession
	}
	pomodoros := input.Pomodoros
	if pomodoros < 0 || pomodoros > 1000 {
		return models.PomodoroSession{}, errInvalidPomodoroSession
	}
	if kind == "rest" {
		pomodoros = 0
	}
	source := strings.TrimSpace(input.Source)
	if len(source) > 16 {
		source = source[:16]
	}
	return models.PomodoroSession{
		DeviceID:    device.DeviceID,
		SessionID:   sessionID,
		UserID:      *device.UserID,
		Kind:        kind,
		StartedAt:   started.UTC(),
		EndedAt:     ended.UTC(),
		DurationSec: duration,
		Pomodoros:   pomodoros,
		Completed:   input.Completed,
		Source:      source,
	}, nil
}

func parseTimeString(raw string) *time.Time {
	raw = strings.TrimSpace(raw)
	if raw == "" {
		return nil
	}
	parsed, err := time.Parse(time.RFC3339, raw)
	if err != nil {
		return nil
	}
	return &parsed
}
