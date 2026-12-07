package config

import (
	"fmt"
	"log"
	"os"
	"strings"
	"time"

	"gopkg.in/yaml.v3"
)

type Config struct {
	Mode     string         `yaml:"mode"`
	Database DatabaseConfig `yaml:"database"`
	Server   ServerConfig   `yaml:"server"`
	Admin    AdminConfig    `yaml:"admin"`
	Auth     AuthConfig     `yaml:"auth"`
	RSS      RSSConfig      `yaml:"rss"`
	Stocks   StockConfig    `yaml:"stocks"`
	OpenAPI  OpenAPIConfig  `yaml:"openapi"`
	Proxy    ProxyConfig    `yaml:"proxy"`
	Interest InterestConfig `yaml:"interest"`
}

type DatabaseConfig struct {
	Driver string `yaml:"driver"`
	DSN    string `yaml:"dsn"`
}

type ServerConfig struct {
	Host string `yaml:"host"`
	Port int    `yaml:"port"`
	// PublicURL 是设备二维码、图片和 NFC 使用的对外根地址；留空时按请求 Host 推导。
	PublicURL    string `yaml:"public_url"`
	CookieSecure bool   `yaml:"cookie_secure"`
	// Debug 在本地联调时暴露 /debug/pprof；生产保持 false。
	Debug bool `yaml:"debug"`
}

// Admin 是独立于普通用户的管理员账号。password 支持明文或 bcrypt 哈希，
// 明文只在启动时用于生成内存哈希，不写数据库。
type AdminConfig struct {
	Path     string `yaml:"path"`
	Username string `yaml:"username"`
	Password string `yaml:"password"`
}

type AuthConfig struct {
	SessionDays    int  `yaml:"session_days"`
	InviteRequired bool `yaml:"invite_required"`
}

// 每个代理在配置中直接提供密钥，身份与权限由服务器配置决定。
type ProxyCredential struct {
	ID    string `yaml:"id"`
	Token string `yaml:"token"`
}

type OpenAPIConfig struct {
	Proxies []ProxyCredential `yaml:"proxies"`
}

type ProxyConfig struct {
	ServerURL   string `yaml:"server_url"`
	ID          string `yaml:"id"`
	Token       string `yaml:"token"`
	Concurrency int    `yaml:"concurrency"`
	StateDir    string `yaml:"state_dir"`
	MaxCacheMB  int    `yaml:"max_cache_mb"`
	// AllowPrivate 允许代理访问私网地址，仅用于本地测试。
	AllowPrivate bool `yaml:"allow_private"`
}

// InterestConfig 只在 server 使用，密钥从配置文件读取，不进入管理页响应。
type InterestConfig struct {
	Model          string `yaml:"model"`
	APIKey         string `yaml:"api_key" json:"-"`
	TimeoutSeconds int    `yaml:"timeout_seconds"`
	Concurrency    int    `yaml:"concurrency"`
}

func DefaultInterestConfig() InterestConfig {
	return InterestConfig{Model: "~typesafe/jev-latest", TimeoutSeconds: 30, Concurrency: 2}
}

func (c InterestConfig) WithDefaults() InterestConfig {
	d := DefaultInterestConfig()
	if c.Model == "" {
		c.Model = d.Model
	}
	if c.TimeoutSeconds == 0 {
		c.TimeoutSeconds = d.TimeoutSeconds
	}
	if c.Concurrency == 0 {
		c.Concurrency = d.Concurrency
	}
	return c
}

type RSSConfig struct {
	FetchIntervalMinutes int    `yaml:"fetch_interval_minutes"`
	ImageWidth           int    `yaml:"image_width"`
	ImageHeight          int    `yaml:"image_height"`
	MaxAgeHours          int    `yaml:"max_age_hours"`
	ImageResizeFilter    string `yaml:"image_resize_filter"`
	// AllowPrivate 允许订阅私网 RSS/图片地址，仅用于本地测试。
	AllowPrivate bool `yaml:"allow_private"`
}

func (c *RSSConfig) MaxAgeDuration() time.Duration {
	if c.MaxAgeHours <= 0 {
		return 72 * time.Hour
	}
	return time.Duration(c.MaxAgeHours) * time.Hour
}
func (c *RSSConfig) UseCatmullRom() bool { return strings.ToLower(c.ImageResizeFilter) != "nearest" }

// StockConfig 只保留全局刷新间隔；每个用户关注哪些股票由用户名下
// user_stocks 维护。Enabled/Symbols 是旧版本的管理员级配置，仅为兼容
// 已部署的 config.yaml 保留解析，代码不再读取。
type StockConfig struct {
	RefreshSeconds int           `yaml:"refresh_seconds"`
	Enabled        bool          `yaml:"enabled"`
	Symbols        []StockSymbol `yaml:"symbols"`
}

// StockSymbol 是旧配置中的股票项，已废弃，仅为反序列化保留。
type StockSymbol struct {
	Code string `yaml:"code" json:"code"`
	Name string `yaml:"name" json:"name"`
}

var AppConfig *Config

// MaxAge 返回配置基准的保留时长；运行期以 app_settings 为准。
func MaxAge() time.Duration {
	if AppConfig == nil {
		return 72 * time.Hour
	}
	return AppConfig.RSS.MaxAgeDuration()
}

