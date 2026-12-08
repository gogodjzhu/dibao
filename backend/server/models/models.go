package models

import (
	"crypto/sha256"
	"encoding/hex"
	"time"

	"gorm.io/gorm"
)

// User 是租户主体。所有业务数据最终都通过 user_id 或设备归属关联到用户。
type User struct {
	ID           uint       `gorm:"primaryKey" json:"id"`
	Email        string     `gorm:"size:255;uniqueIndex;not null" json:"email"`
	PasswordHash string     `gorm:"size:255;not null" json:"-"`
	DisplayName  string     `gorm:"size:64;not null" json:"display_name"`
	Status       string     `gorm:"size:16;not null;default:'active';index" json:"status"`
	CreatedAt    time.Time  `json:"created_at"`
	UpdatedAt    time.Time  `json:"updated_at"`
	LastLoginAt  *time.Time `json:"last_login_at"`
}

func (User) TableName() string { return "users" }

// Invite 由管理员创建，注册时原子消费一次额度。
type Invite struct {
	ID        uint       `gorm:"primaryKey" json:"id"`
	Code      string     `gorm:"size:32;uniqueIndex;not null" json:"code"`
	Note      string     `gorm:"size:255" json:"note"`
	MaxUses   int        `gorm:"not null;default:1" json:"max_uses"`
	UsedCount int        `gorm:"not null;default:0" json:"used_count"`
	ExpiresAt *time.Time `json:"expires_at"`
	RevokedAt *time.Time `json:"revoked_at"`
	CreatedBy string     `gorm:"size:64" json:"created_by"`
	CreatedAt time.Time  `json:"created_at"`
}

func (Invite) TableName() string { return "invites" }

// Session 同时承载用户与管理员会话；TokenHash 是随机 token 的 SHA-256。
type Session struct {
	ID         uint      `gorm:"primaryKey" json:"-"`
	TokenHash  string    `gorm:"size:64;uniqueIndex;not null" json:"-"`
	UserID     *uint     `gorm:"index" json:"-"`
	Kind       string    `gorm:"size:16;not null;index" json:"-"`
	Subject    string    `gorm:"size:64" json:"-"`
	ExpiresAt  time.Time `gorm:"index;not null" json:"-"`
	CreatedAt  time.Time `json:"-"`
	LastUsedAt time.Time `json:"-"`
	IP         string    `gorm:"size:64" json:"-"`
	UserAgent  string    `gorm:"size:255" json:"-"`
}

func (Session) TableName() string { return "sessions" }

// UserSettings 保存每用户可即时修改的兴趣与展示偏好。
type UserSettings struct {
	UserID              uint      `gorm:"primaryKey;column:user_id" json:"-"`
	InterestPreferences string    `gorm:"type:text" json:"interest_preferences"`
	InterestThreshold   float64   `gorm:"not null;default:3" json:"interest_threshold"`
	InterestRevision    uint64    `gorm:"not null;default:1" json:"-"`
	TranslationDisplay  bool      `gorm:"not null;default:true" json:"translation_display"`
	UpdatedAt           time.Time `json:"updated_at"`
}

func (UserSettings) TableName() string { return "user_settings" }

