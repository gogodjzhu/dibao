package database

import (
	"encoding/json"
	"errors"
	"math"
	"strings"
	"unicode/utf8"

	"dibao/backend/server/config"
	"dibao/backend/server/models"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

var (
	ErrInvalidSettings     = errors.New("配置不合法")
	ErrPreferencesRequired = errors.New("存在开启兴趣过滤的订阅源，兴趣偏好不能为空")
)

// GlobalPatch 中的空指针表示保留原值；显式 false 和零值都会保存。
type GlobalPatch struct {
	TranslationEnabled       *bool
	RegistrationOpen         *bool
	InviteRequired           *bool
	DefaultInterestThreshold *float64
	FetchIntervalMinutes     *int
	MaxAgeHours              *int
	StocksEnabled            *bool
	StocksRefreshSeconds     *int
	Stocks                   *[]config.StockSymbol
	InterestModel            *string
}

// UserPatch 是用户可修改的偏好；偏好变化会使旧评分策略失效。
type UserPatch struct {
	InterestPreferences *string
	InterestThreshold   *float64
	TranslationDisplay  *bool
}

func LockSettings(tx *gorm.DB) (models.AppSettings, error) {
	cfg := models.AppSettings{ID: 1}
	if err := tx.Clauses(clause.OnConflict{DoNothing: true}).Create(&cfg).Error; err != nil {
		return cfg, err
	}
	var current models.AppSettings
	err := tx.Clauses(clause.Locking{Strength: "UPDATE"}).First(&current, 1).Error
	return current, err
}

func UpdateSettings(db *gorm.DB, patch GlobalPatch) (models.AppSettings, error) {
	if patch.DefaultInterestThreshold != nil {
		v := *patch.DefaultInterestThreshold
		if math.IsNaN(v) || math.IsInf(v, 0) || v < 0 || v > 5 {
			return models.AppSettings{}, ErrInvalidSettings
		}
	}
	if patch.FetchIntervalMinutes != nil && (*patch.FetchIntervalMinutes < 1 || *patch.FetchIntervalMinutes > 10080) {
		return models.AppSettings{}, ErrInvalidSettings
	}
	if patch.MaxAgeHours != nil && (*patch.MaxAgeHours < 1 || *patch.MaxAgeHours > 87600) {
		return models.AppSettings{}, ErrInvalidSettings
	}
	if patch.StocksRefreshSeconds != nil && (*patch.StocksRefreshSeconds < 5 || *patch.StocksRefreshSeconds > 3600) {
		return models.AppSettings{}, ErrInvalidSettings
	}
	if patch.InterestModel != nil && strings.TrimSpace(*patch.InterestModel) == "" {
		return models.AppSettings{}, ErrInvalidSettings
	}
	var cfg models.AppSettings
	err := db.Transaction(func(tx *gorm.DB) error {
		var err error
		cfg, err = LockSettings(tx)
		if err != nil {
			return err
		}
		updates := map[string]any{}
		if patch.TranslationEnabled != nil {
			updates["translation_enabled"] = *patch.TranslationEnabled
		}
		if patch.RegistrationOpen != nil {
			updates["registration_open"] = *patch.RegistrationOpen
		}
		if patch.InviteRequired != nil {
			updates["invite_required"] = *patch.InviteRequired
		}
		if patch.DefaultInterestThreshold != nil {
			updates["default_interest_threshold"] = *patch.DefaultInterestThreshold
		}
		if patch.FetchIntervalMinutes != nil {
			updates["fetch_interval_minutes"] = *patch.FetchIntervalMinutes
		}
		if patch.MaxAgeHours != nil {
			updates["max_age_hours"] = *patch.MaxAgeHours
		}
		if patch.StocksEnabled != nil {
			updates["stocks_enabled"] = *patch.StocksEnabled
		}
		if patch.StocksRefreshSeconds != nil {
			updates["stocks_refresh_seconds"] = *patch.StocksRefreshSeconds
		}
		if patch.Stocks != nil {
			raw, err := json.Marshal(*patch.Stocks)
			if err != nil {
				return err
			}
			updates["stocks_json"] = string(raw)
		}
		if patch.InterestModel != nil {
			updates["interest_model"] = strings.TrimSpace(*patch.InterestModel)
		}
		if len(updates) > 0 {
			if err := tx.Model(&models.AppSettings{}).Where("id = ?", 1).Updates(updates).Error; err != nil {
				return err
			}
		}
		cfg, err = GetSettings(tx)
		return err
	})
	return cfg, err
}

func UpdateUserSettings(db *gorm.DB, userID uint, patch UserPatch) (models.UserSettings, error) {
	if patch.InterestThreshold != nil {
		v := *patch.InterestThreshold
		if math.IsNaN(v) || math.IsInf(v, 0) || v < 0 || v > 5 {
			return models.UserSettings{}, ErrInvalidSettings
		}
	}
	if patch.InterestPreferences != nil {
		if !utf8.ValidString(*patch.InterestPreferences) || utf8.RuneCountInString(*patch.InterestPreferences) > 2000 {
			return models.UserSettings{}, ErrInvalidSettings
		}
	}
	var cfg models.UserSettings
	err := db.Transaction(func(tx *gorm.DB) error {
		var err error
		cfg, err = GetUserSettings(tx, userID)
		if err != nil {
			return err
		}
		updates := map[string]any{}
		if patch.InterestThreshold != nil {
			updates["interest_threshold"] = *patch.InterestThreshold
		}
		if patch.TranslationDisplay != nil {
			updates["translation_display"] = *patch.TranslationDisplay
		}
		if patch.InterestPreferences != nil {
			text := strings.TrimSpace(*patch.InterestPreferences)
			if text == "" {
				var count int64
				if err := tx.Model(&models.Subscription{}).
					Where("user_id = ? AND interest_filter_enabled = ?", userID, true).
					Count(&count).Error; err != nil {
					return err
				}
				if count > 0 {
					return ErrPreferencesRequired
				}
			}
			if text != cfg.InterestPreferences {
				updates["interest_preferences"] = text
				updates["interest_revision"] = gorm.Expr("interest_revision + 1")
				// 偏好变化后旧评分立即失效，后台会按新策略重评。
				if err := tx.Model(&models.UserItemInterest{}).
					Where("user_id = ?", userID).
					Updates(map[string]any{"status": "", "score": nil, "policy": "", "error": ""}).Error; err != nil {
					return err
				}
			}
		}
		if len(updates) > 0 {
			if err := tx.Model(&models.UserSettings{}).Where("user_id = ?", userID).Updates(updates).Error; err != nil {
				return err
			}
		}
		cfg, err = GetUserSettings(tx, userID)
		return err
	})
	return cfg, err
}
