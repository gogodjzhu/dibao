package stocks

// 行情刷新服务：按全局间隔把所有用户关注列表去重后统一抓取，
// 把最近一次成功结果保存在内存中，设备与用户页面只读这份快照。
//
// 关注列表属于租户数据，由 watchlist 包管理；本包只负责调度、缓存和
// 按用户顺序组装响应。抓取失败时保留上一份缓存，避免设备行情栏突然消失。

import (
	"context"
	"log"
	"strings"
	"sync"
	"time"

	"dibao/backend/server/metrics"
	"dibao/backend/server/quote"
	"dibao/backend/server/watchlist"
)

const (
	// DefaultRefreshSeconds 是配置文件缺省或非法时的刷新间隔。
	DefaultRefreshSeconds = 30
	MinRefreshSeconds     = 5
	MaxRefreshSeconds     = 3600
	refreshTimeout        = 20 * time.Second
)

// MaxDeviceStocks 是单次设备响应携带的行情条数，与固件一个展示周期
// 能滚完的数量一致；用户关注更多时按设备轮换窗口。
const MaxDeviceStocks = 20

// DeviceQuote 是设备端展示所需的行情；Alias 非空时固件优先显示别名。
type DeviceQuote struct {
	Code      string  `json:"code"`
	Name      string  `json:"name"`
	Alias     string  `json:"alias,omitempty"`
	ChangePct float64 `json:"change_pct"`
}

// Snapshot 是设备端一次行情请求的完整响应。
// WatchCount 让固件区分“用户没有关注”和“暂时没有抓到行情”。
type Snapshot struct {
	RefreshSeconds int           `json:"refresh_seconds"`
	WatchCount     int           `json:"watch_count"`
	Stocks         []DeviceQuote `json:"stocks"`
}

type Service struct {
	watchlist *watchlist.Service
	provider  quote.Provider
	interval  time.Duration

	mu     sync.RWMutex
	quotes map[string]quote.Quote

	cursorMu sync.Mutex
	cursors  map[string]int

	// 以下字段只在刷新协程内读写，用于避免故障期间每轮重复刷日志
	lastErr     string
	lastMissing string

	kick     chan struct{}
	stopCh   chan struct{}
	stopOnce sync.Once
	wg       sync.WaitGroup
}

// New 构造行情服务；刷新间隔非法时回退到默认值，避免配置错误导致高频请求。
func New(provider quote.Provider, watchlistSvc *watchlist.Service, refreshSeconds int) *Service {
	if refreshSeconds < MinRefreshSeconds || refreshSeconds > MaxRefreshSeconds {
		refreshSeconds = DefaultRefreshSeconds
	}
	return &Service{
		watchlist: watchlistSvc,
		provider:  provider,
		interval:  time.Duration(refreshSeconds) * time.Second,
		quotes:    make(map[string]quote.Quote),
		cursors:   make(map[string]int),
		kick:      make(chan struct{}, 1),
		stopCh:    make(chan struct{}),
	}
}

// RefreshSeconds 返回当前生效的全局刷新间隔。
func (s *Service) RefreshSeconds() int {
	return int(s.interval / time.Second)
}

// Start 启动后台刷新：立即拉取一次，之后按间隔刷新。
func (s *Service) Start() {
	s.wg.Add(1)
	go func() {
		defer s.wg.Done()
		s.run()
	}()
}

// Stop 停止后台刷新并等待退出。
func (s *Service) Stop() {
	s.stopOnce.Do(func() { close(s.stopCh) })
	s.wg.Wait()
}

// Notify 请求尽快刷新一次，用于用户新增/删除关注后的即时反馈。
func (s *Service) Notify() {
	select {
	case s.kick <- struct{}{}:
	default:
	}
}

func (s *Service) run() {
	s.refresh()

	ticker := time.NewTicker(s.interval)
	defer ticker.Stop()
	for {
		select {
		case <-ticker.C:
			s.refresh()
		case <-s.kick:
			s.refresh()
		case <-s.stopCh:
			return
		}
	}
}