// Source 是全站共享的 RSS 源：相同 URL 只抓取一次，多个用户通过
// Subscription 订阅同一条目池。Enabled 表示至少有一个启用订阅。
type Source struct {
	ID             uint       `gorm:"primaryKey" json:"id"`
	URL            string     `gorm:"size:2048;uniqueIndex;not null" json:"url"`
	Name           string     `gorm:"size:255;not null" json:"name"`
	SiteURL        string     `gorm:"size:2048" json:"site_url"`
	Description    string     `gorm:"type:text" json:"description"`
	CoverImagePath string     `gorm:"column:cover_image_path" json:"cover_image_path"`
	CoverKey       string     `gorm:"size:64;index" json:"cover_key"`
	Enabled        bool       `gorm:"not null;default:true;index" json:"enabled"`
	Version        uint64     `gorm:"not null;default:1" json:"version"`
	ETag           string     `gorm:"column:etag" json:"-"`
	LastModified   string     `json:"-"`
	NextFetchAt    *time.Time `json:"next_fetch_at"`
	LastProxyID    string     `gorm:"size:64" json:"last_proxy_id"`
	ImageFailures  int        `json:"image_failures"`
	FetchFailures  int        `json:"-"`
	LastSuccessAt  *time.Time `gorm:"column:last_success_at" json:"last_success_at"`
	LastErrorAt    *time.Time `gorm:"column:last_error_at" json:"last_error_at"`
	LastError      string     `gorm:"column:last_error" json:"last_error"`
	CreatedAt      time.Time  `json:"created_at"`
	UpdatedAt      time.Time  `json:"updated_at"`
}

func (Source) TableName() string { return "sources" }

// Feed 是 Source 的内部别名，保留采集器里已经稳定的“源”语义。
type Feed = Source

// Subscription 是用户对共享源的私有订阅；别名、启停、兴趣过滤和自定义封面
// 都属于订阅而不是源，避免一个用户的修改影响其他租户。
type Subscription struct {
	ID                    uint      `gorm:"primaryKey" json:"id"`
	UserID                uint      `gorm:"uniqueIndex:uk_sub_user_source,priority:1;index;not null" json:"-"`
	SourceID              uint      `gorm:"uniqueIndex:uk_sub_user_source,priority:2;index;not null" json:"source_id"`
	Alias                 string    `gorm:"size:255" json:"alias"`
	Enabled               bool      `gorm:"not null;default:true" json:"enabled"`
	InterestFilterEnabled bool      `gorm:"not null;default:false" json:"interest_filter_enabled"`
	CoverImagePath        string    `gorm:"column:cover_image_path" json:"cover_image_path"`
	CoverKey              string    `gorm:"size:64;index" json:"cover_key"`
	CreatedAt             time.Time `json:"created_at"`
	UpdatedAt             time.Time `json:"updated_at"`
}

func (Subscription) TableName() string { return "subscriptions" }

// UserStock 是租户私有的行情关注项；Code 是数据源规范代号（如 sh600519），
// Name 取自定义数据源返回值。唯一键保证同一用户不会重复关注同一只股票。
type UserStock struct {
	ID        uint      `gorm:"primaryKey" json:"id"`
	UserID    uint      `gorm:"uniqueIndex:uk_user_stock_code,priority:1;index;not null" json:"-"`
	Code      string    `gorm:"size:32;uniqueIndex:uk_user_stock_code,priority:2;index;not null" json:"code"`
	Name      string    `gorm:"size:64;not null" json:"name"`
	Alias     string    `gorm:"size:64;not null;default:''" json:"alias"`
	CreatedAt time.Time `json:"created_at"`
}

func (UserStock) TableName() string { return "user_stocks" }

// Item 属于共享源。兴趣分数不在这里，因为同一标题对不同用户有不同结果。
type Item struct {
	ID                     uint       `gorm:"primaryKey" json:"id"`
	SourceID               uint       `gorm:"column:source_id;uniqueIndex:uk_item_source_url,priority:1;index;not null" json:"source_id"`
	Title                  string     `gorm:"type:text" json:"title"`
	TranslatedTitle        string     `gorm:"type:text" json:"translated_title"`
	TranslationStatus      string     `gorm:"size:16;not null;default:'';index" json:"translation_status"`
	TranslationRetryAt     *time.Time `gorm:"index" json:"-"`
	TranslationCompletedAt *time.Time `json:"-"`
	TranslationError       string     `gorm:"type:text" json:"-"`
	URL                    string     `gorm:"type:text" json:"url"`
	URLHash                string     `gorm:"column:url_hash;size:64;uniqueIndex:uk_item_source_url,priority:2;not null" json:"-"`
	ImagePath              string     `gorm:"column:image_path" json:"-"`
	ImageKey               string     `gorm:"column:image_key;size:64;index" json:"-"`
	PublishedAt            *time.Time `gorm:"column:published_at;index" json:"published_at"`
	CreatedAt              time.Time  `json:"created_at"`
	UpdatedAt              time.Time  `json:"updated_at"`
}

