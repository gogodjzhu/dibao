package auth

import (
	"net/http"
	"net/http/httptest"
	"testing"

	"dibao/backend/server/config"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
)

func setup(t *testing.T) (*Manager, models.User) {
	t.Helper()
	cfg := &config.Config{
		Database: config.DatabaseConfig{Driver: "sqlite", DSN: t.TempDir() + "/auth.db"},
		Admin:    config.AdminConfig{Username: "root", Password: "secret-admin"},
		Auth:     config.AuthConfig{SessionDays: 30},
		RSS:      config.RSSConfig{FetchIntervalMinutes: 15, MaxAgeHours: 72},
		Interest: config.InterestConfig{Model: "test", TimeoutSeconds: 30, Concurrency: 1},
	}
	if err := database.Init(&cfg.Database, cfg); err != nil {
		t.Fatal(err)
	}
	hash, err := HashPassword("password123")
	if err != nil {
		t.Fatal(err)
	}
	user := models.User{Email: "u@example.com", PasswordHash: hash, DisplayName: "U", Status: "active"}
	if err := database.DB.Create(&user).Error; err != nil {
		t.Fatal(err)
	}
	mgr, err := New(database.DB, cfg)
	if err != nil {
		t.Fatal(err)
	}
	return mgr, user
}

func TestPasswordAndSession(t *testing.T) {
	mgr, user := setup(t)
	if !CheckPassword(user.PasswordHash, "password123") {
		t.Fatal("password should match")
	}
	if CheckPassword(user.PasswordHash, "wrong") {
		t.Fatal("wrong password must fail")
	}
	raw, err := mgr.NewSession("user", &user.ID, "", "127.0.0.1", "test")
	if err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest("GET", "/api/me", nil)
	req.AddCookie(&http.Cookie{Name: UserCookie, Value: raw})
	got, err := mgr.LookupUser(req)
	if err != nil || got.ID != user.ID {
		t.Fatalf("lookup failed: %v", err)
	}
	req2 := httptest.NewRequest("GET", "/api/me", nil)
	req2.AddCookie(&http.Cookie{Name: UserCookie, Value: "invalid"})
	if _, err := mgr.LookupUser(req2); err == nil {
		t.Fatal("invalid token must fail")
	}
}

func TestAdminPassword(t *testing.T) {
	mgr, _ := setup(t)
	if !mgr.CheckAdminPassword("secret-admin") {
		t.Fatal("admin password should match")
	}
	if mgr.CheckAdminPassword("wrong") {
		t.Fatal("wrong admin password must fail")
	}
}

