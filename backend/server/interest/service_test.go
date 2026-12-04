package interest

import (
	"context"
	"testing"
	"time"

	"dibao/backend/server/config"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
)

func TestPerUserScoring(t *testing.T) {
	cfg := &config.Config{
		Database: config.DatabaseConfig{Driver: "sqlite", DSN: t.TempDir() + "/interest.db"},
		RSS:      config.RSSConfig{FetchIntervalMinutes: 15, MaxAgeHours: 72},
		Interest: config.InterestConfig{Model: "test-model", TimeoutSeconds: 5, Concurrency: 1},
	}
	if err := database.Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	db := database.DB
	user := models.User{Email: "u@example.com", PasswordHash: "x", DisplayName: "U", Status: "active"}
	if err := db.Create(&user).Error; err != nil {
		t.Fatal(err)
	}
	if _, err := database.UpdateUserSettings(db, user.ID, database.UserPatch{InterestPreferences: ptr("关注 AI")}); err != nil {
		t.Fatal(err)
	}
	source := models.Source{URL: "https://example.com/rss", Name: "Example", Enabled: true}
	if err := db.Create(&source).Error; err != nil {
		t.Fatal(err)
	}
	if err := db.Create(&models.Subscription{UserID: user.ID, SourceID: source.ID, Enabled: true, InterestFilterEnabled: true}).Error; err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	item := models.Item{SourceID: source.ID, Title: "AI news", URL: "https://example.com/1", PublishedAt: &now}
	if err := db.Create(&item).Error; err != nil {
		t.Fatal(err)
	}
	score := func(context.Context, string, string) (Result, error) {
		return Result{Score: 4.2, Model: "test-model"}, nil
	}
	svc := NewService(db, cfg.Interest, 72*time.Hour, score, true)
	if !svc.Configured() {
		t.Fatal("service should be configured")
	}
	svc.process(context.Background())

	var row models.UserItemInterest
	if err := db.Where("user_id = ? AND item_id = ?", user.ID, item.ID).First(&row).Error; err != nil {
		t.Fatal(err)
	}
	if row.Status != "succeeded" || row.Score == nil || *row.Score != 4.2 || row.Policy == "" {
		t.Fatalf("unexpected score row: %+v", row)
	}
	status, err := svc.StatusForUser(user.ID)
	if err != nil {
		t.Fatal(err)
	}
	if status.Succeeded != 1 || status.Pending != 0 {
		t.Fatalf("unexpected status: %+v", status)
	}
}

func TestRescoreInvalidatesUserScores(t *testing.T) {
	cfg := &config.Config{
		Database: config.DatabaseConfig{Driver: "sqlite", DSN: t.TempDir() + "/rescore.db"},
		RSS:      config.RSSConfig{FetchIntervalMinutes: 15, MaxAgeHours: 72},
		Interest: config.InterestConfig{Model: "test-model", TimeoutSeconds: 5, Concurrency: 1},
	}
	if err := database.Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	db := database.DB
	user := models.User{Email: "r@example.com", PasswordHash: "x", DisplayName: "R", Status: "active"}
	if err := db.Create(&user).Error; err != nil {
		t.Fatal(err)
	}
	if _, err := database.GetUserSettings(db, user.ID); err != nil {
		t.Fatal(err)
	}
	source := models.Source{URL: "https://example.com/rss", Name: "Example", Enabled: true}
	if err := db.Create(&source).Error; err != nil {
		t.Fatal(err)
	}
	item := models.Item{SourceID: source.ID, Title: "t", URL: "https://example.com/2"}
	if err := db.Create(&item).Error; err != nil {
		t.Fatal(err)
	}
	value := 3.5
	if err := db.Create(&models.UserItemInterest{
		UserID: user.ID, ItemID: item.ID, Status: "succeeded", Score: &value, Policy: "old",
	}).Error; err != nil {
		t.Fatal(err)
	}
	svc := NewService(db, cfg.Interest, 72*time.Hour, nil, false)
	if err := svc.Rescore(user.ID); err != nil {
		t.Fatal(err)
	}
	var row models.UserItemInterest
	if err := db.Where("user_id = ? AND item_id = ?", user.ID, item.ID).First(&row).Error; err != nil {
		t.Fatal(err)
	}
	if row.Status != "" || row.Score != nil || row.Policy != "" {
		t.Fatalf("score should be invalidated: %+v", row)
	}
}

func ptr[T any](v T) *T { return &v }