func (Item) TableName() string { return "items" }

func (i *Item) BeforeCreate(_ *gorm.DB) error {
	if i.URLHash == "" {
		sum := sha256.Sum256([]byte(i.URL))
		i.URLHash = hex.EncodeToString(sum[:])
	}
	return nil
}

// UserItemInterest 是用户维度对共享条目的兴趣评分。
type UserItemInterest struct {
	ID            uint       `gorm:"primaryKey" json:"-"`
	UserID        uint       `gorm:"uniqueIndex:uk_interest_user_item,priority:1;index;not null" json:"-"`
	ItemID        uint       `gorm:"uniqueIndex:uk_interest_user_item,priority:2;index;not null" json:"-"`
	Score         *float64   `json:"interest_score"`
	Status        string     `gorm:"size:16;not null;default:'';index" json:"interest_status"`
	Policy        string     `gorm:"size:64;not null;default:''" json:"-"`
	Model         string     `gorm:"size:128" json:"interest_model"`
	Confidence    *float64   `json:"interest_confidence"`
	Probabilities string     `gorm:"type:text" json:"-"`
	ScoredAt      *time.Time `json:"interest_scored_at"`
	Attempts      int        `gorm:"not null;default:0" json:"-"`
	RetryAt       *time.Time `gorm:"index" json:"-"`
	LeaseUntil    *time.Time `json:"-"`
	Error         string     `gorm:"type:text" json:"interest_error"`
	CreatedAt     time.Time  `json:"-"`
	UpdatedAt     time.Time  `json:"-"`
}

func (UserItemInterest) TableName() string { return "user_item_interests" }

// Device 是一台绑定到用户的 ESP32。TokenHash 是设备令牌的 SHA-256，
// PairingCode 只在 pending 阶段短暂有效。
type Device struct {
	ID              uint       `gorm:"primaryKey" json:"id"`
	DeviceID        string     `gorm:"size:64;uniqueIndex;not null" json:"device_id"`
	UserID          *uint      `gorm:"index" json:"user_id"`
	Name            string     `gorm:"size:64" json:"name"`
	HardwareID      string     `gorm:"size:128;uniqueIndex;not null" json:"hardware_id"`
	Model           string     `gorm:"size:64" json:"model"`
	FirmwareVersion string     `gorm:"size:32" json:"firmware_version"`
	TokenHash       string     `gorm:"size:64;uniqueIndex;not null" json:"-"`
	TokenPrefix     string     `gorm:"size:16" json:"token_prefix"`
	PairingCode     string     `gorm:"size:16;index" json:"-"`
	PairingExpires  *time.Time `json:"-"`
	Status          string     `gorm:"size:16;not null;default:'pending';index" json:"status"`
	NFCSlug         string     `gorm:"size:32;uniqueIndex;not null" json:"nfc_slug"`
	CurrentItemID   *uint      `gorm:"column:current_item_id" json:"current_item_id"`
	LastSeen        *time.Time `json:"last_seen"`
	BoundAt         *time.Time `json:"bound_at"`
	CreatedAt       time.Time  `json:"created_at"`
	UpdatedAt       time.Time  `json:"updated_at"`
}

func (Device) TableName() string { return "devices" }

// DeviceItemView 记录某台设备展示过哪些条目，是 next 曝光模型的依据。
type DeviceItemView struct {
	ID          uint      `gorm:"primaryKey" json:"-"`
	DeviceID    string    `gorm:"size:64;uniqueIndex:uk_view_device_item,priority:1;index;not null" json:"-"`
	ItemID      uint      `gorm:"uniqueIndex:uk_view_device_item,priority:2;index;not null" json:"-"`
	LastShownAt time.Time `gorm:"index" json:"-"`
	ShowCount   int       `gorm:"not null;default:0" json:"-"`
}

