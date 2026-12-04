// Package interest 通过 OpenRouter Decisions 为每个用户独立评估标题兴趣。
// 共享条目只保存一份标题，评分按 (user_id, item_id) 隔离。
package interest

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"math"
	"sync"
	"time"

	"dibao/backend/server/config"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
	"gorm.io/gorm"
)

// Policy 不包含阈值，改阈值立即生效；偏好或模型变化会生成新策略。
func CurrentPolicy(settings models.UserSettings, model string) string {
	if model == "" {
		model = DefaultModel
	}
	input, _ := json.Marshal([]any{settings.InterestPreferences, model, RulesVersion, settings.InterestRevision})
	sum := sha256.Sum256(input)
	return hex.EncodeToString(sum[:])
}

type ScoreFunc func(context.Context, string, string) (Result, error)

// Status 不包含密钥、偏好原文或供应商原始请求。
type Status struct {
	Configured    bool       `json:"configured"`
	Model         string     `json:"model"`
	Paused        bool       `json:"paused"`
	LastSuccessAt *time.Time `json:"last_success_at"`
	LastError     string     `json:"last_error"`
	Pending       int64      `json:"pending"`
	Processing    int64      `json:"processing"`
	Succeeded     int64      `json:"succeeded"`
	Failed        int64      `json:"failed"`
}

type Service struct {
	db         *gorm.DB
	cfg        config.InterestConfig
	maxAge     time.Duration
	score      ScoreFunc
	configured bool
	wake       chan struct{}

	claimMu sync.Mutex
	mu      sync.Mutex
	paused  bool
	// pausedUntil 用于 429/503 的服务级冷却；与暂停不同，到期自动恢复。
	pausedUntil time.Time
	lastError   string
}

func NewService(db *gorm.DB, cfg config.InterestConfig, maxAge time.Duration, score ScoreFunc, configured bool) *Service {
	cfg = cfg.WithDefaults()
	return &Service{
		db: db, cfg: cfg, maxAge: maxAge, score: score,
		configured: configured && score != nil, wake: make(chan struct{}, cfg.Concurrency),
	}
}

func (s *Service) Model() string    { return s.cfg.Model }
func (s *Service) Configured() bool { return s.configured }

func (s *Service) Notify() {
	for i := 0; i < s.cfg.Concurrency; i++ {
		select {
		case s.wake <- struct{}{}:
		default:
			return
		}
	}
}

func (s *Service) Run(ctx context.Context) {
	var wg sync.WaitGroup
	for i := 0; i < s.cfg.Concurrency; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			ticker := time.NewTicker(15 * time.Second)
			defer ticker.Stop()
			for {
				select {
				case <-ctx.Done():
					return
				case <-s.wake:
					s.process(ctx)
				case <-ticker.C:
					s.process(ctx)
				}
			}
		}()
	}
	s.Notify()
	wg.Wait()
}

func (s *Service) available() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.configured && !s.paused && !time.Now().Before(s.pausedUntil)
}

func (s *Service) recordFailure(err error) {
	s.mu.Lock()
	s.lastError = err.Error()
	s.mu.Unlock()
}

func (s *Service) pause(message string) {
	s.mu.Lock()
	s.paused = true
	s.lastError = message
	s.mu.Unlock()
	log.Printf("[interest] 评分服务暂停: %s", message)
}

func (s *Service) cooldownUntil(t time.Time, message string) {
	s.mu.Lock()
	if t.After(s.pausedUntil) {
		s.pausedUntil = t
	}
	s.lastError = message
	s.mu.Unlock()
}

func (s *Service) clearPause() {
	s.mu.Lock()
	s.paused = false
	s.pausedUntil = time.Time{}
	s.lastError = ""
	s.mu.Unlock()
}

func (s *Service) candidateUsers(ctx context.Context) ([]uint, error) {
	var ids []uint
	err := s.db.WithContext(ctx).Table("subscriptions").
		Joins("JOIN sources s ON s.id = subscriptions.source_id AND s.enabled = ?", true).
		Joins("JOIN users u ON u.id = subscriptions.user_id AND u.status = ?", "active").
		Where("subscriptions.enabled = ? AND subscriptions.interest_filter_enabled = ?", true, true).
		Distinct("subscriptions.user_id").Pluck("subscriptions.user_id", &ids).Error
	return ids, err
}

