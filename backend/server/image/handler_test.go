package image

// 图片 capability URL：随机 image_key / cover_key 与数字 ID 兼容。

import (
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"

	"dibao/backend/server/config"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
)

const (
	testImageKey = "62e85b3fde9e17b3bd0dcd1802019064"
	testCoverKey = "8b7b3ed3eb257979c6b47c645f24a399"
)

func setupImage(t *testing.T) (string, *models.Item, *models.Source) {
	t.Helper()
	dir := t.TempDir()
	cfg := &config.Config{
		Database: config.DatabaseConfig{Driver: "sqlite", DSN: filepath.Join(dir, "image.db")},
		RSS:      config.RSSConfig{FetchIntervalMinutes: 15, MaxAgeHours: 72},
		Auth:     config.AuthConfig{InviteRequired: true},
		Interest: config.InterestConfig{Model: "test-model", TimeoutSeconds: 30, Concurrency: 1},
	}
	if err := database.Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	db := database.GetDB()

	imageDir := filepath.Join(dir, "images")
	relPath := filepath.Join("20261208", "item.jpg")
	if err := os.MkdirAll(filepath.Join(imageDir, "20261208"), 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(imageDir, relPath), []byte{0xFF, 0xD8, 0xFF, 0xD9}, 0644); err != nil {
		t.Fatal(err)
	}

	source := models.Source{
		URL: "https://image.example/rss", Name: "Image Test", Enabled: true, CoverKey: testCoverKey,
	}
	if err := db.Create(&source).Error; err != nil {
		t.Fatal(err)
	}
	item := models.Item{
		SourceID: source.ID, Title: "image key item", URL: "https://image.example/item",
		ImageKey: testImageKey, ImagePath: relPath,
	}
	if err := db.Create(&item).Error; err != nil {
		t.Fatal(err)
	}
	return imageDir, &item, &source
}

func TestImageCapabilityKeys(t *testing.T) {
	imageDir, item, source := setupImage(t)
	mux := http.NewServeMux()
	Mount(mux, imageDir)
	serve := func(path string) int {
		req := httptest.NewRequest(http.MethodGet, path, nil)
		rec := httptest.NewRecorder()
		mux.ServeHTTP(rec, req)
		return rec.Code
	}

	cases := []struct {
		name string
		path string
		want int
	}{
		{"image key", "/image/" + testImageKey + ".jpg", http.StatusOK},
		{"numeric item id", "/image/" + itoa(item.ID) + ".jpg", http.StatusOK},
		{"source cover key", "/image/cover/" + source.CoverKey + ".jpg", http.StatusOK},
		{"invalid key", "/image/not-a-capability-key.jpg", http.StatusBadRequest},
		{"unknown image key", "/image/0123456789abcdef0123456789abcdef.jpg", http.StatusNotFound},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if got := serve(tc.path); got != tc.want {
				t.Fatalf("GET %s = %d, want %d", tc.path, got, tc.want)
			}
		})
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
