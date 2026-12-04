package translate

import (
	"context"
	"testing"
	"time"

	"dibao/backend/internal/protocol"
	"dibao/backend/server/config"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
)

func TestTranslationQueueWritesResult(t *testing.T) {
	cfg := &config.Config{
		Database: config.DatabaseConfig{Driver: "sqlite", DSN: t.TempDir() + "/translate.db"},
		RSS:      config.RSSConfig{FetchIntervalMinutes: 15, MaxAgeHours: 72},
		Interest: config.InterestConfig{Model: "test", TimeoutSeconds: 5, Concurrency: 1},
	}
	if err := database.Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	db := database.DB
	enabled := true
	if _, err := database.UpdateSettings(db, database.GlobalPatch{TranslationEnabled: &enabled}); err != nil {
		t.Fatal(err)
	}
	source := models.Source{URL: "https://example.com/rss", Name: "Example", Enabled: true}
	if err := db.Create(&source).Error; err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	item := models.Item{SourceID: source.ID, Title: "Hello world", URL: "https://example.com/1", PublishedAt: &now}
	if err := db.Create(&item).Error; err != nil {
		t.Fatal(err)
	}
	fake := func(_ context.Context, items []protocol.TranslateItem) ([]protocol.TranslateItemResult, error) {
		out := make([]protocol.TranslateItemResult, 0, len(items))
		for _, item := range items {
			out = append(out, protocol.TranslateItemResult{ItemID: item.ItemID, Text: "你好世界"})
		}
		return out, nil
	}
	svc := NewService(db, fake, 72*time.Hour)
	svc.process(context.Background())

	var stored models.Item
	if err := db.First(&stored, item.ID).Error; err != nil {
		t.Fatal(err)
	}
	if stored.TranslatedTitle != "你好世界" {
		t.Fatalf("expected translated title, got %q", stored.TranslatedTitle)
	}
	status, err := svc.Snapshot(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	if !status.Enabled || status.Succeeded != 1 {
		t.Fatalf("unexpected translation status: %+v", status)
	}
}