// PublicBase 返回对外根地址（不带尾部斜杠）；未配置时返回空串。
func PublicBase() string {
	if AppConfig == nil {
		return ""
	}
	return strings.TrimRight(strings.TrimSpace(AppConfig.Server.PublicURL), "/")
}

func Load(path string) (*Config, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	cfg := Config{
		Mode:     "server",
		Database: DatabaseConfig{Driver: "sqlite", DSN: "data/dibao.db"},
		Server:   ServerConfig{Host: "0.0.0.0", Port: 8088},
		Admin:    AdminConfig{Path: "/ops", Username: "admin", Password: "change-me"},
		Auth:     AuthConfig{SessionDays: 30, InviteRequired: true},
		RSS:      RSSConfig{FetchIntervalMinutes: 15, ImageWidth: 320, ImageHeight: 240, MaxAgeHours: 72, ImageResizeFilter: "catmullrom"},
		Stocks:   StockConfig{RefreshSeconds: 30},
		Proxy:    ProxyConfig{Concurrency: 4, StateDir: "data/proxy", MaxCacheMB: 128},
		Interest: DefaultInterestConfig(),
	}
	dec := yaml.NewDecoder(strings.NewReader(string(data)))
	dec.KnownFields(true)
	if err := dec.Decode(&cfg); err != nil {
		return nil, err
	}
	if cfg.Mode != "server" && cfg.Mode != "proxy" {
		return nil, fmt.Errorf("mode 必须为 server 或 proxy")
	}
	if cfg.RSS.FetchIntervalMinutes < 1 || cfg.RSS.FetchIntervalMinutes > 10080 {
		return nil, fmt.Errorf("rss.fetch_interval_minutes 必须为 1~10080")
	}
	if cfg.RSS.MaxAgeHours < 1 || cfg.RSS.MaxAgeHours > 87600 {
		return nil, fmt.Errorf("rss.max_age_hours 必须为 1~87600")
	}
	if cfg.RSS.ImageWidth < 1 || cfg.RSS.ImageWidth > 1920 || cfg.RSS.ImageHeight < 1 || cfg.RSS.ImageHeight > 1920 {
		return nil, fmt.Errorf("RSS 图片宽高必须为 1~1920")
	}
	if cfg.RSS.ImageResizeFilter != "catmullrom" && cfg.RSS.ImageResizeFilter != "nearest" {
		return nil, fmt.Errorf("image_resize_filter 必须为 catmullrom 或 nearest")
	}
	if cfg.Stocks.RefreshSeconds <= 0 {
		cfg.Stocks.RefreshSeconds = 30
	}
	if cfg.Stocks.RefreshSeconds < 5 || cfg.Stocks.RefreshSeconds > 3600 {
		return nil, fmt.Errorf("stocks.refresh_seconds 必须为 5~3600")
	}
	if cfg.Stocks.Enabled || len(cfg.Stocks.Symbols) > 0 {
		log.Printf("[config] stocks.enabled/stocks.symbols 已废弃，请在用户端维护关注列表")
	}
	if cfg.Proxy.Concurrency < 1 || cfg.Proxy.Concurrency > 32 {
		return nil, fmt.Errorf("proxy.concurrency 必须为 1~32")
	}
	if cfg.Proxy.MaxCacheMB < 1 || cfg.Proxy.MaxCacheMB > 10240 {
		return nil, fmt.Errorf("proxy.max_cache_mb 必须为 1~10240")
	}
	if strings.TrimSpace(cfg.Interest.Model) == "" {
		return nil, fmt.Errorf("interest.model 不能为空")
	}
	if cfg.Interest.TimeoutSeconds < 1 || cfg.Interest.TimeoutSeconds > 120 {
		return nil, fmt.Errorf("interest.timeout_seconds 必须为 1~120")
	}
	if cfg.Interest.Concurrency < 1 || cfg.Interest.Concurrency > 8 {
		return nil, fmt.Errorf("interest.concurrency 必须为 1~8")
	}
	if cfg.Auth.SessionDays < 1 || cfg.Auth.SessionDays > 365 {
		return nil, fmt.Errorf("auth.session_days 必须为 1~365")
	}
	if strings.TrimSpace(cfg.Admin.Username) == "" || strings.TrimSpace(cfg.Admin.Password) == "" {
		return nil, fmt.Errorf("admin.username 与 admin.password 不能为空")
	}
	if cfg.Admin.Path == "" {
		cfg.Admin.Path = "/ops"
	}
	cfg.Admin.Path = "/" + strings.Trim(strings.TrimSpace(cfg.Admin.Path), "/")
	reserved := []string{"/api", "/v1", "/image", "/n", "/assets", "/metrics", "/debug"}
	if cfg.Admin.Path == "/" {
		return nil, fmt.Errorf("admin.path 不能为 /")
	}
	for _, prefix := range reserved {
		if cfg.Admin.Path == prefix || strings.HasPrefix(cfg.Admin.Path, prefix+"/") {
			return nil, fmt.Errorf("admin.path 不能与保留前缀 %s 冲突", prefix)
		}
	}
	if cfg.Server.Port < 1 || cfg.Server.Port > 65535 {
		return nil, fmt.Errorf("server.port 必须为 1~65535")
	}
	AppConfig = &cfg
	return &cfg, nil
}