// candidate 按用户当前策略挑选一条待评分条目。policy 不同视为旧结果，
// 即使分数已存在也要重新评分。
func (s *Service) candidate(ctx context.Context, userID uint, policy string, now time.Time) (*models.Item, error) {
	cutoff := now.Add(-s.maxAge)
	var item models.Item
	err := s.db.WithContext(ctx).Raw(`
		SELECT items.* FROM items
		JOIN subscriptions sub ON sub.source_id = items.source_id
		  AND sub.user_id = ? AND sub.interest_filter_enabled = ? AND sub.enabled = ?
		JOIN sources s ON s.id = items.source_id AND s.enabled = ?
		LEFT JOIN user_item_interests ui ON ui.item_id = items.id AND ui.user_id = ?
		WHERE items.title <> ''
		  AND COALESCE(items.published_at, items.created_at) <= ?
		  AND COALESCE(items.published_at, items.created_at) > ?
		  AND (ui.id IS NULL OR ui.policy <> ? OR ui.status IN ('', 'pending')
		       OR (ui.status = 'failed' AND (ui.retry_at IS NULL OR ui.retry_at <= ?))
		       OR (ui.status = 'processing' AND (ui.lease_until IS NULL OR ui.lease_until <= ?)))
		ORDER BY COALESCE(items.published_at, items.created_at) DESC, items.id DESC
		LIMIT 1`,
		userID, true, true, true, userID, now, cutoff, policy, now, now,
	).Scan(&item).Error
	if err != nil || item.ID == 0 {
		return nil, err
	}
	return &item, nil
}

// claim 在进程内串行领取，单 server 调度模型下足够；多实例部署需换成
// 数据库行锁或队列。
func (s *Service) claim(ctx context.Context, userID, itemID uint, policy string, now time.Time) (*models.UserItemInterest, bool, error) {
	s.claimMu.Lock()
	defer s.claimMu.Unlock()
	lease := now.Add(time.Duration(s.cfg.TimeoutSeconds+30) * time.Second).Truncate(time.Millisecond)
	var row models.UserItemInterest
	err := s.db.WithContext(ctx).Where("user_id = ? AND item_id = ?", userID, itemID).First(&row).Error
	switch {
	case errors.Is(err, gorm.ErrRecordNotFound):
		row = models.UserItemInterest{
			UserID: userID, ItemID: itemID, Status: "processing", Policy: policy,
			LeaseUntil: &lease, Attempts: 0,
		}
		if err := s.db.WithContext(ctx).Create(&row).Error; err != nil {
			return nil, false, err
		}
		return &row, true, nil
	case err != nil:
		return nil, false, err
	}
	// 已完成的当前策略结果不重复评分。
	if row.Status == "succeeded" && row.Policy == policy {
		return nil, false, nil
	}
	if row.Status == "processing" && row.LeaseUntil != nil && row.LeaseUntil.After(now) {
		return nil, false, nil
	}
	attempts := row.Attempts
	if row.Policy != policy {
		attempts = 0
	}
	updates := map[string]any{
		"status": "processing", "policy": policy, "attempts": attempts,
		"lease_until": lease, "retry_at": nil, "error": "",
	}
	if err := s.db.WithContext(ctx).Model(&row).Updates(updates).Error; err != nil {
		return nil, false, err
	}
	row.Status, row.Policy, row.Attempts, row.LeaseUntil = "processing", policy, attempts, &lease
	row.RetryAt, row.Error = nil, ""
	return &row, true, nil
}

