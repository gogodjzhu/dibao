package api

// NFC 公开解析与 Universal Links 声明。碰屏语义是「打开屏幕此刻显示的
// 这一条」：只查设备绑定状态与 current_item_id，不查池子、评价与订阅
// 存在性——取消订阅后屏上当前条碰 NFC 不应 404。iOS App 通过
// Universal Links 接管 /n/{slug} 与 /pair；未装 App 时 /n/{slug} 仍
// 302 跳原文，作为落地兜底。

import (
	"encoding/json"
	"net/http"
	"strings"
	"time"

	"dibao/backend/server/models"
)

type nfcItemView struct {
	ID            uint       `json:"id"`
	Title         string     `json:"title"`
	OriginalTitle string     `json:"original_title"`
	Source        string     `json:"source"`
	URL           string     `json:"url"`
	Content       string     `json:"content"`
	ImageURL      string     `json:"image_url"`
	PublishedAt   *time.Time `json:"published_at"`
	ReadSeconds   int        `json:"read_seconds"`
}

type nfcResolveResponse struct {
	DeviceID   string     `json:"device_id"`
	DeviceName string     `json:"device_name"`
	Item       nfcItemView `json:"item"`
}

// resolveNFC: GET /api/nfc/{slug}，公开访问；返回设备当前条目完整信息。
func (s *Server) resolveNFC(w http.ResponseWriter, r *http.Request) {
	slug := strings.TrimSpace(r.PathValue("slug"))
	if slug == "" {
		http.NotFound(w, r)
		return
	}
	var device models.Device
	if err := s.DB.Where("nfc_slug = ? AND status = ?", slug, "active").First(&device).Error; err != nil ||
		device.UserID == nil || device.CurrentItemID == nil {
		writeError(w, http.StatusNotFound, "not_found", "设备不存在或没有正在展示的条目")
		return
	}
	var item models.Item
	if err := s.DB.First(&item, *device.CurrentItemID).Error; err != nil {
		writeError(w, http.StatusNotFound, "not_found", "条目不存在")
		return
	}
	var source models.Source
	if err := s.DB.First(&source, item.SourceID).Error; err != nil {
		internalError(w, err)
		return
	}

	imagePath := coverURL(&item, nil, &source)
	if imagePath == "" {
		imagePath = "/image/cover/" + source.CoverKey + ".jpg"
	}
	now := time.Now()
	resp := nfcResolveResponse{
		DeviceID:   device.DeviceID,
		DeviceName: device.Name,
		Item: nfcItemView{
			ID: item.ID, Title: item.Title, OriginalTitle: item.Title,
			Source: source.Name, URL: item.URL, Content: item.Content,
			ImageURL: absoluteURL(r, imagePath), PublishedAt: item.PublishedAt,
			ReadSeconds: readSecondsEstimate(item.Title),
		},
	}
	if device.Name == "" {
		resp.DeviceName = device.DeviceID
	}
	recordNFCOpen(s.DB, device.DeviceID, item.ID, now)
	writeJSON(w, http.StatusOK, resp)
}

// appleAppSiteAssociation: GET /.well-known/apple-app-site-association。
// 仅在配置了 ios.app_id（格式 TEAMID.bundle）时提供，覆盖 /n/* 与 /pair/*。
func (s *Server) appleAppSiteAssociation(w http.ResponseWriter, r *http.Request) {
	appID := strings.TrimSpace(s.Cfg.IOS.AppID)
	if appID == "" {
		http.NotFound(w, r)
		return
	}
	payload := map[string]any{
		"applinks": map[string]any{
			"details": []map[string]any{{
				"appIDs":     []string{appID},
				"components": []map[string]any{{"/": "/n/*"}, {"/": "/pair/*"}},
			}},
		},
		"webcredentials": map[string]any{"apps": []string{appID}},
	}
	body, err := json.Marshal(payload)
	if err != nil {
		internalError(w, err)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write(body)
}
