package database

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"log"
	"os"
	"path/filepath"
	"strings"
	"time"

	"dibao/backend/server/config"
	"dibao/backend/server/cover"
	"dibao/backend/server/models"
	"github.com/glebarez/sqlite"
	"gorm.io/driver/mysql"
	"gorm.io/gorm"
	"gorm.io/gorm/logger"
)

var DB *gorm.DB

func Init(cfg *config.DatabaseConfig, app *config.Config) error {
	var db *gorm.DB
	var err error

	if err := ensureDSNDir(cfg); err != nil {
		return err
	}

	switch cfg.Driver {
	case "mysql":
		db, err = gorm.Open(mysql.Open(cfg.DSN), &gorm.Config{
			Logger: logger.Default.LogMode(logger.Warn),
		})
	case "sqlite":
		fallthrough
	default:
		db, err = gorm.Open(sqlite.Open(cfg.DSN), &gorm.Config{
			Logger: logger.Default.LogMode(logger.Warn),
		})
	}
	if err != nil {
		return fmt.Errorf("failed to connect to database: %w", err)
	}

	sqlDB, err := db.DB()
	if err != nil {
		return err
	}
	ready := false
	defer func() {
		if !ready {
			sqlDB.Close()
		}
	}()
	if db.Dialector.Name() == "sqlite" {
		// 单连接串行写事务，避免调度、结果入库和管理操作竞争写锁。
		sqlDB.SetMaxOpenConns(1)
		if err := db.Exec("PRAGMA busy_timeout=5000").Error; err != nil {
			return err
		}
	}

	if err := db.AutoMigrate(
		&models.User{},
		&models.Invite{},
		&models.Session{},
		&models.UserSettings{},
		&models.Source{},
		&models.Subscription{},
		&models.Item{},
		&models.UserItemInterest{},
		&models.ItemReaction{},
		&models.Edition{},
		&models.EditionItem{},
		&models.Device{},
		&models.DeviceItemView{},
		&models.ItemNfcOpen{},
		&models.DeviceConfig{},
		&models.DeviceStock{},
		&models.DevicePresencePairing{},
		&models.DevicePresenceSegment{},
		&models.FetchJob{},
		&models.AppSettings{},
		&models.AuditLog{},
	); err != nil {
		return fmt.Errorf("failed to migrate database: %w", err)
	}

	if cfg.Driver == "sqlite" || cfg.Driver == "" {
		// WAL 让读写并发更稳，避免抓取写入时阻塞 next 读取
		if err := db.Exec("PRAGMA journal_mode=WAL").Error; err != nil {
			log.Printf("[db] 设置 WAL 失败: %v", err)
		}
	}

	DB = db
	ready = true
	if err := seedSettings(db, app); err != nil {
		return err
	}
	if err := backfillCapabilityKeys(db); err != nil {
		return err
	}
	log.Println("Database connected and migrated successfully")
	return nil
}

// seedSettings 只在首次启动写入全局配置种子；之后以管理端保存值为准。
func seedSettings(db *gorm.DB, app *config.Config) error {
	var count int64
	if err := db.Model(&models.AppSettings{}).Where("id = ?", 1).Count(&count).Error; err != nil {
		return err
	}
	if count > 0 {
		return nil
	}
	settings := models.AppSettings{
		ID:                       1,
		TranslationEnabled:       false,
		RegistrationOpen:         true,
		InviteRequired:           app.Auth.InviteRequired,
		DefaultInterestThreshold: 3,
		FetchIntervalMinutes:     app.RSS.FetchIntervalMinutes,
		MaxAgeHours:              app.RSS.MaxAgeHours,
		InterestModel:            app.Interest.WithDefaults().Model,
	}
	return db.Create(&settings).Error
}

// GetSettings 在尚未保存时创建默认行；零阈值是合法的已保存值。
func GetSettings(db *gorm.DB) (models.AppSettings, error) {
	cfg := models.AppSettings{
		ID:                       1,
		DefaultInterestThreshold: 3,
		FetchIntervalMinutes:     15,
		MaxAgeHours:              72,
	}
	err := db.FirstOrCreate(&cfg, models.AppSettings{ID: 1}).Error
	return cfg, err
}

// GetUserSettings 在首次访问时创建该用户的默认设置。
func GetUserSettings(db *gorm.DB, userID uint) (models.UserSettings, error) {
	global, err := GetSettings(db)
	if err != nil {
		return models.UserSettings{}, err
	}
	cfg := models.UserSettings{
		UserID:             userID,
		InterestThreshold:  global.DefaultInterestThreshold,
		InterestRevision:   1,
		EditionSize:        20,
		TranslationDisplay: true,
	}
	err = db.FirstOrCreate(&cfg, models.UserSettings{UserID: userID}).Error
	return cfg, err
}

