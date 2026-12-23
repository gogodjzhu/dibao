package stocks

import (
	"context"
	"errors"
	"fmt"
	"path/filepath"
	"testing"

	"dibao/backend/server/models"
	"dibao/backend/server/quote"
	"dibao/backend/server/watchlist"
	"github.com/glebarez/sqlite"
	"gorm.io/gorm"
	"gorm.io/gorm/logger"
)

type fakeProvider struct {
	quotes map[string]quote.Quote
	err    error
	calls  int
}

func (f *fakeProvider) Fetch(_ context.Context, codes []string) (map[string]quote.Quote, []string, error) {
	f.calls++
	if f.err != nil {
		return nil, nil, f.err
	}
	out := make(map[string]quote.Quote, len(codes))
	var missing []string
	for _, code := range codes {
		if item, ok := f.quotes[code]; ok {
			out[code] = item
		} else {
			missing = append(missing, code)
		}
	}
	return out, missing, nil
}

func (f *fakeProvider) FetchOne(_ context.Context, code string) (quote.Quote, error) {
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
	db, err := gorm.Open(sqlite.Open(filepath.Join(t.TempDir(), "stocks.db")), &gorm.Config{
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

func setup(t *testing.T, p *fakeProvider) (*Service, *gorm.DB) {
	db := newDB(t)
	wl := watchlist.New(db, p)
	svc := New(p, wl, 30)
	return svc, db
}

func TestSnapshotForDeviceKeepsWatchlistOrder(t *testing.T) {
	db := newDB(t)
	_ = db.Create(&models.DeviceStock{DeviceID: "dev-1", Code: "sh600519", Name: "贵州茅台", Alias: "茅台"}).Error
	_ = db.Create(&models.DeviceStock{DeviceID: "dev-1", Code: "hk00700", Name: "腾讯控股"}).Error
	_ = db.Create(&models.DeviceStock{DeviceID: "dev-2", Code: "sz000001", Name: "平安银行"}).Error

	p := &fakeProvider{quotes: map[string]quote.Quote{
		"sh600519": {Code: "sh600519", Name: "贵州茅台", ChangePct: 1.2},
		"hk00700":  {Code: "hk00700", Name: "腾讯控股", ChangePct: -0.5},
		"sz000001": {Code: "sz000001", Name: "平安银行", ChangePct: 0.3},
	}}
	svc := New(p, watchlist.New(db, p), 60)
	svc.refresh()

	got, err := svc.SnapshotForDevice(context.Background(), "dev-1", 0)
	if err != nil {
		t.Fatalf("SnapshotForDevice: %v", err)
	}
	if got.RefreshSeconds != 60 || got.WatchCount != 2 || len(got.Stocks) != 2 {
		t.Fatalf("unexpected snapshot: %+v", got)
	}
	if got.Stocks[0].Code != "sh600519" || got.Stocks[1].Code != "hk00700" {
		t.Fatalf("watchlist order must be preserved: %+v", got.Stocks)
	}
	if got.Stocks[0].Alias != "茅台" || got.Stocks[1].Alias != "" {
		t.Fatalf("alias must be carried into device quotes: %+v", got.Stocks)
	}

	other, _ := svc.SnapshotForDevice(context.Background(), "dev-2", 0)
	if other.WatchCount != 1 || len(other.Stocks) != 1 || other.Stocks[0].Code != "sz000001" {
		t.Fatalf("device isolation failed: %+v", other)
	}
}

func TestDeviceSnapshotRotates(t *testing.T) {
	db := newDB(t)
	p := &fakeProvider{quotes: map[string]quote.Quote{}}
	for i := 0; i < 25; i++ {
		code := fmt.Sprintf("sh%06d", 600000+i)
		_ = db.Create(&models.DeviceStock{DeviceID: "dev-1", Code: code, Name: fmt.Sprintf("S%d", i)}).Error
		p.quotes[code] = quote.Quote{Code: code, Name: fmt.Sprintf("S%d", i), ChangePct: 1}
	}
	svc := New(p, watchlist.New(db, p), 30)
	svc.refresh()

	first, err := svc.SnapshotForDevice(context.Background(), "dev-1", MaxDeviceStocks)
	if err != nil {
		t.Fatalf("first window: %v", err)
	}
	if first.WatchCount != 25 || len(first.Stocks) != MaxDeviceStocks {
		t.Fatalf("unexpected first window: %+v", first)
	}
	if first.Stocks[0].Code != "sh600000" {
		t.Fatalf("first window should start at first stock, got %+v", first.Stocks[0])
	}

	second, _ := svc.SnapshotForDevice(context.Background(), "dev-1", MaxDeviceStocks)
	if len(second.Stocks) != MaxDeviceStocks || second.Stocks[0].Code != "sh600020" {
		t.Fatalf("second window should start at stock 20, got %+v", second.Stocks[0])
	}
	if second.Stocks[5].Code != "sh600000" {
		t.Fatalf("second window should wrap to first stock at index 5, got %+v", second.Stocks[5])
	}

	third, _ := svc.SnapshotForDevice(context.Background(), "dev-1", MaxDeviceStocks)
	if third.Stocks[0].Code != "sh600015" {
		t.Fatalf("third window should start at stock 15, got %+v", third.Stocks[0])
	}

	// 另一台设备从自己的起点开始，不受第一台影响。
	other, _ := svc.SnapshotForDevice(context.Background(), "dev-2", MaxDeviceStocks)
	if len(other.Stocks) != 0 || other.WatchCount != 0 {
		t.Fatalf("other device has no watchlist, got %+v", other)
	}
}

func TestRefreshKeepsOldQuotesOnError(t *testing.T) {
	p := &fakeProvider{quotes: map[string]quote.Quote{
		"sh600519": {Code: "sh600519", Name: "贵州茅台", ChangePct: 1.2},
	}}
	svc, db := setup(t, p)
	_ = db.Create(&models.DeviceStock{DeviceID: "dev-1", Code: "sh600519", Name: "贵州茅台"}).Error

	svc.refresh()
	got, _ := svc.SnapshotForDevice(context.Background(), "dev-1", 0)
	if len(got.Stocks) != 1 || got.Stocks[0].ChangePct != 1.2 {
		t.Fatalf("unexpected initial snapshot: %+v", got)
	}

	// 上游整体失败：保留上一份缓存
	p.err = quote.ErrUpstream
	svc.refresh()
	got, _ = svc.SnapshotForDevice(context.Background(), "dev-1", 0)
	if len(got.Stocks) != 1 || got.Stocks[0].ChangePct != 1.2 {
		t.Fatalf("cache must survive provider failure: %+v", got)
	}

	// 单只缺失：保留旧价，不把整栏清空
	p.err = nil
	p.quotes = map[string]quote.Quote{}
	svc.refresh()
	got, _ = svc.SnapshotForDevice(context.Background(), "dev-1", 0)
	if len(got.Stocks) != 1 || got.Stocks[0].ChangePct != 1.2 {
		t.Fatalf("missing quote must keep old value: %+v", got)
	}
}

func TestSnapshotForDeviceEmptyWatchlist(t *testing.T) {
	p := &fakeProvider{}
	svc, _ := setup(t, p)

	got, err := svc.SnapshotForDevice(context.Background(), "dev-none", 0)
	if err != nil {
		t.Fatalf("SnapshotForDevice: %v", err)
	}
	if got.WatchCount != 0 || got.Stocks == nil || len(got.Stocks) != 0 {
		t.Fatalf("expected empty non-nil stocks, got %+v", got)
	}

	svc.refresh()
	if p.calls != 0 {
		t.Fatalf("provider must not be called without watchlists, calls=%d", p.calls)
	}
}

func TestPutQuoteIsImmediatelyVisible(t *testing.T) {
	p := &fakeProvider{}
	svc, db := setup(t, p)
	_ = db.Create(&models.DeviceStock{DeviceID: "dev-1", Code: "usAAPL", Name: "苹果"}).Error

	svc.PutQuote(quote.Quote{Code: "usAAPL", Name: "苹果", ChangePct: 3.1})
	got, _ := svc.SnapshotForDevice(context.Background(), "dev-1", 0)
	if len(got.Stocks) != 1 || got.Stocks[0].ChangePct != 3.1 {
		t.Fatalf("PutQuote not visible: %+v", got)
	}
}

func TestRefreshIntervalFallback(t *testing.T) {
	p := &fakeProvider{}
	wl := watchlist.New(newDB(t), p)
	cases := []struct {
		in   int
		want int
	}{
		{0, DefaultRefreshSeconds},
		{1, DefaultRefreshSeconds},
		{5, 5},
		{3600, 3600},
		{3601, DefaultRefreshSeconds},
	}
	for _, c := range cases {
		if got := New(p, wl, c.in).RefreshSeconds(); got != c.want {
			t.Fatalf("New(...%d).RefreshSeconds() = %d, want %d", c.in, got, c.want)
		}
	}
}

func TestRefreshProviderErrorIsNotFatal(t *testing.T) {
	p := &fakeProvider{err: errors.New("boom")}
	svc, db := setup(t, p)
	_ = db.Create(&models.DeviceStock{DeviceID: "dev-1", Code: "sh600519", Name: "贵州茅台"}).Error
	svc.refresh() // 不应 panic，也不应写入任何行情
	got, _ := svc.SnapshotForDevice(context.Background(), "dev-1", 0)
	if got.WatchCount != 1 || len(got.Stocks) != 0 {
		t.Fatalf("unexpected snapshot after provider error: %+v", got)
	}
}
