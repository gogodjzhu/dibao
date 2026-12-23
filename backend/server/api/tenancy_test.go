package api

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/config"
	"dibao/backend/server/database"
	"dibao/backend/server/interest"
	"dibao/backend/server/models"
	"gorm.io/gorm"
)

func setupTenancy(t *testing.T) (*Server, *gorm.DB, models.User, models.User, models.Item, models.Item) {
	t.Helper()
	cfg := &config.Config{
		Database: config.DatabaseConfig{Driver: "sqlite", DSN: t.TempDir() + "/tenancy.db"},
		RSS:      config.RSSConfig{FetchIntervalMinutes: 15, MaxAgeHours: 72},
		Auth:     config.AuthConfig{InviteRequired: true},
		Interest: config.InterestConfig{Model: "test-model", TimeoutSeconds: 30, Concurrency: 1},
	}
	if err := database.Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	db := database.DB
	userA := models.User{Email: "a@example.com", PasswordHash: "x", DisplayName: "A", Status: "active"}
	userB := models.User{Email: "b@example.com", PasswordHash: "x", DisplayName: "B", Status: "active"}
	if err := db.Create(&userA).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Create(&userB).Error; err != nil {
		t.Fatal(err)
	}
	sourceA := models.Source{URL: "https://a.example/rss", Name: "A Source", Enabled: true, CoverKey: "cover-a"}
	sourceB := models.Source{URL: "https://b.example/rss", Name: "B Source", Enabled: true, CoverKey: "cover-b"}
	if err := db.Create(&sourceA).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Create(&sourceB).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Create(&models.Subscription{UserID: userA.ID, SourceID: sourceA.ID, Enabled: true, CoverKey: "sub-a"}).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Create(&models.Subscription{UserID: userB.ID, SourceID: sourceB.ID, Enabled: true, CoverKey: "sub-b"}).Error; err != nil {
		t.Fatal(err)
	}
	now := time.Now().Add(-time.Minute)
	itemA := models.Item{SourceID: sourceA.ID, Title: "only for A", URL: "https://a.example/1", PublishedAt: &now}
	itemB := models.Item{SourceID: sourceB.ID, Title: "only for B", URL: "https://b.example/1", PublishedAt: &now}
	if err := db.Create(&itemA).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Create(&itemB).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Create(&models.Device{
		DeviceID: "db-a", UserID: &userA.ID, HardwareID: "hw-a", TokenHash: auth.TokenHash("token-a"),
		Status: "active", NFCSlug: "slug-a", Name: "A device",
	}).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Create(&models.Device{
		DeviceID: "db-b", UserID: &userB.ID, HardwareID: "hw-b", TokenHash: auth.TokenHash("token-b"),
		Status: "active", NFCSlug: "slug-b", Name: "B device",
	}).Error; err != nil {
		t.Fatal(err)
	}
	return &Server{DB: db, Cfg: cfg, Limiter: auth.NewLimiter()}, db, userA, userB, itemA, itemB
}

func nextFor(t *testing.T, s *Server, token string) (*httptest.ResponseRecorder, *nextItemResponse) {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, "/v1/device/next?size=3", nil)
	req.Header.Set("Authorization", "Bearer "+token)
	rec := httptest.NewRecorder()
	s.deviceNext(rec, req)
	var payload nextItemResponse
	if rec.Code == http.StatusOK {
		if err := json.Unmarshal(rec.Body.Bytes(), &payload); err != nil {
			t.Fatal(err)
		}
	}
	return rec, &payload
}

func TestDeviceNextIsTenantScoped(t *testing.T) {
	s, _, _, _, itemA, itemB := setupTenancy(t)
	rec, payload := nextFor(t, s, "token-a")
	if rec.Code != http.StatusOK || payload.ItemID != itemA.ID {
		t.Fatalf("A should receive A item, got status=%d payload=%+v", rec.Code, payload)
	}
	rec, payload = nextFor(t, s, "token-b")
	if rec.Code != http.StatusOK || payload.ItemID != itemB.ID {
		t.Fatalf("B should receive B item, got status=%d payload=%+v", rec.Code, payload)
	}
	// 全部看过后走历史兜底，仍只返回 A 自己的条目，不能永久 204。
	rec, payload = nextFor(t, s, "token-a")
	if rec.Code != http.StatusOK || payload.ItemID != itemA.ID {
		t.Fatalf("A history fallback must return own item, got status=%d payload=%+v", rec.Code, payload)
	}
}

func TestInterestFilterBlocksUntilScored(t *testing.T) {
	s, db, userA, _, itemA, _ := setupTenancy(t)
	if err := db.Model(&models.Subscription{}).Where("user_id = ?", userA.ID).Update("interest_filter_enabled", true).Error; err != nil {
		t.Fatal(err)
	}
	rec, _ := nextFor(t, s, "token-a")
	if rec.Code != http.StatusNoContent {
		t.Fatalf("unscored item must be filtered, got %d", rec.Code)
	}
	global, err := database.GetSettings(db)
	if err != nil {
		t.Fatal(err)
	}
	userSettings, err := database.GetUserSettings(db, userA.ID)
	if err != nil {
		t.Fatal(err)
	}
	score := 4.5
	now := time.Now()
	if err := db.Create(&models.UserItemInterest{
		UserID: userA.ID, ItemID: itemA.ID, Score: &score, Status: "succeeded",
		Policy: interest.CurrentPolicy(userSettings, global.InterestModel), ScoredAt: &now,
	}).Error; err != nil {
		t.Fatal(err)
	}
	rec, payload := nextFor(t, s, "token-a")
	if rec.Code != http.StatusOK || payload.ItemID != itemA.ID {
		t.Fatalf("scored item should pass, got status=%d payload=%+v", rec.Code, payload)
	}
}

func TestDeviceReactionIsScopedToSubscribedSource(t *testing.T) {
	s, _, _, _, itemA, itemB := setupTenancy(t)
	react := func(token string, itemID uint) int {
		body := `{"item_id":` + itoa(itemID) + `,"value":"like"}`
		req := httptest.NewRequest(http.MethodPost, "/v1/device/reaction", strings.NewReader(body))
		req.Header.Set("Authorization", "Bearer "+token)
		req.Header.Set("Content-Type", "application/json")
		rec := httptest.NewRecorder()
		s.deviceReaction(rec, req)
		return rec.Code
	}
	if code := react("token-a", itemA.ID); code != http.StatusOK {
		t.Fatalf("own item reaction should work, got %d", code)
	}
	if code := react("token-a", itemB.ID); code != http.StatusNotFound {
		t.Fatalf("other tenant item must be rejected, got %d", code)
	}

	// 非法评价值拒绝。
	req := httptest.NewRequest(http.MethodPost, "/v1/device/reaction", strings.NewReader(`{"item_id":1,"value":"love"}`))
	req.Header.Set("Authorization", "Bearer token-a")
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	s.deviceReaction(rec, req)
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("invalid reaction value must be 400, got %d", rec.Code)
	}
}

func itoa(v uint) string {
	if v == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = byte('0' + v%10)
		v /= 10
	}
	return string(buf[i:])
}
