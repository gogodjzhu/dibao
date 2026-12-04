package database

import (
	"testing"
	"time"

	"dibao/backend/server/config"
	"dibao/backend/server/models"
)

func testConfig(t *testing.T) *config.Config {
	t.Helper()
	return &config.Config{
		Database: config.DatabaseConfig{Driver: "sqlite", DSN: t.TempDir() + "/test.db"},
		RSS:      config.RSSConfig{FetchIntervalMinutes: 15, MaxAgeHours: 72},
		Auth:     config.AuthConfig{InviteRequired: true},
		Interest: config.InterestConfig{Model: "test-model", TimeoutSeconds: 30, Concurrency: 1},
	}
}

func TestInitAndSettings(t *testing.T) {
	cfg := testConfig(t)
	if err := Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	settings, err := GetSettings(DB)
	if err != nil {
		t.Fatal(err)
	}
	if settings.FetchIntervalMinutes != 15 || settings.MaxAgeHours != 72 || !settings.InviteRequired {
		t.Fatalf("unexpected seed settings: %+v", settings)
	}

	user := models.User{Email: "a@example.com", PasswordHash: "x", DisplayName: "A", Status: "active"}
	if err := DB.Create(&user).Error; err != nil {
		t.Fatal(err)
	}
	userSettings, err := GetUserSettings(DB, user.ID)
	if err != nil {
		t.Fatal(err)
	}
	if userSettings.InterestThreshold != 3 || !userSettings.TranslationDisplay {
		t.Fatalf("unexpected user defaults: %+v", userSettings)
	}
}

func TestUpdateUserSettingsInvalidatesScores(t *testing.T) {
	cfg := testConfig(t)
	if err := Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	user := models.User{Email: "b@example.com", PasswordHash: "x", DisplayName: "B", Status: "active"}
	if err := DB.Create(&user).Error; err != nil {
		t.Fatal(err)
	}
	if _, err := GetUserSettings(DB, user.ID); err != nil {
		t.Fatal(err)
	}
	source := models.Source{URL: "https://example.com/rss", Name: "Example", Enabled: true}
	if err := DB.Create(&source).Error; err != nil {
		t.Fatal(err)
	}
	sub := models.Subscription{UserID: user.ID, SourceID: source.ID, Enabled: true, InterestFilterEnabled: true}
	if err := DB.Create(&sub).Error; err != nil {
		t.Fatal(err)
	}
	item := models.Item{SourceID: source.ID, Title: "hello", URL: "https://example.com/1"}
	if err := DB.Create(&item).Error; err != nil {
		t.Fatal(err)
	}
	score := 4.2
	now := time.Now()
	if err := DB.Create(&models.UserItemInterest{
		UserID: user.ID, ItemID: item.ID, Score: &score, Status: "succeeded",
		Policy: "old", ScoredAt: &now,
	}).Error; err != nil {
		t.Fatal(err)
	}
	prefs := "关注 Go 和 AI"
	if _, err := UpdateUserSettings(DB, user.ID, UserPatch{InterestPreferences: &prefs}); err != nil {
		t.Fatal(err)
	}
	var row models.UserItemInterest
	if err := DB.Where("user_id = ? AND item_id = ?", user.ID, item.ID).First(&row).Error; err != nil {
		t.Fatal(err)
	}
	if row.Status != "" || row.Score != nil || row.Policy != "" {
		t.Fatalf("old score should be invalidated: %+v", row)
	}
}

func TestUpdateSettingsValidation(t *testing.T) {
	cfg := testConfig(t)
	if err := Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	bad := 6.0
	if _, err := UpdateSettings(DB, GlobalPatch{DefaultInterestThreshold: &bad}); err == nil {
		t.Fatal("expected invalid threshold error")
	}
	minutes := 5
	updated, err := UpdateSettings(DB, GlobalPatch{FetchIntervalMinutes: &minutes})
	if err != nil {
		t.Fatal(err)
	}
	if updated.FetchIntervalMinutes != 5 {
		t.Fatalf("expected 5, got %d", updated.FetchIntervalMinutes)
	}
}
