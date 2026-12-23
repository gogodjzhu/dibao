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
	Phone        string     `gorm:"size:32" json:"phone"`
	AvatarURL    string     `gorm:"size:2048" json:"avatar_url"`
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

// UserSettings 保存每用户可即时修改的兴趣与阅读偏好。
type UserSettings struct {
	UserID              uint   `gorm:"primaryKey;column:user_id" json:"-"`
	InterestPreferences string `gorm:"type:text" json:"interest_preferences"`
	InterestThreshold   float64 `gorm:"not null;default:3" json:"interest_threshold"`
	InterestRevision    uint64 `gorm:"not null;default:1" json:"-"`
	// EditionSize 是今日邸报单批条数，只允许 10/20/30。
	EditionSize         int    `gorm:"not null;default:20" json:"edition_size"`
	TranslationDisplay  bool   `gorm:"not null;default:true" json:"translation_display"`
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

// Item 属于共享源。正文 v1 为占位内容（「内容详情: 原始链接」），
// 真实抓取/翻译管线上线后由采集链路覆盖写入。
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
	Content                string     `gorm:"type:text" json:"content"`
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

// ItemReaction 是三元评价：用户×条目唯一一条，覆盖写。
// Value ∈ like / neutral / dislike；Source 记录来自 App 还是设备。
type ItemReaction struct {
	ID        uint      `gorm:"primaryKey" json:"-"`
	UserID    uint      `gorm:"uniqueIndex:uk_reaction_user_item,priority:1;index;not null" json:"-"`
	ItemID    uint      `gorm:"uniqueIndex:uk_reaction_user_item,priority:2;index;not null" json:"item_id"`
	Value     string    `gorm:"size:16;not null" json:"value"`
	Source    string    `gorm:"size:16;not null;default:'app'" json:"source"`
	DeviceID  string    `gorm:"size:64" json:"device_id"`
	CreatedAt time.Time `json:"created_at"`
	UpdatedAt time.Time `json:"updated_at"`
}

func (ItemReaction) TableName() string { return "item_reactions" }

// Edition 是某用户某一天的一刊邸报；同一天可有多刊（正刊 + 加刊）。
// Day 为服务器本地日期（2006-01-02）；(user_id, day, batch) 唯一键防止并发重复定版。
type Edition struct {
	ID        uint      `gorm:"primaryKey" json:"id"`
	UserID    uint      `gorm:"uniqueIndex:uk_edition_user_day_batch,priority:1;not null" json:"-"`
	Day       string    `gorm:"size:10;uniqueIndex:uk_edition_user_day_batch,priority:2;not null" json:"day"`
	Batch     int       `gorm:"uniqueIndex:uk_edition_user_day_batch,priority:3;not null;default:1" json:"batch"`
	Size      int       `gorm:"not null" json:"size"`
	CreatedAt time.Time `json:"created_at"`
}

func (Edition) TableName() string { return "editions" }

// EditionItem 是定版条目快照；Score 为定版时刻的兴趣分（可空）。
type EditionItem struct {
	ID        uint      `gorm:"primaryKey" json:"-"`
	EditionID uint      `gorm:"index;not null" json:"edition_id"`
	ItemID    uint      `gorm:"index;not null" json:"item_id"`
	Rank      int       `gorm:"not null" json:"rank"`
	Score     *float64  `json:"score"`
	CreatedAt time.Time `json:"created_at"`
}

func (EditionItem) TableName() string { return "edition_items" }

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

// DeviceConfig 是设备配置整包：服务端唯一权威，Version 单调递增，
// Applied 为设备已回报应用的版本（App 据此显示同步状态）。
type DeviceConfig struct {
	DeviceID  string    `gorm:"primaryKey;size:64" json:"-"`
	UserID    uint      `gorm:"index;not null" json:"-"`
	Version   uint64    `gorm:"not null;default:1" json:"version"`
	Applied   uint64    `gorm:"not null;default:0" json:"applied"`
	Payload   string    `gorm:"type:text" json:"-"`
	UpdatedAt time.Time `json:"updated_at"`
}

func (DeviceConfig) TableName() string { return "device_configs" }

// DeviceStock 是单台设备的行情关注项；行情关注列表跟着设备走，
// 与用户账号解耦。唯一键保证同一设备不会重复关注同一只股票。
type DeviceStock struct {
	ID        uint      `gorm:"primaryKey" json:"id"`
	DeviceID  string    `gorm:"size:64;uniqueIndex:uk_device_stock_code,priority:1;index;not null" json:"-"`
	Code      string    `gorm:"size:32;uniqueIndex:uk_device_stock_code,priority:2;not null" json:"code"`
	Name      string    `gorm:"size:64;not null" json:"name"`
	Alias     string    `gorm:"size:64;not null;default:''" json:"alias"`
	CreatedAt time.Time `json:"created_at"`
}

func (DeviceStock) TableName() string { return "device_stocks" }

// DevicePresencePairing 是 BLE 在场配对的命令与回执落点：
// 服务端只保存配对命令与 IRK 指纹，不接触手机密钥本身。
// 设备换绑其他用户时整行重置，不跨租户继承。
type DevicePresencePairing struct {
	DeviceID        string     `gorm:"primaryKey;size:64" json:"-"`
	UserID          uint       `gorm:"index;not null" json:"-"`
	Enrolled        bool       `gorm:"not null;default:false" json:"enrolled"`
	IRKFingerprint  string     `gorm:"size:32" json:"irk_fingerprint"`
	EnrolledAt      *time.Time `json:"enrolled_at"`
	EnrollNonce     string     `gorm:"size:64;index" json:"-"`
	EnrollExpiresAt *time.Time `json:"-"`
	ClearPairing    bool       `gorm:"not null;default:false" json:"-"`
	UpdatedAt       time.Time  `json:"updated_at"`
}

func (DevicePresencePairing) TableName() string { return "device_presence_pairing" }

// DevicePresenceSegment 是设备在场状态段：状态变化开新段，
// 心跳持续推进入中段的结束时刻。服务端按段聚合专注循环与在场统计。
type DevicePresenceSegment struct {
	ID        uint      `gorm:"primaryKey" json:"-"`
	DeviceID  string    `gorm:"size:64;index:idx_presence_segment,priority:1;not null" json:"-"`
	UserID    uint      `gorm:"index;not null" json:"-"`
	Status    string    `gorm:"size:8;not null" json:"status"`
	StartedAt time.Time `gorm:"index:idx_presence_segment,priority:2;not null" json:"started_at"`
	EndedAt   time.Time `gorm:"not null" json:"ended_at"`
}

func (DevicePresenceSegment) TableName() string { return "device_presence_segments" }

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
	CompletedAt time.Time `gorm:"index"`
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