func (s *Service) process(ctx context.Context) {
	for ctx.Err() == nil && s.available() {
		users, err := s.candidateUsers(ctx)
		if err != nil {
			s.recordFailure(errors.New("查询兴趣评分用户失败"))
			return
		}
		progressed := false
		for _, userID := range users {
			if ctx.Err() != nil || !s.available() {
				return
			}
			userSettings, err := database.GetUserSettings(s.db.WithContext(ctx), userID)
			if err != nil {
				continue
			}
			if userSettings.InterestPreferences == "" {
				continue
			}
			global, err := database.GetSettings(s.db.WithContext(ctx))
			if err != nil {
				continue
			}
			policy := CurrentPolicy(userSettings, global.InterestModel)
			now := time.Now()
			item, err := s.candidate(ctx, userID, policy, now)
			if err != nil || item == nil {
				continue
			}
			claim, ok, err := s.claim(ctx, userID, item.ID, policy, now)
			if err != nil || !ok || claim == nil {
				continue
			}
			progressed = true
			// 领取后再次确认订阅仍然开启过滤，避免竞态下为已关闭的源评分。
			var still int64
			s.db.WithContext(ctx).Model(&models.Subscription{}).
				Joins("JOIN sources s ON s.id = subscriptions.source_id AND s.enabled = ?", true).
				Where("subscriptions.user_id = ? AND subscriptions.source_id = ? AND subscriptions.enabled = ? AND subscriptions.interest_filter_enabled = ?", userID, item.SourceID, true, true).
				Count(&still)
			if still == 0 {
				s.release(ctx, *claim)
				continue
			}
			callCtx, cancel := context.WithTimeout(ctx, time.Duration(s.cfg.TimeoutSeconds)*time.Second)
			result, scoreErr := s.score(callCtx, item.Title, userSettings.InterestPreferences)
			cancel()
			if ctx.Err() != nil {
				return
			}
			if scoreErr == nil && (math.IsNaN(result.Score) || math.IsInf(result.Score, 0) || result.Score < 0 || result.Score > 5) {
				scoreErr = errors.New("Jev 返回的评分不合法")
			}
			if err := s.complete(ctx, *claim, result, scoreErr); err != nil {
				s.recordFailure(errors.New("保存兴趣评分失败"))
				return
			}
		}
		if !progressed {
			return
		}
	}
}

func (s *Service) release(ctx context.Context, row models.UserItemInterest) {
	s.db.WithContext(ctx).Model(&models.UserItemInterest{}).
		Where("id = ? AND status = ? AND lease_until = ?", row.ID, "processing", row.LeaseUntil).
		Updates(map[string]any{"status": "pending", "lease_until": nil})
}

func (s *Service) complete(ctx context.Context, row models.UserItemInterest, result Result, scoreErr error) error {
	now := time.Now()
	updates := map[string]any{"lease_until": nil}
	var apiErr *APIError
	if scoreErr == nil {
		updates["status"] = "succeeded"
		updates["score"] = result.Score
		updates["confidence"] = result.Confidence
		updates["probabilities"] = result.Probabilities
		updates["model"] = result.Model
		updates["scored_at"] = now
		updates["attempts"] = 0
		updates["retry_at"] = nil
		updates["error"] = ""
	} else {
		attempts := min(row.Attempts+1, 16)
		delay := min(time.Duration(1<<min(attempts-1, 7))*30*time.Second, time.Hour)
		message := "Jev 评分失败，将自动重试"
		if errors.As(scoreErr, &apiErr) {
			message = fmt.Sprintf("Jev 请求失败：HTTP %d", apiErr.StatusCode)
			if apiErr.RetryAfter > delay {
				delay = apiErr.RetryAfter
			}
		}
		retryAt := now.Add(delay)
		updates["status"] = "failed"
		updates["attempts"] = attempts
		updates["retry_at"] = retryAt
		updates["error"] = message
		if apiErr != nil {
			switch apiErr.StatusCode {
			case 401, 402, 403, 400, 404, 422:
				s.pause("Jev 账户、模型或参数需要修复，请检查管理端配置")
			case 429, 503:
				s.cooldownUntil(retryAt, message)
			}
		}
	}
	res := s.db.WithContext(ctx).Model(&models.UserItemInterest{}).
		Where("id = ? AND status = ? AND policy = ? AND lease_until = ?", row.ID, "processing", row.Policy, row.LeaseUntil).
		Updates(updates)
	if res.Error != nil {
		return res.Error
	}
	if res.RowsAffected == 0 {
		return nil
	}
	s.mu.Lock()
	if scoreErr == nil && s.lastError != "" && time.Now().After(s.pausedUntil) {
		s.lastError = ""
	}
	s.mu.Unlock()
	return nil
}

