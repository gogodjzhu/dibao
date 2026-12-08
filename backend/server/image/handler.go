package image

import (
	"errors"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"dibao/backend/server/cover"
	"dibao/backend/server/database"
	"dibao/backend/server/models"
)

const (
	itemImageMaxAge = 604800 // 条目图片按内容哈希落盘，可以长缓存
	coverMaxAge     = 3600   // 封面可能被管理页替换，用较短缓存
)

type Handler struct {
	imageDir string
}

func New(imageDir string) *Handler {
	return &Handler{imageDir: imageDir}
}

// ServeHTTP 返回条目的图片。条目自身没有图片（或文件已丢失）时，
// 依次回退到订阅源自定义封面、按订阅源名称生成的封面，保证永远有图可显示。
func (h *Handler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	ref, err := parseImageRef(r.URL.Path)
	if err != nil {
		http.Error(w, "Invalid image reference", http.StatusBadRequest)
		return
	}

	db := database.GetDB()
	var item models.Item
	var queryErr error
	if ref.id != 0 {
		queryErr = db.Select("id", "source_id", "image_path").First(&item, ref.id).Error
	} else {
		queryErr = db.Select("id", "source_id", "image_path").
			Where("image_key = ?", ref.key).First(&item).Error
	}
	if queryErr != nil {
		http.NotFound(w, r)
		return
	}

	if path, ok := h.resolve(item.ImagePath); ok {
		h.serveFile(w, r, path, itemImageMaxAge)
		return
	}

	if path, ok := h.feedCover(item.SourceID); ok {
		h.serveFile(w, r, path, coverMaxAge)
		return
	}

	http.Error(w, "Image unavailable", http.StatusInternalServerError)
}

// FeedHandler 返回订阅源当前封面，供管理页预览。
// 复用 Handler 的路径解析与文件服务逻辑。
type FeedHandler struct {
	*Handler
}

func NewFeed(imageDir string) *FeedHandler {
	return &FeedHandler{Handler: New(imageDir)}
}

func (h *FeedHandler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	id, err := parseImageID(r.URL.Path)
	if err != nil {
		http.Error(w, "Invalid feed ID", http.StatusBadRequest)
		return
	}

	var feed models.Feed
	if err := database.GetDB().Select("id", "name", "cover_image_path").First(&feed, id).Error; err != nil {
		http.NotFound(w, r)
		return
	}

	path, ok := h.coverPath(&feed)
	if !ok {
		http.Error(w, "Image unavailable", http.StatusInternalServerError)
		return
	}
	h.serveFile(w, r, path, coverMaxAge)
}

// CoverKeyHandler 解析 /image/cover/<cover_key>.jpg。
// 订阅自定义封面优先，其次源封面，最后按源名称生成兜底封面。
type CoverKeyHandler struct {
	*Handler
}

func NewCover(imageDir string) *CoverKeyHandler {
	return &CoverKeyHandler{Handler: New(imageDir)}
}

func (h *CoverKeyHandler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	key, err := parseCoverKey(r.URL.Path)
	if err != nil {
		http.NotFound(w, r)
		return
	}

	db := database.GetDB()
	var sub models.Subscription
	if err := db.Select("id", "source_id", "cover_image_path").
		Where("cover_key = ?", key).First(&sub).Error; err == nil {
		if path, ok := h.resolve(sub.CoverImagePath); ok {
			h.serveFile(w, r, path, coverMaxAge)
			return
		}
		var source models.Source
		if err := db.Select("id", "name", "cover_image_path").First(&source, sub.SourceID).Error; err == nil {
			if path, ok := h.coverPath(&source); ok {
				h.serveFile(w, r, path, coverMaxAge)
				return
			}
		}
	}

	var source models.Source
	if err := db.Select("id", "name", "cover_image_path").
		Where("cover_key = ?", key).First(&source).Error; err == nil {
		if path, ok := h.coverPath(&source); ok {
			h.serveFile(w, r, path, coverMaxAge)
			return
		}
	}

	if path, ok := h.generatedCover("RSS"); ok {
		h.serveFile(w, r, path, coverMaxAge)
		return
	}
	http.NotFound(w, r)
}

