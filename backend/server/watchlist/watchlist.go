package watchlist

// 单设备行情关注列表：每台设备维护自己的股票代号，与用户账号解耦、
// 互不可见。本包只依赖数据库、模型和行情 Provider，不感知 HTTP 与
// 刷新调度。

import (
	"context"
	"errors"
	"strings"
	"unicode/utf8"

	"dibao/backend/server/models"
	"dibao/backend/server/quote"
	"gorm.io/gorm"
)

// MaxPerDevice 是单台设备的关注上限；全站抓取量按所有设备代号去重合并。
const MaxPerDevice = 200

var (
	ErrLimitReached = errors.New("关注列表已达上限")
	ErrDuplicate    = errors.New("股票已在关注列表中")
	ErrAliasTooLong = errors.New("别名最多 32 个字符")
)

type Service struct {
	db       *gorm.DB
	provider quote.Provider
}

func New(db *gorm.DB, provider quote.Provider) *Service {
	return &Service{db: db, provider: provider}
}

// List 返回设备关注列表，按添加顺序排列。
func (s *Service) List(ctx context.Context, deviceID string) ([]models.DeviceStock, error) {
	var items []models.DeviceStock
	err := s.db.WithContext(ctx).
		Where("device_id = ?", deviceID).
		Order("id ASC").
		Find(&items).Error
	return items, err
}

// Add 先向数据源校验代号，再落库；返回的 Quote 可直接写入行情缓存，
// 让用户添加后立刻看到价格，而不必等下一轮全局刷新。
func (s *Service) Add(ctx context.Context, deviceID string, market quote.Market, rawCode, alias string) (models.DeviceStock, quote.Quote, error) {
	code, err := quote.Normalize(market, rawCode)
	if err != nil {
		return models.DeviceStock{}, quote.Quote{}, err
	}
	alias, err = normalizeAlias(alias)
	if err != nil {
		return models.DeviceStock{}, quote.Quote{}, err
	}

	// 先做一次本地检查，避免重复添加或已满时仍然请求外部行情接口。
	// 事务内会再次检查，覆盖并发添加的竞态。
	var count int64
	if err := s.db.WithContext(ctx).Model(&models.DeviceStock{}).
		Where("device_id = ?", deviceID).Count(&count).Error; err != nil {
		return models.DeviceStock{}, quote.Quote{}, err
	}
	if count >= MaxPerDevice {
		return models.DeviceStock{}, quote.Quote{}, ErrLimitReached
	}
	var exists int64
	if err := s.db.WithContext(ctx).Model(&models.DeviceStock{}).
		Where("device_id = ? AND code = ?", deviceID, code).Count(&exists).Error; err != nil {
		return models.DeviceStock{}, quote.Quote{}, err
	}
	if exists > 0 {
		return models.DeviceStock{}, quote.Quote{}, ErrDuplicate
	}

	item, err := s.provider.FetchOne(ctx, code)
	if err != nil {
		return models.DeviceStock{}, quote.Quote{}, err
	}

	stock := models.DeviceStock{DeviceID: deviceID, Code: code, Name: item.Name, Alias: alias}
	err = s.db.WithContext(ctx).Transaction(func(tx *gorm.DB) error {
		var count int64
		if err := tx.Model(&models.DeviceStock{}).Where("device_id = ?", deviceID).Count(&count).Error; err != nil {
			return err
		}
		if count >= MaxPerDevice {
			return ErrLimitReached
		}

		var exists int64
		if err := tx.Model(&models.DeviceStock{}).
			Where("device_id = ? AND code = ?", deviceID, code).
			Count(&exists).Error; err != nil {
			return err
		}
		if exists > 0 {
			return ErrDuplicate
		}
		return tx.Create(&stock).Error
	})
	if err != nil {
		if errors.Is(err, gorm.ErrDuplicatedKey) {
			return models.DeviceStock{}, quote.Quote{}, ErrDuplicate
		}
		return models.DeviceStock{}, quote.Quote{}, err
	}
	return stock, item, nil
}

// UpdateAlias 只更新该设备的关注项；别名可以为空，表示恢复显示行情名称。
func (s *Service) UpdateAlias(ctx context.Context, deviceID string, id uint, alias string) (models.DeviceStock, error) {
	text, err := normalizeAlias(alias)
	if err != nil {
		return models.DeviceStock{}, err
	}
	result := s.db.WithContext(ctx).Model(&models.DeviceStock{}).
		Where("device_id = ? AND id = ?", deviceID, id).
		Update("alias", text)
	if result.Error != nil {
		return models.DeviceStock{}, result.Error
	}
	var stock models.DeviceStock
	if err := s.db.WithContext(ctx).
		Where("device_id = ? AND id = ?", deviceID, id).
		First(&stock).Error; err != nil {
		return models.DeviceStock{}, err
	}
	return stock, nil
}

func normalizeAlias(alias string) (string, error) {
	text := strings.TrimSpace(alias)
	if utf8.RuneCountInString(text) > 32 {
		return "", ErrAliasTooLong
	}
	return text, nil
}

// Remove 严格按 device_id + id 删除，防止跨设备操作。
func (s *Service) Remove(ctx context.Context, deviceID string, id uint) error {
	result := s.db.WithContext(ctx).
		Where("device_id = ? AND id = ?", deviceID, id).
		Delete(&models.DeviceStock{})
	if result.Error != nil {
		return result.Error
	}
	if result.RowsAffected == 0 {
		return gorm.ErrRecordNotFound
	}
	return nil
}

// Codes 返回全站所有设备关注代号的去重集合，供全局刷新合并请求。
func (s *Service) Codes(ctx context.Context) ([]string, error) {
	var codes []string
	err := s.db.WithContext(ctx).
		Model(&models.DeviceStock{}).
		Distinct().
		Order("code ASC").
		Pluck("code", &codes).Error
	return codes, err
}
