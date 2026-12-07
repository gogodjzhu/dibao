package main

import (
	"context"
	"errors"
	"fmt"
	"log"
	"net"
	"net/http"
	_ "net/http/pprof"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"syscall"
	"time"

	"dibao/backend/internal/buildinfo"
	"dibao/backend/internal/proxy"
	"dibao/backend/server/api"
	"dibao/backend/server/auth"
	"dibao/backend/server/collector"
	"dibao/backend/server/config"
	"dibao/backend/server/database"
	"dibao/backend/server/interest"
	"dibao/backend/server/quote"
	"dibao/backend/server/stocks"
	"dibao/backend/server/translate"
	"dibao/backend/server/watchlist"
	"dibao/backend/server/web"
	"github.com/prometheus/client_golang/prometheus/promhttp"
	"github.com/spf13/cobra"
)

var (
	configPath string
	imageDir   string
)

var rootCmd = &cobra.Command{Use: "dibao", RunE: run}

func init() {
	rootCmd.Version = buildinfo.Current().String()
	rootCmd.SetVersionTemplate("{{.Version}}\n")
	rootCmd.Flags().StringVar(&configPath, "config", "config.yaml", "配置文件路径")
	rootCmd.Flags().StringVar(&imageDir, "image-dir", "data/images", "图片目录")
}

func main() {
	if err := rootCmd.Execute(); err != nil {
		log.Fatal(err)
	}
}

func run(cmd *cobra.Command, _ []string) error {
	cfg, err := config.Load(configPath)
	if err != nil {
		return fmt.Errorf("加载配置失败: %w", err)
	}
	log.Printf("启动 %s: %s", cfg.Mode, buildinfo.Current())
	ctx, cancel := signal.NotifyContext(cmd.Context(), syscall.SIGINT, syscall.SIGTERM)
	defer cancel()
	if cfg.Mode == "proxy" {
		err := proxy.Run(ctx, &cfg.Proxy)
		if errors.Is(err, context.Canceled) && ctx.Err() != nil {
			return nil
		}
		return err
	}
	return runServer(ctx, cfg)
}

func runServer(ctx context.Context, cfg *config.Config) error {
	if err := os.MkdirAll(imageDir, 0755); err != nil {
		return err
	}
	if err := database.Init(&cfg.Database, cfg); err != nil {
		return err
	}
	db := database.GetDB()
	sqlDB, err := db.DB()
	if err != nil {
		return err
	}
	defer sqlDB.Close()

	collectorSvc, err := collector.New(db, cfg, imageDir)
	if err != nil {
		return err
	}
	settings, err := database.GetSettings(db)
	if err != nil {
		return err
	}
	maxAge := time.Duration(settings.MaxAgeHours) * time.Hour
	if maxAge <= 0 {
		maxAge = cfg.RSS.MaxAgeDuration()
	}

	workerCtx, stopWorker := context.WithCancel(ctx)
	defer stopWorker()

	interestCfg := cfg.Interest.WithDefaults()
	apiKey := strings.TrimSpace(interestCfg.APIKey)
	interestClient := interest.NewClient(apiKey, interestCfg.Model, time.Duration(interestCfg.TimeoutSeconds)*time.Second)
	score := func(ctx context.Context, title, preferences string) (interest.Result, error) {
		current, err := database.GetSettings(db)
		if err != nil {
			return interest.Result{}, err
		}
		return interestClient.ScoreWithModel(ctx, title, preferences, current.InterestModel)
	}
	interestSvc := interest.NewService(db, interestCfg, maxAge, score, apiKey != "")

	translationSvc := translate.NewService(db, collectorSvc.Translate, maxAge)
	collectorSvc.SetAfterIngest(func() {
		translationSvc.Notify()
		interestSvc.Notify()
	})

	authMgr, err := auth.New(db, cfg)
	if err != nil {
		return err
	}
	apiServer := api.NewServer(db, cfg, authMgr, collectorSvc, interestSvc, translationSvc, imageDir, auth.NewLimiter())

	// 行情关注列表由每个用户维护；管理员只配置全局刷新间隔。
	quoteProvider := quote.NewTencent(5 * time.Second)
	watchlistSvc := watchlist.New(db, quoteProvider)
	stockSvc := stocks.New(quoteProvider, watchlistSvc, cfg.Stocks.RefreshSeconds)
	apiServer.Watchlist = watchlistSvc
	apiServer.Stocks = stockSvc

	mux := http.NewServeMux()
	mux.Handle("GET /metrics", promhttp.Handler())
	if cfg.Server.Debug {
		mux.Handle("GET /debug/pprof/", http.DefaultServeMux)
		go func() {
			ticker := time.NewTicker(10 * time.Second)
			defer ticker.Stop()
			for range ticker.C {
				stats := sqlDB.Stats()
				log.Printf("[db] in_use=%d idle=%d wait=%d wait_duration=%s", stats.InUse, stats.Idle, stats.WaitCount, stats.WaitDuration)
			}
		}()
	}
	collectorSvc.Mount(mux)
	apiServer.Register(mux)
	web.Mount(mux, cfg.Admin.Path)

	interestDone := make(chan struct{})
	go func() { defer close(interestDone); interestSvc.Run(workerCtx) }()
	translateDone := make(chan struct{})
	go func() { defer close(translateDone); translationSvc.Run(workerCtx) }()
	collectorDone := make(chan struct{})
	go func() { defer close(collectorDone); collectorSvc.Run(workerCtx) }()
	defer func() {
		stopWorker()
		<-interestDone
		<-translateDone
		<-collectorDone
	}()
	stockSvc.Start()
	defer stockSvc.Stop()

	addr := net.JoinHostPort(cfg.Server.Host, strconv.Itoa(cfg.Server.Port))
	server := &http.Server{
		Addr: addr, Handler: requestLog(mux),
		ReadHeaderTimeout: 10 * time.Second, IdleTimeout: 90 * time.Second,
	}
	listener, err := net.Listen("tcp", addr)
	if err != nil {
		return err
	}
	defer server.Close()
	log.Printf("server 启动于 %s，管理入口 %s，已配置代理 %d 个", addr, cfg.Admin.Path, len(cfg.OpenAPI.Proxies))
	errorsCh := make(chan error, 1)
	go func() { errorsCh <- server.Serve(listener) }()
	select {
	case <-ctx.Done():
	case err := <-errorsCh:
		if !errors.Is(err, http.ErrServerClosed) {
			return err
		}
	}
	stopWorker()
	shutdownCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	if err := server.Shutdown(shutdownCtx); err != nil {
		server.Close()
		return err
	}
	log.Println("server 已停止")
	return nil
}

func requestLog(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		next.ServeHTTP(w, r)
		// 设备轮询很频繁，只记录慢请求和错误路径，避免日志淹没。
		if elapsed := time.Since(start); elapsed > time.Second || strings.HasPrefix(r.URL.Path, "/v1/device/register") {
			log.Printf("%s %s %s", r.Method, r.URL.Path, elapsed.Round(time.Millisecond))
		}
	})
}