func (h *Handler) feedCover(feedID uint) (string, bool) {	var feed models.Feed
	if err := database.GetDB().Select("id", "name", "cover_image_path").First(&feed, feedID).Error; err != nil {
		// 数据不一致时仍给一张通用封面，不让设备缺图
		return h.generatedCover("RSS")
	}
	return h.coverPath(&feed)
}

func (h *Handler) coverPath(feed *models.Feed) (string, bool) {
	if path, ok := h.resolve(feed.CoverImagePath); ok {
		return path, true
	}
	return h.generatedCover(feed.Name)
}

func (h *Handler) generatedCover(name string) (string, bool) {
	path, err := cover.EnsureGenerated(h.imageDir, name)
	if err != nil {
		log.Printf("[image] 生成封面失败 feed=%q: %v", name, err)
		return "", false
	}
	return path, true
}

func (h *Handler) serveFile(w http.ResponseWriter, r *http.Request, path string, maxAge int) {
	w.Header().Set("Content-Type", "image/jpeg")
	w.Header().Set("Cache-Control", "public, max-age="+strconv.Itoa(maxAge))
	http.ServeFile(w, r, path)
}

func Mount(mux *http.ServeMux, imageDir string) {
	mux.Handle("/image/feed/", NewFeed(imageDir))
	mux.Handle("/image/cover/", NewCover(imageDir))
	mux.Handle("/image/", New(imageDir))
}

type imageRef struct {
	id  uint64
	key string
}

var errInvalidImageRef = errors.New("invalid image reference")

// parseImageRef 兼容 /image/123.jpg（历史数字 ID）和
// /image/<32 位十六进制 image_key>.jpg（capability URL）。
func parseImageRef(urlPath string) (imageRef, error) {
	raw := strings.TrimSuffix(filepath.Base(urlPath), filepath.Ext(urlPath))
	if id, err := strconv.ParseUint(raw, 10, 64); err == nil {
		return imageRef{id: id}, nil
	}
	key, err := normalizeCapabilityKey(raw)
	if err != nil {
		return imageRef{}, err
	}
	return imageRef{key: key}, nil
}

func parseCoverKey(urlPath string) (string, error) {
	raw := strings.TrimSuffix(filepath.Base(urlPath), filepath.Ext(urlPath))
	return normalizeCapabilityKey(raw)
}

func normalizeCapabilityKey(raw string) (string, error) {
	if len(raw) < 8 || len(raw) > 64 {
		return "", errInvalidImageRef
	}
	for _, c := range raw {
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
			return "", errInvalidImageRef
		}
	}
	return strings.ToLower(raw), nil
}

// parseImageID 从 /image/123.jpg 或 /image/feed/12.jpg 中取出数字 ID。
func parseImageID(urlPath string) (uint64, error) {
	base := filepath.Base(urlPath)
	idStr := strings.TrimSuffix(base, filepath.Ext(base))
	return strconv.ParseUint(idStr, 10, 64)
}

// resolve 把 image_path 解析成可读的实际文件。新条目存相对 imageDir 的
// "<日期>/<哈希>.jpg"；老条目可能是绝对路径，或带 "data/images/" 前缀的
// 历史写法，逐一尝试后再放弃。
func (h *Handler) resolve(imagePath string) (string, bool) {
	if imagePath == "" {
		return "", false
	}
	candidates := []string{}
	if filepath.IsAbs(imagePath) {
		candidates = append(candidates, imagePath)
	} else {
		candidates = append(candidates, filepath.Join(h.imageDir, imagePath))
		// 兼容 "data/images/20261030/x.jpg" 这类带目录前缀的旧路径
		legacy := filepath.Join(h.imageDir, filepath.Base(filepath.Dir(imagePath)), filepath.Base(imagePath))
		candidates = append(candidates, legacy)
	}
	for _, p := range candidates {
		if info, err := os.Stat(p); err == nil && !info.IsDir() {
			return p, true
		}
	}
	return "", false
}
