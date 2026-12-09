package api

// 久坐提醒接口：租户隔离、心跳切段、配对命令与重绑重置。

import (
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"testing"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/models"
)

func setupPomodoro(t *testing.T) (*Server, *models.Device, *models.Device, *http.Cookie, *http.Cookie) {
	t.Helper()
	s, db, userA, userB, _, _ := setupTenancy(t)
	mgr, err := auth.New(db, s.Cfg)
	if err != nil {
		t.Fatal(err)
	}
	s.Auth = mgr

	var deviceA, deviceB models.Device
	if err := db.Where("device_id = ?", "db-a").First(&deviceA).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Where("device_id = ?", "db-b").First(&deviceB).Error; err != nil {
		t.Fatal(err)
	}
	cookie := func(user models.User) *http.Cookie {
		raw, err := mgr.NewSession("user", &user.ID, user.Email, "127.0.0.1", "test")
		if err != nil {
			t.Fatal(err)
		}
		return &http.Cookie{Name: auth.UserCookie, Value: raw}
	}
	return s, &deviceA, &deviceB, cookie(userA), cookie(userB)
}

func userPomodoroCall(t *testing.T, s *Server, cookie *http.Cookie, method, path, body string,
	handler http.HandlerFunc) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(method, path, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	req.AddCookie(cookie)
	// 直接调用 handler 不经过 ServeMux，需要补齐路径参数。
	parts := strings.Split(strings.Trim(path, "/"), "/")
	if len(parts) >= 3 && parts[0] == "api" && parts[1] == "devices" {
		if _, err := strconv.ParseUint(parts[2], 10, 32); err == nil {
			req.SetPathValue("id", parts[2])
		}
	}
	rec := httptest.NewRecorder()
	s.Auth.RequireUser(handler)(rec, req)
	return rec
}

func deviceCall(t *testing.T, s *Server, token, method, path, body string,
	handler http.HandlerFunc) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(method, path, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	rec := httptest.NewRecorder()
	handler(rec, req)
	return rec
}

func decodePomodoro(t *testing.T, rec *httptest.ResponseRecorder) pomodoroOverview {
	t.Helper()
	var payload pomodoroOverview
	if err := json.Unmarshal(rec.Body.Bytes(), &payload); err != nil {
		t.Fatalf("decode overview: %v body=%s", err, rec.Body.String())
	}
	return payload
}

func presenceSegments(t *testing.T, s *Server, deviceID string) []models.DevicePresenceSegment {
	t.Helper()
	var segments []models.DevicePresenceSegment
	if err := s.DB.Where("device_id = ?", deviceID).
		Order("started_at ASC").Find(&segments).Error; err != nil {
		t.Fatal(err)
	}
	return segments
}

