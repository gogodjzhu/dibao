package api

// 在场/专注与设备配置整包接口：心跳切段、配对命令、换绑重置、
// 专注循环按当前配置现算、配置整包的下发与 ack。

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

func setupPresence(t *testing.T) (*Server, *models.Device, *models.Device, *http.Cookie, *http.Cookie) {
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

// userDeviceCall 直接调用用户端 handler，并按路径补齐 {id} 路径参数。
func userDeviceCall(t *testing.T, s *Server, cookie *http.Cookie, method, path, body string,
	handler http.HandlerFunc) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(method, path, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	req.AddCookie(cookie)
	if idx := strings.Index(path, "?"); idx >= 0 {
		path = path[:idx]
	}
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

func presenceSegments(t *testing.T, s *Server, deviceID string) []models.DevicePresenceSegment {
	t.Helper()
	var segments []models.DevicePresenceSegment
	if err := s.DB.Where("device_id = ?", deviceID).
		Order("started_at ASC").Find(&segments).Error; err != nil {
		t.Fatal(err)
	}
	return segments
}

func decodeJSONBody(t *testing.T, rec *httptest.ResponseRecorder, dst any) {
	t.Helper()
	if err := json.Unmarshal(rec.Body.Bytes(), dst); err != nil {
		t.Fatalf("decode response: %v body=%s", err, rec.Body.String())
	}
}

/* ---------- 心跳切段 ---------- */

func TestPresenceHeartbeatSegments(t *testing.T) {
	s, deviceA, _, cookieA, _ := setupPresence(t)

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

	// 用户端专注视图看到当前状态与在线标记。
	pathA := fmt.Sprintf("/api/devices/%d/focus", deviceA.ID)
	rec = userDeviceCall(t, s, cookieA, http.MethodGet, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceFocus(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("focus view: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var focus focusResponse
	decodeJSONBody(t, rec, &focus)
	if focus.Today.Status != "absent" || !focus.Today.Online {
		t.Fatalf("unexpected presence state: %+v", focus.Today)
	}
	if focus.SitMinutes != 45 || focus.RestMinutes != 5 || focus.Goal != 6 {
		t.Fatalf("focus thresholds must come from default config: %+v", focus)
	}
}

/* ---------- 配对命令与回执 ---------- */

func TestPresenceEnrollAndClearCommands(t *testing.T) {
	s, deviceA, _, cookieA, _ := setupPresence(t)
	pathA := fmt.Sprintf("/api/devices/%d/presence/enroll", deviceA.ID)

	rec := userDeviceCall(t, s, cookieA, http.MethodPost, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.startPresenceEnroll(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("enroll: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var pairing presencePairingView
	decodeJSONBody(t, rec, &pairing)
	if !pairing.EnrollRequested || pairing.EnrollExpiresAt == nil {
		t.Fatalf("unexpected enroll response: %+v", pairing)
	}

	// 设备端策略拉取只剩配对命令，不再携带久坐策略。
	rec = deviceCall(t, s, "token-a", http.MethodGet, "/v1/device/presence", "",
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceConfig(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("device config: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var config devicePresenceConfigResponse
	decodeJSONBody(t, rec, &config)
	if !config.EnrollRequested || config.EnrollNonce == "" || config.ServerTime.IsZero() {
		t.Fatalf("device must see enroll command: %+v", config)
	}
	if strings.Contains(rec.Body.String(), "sit_minutes") {
		t.Fatalf("device presence config must not carry focus policy: %s", rec.Body.String())
	}

	// 配对回执借道心跳：enrolled 结果顺带指纹，nonce 确认后清空。
	ack := fmt.Sprintf(`{"status":"present","enrolled":true,"irk_fingerprint":"abcd1234","enroll_nonce":%q,"enroll_result":"enrolled"}`,
		config.EnrollNonce)
	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/presence", ack,
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceReport(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("enroll ack: status=%d body=%s", rec.Code, rec.Body.String())
	}

	// 用户端通过专注视图查看配对状态。
	rec = userDeviceCall(t, s, cookieA, http.MethodGet, fmt.Sprintf("/api/devices/%d/focus", deviceA.ID), "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceFocus(w, r) })
	var focus focusResponse
	decodeJSONBody(t, rec, &focus)
	if !focus.Pairing.Enrolled || focus.Pairing.Fingerprint != "abcd1234" || focus.Pairing.EnrollRequested {
		t.Fatalf("pairing not updated: %+v", focus.Pairing)
	}
	if focus.Pairing.EnrolledAt == nil {
		t.Fatalf("enrolled_at must be stamped on server receipt: %+v", focus.Pairing)
	}

	// 取消配对命令：enroll 命令立即消失。
	rec = userDeviceCall(t, s, cookieA, http.MethodDelete, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.cancelPresenceEnroll(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("cancel enroll: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var cancelled presencePairingView
	decodeJSONBody(t, rec, &cancelled)
	if cancelled.EnrollRequested {
		t.Fatalf("enroll command must be cancelled: %+v", cancelled)
	}

	// 重新下发命令后走清除流程。
	rec = userDeviceCall(t, s, cookieA, http.MethodPost, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.startPresenceEnroll(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("re-enroll: status=%d body=%s", rec.Code, rec.Body.String())
	}
	rec = userDeviceCall(t, s, cookieA, http.MethodDelete, fmt.Sprintf("/api/devices/%d/presence/pairing", deviceA.ID), "",
		func(w http.ResponseWriter, r *http.Request) { s.clearPresencePairing(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("clear pairing: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var clearing presencePairingView
	decodeJSONBody(t, rec, &clearing)
	if !clearing.ClearRequested {
		t.Fatalf("clear command not set: %+v", clearing)
	}

	rec = deviceCall(t, s, "token-a", http.MethodGet, "/v1/device/presence", "",
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceConfig(w, r) })
	var deviceCfg devicePresenceConfigResponse
	decodeJSONBody(t, rec, &deviceCfg)
	if !deviceCfg.ClearPairing {
		t.Fatalf("device must see clear command: %+v", deviceCfg)
	}

	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/presence",
		`{"status":"absent","enrolled":false,"pairing_cleared":true}`,
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceReport(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("clear ack: status=%d body=%s", rec.Code, rec.Body.String())
	}
	rec = userDeviceCall(t, s, cookieA, http.MethodGet, fmt.Sprintf("/api/devices/%d/focus", deviceA.ID), "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceFocus(w, r) })
	decodeJSONBody(t, rec, &focus)
	// 设备确认清除后“清除中”结束；enrolled 也被回执覆盖为 false。
	if focus.Pairing.ClearRequested || focus.Pairing.Enrolled {
		t.Fatalf("clear ack not handled correctly: %+v", focus.Pairing)
	}

	// 指纹过长拒绝。
	rec = deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/presence",
		`{"status":"present","irk_fingerprint":"`+strings.Repeat("x", 40)+`"}`,
		func(w http.ResponseWriter, r *http.Request) { s.devicePresenceReport(w, r) })
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("oversized fingerprint must be 400, got %d", rec.Code)
	}

	// 跨租户设备操作被拒。
	rec = userDeviceCall(t, s, cookieB(t, s), http.MethodPost, pathA, "",
		func(w http.ResponseWriter, r *http.Request) { s.startPresenceEnroll(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant enroll must be 404, got %d", rec.Code)
	}
}

// cookieB 为 setupPresence 场景里的第二个用户补发会话 Cookie。
func cookieB(t *testing.T, s *Server) *http.Cookie {
	t.Helper()
	var userB models.User
	if err := s.DB.Where("email = ?", "b@example.com").First(&userB).Error; err != nil {
		t.Fatal(err)
	}
	raw, err := s.Auth.NewSession("user", &userB.ID, userB.Email, "127.0.0.1", "test")
	if err != nil {
		t.Fatal(err)
	}
	return &http.Cookie{Name: auth.UserCookie, Value: raw}
}

/* ---------- 换绑重置 ---------- */

func TestPresenceRebindResetsTenantData(t *testing.T) {
	s, deviceA, _, cookieA, _ := setupPresence(t)

	// 用户 A 修改配置并产生在场数据。
	rec := userDeviceCall(t, s, cookieA, http.MethodPut, fmt.Sprintf("/api/devices/%d/config", deviceA.ID),
		`{"focus":{"enabled":true,"sit_minutes":30,"rest_minutes":10,"daily_goal":8}}`,
		func(w http.ResponseWriter, r *http.Request) { s.putDeviceConfig(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("put config A: status=%d body=%s", rec.Code, rec.Body.String())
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

	// 模拟设备被解绑后由用户 B 重新绑定（绕过解绑直达换绑态）。
	var userB models.User
	if err := s.DB.Where("email = ?", "b@example.com").First(&userB).Error; err != nil {
		t.Fatal(err)
	}
	if err := s.DB.Model(&models.Device{}).Where("id = ?", deviceA.ID).
		Update("user_id", userB.ID).Error; err != nil {
		t.Fatal(err)
	}

	cookieBValue := cookieB(t, s)
	rec = userDeviceCall(t, s, cookieBValue, http.MethodGet, fmt.Sprintf("/api/devices/%d/focus", deviceA.ID), "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceFocus(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("B focus: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var focus focusResponse
	decodeJSONBody(t, rec, &focus)
	if focus.SitMinutes != 45 || focus.Goal != 6 {
		t.Fatalf("new tenant must get default config, got %+v", focus)
	}
	if focus.Today.Status != "" || focus.Today.Online {
		t.Fatalf("new tenant must not see previous presence: %+v", focus.Today)
	}
	if len(presenceSegments(t, s, deviceA.DeviceID)) != 0 {
		t.Fatal("rebind must clear previous tenant segments")
	}
	if focus.Pairing.Enrolled || focus.Pairing.EnrollRequested || focus.Pairing.ClearRequested {
		t.Fatalf("rebind must reset pairing: %+v", focus.Pairing)
	}

	// 原用户 A 不再拥有该设备。
	rec = userDeviceCall(t, s, cookieA, http.MethodGet, fmt.Sprintf("/api/devices/%d/focus", deviceA.ID), "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceFocus(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("previous tenant must lose access, got %d", rec.Code)
	}
}

/* ---------- 专注循环：按当前配置现算 ---------- */

func TestFocusCyclesFromSegmentsAndConfig(t *testing.T) {
	s, deviceA, _, cookieA, _ := setupPresence(t)
	focusPath := func() string {
		return fmt.Sprintf("/api/devices/%d/focus?month=", deviceA.ID) + time.Now().Format("2006-01")
	}
	putConfig := func(body string) *httptest.ResponseRecorder {
		return userDeviceCall(t, s, cookieA, http.MethodPut, fmt.Sprintf("/api/devices/%d/config", deviceA.ID), body,
			func(w http.ResponseWriter, r *http.Request) { s.putDeviceConfig(w, r) })
	}

	// sit=30 / rest=5。
	rec := putConfig(`{"focus":{"enabled":true,"sit_minutes":30,"rest_minutes":5,"daily_goal":6}}`)
	if rec.Code != http.StatusOK {
		t.Fatalf("put config: status=%d body=%s", rec.Code, rec.Body.String())
	}

	// 段 1：在场 50 分钟 + 离开 5 分钟 → 1 个循环。
	// 段 2：在场 10 分钟 + 离开 5 分钟 → 不足久坐阈值，不计循环。
	now := time.Now()
	segments := []models.DevicePresenceSegment{
		{DeviceID: deviceA.DeviceID, UserID: *deviceA.UserID, Status: "present",
			StartedAt: now.Add(-80 * time.Minute), EndedAt: now.Add(-30 * time.Minute)},
		{DeviceID: deviceA.DeviceID, UserID: *deviceA.UserID, Status: "absent",
			StartedAt: now.Add(-30 * time.Minute), EndedAt: now.Add(-25 * time.Minute)},
		{DeviceID: deviceA.DeviceID, UserID: *deviceA.UserID, Status: "present",
			StartedAt: now.Add(-25 * time.Minute), EndedAt: now.Add(-15 * time.Minute)},
		{DeviceID: deviceA.DeviceID, UserID: *deviceA.UserID, Status: "absent",
			StartedAt: now.Add(-15 * time.Minute), EndedAt: now.Add(-10 * time.Minute)},
	}
	if err := s.DB.Create(&segments).Error; err != nil {
		t.Fatal(err)
	}

	rec = userDeviceCall(t, s, cookieA, http.MethodGet, focusPath(), "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceFocus(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("focus: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var focus focusResponse
	decodeJSONBody(t, rec, &focus)

	todayKey := now.Format("2006-01-02")
	var today *focusDayView
	for i := range focus.Days {
		if focus.Days[i].Day == todayKey {
			today = &focus.Days[i]
			break
		}
	}
	if today == nil {
		t.Fatalf("today must appear in days (only days with data): %+v", focus.Days)
	}
	if today.Cycles != 1 {
		t.Fatalf("expected exactly 1 cycle, got %+v", today)
	}
	if today.PresentMinutes < 60 {
		t.Fatalf("present minutes must cover 50+10 minutes, got %+v", today)
	}
	if focus.Today.TodayCycles != 1 {
		t.Fatalf("today realtime cycles must match, got %+v", focus.Today)
	}

	// 改目标重算：久坐阈值提高到 60 分钟后，50 分钟段不再构成循环。
	rec = putConfig(`{"focus":{"enabled":true,"sit_minutes":60,"rest_minutes":5,"daily_goal":6}}`)
	if rec.Code != http.StatusOK {
		t.Fatalf("put config 2: status=%d body=%s", rec.Code, rec.Body.String())
	}
	rec = userDeviceCall(t, s, cookieA, http.MethodGet, focusPath(), "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceFocus(w, r) })
	decodeJSONBody(t, rec, &focus)
	if focus.SitMinutes != 60 {
		t.Fatalf("config change must be reflected, got %+v", focus)
	}
	for _, day := range focus.Days {
		if day.Day == todayKey && day.Cycles != 0 {
			t.Fatalf("raising sit threshold must rewrite history: %+v", day)
		}
	}

	// 非法 month 参数拒绝。
	rec = userDeviceCall(t, s, cookieA, http.MethodGet, fmt.Sprintf("/api/devices/%d/focus?month=2026-13", deviceA.ID), "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceFocus(w, r) })
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("invalid month must be 400, got %d", rec.Code)
	}
}

/* ---------- 设备配置整包生命周期 ---------- */

func TestDeviceConfigLifecycle(t *testing.T) {
	s, deviceA, _, cookieA, _ := setupPresence(t)
	configPath := fmt.Sprintf("/api/devices/%d/config", deviceA.ID)

	// 首次访问生成默认整包。
	rec := userDeviceCall(t, s, cookieA, http.MethodGet, configPath, "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceConfig(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("get config: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var initial deviceConfigView
	decodeJSONBody(t, rec, &initial)
	// 首次访问生成 version=1 整包；设备尚未拉取应用，pending 为真直到 ack。
	if initial.Version != 1 || initial.Applied != 0 || !initial.Pending || initial.Config.Focus.SitMinutes != 45 {
		t.Fatalf("unexpected initial config: %+v", initial)
	}

	// 段级合并：只改 display，focus/market 保持默认。
	rec = userDeviceCall(t, s, cookieA, http.MethodPut, configPath,
		`{"display":{"flip":true,"next_interval_sec":15,"night_off":{"enabled":true,"start":"23:30","end":"07:30"}}}`,
		func(w http.ResponseWriter, r *http.Request) { s.putDeviceConfig(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("put config: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var updated deviceConfigView
	decodeJSONBody(t, rec, &updated)
	if updated.Version != 2 || !updated.Pending {
		t.Fatalf("version must bump and stay pending: %+v", updated)
	}
	if !updated.Config.Display.Flip || updated.Config.Display.NextIntervalSec != 15 ||
		!updated.Config.Display.NightOff.Enabled || updated.Config.Display.NightOff.Start != "23:30" {
		t.Fatalf("display section not merged: %+v", updated.Config.Display)
	}
	if updated.Config.Focus.SitMinutes != 45 || !updated.Config.Market.Enabled {
		t.Fatalf("other sections must keep defaults: %+v", updated.Config)
	}

	// 设备端拉取看到整包与版本号。
	rec = deviceCall(t, s, "token-a", http.MethodGet, "/v1/device/config", "",
		func(w http.ResponseWriter, r *http.Request) { s.deviceConfigGet(w, r) })
	if rec.Code != http.StatusOK {
		t.Fatalf("device get config: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var deviceCfg deviceConfigResponse
	decodeJSONBody(t, rec, &deviceCfg)
	if deviceCfg.Version != 2 || !deviceCfg.Display.Flip || deviceCfg.Display.NextIntervalSec != 15 {
		t.Fatalf("device must see merged payload: %+v", deviceCfg)
	}

	// 非法段值与未知组名拒绝，版本不动。
	for _, body := range []string{
		`{"display":{"flip":false,"next_interval_sec":3,"night_off":{"enabled":false,"start":"23:00","end":"07:00"}}}`,
		`{"focus":{"enabled":true,"sit_minutes":4,"rest_minutes":5,"daily_goal":6}}`,
		`{"focus":{"enabled":true,"sit_minutes":45,"rest_minutes":5,"daily_goal":21}}`,
		`{"display":{"flip":false,"next_interval_sec":30,"night_off":{"enabled":true,"start":"23:00","end":"23:00"}}}`,
		`{"unknown":{"x":1}}`,
		`not json`,
	} {
		rec = userDeviceCall(t, s, cookieA, http.MethodPut, configPath, body,
			func(w http.ResponseWriter, r *http.Request) { s.putDeviceConfig(w, r) })
		if rec.Code != http.StatusBadRequest {
			t.Fatalf("invalid config %s must be 400, got %d", body, rec.Code)
		}
	}

	// ack 推进 applied；回退版本与超前版本拒绝。
	ack := func(version uint64) *httptest.ResponseRecorder {
		body := fmt.Sprintf(`{"version":%d}`, version)
		return deviceCall(t, s, "token-a", http.MethodPost, "/v1/device/config/ack", body,
			func(w http.ResponseWriter, r *http.Request) { s.deviceConfigAck(w, r) })
	}
	if rec := ack(0); rec.Code != http.StatusBadRequest {
		t.Fatalf("zero version must be 400, got %d", rec.Code)
	}
	if rec := ack(99); rec.Code != http.StatusBadRequest {
		t.Fatalf("future version must be 400, got %d", rec.Code)
	}
	if rec := ack(2); rec.Code != http.StatusOK {
		t.Fatalf("ack: status=%d body=%s", rec.Code, rec.Body.String())
	}

	rec = userDeviceCall(t, s, cookieA, http.MethodGet, configPath, "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceConfig(w, r) })
	decodeJSONBody(t, rec, &updated)
	if updated.Applied != 2 || updated.Pending {
		t.Fatalf("ack must clear pending: %+v", updated)
	}

	// 幂等：重复 ack 同版本直接返回。
	if rec := ack(2); rec.Code != http.StatusOK {
		t.Fatalf("idempotent ack must be 200, got %d", rec.Code)
	}

	// 跨租户配置读写被拒。
	cookieBValue := cookieB(t, s)
	rec = userDeviceCall(t, s, cookieBValue, http.MethodGet, configPath, "",
		func(w http.ResponseWriter, r *http.Request) { s.getDeviceConfig(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant config read must be 404, got %d", rec.Code)
	}
	rec = userDeviceCall(t, s, cookieBValue, http.MethodPut, configPath,
		`{"market":{"enabled":false,"red_up":false}}`,
		func(w http.ResponseWriter, r *http.Request) { s.putDeviceConfig(w, r) })
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant config write must be 404, got %d", rec.Code)
	}

	// 未绑定设备拉取配置被拒。
	rec = deviceCall(t, s, "token-b", http.MethodGet, "/v1/device/config", "",
		func(w http.ResponseWriter, r *http.Request) { s.deviceConfigGet(w, r) })
	// token-b 属于用户 B 的设备，应正常返回；用不存在设备演示 401。
	rec = deviceCall(t, s, "no-such-token", http.MethodGet, "/v1/device/config", "",
		func(w http.ResponseWriter, r *http.Request) { s.deviceConfigGet(w, r) })
	if rec.Code != http.StatusUnauthorized {
		t.Fatalf("unknown device token must be 401, got %d", rec.Code)
	}
}
