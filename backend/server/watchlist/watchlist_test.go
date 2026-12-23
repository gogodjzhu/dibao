package watchlist

import (
	"context"
	"errors"
	"path/filepath"
	"strings"
	"testing"

	"dibao/backend/server/models"
	"dibao/backend/server/quote"
	"github.com/glebarez/sqlite"
	"gorm.io/gorm"
	"gorm.io/gorm/logger"
)

type fakeProvider struct {
	quotes map[string]quote.Quote
	err    error
	calls  []string
}

func (f *fakeProvider) Fetch(_ context.Context, codes []string) (map[string]quote.Quote, []string, error) {
	out := make(map[string]quote.Quote, len(codes))
	var missing []string
	for _, code := range codes {
		if item, ok := f.quotes[code]; ok {
			out[code] = item
		} else {
			missing = append(missing, code)
		}
	}
	return out, missing, f.err
}

func (f *fakeProvider) FetchOne(_ context.Context, code string) (quote.Quote, error) {
	f.calls = append(f.calls, code)
	if f.err != nil {
		return quote.Quote{}, f.err
	}
	item, ok := f.quotes[code]
	if !ok {
		return quote.Quote{}, quote.ErrNotFound
	}
	return item, nil
}

func newDB(t *testing.T) *gorm.DB {
	t.Helper()
	db, err := gorm.Open(sqlite.Open(filepath.Join(t.TempDir(), "watchlist.db")), &gorm.Config{
		Logger: logger.Default.LogMode(logger.Silent),
	})
	if err != nil {
		t.Fatalf("open db: %v", err)
	}
	if err := db.AutoMigrate(&models.DeviceStock{}); err != nil {
		t.Fatalf("migrate: %v", err)
	}
	return db
}

func provider() *fakeProvider {
	return &fakeProvider{quotes: map[string]quote.Quote{
		"sh600519": {Code: "sh600519", Name: "贵州茅台", ChangePct: 1.2},
		"sz000001": {Code: "sz000001", Name: "平安银行", ChangePct: -0.3},
		"hk00700":  {Code: "hk00700", Name: "腾讯控股", ChangePct: 2.0},
	}}
}

func TestAddNormalizesAndValidates(t *testing.T) {
	svc := New(newDB(t), provider())

	item, price, err := svc.Add(context.Background(), "dev-1", quote.MarketHK, "700", "")
	if err != nil {
		t.Fatalf("Add: %v", err)
	}
	if item.Code != "hk00700" || item.Name != "腾讯控股" || item.DeviceID != "dev-1" {
		t.Fatalf("unexpected item: %+v", item)
	}
	if price.ChangePct != 2.0 {
		t.Fatalf("unexpected quote: %+v", price)
	}

	// 非法代码不应触达数据源
	p := provider()
	svc = New(newDB(t), p)
	if _, _, err := svc.Add(context.Background(), "dev-1", quote.MarketSH, "123", ""); !errors.Is(err, quote.ErrInvalidCode) {
		t.Fatalf("expected ErrInvalidCode, got %v", err)
	}
	if len(p.calls) != 0 {
		t.Fatalf("provider must not be called for invalid code, got %v", p.calls)
	}
}

func TestAlias(t *testing.T) {
	svc := New(newDB(t), provider())

	item, _, err := svc.Add(context.Background(), "dev-1", quote.MarketSH, "600519", "茅台")
	if err != nil {
		t.Fatalf("Add with alias: %v", err)
	}
	if item.Alias != "茅台" {
		t.Fatalf("expected alias 茅台, got %q", item.Alias)
	}

	updated, err := svc.UpdateAlias(context.Background(), "dev-1", item.ID, "  白酒  ")
	if err != nil {
		t.Fatalf("UpdateAlias: %v", err)
	}
	if updated.Alias != "白酒" {
		t.Fatalf("alias must be trimmed, got %q", updated.Alias)
	}

	// 跨设备更新必须失败
	if _, err := svc.UpdateAlias(context.Background(), "dev-2", item.ID, "别人的"); !errors.Is(err, gorm.ErrRecordNotFound) {
		t.Fatalf("expected not found for other device, got %v", err)
	}

	// 过长别名被拒绝
	if _, err := svc.UpdateAlias(context.Background(), "dev-1", item.ID, strings.Repeat("茅", 33)); !errors.Is(err, ErrAliasTooLong) {
		t.Fatalf("expected ErrAliasTooLong, got %v", err)
	}

	// 清空别名恢复行情名称
	cleared, err := svc.UpdateAlias(context.Background(), "dev-1", item.ID, " ")
	if err != nil {
		t.Fatalf("clear alias: %v", err)
	}
	if cleared.Alias != "" {
		t.Fatalf("expected empty alias, got %q", cleared.Alias)
	}
}

