package api

// 设备行情接口的租户隔离与 /next 解耦测试。

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"testing"

	"dibao/backend/server/auth"
	"dibao/backend/server/models"
	"dibao/backend/server/quote"
	"dibao/backend/server/stocks"
	"dibao/backend/server/watchlist"
)

type apiFakeProvider struct{}

func (apiFakeProvider) Fetch(_ context.Context, codes []string) (map[string]quote.Quote, []string, error) {
	out := make(map[string]quote.Quote, len(codes))
	for _, code := range codes {
		out[code] = quote.Quote{Code: code, Name: code, ChangePct: 1}
	}
	return out, nil, nil
}

func (apiFakeProvider) FetchOne(ctx context.Context, code string) (quote.Quote, error) {
	got, _, err := apiFakeProvider{}.Fetch(ctx, []string{code})
	return got[code], err
}

func TestDeviceStocksIsTenantScoped(t *testing.T) {
	s, db, _, _, _, _ := setupTenancy(t)
	provider := apiFakeProvider{}
	s.Watchlist = watchlist.New(db, provider)
	s.Stocks = stocks.New(provider, s.Watchlist, 30)

	_ = db.Create(&models.DeviceStock{DeviceID: "db-a", Code: "sh600519", Name: "贵州茅台", Alias: "茅台"}).Error
	_ = db.Create(&models.DeviceStock{DeviceID: "db-b", Code: "hk00700", Name: "腾讯控股"}).Error
	s.Stocks.PutQuote(quote.Quote{Code: "sh600519", Name: "贵州茅台", ChangePct: 1.2})
	s.Stocks.PutQuote(quote.Quote{Code: "hk00700", Name: "腾讯控股", ChangePct: -0.5})

	fetch := func(token string) (*httptest.ResponseRecorder, stocks.Snapshot) {
		req := httptest.NewRequest(http.MethodGet, "/v1/device/stocks", nil)
		req.Header.Set("Authorization", "Bearer "+token)
		rec := httptest.NewRecorder()
		s.deviceStocks(rec, req)
		var payload stocks.Snapshot
		if rec.Code == http.StatusOK {
			if err := json.Unmarshal(rec.Body.Bytes(), &payload); err != nil {
				t.Fatal(err)
			}
		}
		return rec, payload
	}

	rec, gotA := fetch("token-a")
	if rec.Code != http.StatusOK || gotA.WatchCount != 1 || len(gotA.Stocks) != 1 || gotA.Stocks[0].Code != "sh600519" {
		t.Fatalf("unexpected device A snapshot: status=%d payload=%+v", rec.Code, gotA)
	}
	if gotA.Stocks[0].Alias != "茅台" {
		t.Fatalf("expected alias in device snapshot, got %+v", gotA.Stocks[0])
	}
	if gotA.RefreshSeconds != 30 {
		t.Fatalf("expected refresh_seconds=30, got %d", gotA.RefreshSeconds)
	}

	rec, gotB := fetch("token-b")
	if rec.Code != http.StatusOK || gotB.WatchCount != 1 || len(gotB.Stocks) != 1 || gotB.Stocks[0].Code != "hk00700" {
		t.Fatalf("unexpected device B snapshot: status=%d payload=%+v", rec.Code, gotB)
	}

	if rec, _ := fetch("missing-token"); rec.Code != http.StatusUnauthorized {
		t.Fatalf("unknown token must be 401, got %d", rec.Code)
	}
}

func TestDeviceStocksRequiresBinding(t *testing.T) {
	s, db, _, _, _, _ := setupTenancy(t)
	s.Watchlist = watchlist.New(db, apiFakeProvider{})
	s.Stocks = stocks.New(apiFakeProvider{}, s.Watchlist, 30)

	if err := db.Create(&models.Device{
		DeviceID: "db-pending", HardwareID: "hw-pending", TokenHash: auth.TokenHash("token-pending"),
		Status: "pending", NFCSlug: "slug-pending",
	}).Error; err != nil {
		t.Fatal(err)
	}

	req := httptest.NewRequest(http.MethodGet, "/v1/device/stocks", nil)
	req.Header.Set("Authorization", "Bearer token-pending")
	rec := httptest.NewRecorder()
	s.deviceStocks(rec, req)
	if rec.Code != http.StatusForbidden {
		t.Fatalf("unbound device must be 403, got %d", rec.Code)
	}
}