func (s *Service) refresh() {
	ctx, cancel := context.WithTimeout(context.Background(), refreshTimeout)
	defer cancel()

	codes, err := s.watchlist.Codes(ctx)
	if err != nil {
		log.Printf("[stocks] load watchlist failed: %v", err)
		return
	}
	if len(codes) == 0 {
		s.mu.Lock()
		s.quotes = make(map[string]quote.Quote)
		s.mu.Unlock()
		metrics.StockQuotes.Set(0)
		return
	}

	metrics.StockFetchTotal.Add(1)
	fetched, missing, err := s.provider.Fetch(ctx, codes)
	if err != nil {
		metrics.StockFetchError.Add(1)
		s.logError(err)
		return
	}

	s.mu.Lock()
	// 只保留当前关注集合；本轮缺失的代号沿用旧缓存，避免单只股票异常导致整栏消失。
	next := make(map[string]quote.Quote, len(codes))
	for _, code := range codes {
		if item, ok := fetched[code]; ok {
			next[code] = item
			continue
		}
		if old, ok := s.quotes[code]; ok {
			next[code] = old
		}
	}
	s.quotes = next
	s.mu.Unlock()

	metrics.StockQuotes.Set(float64(len(next)))
	if s.lastErr != "" {
		log.Printf("[stocks] fetch recovered")
		s.lastErr = ""
	}
	s.logMissing(missing)
}

// PutQuote 把一次实时校验结果写入缓存，用户添加后无需等待下一轮刷新。
func (s *Service) PutQuote(item quote.Quote) {
	if item.Code == "" {
		return
	}
	s.mu.Lock()
	s.quotes[item.Code] = item
	s.mu.Unlock()
}

// QuotesFor 返回缓存中存在的代号行情；调用方负责按自己的顺序组装。
func (s *Service) QuotesFor(codes []string) map[string]quote.Quote {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make(map[string]quote.Quote, len(codes))
	for _, code := range codes {
		if item, ok := s.quotes[code]; ok {
			out[code] = item
		}
	}
	return out
}

// SnapshotFor 返回用户全部关注行情，主要供测试和非设备场景使用。
func (s *Service) SnapshotFor(ctx context.Context, userID uint) (Snapshot, error) {
	return s.SnapshotForDevice(ctx, userID, "", 0)
}

// SnapshotForDevice 按用户关注顺序组装设备响应。
// limit 大于 0 且关注数超过 limit 时，按设备轮换窗口返回 limit 条；
// watch_count 始终是用户关注总数，固件据此判断是否清空本地行情。
func (s *Service) SnapshotForDevice(ctx context.Context, userID uint, deviceID string, limit int) (Snapshot, error) {
	items, err := s.watchlist.List(ctx, userID)
	if err != nil {
		return Snapshot{}, err
	}

	codes := make([]string, 0, len(items))
	for _, item := range items {
		codes = append(codes, item.Code)
	}
	quotes := s.QuotesFor(codes)

	available := make([]DeviceQuote, 0, len(items))
	for _, item := range items {
		if price, ok := quotes[item.Code]; ok {
			available = append(available, DeviceQuote{
				Code: item.Code, Name: price.Name, Alias: item.Alias, ChangePct: price.ChangePct,
			})
		}
	}

	out := Snapshot{
		RefreshSeconds: s.RefreshSeconds(),
		WatchCount:     len(items),
		Stocks:         make([]DeviceQuote, 0, len(available)),
	}

	if limit <= 0 || len(available) <= limit {
		out.Stocks = append(out.Stocks, available...)
		if deviceID != "" {
			s.cursorMu.Lock()
			s.cursors[deviceID] = 0
			s.cursorMu.Unlock()
		}
		return out, nil
	}

	s.cursorMu.Lock()
	start := s.cursors[deviceID] % len(available)
	for i := 0; i < limit; i++ {
		out.Stocks = append(out.Stocks, available[(start+i)%len(available)])
	}
	s.cursors[deviceID] = (start + limit) % len(available)
	s.cursorMu.Unlock()
	return out, nil
}

// logError 只在错误内容变化时输出，避免行情源长时间不可用时刷屏。
func (s *Service) logError(err error) {
	if err.Error() == s.lastErr {
		return
	}
	s.lastErr = err.Error()
	log.Printf("[stocks] fetch failed: %v", err)
}

// logMissing 记录关注了但没有拿到行情的代号，同样只在集合变化时输出。
func (s *Service) logMissing(missing []string) {
	joined := strings.Join(missing, ",")
	if joined == s.lastMissing {
		return
	}
	s.lastMissing = joined
	if joined != "" {
		log.Printf("[stocks] no quote for watched symbols: %s", joined)
	}
}