// StatusForUser 统计用户开启兴趣过滤的订阅源在保留期内的条目。
func (s *Service) StatusForUser(userID uint) (Status, error) {
	global, err := database.GetSettings(s.db)
	if err != nil {
		return Status{}, err
	}
	userSettings, err := database.GetUserSettings(s.db, userID)
	if err != nil {
		return Status{}, err
	}
	policy := CurrentPolicy(userSettings, global.InterestModel)
	status := s.baseStatus(global.InterestModel)
	now := time.Now()
	cutoff := now.Add(-s.maxAge)
	total := s.db.Table("items").
		Joins("JOIN subscriptions sub ON sub.source_id = items.source_id AND sub.user_id = ? AND sub.interest_filter_enabled = ? AND sub.enabled = ?", userID, true, true).
		Joins("JOIN sources s ON s.id = items.source_id AND s.enabled = ?", true).
		Where("items.title <> '' AND COALESCE(items.published_at, items.created_at) <= ? AND COALESCE(items.published_at, items.created_at) > ?", now, cutoff).
		Distinct("items.id").Count(&status.Pending)
	if total.Error != nil {
		return Status{}, total.Error
	}
	var processing, succeeded, failed int64
	s.db.Table("user_item_interests ui").
		Joins("JOIN items ON items.id = ui.item_id").
		Joins("JOIN subscriptions sub ON sub.source_id = items.source_id AND sub.user_id = ui.user_id AND sub.user_id = ? AND sub.interest_filter_enabled = ? AND sub.enabled = ?", userID, true, true).
		Joins("JOIN sources s ON s.id = items.source_id AND s.enabled = ?", true).
		Where("items.title <> '' AND COALESCE(items.published_at, items.created_at) <= ? AND COALESCE(items.published_at, items.created_at) > ?", now, cutoff).
		Select("COALESCE(SUM(CASE WHEN ui.status = 'processing' AND (ui.lease_until IS NULL OR ui.lease_until > ?) THEN 1 ELSE 0 END),0) AS processing, COALESCE(SUM(CASE WHEN ui.status = 'succeeded' AND ui.policy = ? THEN 1 ELSE 0 END),0) AS succeeded, COALESCE(SUM(CASE WHEN ui.status = 'failed' THEN 1 ELSE 0 END),0) AS failed", now, policy).
		Row().Scan(&processing, &succeeded, &failed)
	status.Processing, status.Succeeded, status.Failed = processing, succeeded, failed
	status.Pending -= processing + succeeded + failed
	if status.Pending < 0 {
		status.Pending = 0
	}
	var latest models.UserItemInterest
	s.db.Select("scored_at").Where("user_id = ? AND status = ? AND scored_at IS NOT NULL", userID, "succeeded").Order("scored_at DESC").Limit(1).Find(&latest)
	status.LastSuccessAt = latest.ScoredAt
	if status.LastError == "" {
		var failedRow models.UserItemInterest
		s.db.Select("error").Where("user_id = ? AND status = ? AND COALESCE(error, '') <> ''", userID, "failed").Order("updated_at DESC").Limit(1).Find(&failedRow)
		status.LastError = failedRow.Error
	}
	return status, nil
}