// RecomputeSourceEnabled 让共享源只在至少一个用户启用订阅时才参与调度。
// 调用方负责在需要时立即安排抓取。
func RecomputeSourceEnabled(tx *gorm.DB, sourceID uint) error {
	var count int64
	if err := tx.Model(&models.Subscription{}).
		Where("source_id = ? AND enabled = ?", sourceID, true).
		Count(&count).Error; err != nil {
		return err
	}
	return tx.Model(&models.Source{}).Where("id = ?", sourceID).
		Updates(map[string]any{"enabled": count > 0}).Error
}

// Cleanup 清理超过 maxAge 的条目及其用户评分/曝光/评分记录，再回收不再被
// 引用的图片文件。返回删除的条目数与图片文件数。
func Cleanup(maxAge time.Duration, imageDir string) (int64, int, error) {
	db := DB
	if db == nil {
		return 0, 0, fmt.Errorf("database not initialized")
	}
	cutoff := time.Now().Add(-maxAge)

	var expired []models.Item
	if err := db.Select("id", "image_path", "image_key").
		Where("COALESCE(published_at, created_at) < ?", cutoff).
		Find(&expired).Error; err != nil {
		return 0, 0, fmt.Errorf("query expired items: %w", err)
	}

	var deleted int64
	if len(expired) > 0 {
		ids := make([]uint, 0, len(expired))
		for _, item := range expired {
			ids = append(ids, item.ID)
		}
		err := db.Transaction(func(tx *gorm.DB) error {
			if err := tx.Where("item_id IN ?", ids).Delete(&models.DeviceItemView{}).Error; err != nil {
				return err
			}
			if err := tx.Where("item_id IN ?", ids).Delete(&models.ItemReaction{}).Error; err != nil {
				return err
			}
			if err := tx.Where("item_id IN ?", ids).Delete(&models.ItemNfcOpen{}).Error; err != nil {
				return err
			}
			if err := tx.Where("item_id IN ?", ids).Delete(&models.UserItemInterest{}).Error; err != nil {
				return err
			}
			if err := tx.Where("item_id IN ?", ids).Delete(&models.EditionItem{}).Error; err != nil {
				return err
			}
			res := tx.Where("id IN ?", ids).Delete(&models.Item{})
			deleted = res.RowsAffected
			return res.Error
		})
		if err != nil {
			return 0, 0, fmt.Errorf("delete expired items: %w", err)
		}
	}

	// 过期会话、邀请码和设备配对码不必长期保留。
	now := time.Now()
	db.Where("expires_at < ?", now).Delete(&models.Session{})
	db.Where("pairing_expires < ? AND status = ?", now, "pending").Delete(&models.Device{})

	// 定版次日即过期；保留最近 30 天供阅读轨迹回看，更早的整刊清理。
	if err := db.Transaction(func(tx *gorm.DB) error {
		cutoffDay := now.AddDate(0, 0, -30).Format("2006-01-02")
		var editionIDs []uint
		if err := tx.Model(&models.Edition{}).Where("day < ?", cutoffDay).Pluck("id", &editionIDs).Error; err != nil {
			return err
		}
		if len(editionIDs) > 0 {
			if err := tx.Where("edition_id IN ?", editionIDs).Delete(&models.EditionItem{}).Error; err != nil {
				return err
			}
			return tx.Where("id IN ?", editionIDs).Delete(&models.Edition{}).Error
		}
		return nil
	}); err != nil {
		return 0, 0, fmt.Errorf("cleanup old editions: %w", err)
	}

	removed, err := gcImages(imageDir)
	if err != nil {
		return deleted, removed, err
	}
	coverRemoved, err := gcCovers(imageDir)
	if err != nil {
		return deleted, removed, err
	}
	if deleted > 0 || removed > 0 || coverRemoved > 0 {
		log.Printf("[cleanup] 清理过期条目 %d 条，回收图片 %d 个、封面 %d 个", deleted, removed, coverRemoved)
	}
	return deleted, removed, nil
}

