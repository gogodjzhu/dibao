package api

import (
	"net/http"
	"os"
	"path/filepath"
	"strings"

	"dibao/backend/server/cover"
	"dibao/backend/server/models"
)

// imageHandler 提供两类 capability URL：
//   /image/{image_key}.jpg       条目的处理后图片
//   /image/cover/{cover_key}.jpg 订阅或个人封面
//
// 随机 key 避免通过自增 ID 枚举其他租户的内容。
func (s *Server) imageHandler() http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		path := strings.TrimPrefix(r.URL.Path, "/image/")
		if strings.HasPrefix(path, "cover/") {
			s.serveCover(w, r, strings.TrimSuffix(strings.TrimPrefix(path, "cover/"), ".jpg"))
			return
		}
		key := strings.TrimSuffix(path, ".jpg")
		if key == "" || strings.ContainsAny(key, "/\\.") {
			http.NotFound(w, r)
			return
		}
		var item models.Item
		if err := s.DB.Select("id", "source_id", "image_path").Where("image_key = ?", key).First(&item).Error; err != nil {
			http.NotFound(w, r)
			return
		}
		if item.ImagePath != "" {
			if file, ok := resolveImagePath(s.ImageDir, item.ImagePath); ok {
				w.Header().Set("Content-Type", "image/jpeg")
				w.Header().Set("Cache-Control", "public, max-age=604800")
				http.ServeFile(w, r, file)
				return
			}
		}
		// 条目图片丢失时回退到共享源封面，保证设备仍有图可显示。
		var source models.Source
		if err := s.DB.Select("name", "cover_image_path").First(&source, item.SourceID).Error; err == nil {
			if file, ok := s.coverFile(&source, ""); ok {
				w.Header().Set("Content-Type", "image/jpeg")
				w.Header().Set("Cache-Control", "public, max-age=3600")
				http.ServeFile(w, r, file)
				return
			}
		}
		http.NotFound(w, r)
	})
}

func (s *Server) serveCover(w http.ResponseWriter, r *http.Request, key string) {
	if key == "" || strings.ContainsAny(key, "/\\.") {
		http.NotFound(w, r)
		return
	}
	var sub models.Subscription
	var source models.Source
	if err := s.DB.Where("cover_key = ?", key).First(&sub).Error; err == nil {
		if err := s.DB.First(&source, sub.SourceID).Error; err == nil {
			if file, ok := s.coverFile(&source, sub.CoverImagePath); ok {
				w.Header().Set("Content-Type", "image/jpeg")
				w.Header().Set("Cache-Control", "public, max-age=3600")
				http.ServeFile(w, r, file)
				return
			}
		}
	}
	if err := s.DB.Where("cover_key = ?", key).First(&source).Error; err == nil {
		if file, ok := s.coverFile(&source, ""); ok {
			w.Header().Set("Content-Type", "image/jpeg")
			w.Header().Set("Cache-Control", "public, max-age=3600")
			http.ServeFile(w, r, file)
			return
		}
	}
	http.NotFound(w, r)
}

func (s *Server) coverFile(source *models.Source, customPath string) (string, bool) {
	if customPath != "" {
		if file, ok := resolveImagePath(s.ImageDir, customPath); ok {
			return file, true
		}
	}
	if source.CoverImagePath != "" {
		if file, ok := resolveImagePath(s.ImageDir, source.CoverImagePath); ok {
			return file, true
		}
	}
	name := source.Name
	if name == "" {
		name = "RSS"
	}
	file, err := cover.EnsureGenerated(s.ImageDir, name)
	if err != nil {
		return "", false
	}
	return file, true
}

func resolveImagePath(imageDir, rel string) (string, bool) {
	if rel == "" {
		return "", false
	}
	clean := filepath.Clean(rel)
	if filepath.IsAbs(clean) {
		// 只允许图片目录内的绝对路径。
		root, err := filepath.Abs(imageDir)
		if err != nil || !strings.HasPrefix(clean, root+string(os.PathSeparator)) {
			return "", false
		}
		if info, err := os.Stat(clean); err == nil && !info.IsDir() {
			return clean, true
		}
		return "", false
	}
	file := filepath.Join(imageDir, clean)
	if info, err := os.Stat(file); err == nil && !info.IsDir() {
		return file, true
	}
	return "", false
}