func TestDeviceStockRoutesAreTenantScoped(t *testing.T) {
	s, db, userA, userB, _, _ := setupTenancy(t)
	provider := apiFakeProvider{}
	s.Watchlist = watchlist.New(db, provider)
	s.Stocks = stocks.New(provider, s.Watchlist, 30)
	mgr, err := auth.New(db, s.Cfg)
	if err != nil {
		t.Fatal(err)
	}
	s.Auth = mgr

	var deviceA models.Device
	if err := db.Where("device_id = ?", "db-a").First(&deviceA).Error; err != nil {
		t.Fatal(err)
	}

	session := func(user models.User) *http.Cookie {
		raw, err := mgr.NewSession("user", &user.ID, user.Email, "127.0.0.1", "test")
		if err != nil {
			t.Fatal(err)
		}
		return &http.Cookie{Name: auth.UserCookie, Value: raw}
	}
	cookieA, cookieB := session(userA), session(userB)

	path := "/api/devices/" + strconv.FormatUint(uint64(deviceA.ID), 10) + "/stocks"
	stockPath := func(id uint) string { return path + "/" + strconv.FormatUint(uint64(id), 10) }

	call := func(cookie *http.Cookie, method, body string, handler http.HandlerFunc) *httptest.ResponseRecorder {
		req := httptest.NewRequest(method, path, strings.NewReader(body))
		req.Header.Set("Content-Type", "application/json")
		req.AddCookie(cookie)
		req.SetPathValue("id", strconv.FormatUint(uint64(deviceA.ID), 10))
		rec := httptest.NewRecorder()
		s.Auth.RequireUser(handler)(rec, req)
		return rec
	}

	rec := call(cookieA, http.MethodPost, `{"market":"sh","code":"600519"}`, s.addDeviceStock)
	if rec.Code != http.StatusCreated {
		t.Fatalf("add device stock: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var added deviceStockView
	if err := json.Unmarshal(rec.Body.Bytes(), &added); err != nil || added.Code != "sh600519" || !added.HasQuote {
		t.Fatalf("unexpected add response: %+v err=%v", added, err)
	}

	rec = call(cookieA, http.MethodGet, "", s.listDeviceStocks)
	var listA deviceStocksResponse
	if err := json.Unmarshal(rec.Body.Bytes(), &listA); err != nil {
		t.Fatal(err)
	}
	if rec.Code != http.StatusOK || len(listA.Stocks) != 1 || listA.Stocks[0].Code != "sh600519" {
		t.Fatalf("unexpected device A list: status=%d payload=%+v", rec.Code, listA)
	}

	// 用户 B 无权操作用户 A 的设备。
	rec = call(cookieB, http.MethodGet, "", s.listDeviceStocks)
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant read must be 404, got %d", rec.Code)
	}
	rec = call(cookieB, http.MethodPost, `{"market":"hk","code":"700"}`, s.addDeviceStock)
	if rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant add must be 404, got %d", rec.Code)
	}

	// 别名更新与删除走 stock_id 路径参数。
	patchAlias := func(cookie *http.Cookie) *httptest.ResponseRecorder {
		req := httptest.NewRequest(http.MethodPatch, stockPath(added.ID), strings.NewReader(`{"alias":"茅台"}`))
		req.SetPathValue("id", strconv.FormatUint(uint64(deviceA.ID), 10))
		req.SetPathValue("stock_id", strconv.FormatUint(uint64(added.ID), 10))
		req.Header.Set("Content-Type", "application/json")
		req.AddCookie(cookie)
		rec := httptest.NewRecorder()
		s.Auth.RequireUser(s.updateDeviceStock)(rec, req)
		return rec
	}
	rec = patchAlias(cookieA)
	if rec.Code != http.StatusOK {
		t.Fatalf("update own alias: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var updated deviceStockView
	_ = json.Unmarshal(rec.Body.Bytes(), &updated)
	if updated.Alias != "茅台" {
		t.Fatalf("unexpected alias response: %+v", updated)
	}
	if rec := patchAlias(cookieB); rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant alias update must be 404, got %d", rec.Code)
	}

	remove := func(cookie *http.Cookie) *httptest.ResponseRecorder {
		req := httptest.NewRequest(http.MethodDelete, stockPath(added.ID), nil)
		req.SetPathValue("id", strconv.FormatUint(uint64(deviceA.ID), 10))
		req.SetPathValue("stock_id", strconv.FormatUint(uint64(added.ID), 10))
		req.AddCookie(cookie)
		rec := httptest.NewRecorder()
		s.Auth.RequireUser(s.deleteDeviceStock)(rec, req)
		return rec
	}
	if rec := remove(cookieB); rec.Code != http.StatusNotFound {
		t.Fatalf("cross-tenant delete must be 404, got %d", rec.Code)
	}
	if rec := remove(cookieA); rec.Code != http.StatusOK {
		t.Fatalf("own delete must be 200, got %d", rec.Code)
	}
}

func TestNextDoesNotCarryStocks(t *testing.T) {
	s, _, _, _, _, _ := setupTenancy(t)
	req := httptest.NewRequest(http.MethodGet, "/v1/device/next?size=3", nil)
	req.Header.Set("Authorization", "Bearer token-a")
	rec := httptest.NewRecorder()
	s.deviceNext(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("unexpected status %d", rec.Code)
	}
	if strings.Contains(rec.Body.String(), "stocks") {
		t.Fatalf("/next must not include stocks: %s", rec.Body.String())
	}
	// next 携带 config_version，设备据此发现配置整包变化。
	if !strings.Contains(rec.Body.String(), "config_version") {
		t.Fatalf("/next must carry config_version: %s", rec.Body.String())
	}
}

func TestDeviceStocksCarryConfigVersion(t *testing.T) {
	s, db, userA, _, _, _ := setupTenancy(t)
	provider := apiFakeProvider{}
	s.Watchlist = watchlist.New(db, provider)
	s.Stocks = stocks.New(provider, s.Watchlist, 30)

	// 先让设备端拉一次配置生成默认行（version=1）。
	req := httptest.NewRequest(http.MethodGet, "/v1/device/config", nil)
	req.Header.Set("Authorization", "Bearer token-a")
	rec := httptest.NewRecorder()
	s.deviceConfigGet(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("device config get: status=%d body=%s", rec.Code, rec.Body.String())
	}
	var config deviceConfigResponse
	if err := json.Unmarshal(rec.Body.Bytes(), &config); err != nil {
		t.Fatal(err)
	}

	req = httptest.NewRequest(http.MethodGet, "/v1/device/stocks", nil)
	req.Header.Set("Authorization", "Bearer token-a")
	rec = httptest.NewRecorder()
	s.deviceStocks(rec, req)
	var payload stocks.Snapshot
	if err := json.Unmarshal(rec.Body.Bytes(), &payload); err != nil {
		t.Fatal(err)
	}
	if payload.ConfigVersion != config.Version {
		t.Fatalf("stocks config_version=%d must match device config version=%d", payload.ConfigVersion, config.Version)
	}
	_ = userA
}