// gcCovers 回收 covers 目录里不再被任何源或订阅引用的封面。
func gcCovers(imageDir string) (int, error) {
	if imageDir == "" {
		return 0, nil
	}
	var sources []models.Source
	if err := DB.Select("name", "cover_image_path").Find(&sources).Error; err != nil {
		return 0, fmt.Errorf("query source covers: %w", err)
	}
	var subs []models.Subscription
	if err := DB.Select("cover_image_path").Where("cover_image_path <> ''").Find(&subs).Error; err != nil {
		return 0, fmt.Errorf("query subscription covers: %w", err)
	}
	keep := make(map[string]struct{}, len(sources)*2+len(subs))
	for _, source := range sources {
		if source.CoverImagePath != "" {
			keep[filepath.Base(source.CoverImagePath)] = struct{}{}
		}
		keep[filepath.Base(cover.GeneratedRelPath(source.Name))] = struct{}{}
	}
	for _, sub := range subs {
		keep[filepath.Base(sub.CoverImagePath)] = struct{}{}
	}
	return cover.Cleanup(imageDir, keep)
}

// gcImages 删除 imageDir 下没有任何条目引用的 jpg 文件。
func gcImages(imageDir string) (int, error) {
	if imageDir == "" {
		return 0, nil
	}
	if _, err := os.Stat(imageDir); err != nil {
		if os.IsNotExist(err) {
			return 0, nil
		}
		return 0, err
	}

	var referenced []string
	if err := DB.Model(&models.Item{}).
		Where("image_path <> '' AND image_path NOT LIKE 'http%'").
		Pluck("image_path", &referenced).Error; err != nil {
		return 0, fmt.Errorf("query referenced images: %w", err)
	}
	keep := make(map[string]struct{}, len(referenced))
	for _, p := range referenced {
		keep[filepath.Base(p)] = struct{}{}
	}

	removed := 0
	err := filepath.WalkDir(imageDir, func(path string, d os.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		if d.IsDir() {
			if path != imageDir && (d.Name() == cover.DirName || d.Name() == ".incoming") {
				return filepath.SkipDir
			}
			return nil
		}
		if !strings.HasSuffix(strings.ToLower(d.Name()), ".jpg") {
			return nil
		}
		if _, ok := keep[d.Name()]; ok {
			return nil
		}
		if err := os.Remove(path); err != nil {
			log.Printf("[cleanup] 删除孤儿图片失败 %s: %v", path, err)
			return nil
		}
		removed++
		return nil
	})
	return removed, err
}

func ensureDSNDir(cfg *config.DatabaseConfig) error {
	if cfg.Driver == "mysql" {
		return nil
	}
	dsn := cfg.DSN
	if dsn == "" || strings.Contains(dsn, "mode=memory") || strings.HasPrefix(dsn, "file::memory:") {
		return nil
	}
	if idx := strings.IndexByte(dsn, '?'); idx != -1 {
		dsn = dsn[:idx]
	}
	dir := filepath.Dir(dsn)
	if dir == "." || dir == "" {
		return nil
	}
	if err := os.MkdirAll(dir, 0755); err != nil {
		return fmt.Errorf("failed to create database directory %s: %w", dir, err)
	}
	return nil
}

func GetDB() *gorm.DB {
	return DB
}

// backfillCapabilityKeys 为历史/手工插入的源、订阅和条目补齐随机 capability key，
// 保证 next 永远能生成图片 URL，而不是暴露自增 ID。
func backfillCapabilityKeys(db *gorm.DB) error {
	random := func() string {
		var buf [16]byte
		if _, err := rand.Read(buf[:]); err != nil {
			panic(err)
		}
		return hex.EncodeToString(buf[:])
	}
	var sources []models.Source
	if err := db.Where("cover_key = ? OR cover_key IS NULL", "").Find(&sources).Error; err != nil {
		return err
	}
	for _, source := range sources {
		if err := db.Model(&models.Source{}).Where("id = ?", source.ID).Update("cover_key", random()).Error; err != nil {
			return err
		}
	}
	var subs []models.Subscription
	if err := db.Where("cover_key = ? OR cover_key IS NULL", "").Find(&subs).Error; err != nil {
		return err
	}
	for _, sub := range subs {
		if err := db.Model(&models.Subscription{}).Where("id = ?", sub.ID).Update("cover_key", random()).Error; err != nil {
			return err
		}
	}
	var items []models.Item
	if err := db.Where("image_path <> '' AND (image_key = ? OR image_key IS NULL)", "").Find(&items).Error; err != nil {
		return err
	}
	for _, item := range items {
		if err := db.Model(&models.Item{}).Where("id = ?", item.ID).Update("image_key", random()).Error; err != nil {
			return err
		}
	}
	return nil
}
