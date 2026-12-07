package watchlist

// 租户行情关注列表：每个用户维护自己的股票代号，互不可见。
// 本包只依赖数据库、模型和行情 Provider，不感知 HTTP 与刷新调度。

import (
	"context"
	"errors"
	"strings"
	"unicode/utf8"

	"dibao/backend/server/models"
	"dibao/backend/server/quote"
	"gorm.io/gorm"
)

const MaxPerUser = 200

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

// List 返回用户关注列表，按添加顺序排列。
func (s *Service) List(ctx context.Context, userID uint) ([]models.UserStock, error) {
	var items []models.UserStock
	err := s.db.WithContext(ctx).
		Where("user_id = ?", userID).
		Order("id ASC").
		Find(&items).Error
	return items, err
}

// Add 先向数据源校验代号，再落库；返回的 Quote 可直接写入行情缓存，
// 让用户添加后立刻看到价格，而不必等下一轮全局刷新。
func (s *Service) Add(ctx context.Context, userID uint, market quote.Market, rawCode, alias string) (models.UserStock, quote.Quote, error) {
	code, err := quote.Normalize(market, rawCode)
	if err != nil {
		return models.UserStock{}, quote.Quote{}, err
	}
	alias, err = normalizeAlias(alias)
	if err != nil {
		return models.UserStock{}, quote.Quote{}, err
	}

	// 先做一次本地检查，避免用户重复添加或已满时仍然请求外部行情接口。
	// 事务内会再次检查，覆盖并发添加的竞态。
	var count int64
	if err := s.db.WithContext(ctx).Model(&models.UserStock{}).
		Where("user_id = ?", userID).Count(&count).Error; err != nil {
		return models.UserStock{}, quote.Quote{}, err
	}
	if count >= MaxPerUser {
		return models.UserStock{}, quote.Quote{}, ErrLimitReached
	}
	var exists int64
	if err := s.db.WithContext(ctx).Model(&models.UserStock{}).
		Where("user_id = ? AND code = ?", userID, code).Count(&exists).Error; err != nil {
		return models.UserStock{}, quote.Quote{}, err
	}
	if exists > 0 {
		return models.UserStock{}, quote.Quote{}, ErrDuplicate
	}

	item, err := s.provider.FetchOne(ctx, code)
	if err != nil {
		return models.UserStock{}, quote.Quote{}, err
	}

	stock := models.UserStock{UserID: userID, Code: code, Name: item.Name, Alias: alias}
	err = s.db.WithContext(ctx).Transaction(func(tx *gorm.DB) error {
		var count int64
		if err := tx.Model(&models.UserStock{}).Where("user_id = ?", userID).Count(&count).Error; err != nil {
			return err
		}
		if count >= MaxPerUser {
			return ErrLimitReached
		}

		var exists int64
		if err := tx.Model(&models.UserStock{}).
			Where("user_id = ? AND code = ?", userID, code).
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
			return models.UserStock{}, quote.Quote{}, ErrDuplicate
		}
		return models.UserStock{}, quote.Quote{}, err
	}
	return stock, item, nil
}

// UpdateAlias 只更新当前用户的关注项；别名可以为空，表示恢复显示行情名称。
func (s *Service) UpdateAlias(ctx context.Context, userID, id uint, alias string) (models.UserStock, error) {
	text, err := normalizeAlias(alias)
	if err != nil {
		return models.UserStock{}, err
	}
	result := s.db.WithContext(ctx).Model(&models.UserStock{}).
		Where("user_id = ? AND id = ?", userID, id).
		Update("alias", text)
	if result.Error != nil {
		return models.UserStock{}, result.Error
	}
	var stock models.UserStock
	if err := s.db.WithContext(ctx).
		Where("user_id = ? AND id = ?", userID, id).
		First(&stock).Error; err != nil {
		return models.UserStock{}, err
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

// Remove 严格按 user_id + id 删除，防止跨租户操作。
func (s *Service) Remove(ctx context.Context, userID, id uint) error {
	result := s.db.WithContext(ctx).
		Where("user_id = ? AND id = ?", userID, id).
		Delete(&models.UserStock{})
	if result.Error != nil {
		return result.Error
	}
	if result.RowsAffected == 0 {
		return gorm.ErrRecordNotFound
	}
	return nil
}

// Codes 返回全站关注代号的去重集合，供全局刷新合并请求。
func (s *Service) Codes(ctx context.Context) ([]string, error) {
	var codes []string
	err := s.db.WithContext(ctx).
		Model(&models.UserStock{}).
		Distinct().
		Order("code ASC").
		Pluck("code", &codes).Error
	return codes, err
}
