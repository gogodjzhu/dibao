package api

// 今日邸报（定版）：按日惰性生成。当天首次打开 App 时从账号候选池取
// Top N 物化为快照；排序规则写死——有兴趣分的按分数降序在前，无分的
// （关闭过滤的源）按发布时间降序补位。加刊按同一规则取未入刊条目。
// 定版只约束 App 刷卡，桌面屏继续按自己的节奏轮播，两套进度互不影响。

import (
	"errors"
	"net/http"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/database"
	"dibao/backend/server/interest"
	"dibao/backend/server/models"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

var errEditionPoolExhausted = errors.New("候选池已取完，没有可入刊的条目")

// editionCandidateSelect 与 next 的候选池条件保持一致（启用订阅 ∩ 兴趣
// 条件 ∩ 时间窗），只是排序与排除规则不同：排除当日已入刊条目，按
// 「有分在前分数降序 → 无分按发布时间降序」取批。
const editionCandidateSelect = `
	SELECT items.id, items.title, items.translated_title, items.url, items.content,
	       items.image_key, items.source_id, items.published_at, items.created_at,
	       ui.score AS interest_score
	FROM items
	JOIN sources s ON s.id = items.source_id
	JOIN subscriptions sub ON sub.source_id = s.id AND sub.user_id = ? AND sub.enabled = ?
	LEFT JOIN user_item_interests ui ON ui.item_id = items.id AND ui.user_id = ?
	WHERE s.enabled = ?
	  AND COALESCE(items.published_at, items.created_at) <= ?
	  AND COALESCE(items.published_at, items.created_at) > ?
	  AND (sub.interest_filter_enabled = ? OR
	       (ui.status = ? AND ui.policy = ? AND ui.score >= ? AND ui.score <= 5))
	  AND NOT EXISTS (
	      SELECT 1 FROM edition_items ei
	      JOIN editions e ON e.id = ei.edition_id
	      WHERE e.user_id = ? AND e.day = ? AND ei.item_id = items.id
	  )
	ORDER BY (ui.id IS NULL) ASC, ui.score DESC,
	         COALESCE(items.published_at, items.created_at) DESC, items.id DESC
	LIMIT ?`

type editionCandidateRow struct {
	ID              uint
	Title           string
	TranslatedTitle string
	URL             string
	Content         string
	ImageKey        string
	SourceID        uint
	PublishedAt     *time.Time
	CreatedAt       time.Time
	InterestScore   *float64 `gorm:"column:interest_score"`
}

func (s *Server) editionCandidates(user *models.User, day string, settings models.AppSettings, userSettings models.UserSettings, limit int) ([]editionCandidateRow, error) {
	policy := interest.CurrentPolicy(userSettings, settings.InterestModel)
	maxAge := time.Duration(settings.MaxAgeHours) * time.Hour
	if maxAge <= 0 {
		maxAge = 72 * time.Hour
	}
	now := time.Now()
	var rows []editionCandidateRow
	err := s.DB.Raw(editionCandidateSelect,
		user.ID, true,
		user.ID,
		true,
		now, now.Add(-maxAge),
		false, "succeeded", policy, userSettings.InterestThreshold,
		user.ID, day,
		limit,
	).Scan(&rows).Error
	return rows, err
}

// generateEdition 物化一批定版：写 editions + edition_items，
// 分数取定版时刻快照。并发竞争由唯一键兜底，命中冲突时回读已有批次。
func (s *Server) generateEdition(user *models.User, day string, settings models.AppSettings, userSettings models.UserSettings) (*models.Edition, error) {
	rows, err := s.editionCandidates(user, day, settings, userSettings, userSettings.EditionSize)
	if err != nil {
		return nil, err
	}
	if len(rows) == 0 {
		return nil, errEditionPoolExhausted
	}
	var batch int
	s.DB.Model(&models.Edition{}).Where("user_id = ? AND day = ?", user.ID, day).
		Select("COALESCE(MAX(batch), 0)").Scan(&batch)
	now := time.Now()
	edition := models.Edition{UserID: user.ID, Day: day, Batch: batch + 1, Size: len(rows), CreatedAt: now}
	err = s.DB.Transaction(func(tx *gorm.DB) error {
		if err := tx.Clauses(clause.OnConflict{DoNothing: true}).Create(&edition).Error; err != nil {
			return err
		}
		if edition.ID == 0 {
			return errEditionConcurrent
		}
		items := make([]models.EditionItem, len(rows))
		for i, row := range rows {
			items[i] = models.EditionItem{
				EditionID: edition.ID, ItemID: row.ID, Rank: i + 1,
				Score: row.InterestScore, CreatedAt: now,
			}
		}
		return tx.Create(&items).Error
	})
	if errors.Is(err, errEditionConcurrent) {
		var existing models.Edition
		if findErr := s.DB.Where("user_id = ? AND day = ? AND batch = ?", user.ID, day, batch+1).
			Limit(1).Find(&existing).Error; findErr == nil && existing.ID != 0 {
			return &existing, nil
		}
		return nil, err
	}
	if err != nil {
		return nil, err
	}
	return &edition, nil
}

var errEditionConcurrent = errors.New("定版批次已被并发请求创建")

/* ---------- 视图 ---------- */

type editionItemView struct {
	ItemID        uint       `json:"item_id"`
	Rank          int        `json:"rank"`
	Title         string     `json:"title"`
	OriginalTitle string     `json:"original_title"`
	Source        string     `json:"source"`
	URL           string     `json:"url"`
	Content       string     `json:"content"`
	ImageURL      string     `json:"image_url"`
	PublishedAt   *time.Time `json:"published_at"`
	InterestScore *float64   `json:"interest_score"`
	Reaction      string     `json:"reaction,omitempty"`
	ReadSeconds   int        `json:"read_seconds"`
}

type editionBatchView struct {
	Batch     int               `json:"batch"`
	Size      int               `json:"size"`
	CreatedAt time.Time         `json:"created_at"`
	Items     []editionItemView `json:"items"`
}

type editionResponse struct {
	Day         string             `json:"day"`
	EditionSize int                `json:"edition_size"`
	Batches     []editionBatchView `json:"batches"`
	Total       int                `json:"total"`
	Processed   int                `json:"processed"`
	Remaining   int                `json:"remaining"`
	GeneratedAt *time.Time         `json:"generated_at"`
}

const editionItemsSelect = `
	SELECT ei.rank, ei.score AS snapshot_score, items.id, items.title, items.translated_title,
	       items.url, items.content, items.image_key, items.source_id,
	       items.published_at, items.created_at,
	       s.name AS source_name, COALESCE(sub.alias, '') AS alias, s.cover_key AS source_cover_key
	FROM edition_items ei
	JOIN editions e ON e.id = ei.edition_id
	JOIN items ON items.id = ei.item_id
	JOIN sources s ON s.id = items.source_id
	LEFT JOIN subscriptions sub ON sub.source_id = items.source_id AND sub.user_id = ?
	WHERE e.user_id = ? AND e.day = ?
	ORDER BY e.batch ASC, ei.rank ASC`

type editionItemRow struct {
	Rank            int
	SnapshotScore   *float64 `gorm:"column:snapshot_score"`
	ID              uint
	Title           string
	TranslatedTitle string
	URL             string
	Content         string
	ImageKey        string
	SourceID        uint
	PublishedAt     *time.Time
	CreatedAt       time.Time
	SourceName      string `gorm:"column:source_name"`
	Alias           string
	SourceCoverKey  string `gorm:"column:source_cover_key"`
}

func (s *Server) buildEditionResponse(r *http.Request, user *models.User, day string) (editionResponse, error) {
	settings, err := database.GetSettings(s.DB)
	if err != nil {
		return editionResponse{}, err
	}
	userSettings, err := database.GetUserSettings(s.DB, user.ID)
	if err != nil {
		return editionResponse{}, err
	}

	var editions []models.Edition
	if err := s.DB.Where("user_id = ? AND day = ?", user.ID, day).Order("batch ASC").Find(&editions).Error; err != nil {
		return editionResponse{}, err
	}
	resp := editionResponse{Day: day, EditionSize: userSettings.EditionSize, Batches: []editionBatchView{}}
	if len(editions) == 0 {
		return resp, nil
	}
	resp.GeneratedAt = &editions[0].CreatedAt

	var rows []editionItemRow
	if err := s.DB.Raw(editionItemsSelect, user.ID, user.ID, day).Scan(&rows).Error; err != nil {
		return editionResponse{}, err
	}

	// 一次性载入这些条目的评价，避免逐条查询。
	itemIDs := make([]uint, 0, len(rows))
	for _, row := range rows {
		itemIDs = append(itemIDs, row.ID)
	}
	reactions := map[uint]string{}
	if len(itemIDs) > 0 {
		var reactionRows []models.ItemReaction
		if err := s.DB.Where("user_id = ? AND item_id IN ?", user.ID, itemIDs).Find(&reactionRows).Error; err != nil {
			return editionResponse{}, err
		}
		for _, reaction := range reactionRows {
			reactions[reaction.ItemID] = reaction.Value
		}
	}

	// 快照分数优先生效；条目未变化时两者一致，重评后仍以定版时刻为准。
	scores := map[uint]*float64{}
	for _, row := range rows {
		if row.SnapshotScore != nil {
			scores[row.ID] = row.SnapshotScore
		}
	}

	for _, edition := range editions {
		resp.Batches = append(resp.Batches, editionBatchView{
			Batch: edition.Batch, Size: edition.Size, CreatedAt: edition.CreatedAt, Items: []editionItemView{},
		})
	}
	for _, row := range rows {
		imagePath := ""
		if row.ImageKey != "" {
			imagePath = "/image/" + row.ImageKey + ".jpg"
		} else if row.SourceCoverKey != "" {
			imagePath = "/image/cover/" + row.SourceCoverKey + ".jpg"
		}
		name := row.Alias
		if name == "" {
			name = row.SourceName
		}
		view := editionItemView{
			ItemID: row.ID, Rank: row.Rank,
			Title: displayTitle(settings, userSettings, &models.Item{
				Title: row.Title, TranslatedTitle: row.TranslatedTitle,
			}),
			OriginalTitle: row.Title, Source: name, URL: row.URL, Content: row.Content,
			ImageURL: absoluteURL(r, imagePath), PublishedAt: row.PublishedAt,
			InterestScore: scores[row.ID], ReadSeconds: readSecondsEstimate(row.Title),
			Reaction: reactions[row.ID],
		}
		// 行按批次升序、批次内按 rank 升序返回，依次填入最近一个未满的批次。
		appended := false
		for i := len(resp.Batches) - 1; i >= 0; i-- {
			if len(resp.Batches[i].Items) < resp.Batches[i].Size {
				resp.Batches[i].Items = append(resp.Batches[i].Items, view)
				appended = true
				break
			}
		}
		if !appended {
			resp.Batches = append(resp.Batches, editionBatchView{
				Batch: len(resp.Batches) + 1, Size: 1, CreatedAt: time.Now(), Items: []editionItemView{view},
			})
		}
		resp.Total++
		if view.Reaction != "" {
			resp.Processed++
		}
	}
	resp.Remaining = resp.Total - resp.Processed
	return resp, nil
}

// getEditionToday 惰性定版：当天首次访问时生成正刊，返回全部批次与进度。
func (s *Server) getEditionToday(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	day := time.Now().Format("2006-01-02")

	var count int64
	s.DB.Model(&models.Edition{}).Where("user_id = ? AND day = ?", user.ID, day).Count(&count)
	if count == 0 {
		settings, err := database.GetSettings(s.DB)
		if err != nil {
			internalError(w, err)
			return
		}
		userSettings, err := database.GetUserSettings(s.DB, user.ID)
		if err != nil {
			internalError(w, err)
			return
		}
		// 无候选（含无订阅）时返回空态，不落库、不做兜底推荐。
		if _, err := s.generateEdition(user, day, settings, userSettings); err != nil && !errors.Is(err, errEditionPoolExhausted) {
			internalError(w, err)
			return
		}
	}
	resp, err := s.buildEditionResponse(r, user, day)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

// postEditionExtra 加刊一版：排除当日已入刊条目，按同一排序规则取下一批。
func (s *Server) postEditionExtra(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	day := time.Now().Format("2006-01-02")

	var count int64
	s.DB.Model(&models.Edition{}).Where("user_id = ? AND day = ?", user.ID, day).Count(&count)
	if count == 0 {
		writeError(w, http.StatusConflict, "edition_not_generated", "今日邸报尚未生成，请先打开今日邸报")
		return
	}
	settings, err := database.GetSettings(s.DB)
	if err != nil {
		internalError(w, err)
		return
	}
	userSettings, err := database.GetUserSettings(s.DB, user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	if _, err := s.generateEdition(user, day, settings, userSettings); err != nil {
		if errors.Is(err, errEditionPoolExhausted) {
			writeError(w, http.StatusConflict, "pool_exhausted", "候选池已取完，没有更多条目可以加刊")
			return
		}
		internalError(w, err)
		return
	}
	resp, err := s.buildEditionResponse(r, user, day)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, resp)
}
