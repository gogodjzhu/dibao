package api

// 番茄专注接口：租户隔离、配对命令、会话幂等与统计聚合。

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

func TestPomodoroSettingsAreTenantScoped(t *testing.T) {
	s, deviceA, deviceB, cookieA, cookieB := setupPomodoro(t)
	pathA := fmt.Sprintf("/api/devices/%d/pomodoro", deviceA.ID)

	rec := userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("get A: status=%d body=%s", rec.Code, rec.Body.String())
	}
	got := decodePomodoro(t, rec)
	if !got.Settings.Enabled || got.Settings.FocusMinutes != 25 || got.Settings.RSSIThreshold != -85 {
		t.Fatalf("unexpected defaults: %+v", got.Settings)
	}

	rec = userPomodoroCall(t, s, cookieA, http.MethodPut, pathA,
		`{"focus_minutes":50,"min_focus_minutes":30,"away_timeout_seconds":120,"rssi_threshold":-75}`,
		func(w http.ResponseWriter, r *http.Request) { s.updateUserPomodoro(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("update A: status=%d body=%s", rec.Code, rec.Body.String())
	}
	got = decodePomodoro(t, rec)
	if got.Settings.FocusMinutes != 50 || got.Settings.MinFocusMinutes != 30 {
		t.Fatalf("settings not persisted: %+v", got.Settings)
	}

	// 用户 B 不能读取或修改用户 A 的设备。
	rec = userPomodoroCall(t, s, cookieB, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant read must be 404, got %d", rec.Code)
	}
	rec = userPomodoroCall(t, s, cookieB, http.MethodPut, pathA, `{"focus_minutes":30}`,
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

	// 最短专注不能超过专注时长。
	rec = userPomodoroCall(t, s, cookieA, http.MethodPut, pathA,
		`{"focus_minutes":10,"min_focus_minutes":20}`,
		func(w http.ResponseWriter, r *http.Request) { s.updateUserPomodoro(w, r) })
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("min focus > focus must be 400, got %d", rec.Code)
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

	rec = deviceCall(t, s, "token-a", http.MethodGet, "/v1/device/pomodoro", "",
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

	now := time.Now().UTC()
	state := fmt.Sprintf(`{"enrolled":true,"irk_fingerprint":"abcd1234","enrolled_at":%q,"present":true,"state":"work","since":%q,"last_seen_at":%q,"rssi":-60,"enroll_nonce":%q,"enroll_result":"enrolled"}`,
		now.Format(time.RFC3339), now.Add(-time.Minute).Format(time.RFC3339), now.Format(time.RFC3339), config.EnrollNonce)
	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/pomodoro/state", state,
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroState(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("state ack: status=%d body=%s", rec.Code, rec.Body.String())
	}

	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	got := decodePomodoro(t, rec)
	if !got.Pairing.Enrolled || got.Pairing.Fingerprint != "abcd1234" || got.Pairing.EnrollRequested {
		t.Fatalf("pairing not updated: %+v", got.Pairing)
	}

	rec = userPomodoroCall(t, s, cookieA, http.MethodDelete, pathA+"/pairing", "",
		func(w http.ResponseWriter, r *http.Request) { s.clearUserPomodoroPairing(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("clear pairing: status=%d body=%s", rec.Code, rec.Body.String())
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &pairing); err != nil || !pairing.ClearRequested {
		t.Fatalf("clear command not set: %+v err=%v", pairing, err)
	}

	rec = deviceCall(t, s, "token-a", http.MethodGet, "/v1/device/pomodoro", "",
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroConfig(w, r) })
	if err := json.Unmarshal(rec.Body.Bytes(), &config); err != nil || !config.ClearPairing {
		t.Fatalf("device must see clear command: %+v err=%v", config, err)
	}

	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/pomodoro/state",
		`{"enrolled":true,"present":true,"state":"work","rssi":-60,"pairing_cleared":true}`,
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroState(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("clear ack: status=%d body=%s", rec.Code, rec.Body.String())
	}
	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	got = decodePomodoro(t, rec)
	// 设备可能清除后立刻重新配对；显式 ack 应结束“清除中”，并保留新的配对状态。
	if got.Pairing.ClearRequested || !got.Pairing.Enrolled {
		t.Fatalf("clear ack not handled correctly: %+v", got.Pairing)
	}
}

func TestPomodoroSessionsAreIdempotentAndScoped(t *testing.T) {
	s, deviceA, _, cookieA, cookieB := setupPomodoro(t)
	now := time.Now().UTC()
	started := now.Add(-2 * time.Minute).Format(time.RFC3339)
	ended := now.Add(-time.Minute).Format(time.RFC3339)
	body := fmt.Sprintf(`{"sessions":[
		{"session_id":"boot-1","kind":"work","started_at":%q,"ended_at":%q,"duration_seconds":60,"pomodoros":1,"completed":true,"source":"ble"},
		{"session_id":"boot-2","kind":"rest","started_at":%q,"ended_at":%q,"duration_seconds":30,"pomodoros":0,"completed":true,"source":"ble"}
	]}`, started, ended, started, ended)

	rec := deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/pomodoro/sessions", body,
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroSessions(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("sessions: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var accepted devicePomodoroSessionsResponse
	if err := json.Unmarshal(rec.Body.Bytes(), &accepted); err != nil || accepted.Accepted != 2 {
		t.Fatalf("expected 2 accepted, got %+v err=%v", accepted, err)
	}

	// 重复上报同一批会话不应重复计数。
	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/pomodoro/sessions", body,
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroSessions(w, r) })
	if err := json.Unmarshal(rec.Body.Bytes(), &accepted); err != nil || accepted.Accepted != 0 {
		t.Fatalf("duplicate must be ignored, got %+v err=%v", accepted, err)
	}

	pathA := fmt.Sprintf("/api/devices/%d/pomodoro", deviceA.ID)
	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	got := decodePomodoro(t, rec)
	if got.Stats.Today.WorkSeconds != 60 || got.Stats.Today.RestSeconds != 30 {
		t.Fatalf("unexpected today stats: %+v", got.Stats.Today)
	}
	if got.Stats.Today.Pomodoros != 1 || got.Stats.Today.Breaks != 1 {
		t.Fatalf("unexpected pomodoro counts: %+v", got.Stats.Today)
	}
	if len(got.Stats.Recent) != 2 {
		t.Fatalf("expected 2 recent sessions, got %d", len(got.Stats.Recent))
	}

	// 另一个租户看不到 A 的数据。
	rec = userPomodoroCall(t, s, cookieB, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant stats must be 404, got %d", rec.Code)
	}

	// 设备 B 的会话不会混入设备 A。
	rec = deviceCall(t, s, "token-b", http.MethodPost, "/v1/device/pomodoro/sessions", body,
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroSessions(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("device B sessions: status=%d body=%s", rec.Code, rec.Body.String())
	}
}

func TestPomodoroRebindResetsTenantData(t *testing.T) {
	s, deviceA, _, cookieA, cookieB := setupPomodoro(t)
	pathA := fmt.Sprintf("/api/devices/%d/pomodoro", deviceA.ID)

	// 用户 A 配置并产生一条会话。
	rec := userPomodoroCall(t, s, cookieA, http.MethodPut, pathA, `{"focus_minutes":50}`,
		func(w http.ResponseWriter, r *http.Request) { s.updateUserPomodoro(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("update A: status=%d body=%s", rec.Code, rec.Body.String())
	}
	now := time.Now().UTC()
	body := fmt.Sprintf(`{"sessions":[{"session_id":"a-boot-1","kind":"work","started_at":%q,"ended_at":%q,"duration_seconds":60,"pomodoros":1,"completed":true}]}`,
		now.Add(-2*time.Minute).Format(time.RFC3339), now.Add(-time.Minute).Format(time.RFC3339))
	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/pomodoro/sessions", body,
		func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroSessions(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("A session: status=%d body=%s", rec.Code, rec.Body.String())
	}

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
	if got.Settings.FocusMinutes != 25 {
		t.Fatalf("new tenant must get default settings, got %+v", got.Settings)
	}
	if got.Stats.Today.WorkSeconds != 0 || len(got.Stats.Recent) != 0 {
		t.Fatalf("new tenant must not see previous sessions: %+v", got.Stats)
	}

	// 原用户 A 不再拥有该设备。
	rec = userPomodoroCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getUserPomodoro(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("previous tenant must lose access, got %d", rec.Code)
	}
}

func TestPomodoroSessionValidation(t *testing.T) {
	s, _, _, _, _ := setupPomodoro(t)
	now := time.Now().UTC().Format(time.RFC3339)
	cases := []string{
		`{"sessions":[{"session_id":"x","kind":"nap","started_at":"` + now + `","ended_at":"` + now + `","duration_seconds":10}]}`,
		`{"sessions":[{"session_id":"","kind":"work","started_at":"` + now + `","ended_at":"` + now + `","duration_seconds":10}]}`,
		`{"sessions":[{"session_id":"x","kind":"work","started_at":"bad","ended_at":"` + now + `","duration_seconds":10}]}`,
		`{"sessions":[]}`,
	}
	for _, body := range cases {
		rec := deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/pomodoro/sessions", body,
			func(w http.ResponseWriter, r *http.Request) { s.devicePomodoroSessions(w, r) })
		if rec.Code != http.StatusBadRequest {
			t.Fatalf("invalid session must be 400, got %d body=%s", rec.Code, rec.Body.String())
		}
	}
}