// StatusAll 汇总所有用户的兴趣评分队列，供管理端运维观察。
// 计数单位是 (用户, 条目) 任务，而不是去重后的条目数。
func (s *Service) StatusAll() (Status, error) {
	global, err := database.GetSettings(s.db)
	if err != nil {
		return Status{}, err
	}
	status := s.baseStatus(global.InterestModel)
	now := time.Now()
	cutoff := now.Add(-s.maxAge)
	total := s.db.Table("items").
		Joins("JOIN subscriptions sub ON sub.source_id = items.source_id AND sub.interest_filter_enabled = ? AND sub.enabled = ?", true, true).
		Joins("JOIN sources s ON s.id = items.source_id AND s.enabled = ?", true).
		Joins("JOIN users u ON u.id = sub.user_id AND u.status = ?", "active").
		Where("items.title <> '' AND COALESCE(items.published_at, items.created_at) <= ? AND COALESCE(items.published_at, items.created_at) > ?", now, cutoff).
		Count(&status.Pending)
	if total.Error != nil {
		return Status{}, total.Error
	}
	var processing, succeeded, failed int64
	s.db.Table("user_item_interests ui").
		Joins("JOIN items ON items.id = ui.item_id").
		Joins("JOIN subscriptions sub ON sub.source_id = items.source_id AND sub.user_id = ui.user_id AND sub.interest_filter_enabled = ? AND sub.enabled = ?", true, true).
		Joins("JOIN sources s ON s.id = items.source_id AND s.enabled = ?", true).
		Joins("JOIN users u ON u.id = ui.user_id AND u.status = ?", "active").
		Where("items.title <> '' AND COALESCE(items.published_at, items.created_at) <= ? AND COALESCE(items.published_at, items.created_at) > ?", now, cutoff).
		Select("COALESCE(SUM(CASE WHEN ui.status = 'processing' AND (ui.lease_until IS NULL OR ui.lease_until > ?) THEN 1 ELSE 0 END),0) AS processing, COALESCE(SUM(CASE WHEN ui.status = 'succeeded' THEN 1 ELSE 0 END),0) AS succeeded, COALESCE(SUM(CASE WHEN ui.status = 'failed' THEN 1 ELSE 0 END),0) AS failed", now).
		Row().Scan(&processing, &succeeded, &failed)
	status.Processing, status.Succeeded, status.Failed = processing, succeeded, failed
	status.Pending -= processing + succeeded + failed
	if status.Pending < 0 {
		status.Pending = 0
	}
	var latest models.UserItemInterest
	s.db.Select("scored_at").Where("status = ? AND scored_at IS NOT NULL", "succeeded").Order("scored_at DESC").Limit(1).Find(&latest)
	status.LastSuccessAt = latest.ScoredAt
	if status.LastError == "" {
		var failedRow models.UserItemInterest
		s.db.Select("error").Where("status = ? AND COALESCE(error, '') <> ''", "failed").Order("updated_at DESC").Limit(1).Find(&failedRow)
		status.LastError = failedRow.Error
	}
	return status, nil
}

func (s *Service) baseStatus(model string) Status {
	status := Status{Configured: s.Configured(), Model: model}
	s.mu.Lock()
	status.Paused = s.paused || time.Now().Before(s.pausedUntil)
	status.LastError = s.lastError
	s.mu.Unlock()
	return status
}

func (s *Service) Retry(userID uint) error {
	s.clearPause()
	return s.db.Model(&models.UserItemInterest{}).
		Where("user_id = ? AND status = ?", userID, "failed").
		Updates(map[string]any{"status": "pending", "retry_at": nil}).Error
}

func (s *Service) Rescore(userID uint) error {
	err := s.db.Transaction(func(tx *gorm.DB) error {
		if err := tx.Model(&models.UserSettings{}).Where("user_id = ?", userID).
			Update("interest_revision", gorm.Expr("interest_revision + 1")).Error; err != nil {
			return err
		}
		return tx.Model(&models.UserItemInterest{}).Where("user_id = ?", userID).
			Updates(map[string]any{"status": "", "score": nil, "policy": "", "error": "", "retry_at": nil}).Error
	})
	if err == nil {
		s.Notify()
	}
	return err
}

func (s *Service) RetryAll() error {
	s.clearPause()
	return s.db.Model(&models.UserItemInterest{}).Where("status = ?", "failed").
		Updates(map[string]any{"status": "pending", "retry_at": nil}).Error
}

func (s *Service) RescoreAll() error {
	users, err := s.candidateUsers(context.Background())
	if err != nil {
		return err
	}
	for _, userID := range users {
		if err := s.Rescore(userID); err != nil {
			return err
		}
	}
	return nil
}