func (DeviceItemView) TableName() string { return "device_item_views" }

// ItemNfcOpen 记录某台设备对某条目的 NFC 打开次数。
type ItemNfcOpen struct {
	ID          uint      `gorm:"primaryKey" json:"-"`
	ItemID      uint      `gorm:"uniqueIndex:uk_nfc_open_item_device,priority:1;not null" json:"-"`
	DeviceID    string    `gorm:"size:64;uniqueIndex:uk_nfc_open_item_device,priority:2;index;not null" json:"-"`
	OpenCount   int       `gorm:"not null;default:0" json:"-"`
	FirstOpenAt time.Time `json:"-"`
	LastOpenAt  time.Time `gorm:"index" json:"-"`
}

func (ItemNfcOpen) TableName() string { return "item_nfc_opens" }

// ItemRating 是同设备同条目覆盖写的人工评分。
type ItemRating struct {
	ID        uint      `gorm:"primaryKey" json:"-"`
	ItemID    uint      `gorm:"uniqueIndex:uk_rating_item_device,priority:1;not null" json:"item_id"`
	DeviceID  string    `gorm:"size:64;uniqueIndex:uk_rating_item_device,priority:2;index;not null" json:"device_id"`
	Rating    uint8     `gorm:"not null" json:"rating"`
	CreatedAt time.Time `json:"created_at"`
	UpdatedAt time.Time `json:"updated_at"`
}

func (ItemRating) TableName() string { return "item_ratings" }

// DevicePomodoroSettings 是每台设备的专注配置。IRK 只在设备本地保存，
// 服务端只保存策略与配对命令，不接触手机密钥。
type DevicePomodoroSettings struct {
	DeviceID        string     `gorm:"primaryKey;size:64" json:"-"`
	UserID          uint       `gorm:"index;not null" json:"-"`
	Enabled         bool       `gorm:"not null;default:true" json:"enabled"`
	FocusMinutes    int        `gorm:"not null;default:25" json:"focus_minutes"`
	BreakMinutes    int        `gorm:"not null;default:5" json:"break_minutes"`
	AwayTimeoutSec  int        `gorm:"not null;default:60" json:"away_timeout_seconds"`
	RSSIThreshold   int        `gorm:"not null;default:-85" json:"rssi_threshold"`
	MinFocusMinutes int        `gorm:"not null;default:25" json:"min_focus_minutes"`
	ReportSessions  bool       `gorm:"not null;default:true" json:"report_sessions"`
	EnrollNonce     string     `gorm:"size:64;index" json:"-"`
	EnrollExpiresAt *time.Time `json:"-"`
	ClearPairing    bool       `gorm:"not null;default:false" json:"-"`
	UpdatedAt       time.Time  `json:"updated_at"`
}

func (DevicePomodoroSettings) TableName() string { return "device_pomodoro_settings" }

// DevicePomodoroState 是设备上报的最近一次探测状态，用于管理页展示。
type DevicePomodoroState struct {
	DeviceID       string     `gorm:"primaryKey;size:64" json:"-"`
	UserID         uint       `gorm:"index;not null" json:"-"`
	Enrolled       bool       `gorm:"not null;default:false" json:"enrolled"`
	IRKFingerprint string     `gorm:"size:32" json:"irk_fingerprint"`
	EnrolledAt     *time.Time `json:"enrolled_at"`
	Present        bool       `gorm:"not null;default:false" json:"present"`
	State          string     `gorm:"size:16;not null;default:''" json:"state"`
	Since          *time.Time `json:"since"`
	LastSeenAt     *time.Time `json:"last_seen_at"`
	RSSI           int        `gorm:"not null;default:0" json:"rssi"`
	UpdatedAt      time.Time  `json:"updated_at"`
}