func TestPomodoroSettingsAreTenantScoped(t *testing.T) {
	s, deviceA, deviceB, cookieA, cookieB := setupPomodoro(t)
	pathA := fmt.Sprintf("/api/devices/%d/pomodoro", deviceA.ID)

	rec := userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("get A: status=%d body=%s", rec.Code, rec.Body.String())
	}
	got := decodePomodoro(t, rec)
	if !got.Settings.Enabled || got.Settings.SitReminderMinutes != 45 || got.Settings.RSSIThreshold != -85 {
		t.Fatalf("unexpected defaults: %+v", got.Settings)
	}

	rec = userPomodoroCall(t, s, cookieA, http.MethodPut, pathA,
		`{"sit_minutes":30,"away_timeout_seconds":120,"rssi_threshold":-75}`,
		func(w http.ResponseWriter, r *http.Request) { s.updateUserPomodoro(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("update A: status=%d body=%s", rec.Code, rec.Body.String())
	}
	got = decodePomodoro(t, rec)
	if got.Settings.SitReminderMinutes != 30 || got.Settings.AwayTimeoutSeconds != 120 {
		t.Fatalf("settings not persisted: %+v", got.Settings)
	}

	// 用户 B 不能读取或修改用户 A 的设备。
	rec = userPomodoroCall(t, s, cookieB, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant read must be 404, got %d", rec.Code)
	}
	rec = userPomodoroCall(t, s, cookieB, http.MethodPut, pathA, `{"sit_minutes":60}`,
		func(w http.ResponseWriter, r *http.Request) { s.updateUserPomodoro(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant write must be 404, got %d", rec.Code)
	}

	// 用户 A 也不能用 B 的设备 ID。
	pathB := fmt.Sprintf("/api/devices/%d/pomodoro", deviceB.ID)
	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathB, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("wrong device must be 404, got %d", rec.Code)
	}

	// 非法参数拒绝。
	for _, body := range []string{
		`{"sit_minutes":181}`,
		`{"sit_minutes":4}`,
		`{"away_timeout_seconds":9}`,
		`{"rssi_threshold":-10}`,
	} {
		rec = userPomodoroCall(t, s, cookieA, http.MethodPut, pathA, body,
			func(w http.ResponseWriter, r *http.Request) { s.updateUserPomodoro(w, r) })
		if rec.Code != http.StatusBadRequest {
			t.Fatalf("invalid patch %s must be 400, got %d", body, rec.Code)
		}
	}
}

func TestPresenceHeartbeatSegments(t *testing.T) {
	s, deviceA, _, cookieA, _ := setupPomodoro(t)

	// 状态翻转开新段；同状态推进当前段结束时刻。
	beat := func(status string) {
		t.Helper()
		body := fmt.Sprintf(`{"status":%q}`, status)
		rec := deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/presence", body,
			func(w http.ResponseWriter, r *http.Request) { s.devicePresenceReport(w, r) })
		if rec.Code != http.StatusOK {
			t.Fatalf("heartbeat %s: status=%d body=%s", status, rec.Code, rec.Body.String())
		}
	}

	beat("present")
	beat("present")
	segments := presenceSegments(t, s, deviceA.DeviceID)
	if len(segments) != 1 || segments[0].Status != "present" {
		t.Fatalf("same-status heartbeat must extend one segment: %+v", segments)
	}
	extended := segments[0].EndedAt

	beat("absent")
	segments = presenceSegments(t, s, deviceA.DeviceID)
	if len(segments) != 2 {
		t.Fatalf("status flip must open new segment: %+v", segments)
	}
	if segments[1].Status != "absent" {
		t.Fatalf("second segment must be absent: %+v", segments[1])
	}
	if segments[1].StartedAt.Before(extended) {
		t.Fatalf("new segment must start at/after last end: %+v vs %v", segments[1].StartedAt, extended)
	}

	// 心跳断档超过阈值：即使状态不变也切断，避免断网期连成整段。
	if err := s.DB.Model(&models.DevicePresenceSegment{}).
		Where("id = ?", segments[1].ID).
		Update("ended_at", time.Now().Add(-3*time.Minute)).Error; err != nil {
		t.Fatal(err)
	}
	beat("absent")
	segments = presenceSegments(t, s, deviceA.DeviceID)
	if len(segments) != 3 {
		t.Fatalf("stale heartbeat must cut a new segment: %+v", segments)
	}

	// 非法状态拒绝。
	rec := deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/presence", `{"status":"work"}`,
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceReport(w, r) })
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("invalid status must be 400, got %d", rec.Code)
	}

	// 用户端看到当前状态与在线标记。
	pathA := fmt.Sprintf("/api/devices/%d/pomodoro", deviceA.ID)
	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	got := decodePomodoro(t, rec)
	if got.State.Status != "absent" || !got.State.Online {
		t.Fatalf("unexpected presence state: %+v", got.State)
	}

	// 久坐提醒次数：在场段时长达到阈值即计一次。
	now := time.Now()
	longSit := models.DevicePresenceSegment{
		DeviceID: deviceA.DeviceID, UserID: *deviceA.UserID,
		Status: "present",
		StartedAt: now.Add(-60 * time.Minute), EndedAt: now.Add(-10 * time.Minute),
	}
	if err := s.DB.Create(&longSit).Error; err != nil {
		t.Fatal(err)
	}
	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	got = decodePomodoro(t, rec)
	if got.Stats.Today.Reminders != 1 {
		t.Fatalf("50min presence segment must count one reminder: %+v", got.Stats.Today)
	}
	if got.Stats.Today.PresentSeconds < 50*60 {
		t.Fatalf("today present seconds must cover the long segment: %+v", got.Stats.Today)
	}
}