func TestAddRejectsDuplicateAndLimit(t *testing.T) {
	svc := New(newDB(t), provider())

	if _, _, err := svc.Add(context.Background(), "dev-1", quote.MarketSH, "600519", ""); err != nil {
		t.Fatalf("first add: %v", err)
	}
	if _, _, err := svc.Add(context.Background(), "dev-1", quote.MarketSH, "600519", ""); !errors.Is(err, ErrDuplicate) {
		t.Fatalf("expected ErrDuplicate, got %v", err)
	}

	// 直接填充到上限，验证第 201 条被拒绝。
	for i := 0; i < MaxPerDevice-1; i++ {
		if err := svc.db.Create(&models.DeviceStock{DeviceID: "dev-1", Code: "sh" + pad(i, 6), Name: "测试"}).Error; err != nil {
			t.Fatalf("seed: %v", err)
		}
	}
	if _, _, err := svc.Add(context.Background(), "dev-1", quote.MarketSZ, "000001", ""); !errors.Is(err, ErrLimitReached) {
		t.Fatalf("expected ErrLimitReached, got %v", err)
	}
}

func pad(v, width int) string {
	out := make([]byte, width)
	for i := width - 1; i >= 0; i-- {
		out[i] = byte('0' + v%10)
		v /= 10
	}
	return string(out)
}

func TestDeviceIsolation(t *testing.T) {
	db := newDB(t)
	svc := New(db, provider())

	item1, _, err := svc.Add(context.Background(), "dev-1", quote.MarketSH, "600519", "")
	if err != nil {
		t.Fatalf("add dev-1: %v", err)
	}
	if _, _, err := svc.Add(context.Background(), "dev-2", quote.MarketSZ, "000001", ""); err != nil {
		t.Fatalf("add dev-2: %v", err)
	}

	one, _ := svc.List(context.Background(), "dev-1")
	two, _ := svc.List(context.Background(), "dev-2")
	if len(one) != 1 || one[0].Code != "sh600519" {
		t.Fatalf("unexpected dev-1 list: %+v", one)
	}
	if len(two) != 1 || two[0].Code != "sz000001" {
		t.Fatalf("unexpected dev-2 list: %+v", two)
	}

	// 设备 1 不能删除设备 2 的条目
	if err := svc.Remove(context.Background(), "dev-1", two[0].ID); !errors.Is(err, gorm.ErrRecordNotFound) {
		t.Fatalf("expected not found, got %v", err)
	}
	still, _ := svc.List(context.Background(), "dev-2")
	if len(still) != 1 {
		t.Fatal("cross-device delete must not remove dev-2 item")
	}

	if err := svc.Remove(context.Background(), "dev-1", item1.ID); err != nil {
		t.Fatalf("remove own item: %v", err)
	}
	one, _ = svc.List(context.Background(), "dev-1")
	if len(one) != 0 {
		t.Fatalf("dev-1 list should be empty, got %+v", one)
	}
}

func TestCodesAreDeduplicated(t *testing.T) {
	db := newDB(t)
	svc := New(db, provider())

	_ = db.Create(&models.DeviceStock{DeviceID: "dev-1", Code: "sh600519", Name: "贵州茅台"}).Error
	_ = db.Create(&models.DeviceStock{DeviceID: "dev-2", Code: "sh600519", Name: "贵州茅台"}).Error
	_ = db.Create(&models.DeviceStock{DeviceID: "dev-2", Code: "hk00700", Name: "腾讯控股"}).Error

	codes, err := svc.Codes(context.Background())
	if err != nil {
		t.Fatalf("Codes: %v", err)
	}
	if len(codes) != 2 || codes[0] != "hk00700" || codes[1] != "sh600519" {
		t.Fatalf("unexpected codes: %v", codes)
	}
}

func TestProviderErrorPropagates(t *testing.T) {
	p := &fakeProvider{err: quote.ErrUpstream}
	svc := New(newDB(t), p)
	if _, _, err := svc.Add(context.Background(), "dev-1", quote.MarketUS, "AAPL", ""); !errors.Is(err, quote.ErrUpstream) {
		t.Fatalf("expected ErrUpstream, got %v", err)
	}
}