func (DevicePomodoroState) TableName() string { return "device_pomodoro_states" }

// PomodoroSession 是按设备幂等保存的工作/休息会话。
type PomodoroSession struct {
	ID          uint      `gorm:"primaryKey" json:"-"`
	DeviceID    string    `gorm:"size:64;uniqueIndex:uk_pomodoro_session,priority:1;index;not null" json:"-"`
	SessionID   string    `gorm:"size:96;uniqueIndex:uk_pomodoro_session,priority:2;not null" json:"session_id"`
	UserID      uint      `gorm:"index;not null" json:"-"`
	Kind        string    `gorm:"size:8;not null" json:"kind"`
	StartedAt   time.Time `gorm:"index;not null" json:"started_at"`
	EndedAt     time.Time `gorm:"not null" json:"-"`
	DurationSec int       `gorm:"not null" json:"duration_seconds"`
	Pomodoros   int       `gorm:"not null;default:0" json:"pomodoros"`
	Completed   bool      `gorm:"not null;default:false" json:"completed"`
	Source      string    `gorm:"size:16;not null;default:''" json:"source"`
	CreatedAt   time.Time `json:"-"`
}

func (PomodoroSession) TableName() string { return "pomodoro_sessions" }

// FetchJob 保存代理任务及确认结果；单服务器调度，多代理并行执行。
type FetchJob struct {
	ID          string `gorm:"primaryKey;size:64"`
	Kind        string `gorm:"size:16;index"`
	FeedID      uint   `gorm:"index"`
	FeedVersion uint64
	URL         string `gorm:"type:text"`
	State       string `gorm:"size:16;index"`
	ProxyID     string `gorm:"size:64"`
	Lease       string `gorm:"size:64"`
	Deadline    *time.Time
	HeartbeatAt *time.Time
	CreatedAt   time.Time
	CompletedAt *time.Time `gorm:"index"`
	Payload     string     `gorm:"type:longtext"`
	ResultID    string     `gorm:"size:64"`
	ResultHash  string     `gorm:"size:64"`
	Result      string     `gorm:"type:longtext"`
}

func (FetchJob) TableName() string { return "fetch_jobs" }

// AppSettings 是管理端可即时修改的全局配置，只使用 ID=1 的单行记录。
type AppSettings struct {
	ID                       uint      `gorm:"primaryKey" json:"-"`
	TranslationEnabled       bool      `gorm:"column:translation_enabled;not null;default:false" json:"translation_enabled"`
	RegistrationOpen         bool      `gorm:"column:registration_open;not null;default:true" json:"registration_open"`
	InviteRequired           bool      `gorm:"column:invite_required;not null;default:true" json:"invite_required"`
	DefaultInterestThreshold float64   `gorm:"column:default_interest_threshold;not null;default:3" json:"default_interest_threshold"`
	FetchIntervalMinutes     int       `gorm:"column:fetch_interval_minutes;not null;default:15" json:"fetch_interval_minutes"`
	MaxAgeHours              int       `gorm:"column:max_age_hours;not null;default:72" json:"max_age_hours"`
	InterestModel            string    `gorm:"column:interest_model;size:128" json:"interest_model"`
	UpdatedAt                time.Time `json:"updated_at"`
}

func (AppSettings) TableName() string { return "app_settings" }

// AuditLog 记录管理端的关键写操作。
type AuditLog struct {
	ID        uint      `gorm:"primaryKey" json:"id"`
	Admin     string    `gorm:"size:64;index" json:"admin"`
	Action    string    `gorm:"size:64;index" json:"action"`
	Target    string    `gorm:"size:128" json:"target"`
	Detail    string    `gorm:"type:text" json:"detail"`
	IP        string    `gorm:"size:64" json:"ip"`
	CreatedAt time.Time `json:"created_at"`
}

func (AuditLog) TableName() string { return "audit_logs" }