func TestPomodoroEnrollAndClearCommands(t *testing.T) {
	s, deviceA, _, cookieA, _ := setupPomodoro(t)
	pathA := fmt.Sprintf("/api/devices/%d/pomodoro", deviceA.ID)

	rec := userPomodoroCall(t, s, cookieA, http.MethodPost, pathA+"/enroll", "",
		func(w http.ResponseWriter, r *http.Request) { s.startUserPomodoroEnroll(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("enroll: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var pairing pomodoroPairingView
	if err := json.Unmarshal(rec.Body.Bytes(), &pairing); err != nil || !pairing.EnrollRequested {
		t.Fatalf("unexpected enroll response: %+v err=%v", pairing, err)
	}

	rec = deviceCall(t, s, "token-a", http.MethodGet, "/v1/device/presence", "",
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroConfig(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("device config: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var config devicePomodoroConfigResponse
	if err := json.Unmarshal(rec.Body.Bytes(), &config); err != nil {
		t.Fatal(err)
	}
	if !config.EnrollRequested || config.EnrollNonce == "" {
		t.Fatalf("device must see enroll command: %+v", config)
	}
	if config.Settings.SitReminderMinutes != 45 {
		t.Fatalf("device config must carry sit minutes: %+v", config.Settings)
	}

	// 配对回执借道心跳：enrolled 结果顺带指纹，nonce 确认后清空。
	ack := fmt.Sprintf(`{"status":"present","enrolled":true,"irk_fingerprint":"abcd1234","enroll_nonce":%q,"enroll_result":"enrolled"}`,
		config.EnrollNonce)
	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/presence", ack,
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceReport(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("enroll ack: status=%d body=%s", rec.Code, rec.Body.String())
	}

	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	got := decodePomodoro(t, rec)
	if !got.Pairing.Enrolled || got.Pairing.Fingerprint != "abcd1234" || got.Pairing.EnrollRequested {
		t.Fatalf("pairing not updated: %+v", got.Pairing)
	}
	if got.Pairing.EnrolledAt == nil {
		t.Fatalf("enrolled_at must be stamped on server receipt: %+v", got.Pairing)
	}

	rec = userPomodoroCall(t, s, cookieA, http.MethodDelete, pathA+"/pairing", "",
		func(w http.ResponseWriter, r *http.Request) { s.clearUserPomodoroPairing(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("clear pairing: status=%d body=%s", rec.Code, rec.Body.String())
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &pairing); err != nil || !pairing.ClearRequested {
		t.Fatalf("clear command not set: %+v err=%v", pairing, err)
	}

	rec = deviceCall(t, s, "token-a", http.MethodGet, "/v1/device/presence", "",
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroConfig(w, r) })
	if err := json.Unmarshal(rec.Body.Bytes(), &config); err != nil || !config.ClearPairing {
		t.Fatalf("device must see clear command: %+v err=%v", config, err)
	}

	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/presence",
		`{"status":"absent","enrolled":false,"pairing_cleared":true}`,
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceReport(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("clear ack: status=%d body=%s", rec.Code, rec.Body.String())
	}
	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	got = decodePomodoro(t, rec)
	// 设备可能清除后立刻重新配对；显式 ack 应结束“清除中”。
	if got.Pairing.ClearRequested || got.Pairing.Enrolled {
		t.Fatalf("clear ack not handled correctly: %+v", got.Pairing)
	}

	// 指纹过长拒绝。
	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/presence",
		`{"status":"present","irk_fingerprint":"`+strings.Repeat("x", 40)+`"}`,
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceReport(w, r) })
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("oversized fingerprint must be 400, got %d", rec.Code)
	}
}

func TestPomodoroRebindResetsTenantData(t *testing.T) {
	s, deviceA, _, cookieA, cookieB := setupPomodoro(t)
	pathA := fmt.Sprintf("/api/devices/%d/pomodoro", deviceA.ID)

	// 用户 A 调整策略并产生一段在场数据。
	rec := userPomodoroCall(t, s, cookieA, http.MethodPut, pathA, `{"sit_minutes":30}`,
		func(w http.ResponseWriter, r *http.Request) { s.updateUserPomodoro(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("update A: status=%d body=%s", rec.Code, rec.Body.String())
	}
	beat := func(token, body string) {
		t.Helper()
		r := deviceCall(t, s, token, http.MethodPost, "/v1/device/presence", body,
			func(w http.ResponseWriter, req *http.Request) { s.devicePresenceReport(w, req) })
		if r.Code != http.StatusOK {
			t.Fatalf("heartbeat: status=%d body=%s", r.Code, r.Body.String())
		}
	}
	beat("token-a", `{"status":"present"}`)

	// 模拟设备被解绑后由用户 B 重新绑定。
	var userB models.User
	if err := s.DB.Where("email = ?", "b@example.com").First(&userB).Error; err != nil {
		t.Fatal(err)
	}
	if err := s.DB.Model(&models.Device{}).Where("id = ?", deviceA.ID).
		Update("user_id", userB.ID).Error; err != nil {
		t.Fatal(err)
	}

	rec = userPomodoroCall(t, s, cookieB, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("B get: status=%d body=%s", rec.Code, rec.Body.String())
	}
	got := decodePomodoro(t, rec)
	if got.Settings.SitReminderMinutes != 45 {
		t.Fatalf("new tenant must get default settings, got %+v", got.Settings)
	}
	if got.State.Status != "" || got.State.Online {
		t.Fatalf("new tenant must not see previous presence: %+v", got.State)
	}

	// 原用户 A 不再拥有该设备。
	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("previous tenant must lose access, got %d", rec.Code)
	}
}
