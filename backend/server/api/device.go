package api

import (
	"crypto/rand"
	"errors"
	"fmt"
	"log"
	"math/big"
	"net/http"
	"strings"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/database"
	"dibao/backend/server/interest"
	"dibao/backend/server/models"
	"dibao/backend/server/stocks"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

const pairingTTL = 10 * time.Minute

type deviceRegisterRequest struct {
	HardwareID      string `json:"hardware_id"`
	Model           string `json:"model"`
	FirmwareVersion string `json:"firmware_version"`
}

type deviceRegisterResponse struct {
	DeviceID       string    `json:"device_id"`
	DeviceToken    string    `json:"device_token"`
	PairingCode    string    `json:"pairing_code"`
	PairingExpires time.Time `json:"pairing_expires_at"`
	ServerTime     time.Time `json:"server_time"`
}

func (s *Server) deviceRegister(w http.ResponseWriter, r *http.Request) {
	if !s.Limiter.Allow("device-register:"+auth.ClientIP(r), 30, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "注册过于频繁")
		return
	}
	var req deviceRegisterRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	hardware := strings.TrimSpace(req.HardwareID)
	if len(hardware) < 8 || len(hardware) > 128 || strings.ContainsAny(hardware, " \t\r\n/\\") {
		writeError(w, http.StatusBadRequest, "invalid_hardware_id", "硬件标识不合法")
		return
	}
	model := strings.TrimSpace(req.Model)
	if len(model) > 64 {
		model = model[:64]
	}
	fw := strings.TrimSpace(req.FirmwareVersion)
	if len(fw) > 32 {
		fw = fw[:32]
	}

	rawToken, tokenHash, prefix, err := auth.RandomToken(32, "dbt_")
	if err != nil {
		internalError(w, err)
		return
	}
	code := newPairingCode()
	now := time.Now()
	expires := now.Add(pairingTTL)
	slug := newNFCSlug()

	var device models.Device
	err = s.DB.Transaction(func(tx *gorm.DB) error {
		err := tx.Clauses(clause.Locking{Strength: "UPDATE"}).Where("hardware_id = ?", hardware).First(&device).Error
		switch {
		case errors.Is(err, gorm.ErrRecordNotFound):
			device = models.Device{
				DeviceID: "db-" + randomKey(5), HardwareID: hardware, Model: model,
				FirmwareVersion: fw, TokenHash: tokenHash, TokenPrefix: prefix,
				PairingCode: code, PairingExpires: &expires, Status: "pending", NFCSlug: slug,
			}
			return tx.Create(&device).Error
		case err != nil:
			return err
		case device.Status == "active":
			return errAlreadyBound
		default:
			// 未绑定或已解绑的设备重新注册时轮换 token 与配对码。
			device.Model = model
			device.FirmwareVersion = fw
			device.TokenHash = tokenHash
			device.TokenPrefix = prefix
			device.PairingCode = code
			device.PairingExpires = &expires
			device.Status = "pending"
			device.UserID = nil
			device.BoundAt = nil
			device.CurrentItemID = nil
			if device.NFCSlug == "" {
				device.NFCSlug = slug
			}
			return tx.Save(&device).Error
		}
	})
	if errors.Is(err, errAlreadyBound) {
		writeError(w, http.StatusConflict, "already_bound", "设备已绑定，请先在用户平台解绑")
		return
	}
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, deviceRegisterResponse{
		DeviceID: device.DeviceID, DeviceToken: rawToken, PairingCode: device.PairingCode,
		PairingExpires: expires, ServerTime: now,
	})
}

var errAlreadyBound = errors.New("设备已绑定")

func newPairingCode() string {
	for i := 0; i < 10; i++ {
		n, err := rand.Int(rand.Reader, big.NewInt(1_000_000))
		if err == nil {
			return fmt.Sprintf("%06d", n.Int64())
		}
	}
	return "000000"
}

func newNFCSlug() string {
	const alphabet = "abcdefghijkmnpqrstuvwxyz23456789"
	buf := make([]byte, 16)
	for i := range buf {
		n, err := rand.Int(rand.Reader, big.NewInt(int64(len(alphabet))))
		if err != nil {
			buf[i] = alphabet[i%len(alphabet)]
			continue
		}
		buf[i] = alphabet[n.Int64()]
	}
	return string(buf)
}

var (
	errDeviceUnauthorized = errors.New("设备令牌无效")
	errDeviceUnbound      = errors.New("设备尚未绑定")
)

func (s *Server) authenticateDevice(r *http.Request, allowPending bool) (*models.Device, error) {
	token := bearerToken(r)
	if token == "" {
		return nil, errDeviceUnauthorized
	}
	var device models.Device
	if err := s.DB.Where("token_hash = ?", auth.TokenHash(token)).First(&device).Error; err != nil {
		return nil, errDeviceUnauthorized
	}
	if device.Status == "revoked" || device.Status == "" {
		return nil, errDeviceUnauthorized
	}
	if !allowPending && (device.Status != "active" || device.UserID == nil) {
		return nil, errDeviceUnbound
	}
	if device.UserID != nil {
		var user models.User
		if err := s.DB.Select("status").First(&user, *device.UserID).Error; err != nil || user.Status != "active" {
			return nil, errDeviceUnauthorized
		}
	}
	return &device, nil
}

func (s *Server) writeDeviceAuthError(w http.ResponseWriter, err error) {
	if errors.Is(err, errDeviceUnbound) {
		writeError(w, http.StatusForbidden, "device_unbound", "设备尚未绑定")
		return
	}
	writeError(w, http.StatusUnauthorized, "device_token_invalid", "设备令牌无效")
}

type deviceMeResponse struct {
	DeviceID        string `json:"device_id"`
	Name            string `json:"name"`
	Model           string `json:"model"`
	FirmwareVersion string `json:"firmware_version"`
	Bound           bool   `json:"bound"`
	UserName        string `json:"user_display_name"`
	NFCSlug         string `json:"nfc_slug"`
	NFCURL          string `json:"nfc_url"`
	ServerTime      string `json:"server_time"`
}

func (s *Server) deviceMe(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, true)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	now := time.Now()
	s.DB.Model(device).Update("last_seen", now)
	resp := deviceMeResponse{
		DeviceID: device.DeviceID, Name: device.Name, Model: device.Model,
		FirmwareVersion: device.FirmwareVersion, Bound: device.Status == "active",
		NFCSlug: device.NFCSlug, NFCURL: absoluteURL(r, "/n/"+device.NFCSlug),
		ServerTime: now.Format(time.RFC3339),
	}
	if device.UserID != nil {
		var user models.User
		if err := s.DB.First(&user, *device.UserID).Error; err == nil {
			resp.UserName = user.DisplayName
			if resp.Name == "" {
				resp.Name = user.DisplayName + " 的设备"
			}
		}
	}
	writeJSON(w, http.StatusOK, resp)
}

type pairingResponse struct {
	Status         string     `json:"status"`
	PairingCode    string     `json:"pairing_code,omitempty"`
	PairingExpires *time.Time `json:"pairing_expires_at,omitempty"`
	DeviceName     string     `json:"device_name,omitempty"`
	UserName       string     `json:"user_display_name,omitempty"`
}

func (s *Server) devicePairing(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, true)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	now := time.Now()
	s.DB.Model(device).Update("last_seen", now)
	if device.Status == "active" && device.UserID != nil {
		resp := pairingResponse{Status: "bound", DeviceName: device.Name}
		var user models.User
		if err := s.DB.First(&user, *device.UserID).Error; err == nil {
			resp.UserName = user.DisplayName
		}
		writeJSON(w, http.StatusOK, resp)
		return
	}
	if device.PairingExpires == nil || device.PairingExpires.Before(now) {
		writeJSON(w, http.StatusOK, pairingResponse{Status: "expired"})
		return
	}
	writeJSON(w, http.StatusOK, pairingResponse{
		Status: "pending", PairingCode: device.PairingCode, PairingExpires: device.PairingExpires,
	})
}

func (s *Server) devicePairingRefresh(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, true)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	if device.Status == "active" {
		writeJSON(w, http.StatusOK, pairingResponse{Status: "bound", DeviceName: device.Name})
		return
	}
	if !s.Limiter.Allow("pairing-refresh:"+device.DeviceID, 12, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "刷新配对码过于频繁")
		return
	}
	expires := time.Now().Add(pairingTTL)
	code := newPairingCode()
	if err := s.DB.Model(device).Updates(map[string]any{"pairing_code": code, "pairing_expires": expires}).Error; err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, pairingResponse{Status: "pending", PairingCode: code, PairingExpires: &expires})
}

type nextItemResponse struct {
	ItemID      uint           `json:"item_id"`
	Title       string         `json:"title"`
	ImageURL    string         `json:"image_url"`
	Source      string         `json:"source"`
	PublishedAt string         `json:"published_at"`
	AgeSec      int64          `json:"age_sec"`
	OpenCount   int            `json:"open_count"`
	Stocks      []stocks.Quote `json:"stocks,omitempty"`
}

const pickItemSelect = `
	SELECT items.* FROM items
	JOIN sources s ON s.id = items.source_id
	JOIN subscriptions sub ON sub.source_id = s.id AND sub.user_id = ? AND sub.enabled = ?
	LEFT JOIN user_item_interests ui ON ui.item_id = items.id AND ui.user_id = ?
	WHERE s.enabled = ?
	  AND COALESCE(items.published_at, items.created_at) <= ?
	  AND COALESCE(items.published_at, items.created_at) > ?
	  AND (sub.interest_filter_enabled = ? OR
	       (ui.status = ? AND ui.policy = ? AND ui.score >= ? AND ui.score <= 5))
	  AND NOT EXISTS (
	      SELECT 1 FROM device_item_views v
	      WHERE v.item_id = items.id AND v.device_id = ?
	  )
	ORDER BY COALESCE(items.published_at, items.created_at) DESC, items.id DESC
	LIMIT 1`

// pickHistorySelect 是全部看过的兜底：放宽时间并选择最久未展示的条目，
// 不能继续排除 device_item_views，否则设备轮播完一轮后会永久返回 204。
const pickHistorySelect = `
	SELECT items.* FROM items
	JOIN sources s ON s.id = items.source_id
	JOIN subscriptions sub ON sub.source_id = s.id AND sub.user_id = ? AND sub.enabled = ?
	JOIN device_item_views v ON v.item_id = items.id AND v.device_id = ?
	LEFT JOIN user_item_interests ui ON ui.item_id = items.id AND ui.user_id = ?
	WHERE s.enabled = ?
	  AND COALESCE(items.published_at, items.created_at) <= ?
	  AND COALESCE(items.published_at, items.created_at) > ?
	  AND (sub.interest_filter_enabled = ? OR
	       (ui.status = ? AND ui.policy = ? AND ui.score >= ? AND ui.score <= 5))
	ORDER BY v.last_shown_at ASC, items.id ASC
	LIMIT 1`

func (s *Server) pickItem(device *models.Device, userID uint, settings models.AppSettings, userSettings models.UserSettings, now time.Time, maxAge time.Duration) (*models.Item, error) {
	policy := interest.CurrentPolicy(userSettings, settings.InterestModel)
	lower := now.Add(-maxAge)
	var item models.Item
	err := s.DB.Raw(pickItemSelect,
		userID, true,
		userID,
		true,
		now, lower,
		false, "succeeded", policy, userSettings.InterestThreshold,
		device.DeviceID,
	).Scan(&item).Error
	if err != nil {
		return nil, err
	}
	if item.ID != 0 {
		return &item, nil
	}
	// 历史兜底只放宽时间，兴趣条件保持相同；此时必须允许已看过的条目。
	item = models.Item{}
	err = s.DB.Raw(pickHistorySelect,
		userID, true,
		device.DeviceID,
		userID,
		true,
		now, now.Add(-100*365*24*time.Hour),
		false, "succeeded", policy, userSettings.InterestThreshold,
	).Scan(&item).Error
	if err != nil {
		return nil, err
	}
	if item.ID == 0 {
		return nil, gorm.ErrRecordNotFound
	}
	return &item, nil
}

func (s *Server) deviceNext(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	now := time.Now()
	settings, err := database.GetSettings(s.DB)
	if err != nil {
		internalError(w, err)
		return
	}
	userSettings, err := database.GetUserSettings(s.DB, *device.UserID)
	if err != nil {
		internalError(w, err)
		return
	}
	var enabledSubs int64
	s.DB.Model(&models.Subscription{}).
		Joins("JOIN sources s ON s.id = subscriptions.source_id").
		Where("subscriptions.user_id = ? AND subscriptions.enabled = ? AND s.enabled = ?", *device.UserID, true, true).
		Count(&enabledSubs)
	maxAge := time.Duration(settings.MaxAgeHours) * time.Hour
	if maxAge <= 0 {
		maxAge = 72 * time.Hour
	}
	var item *models.Item
	if enabledSubs > 0 {
		item, err = s.pickItem(device, *device.UserID, settings, userSettings, now, maxAge)
	}
	if err == nil && (item == nil || item.ID == 0) {
		err = gorm.ErrRecordNotFound
	}
	if errors.Is(err, gorm.ErrRecordNotFound) {
		s.DB.Model(device).Updates(map[string]any{"last_seen": now})
		w.Header().Set("Retry-After", "30")
		w.WriteHeader(http.StatusNoContent)
		return
	}
	if err != nil {
		internalError(w, err)
		return
	}

	recordDeviceView(s.DB, device.DeviceID, item.ID, now)
	s.DB.Model(device).Updates(map[string]any{"last_seen": now, "current_item_id": item.ID})

	var source models.Source
	var sub models.Subscription
	if err := s.DB.First(&source, item.SourceID).Error; err != nil {
		internalError(w, err)
		return
	}
	s.DB.Where("user_id = ? AND source_id = ?", *device.UserID, item.SourceID).First(&sub)

	title := item.Title
	if settings.TranslationEnabled && userSettings.TranslationDisplay && item.TranslatedTitle != "" {
		title = item.TranslatedTitle
	}
	imagePath := coverURL(item, &sub, &source)
	if imagePath == "" {
		imagePath = "/image/cover/" + source.CoverKey + ".jpg"
	}
	name := sub.Alias
	if name == "" {
		name = source.Name
	}
	pub := item.CreatedAt
	if item.PublishedAt != nil {
		pub = *item.PublishedAt
	}
	if pub.After(now) {
		pub = now
	}
	var openCount int
	s.DB.Model(&models.ItemNfcOpen{}).Where("item_id = ? AND device_id = ?", item.ID, device.DeviceID).Pluck("open_count", &openCount)

	resp := nextItemResponse{
		ItemID: item.ID, Title: title, ImageURL: absoluteURL(r, imagePath), Source: name,
		PublishedAt: pub.Local().Format("2006-01-02 15:04"),
		AgeSec: int64(now.Sub(pub).Seconds()), OpenCount: openCount,
	}
	if s.Stocks != nil {
		size := queryInt(r, "size", stocks.DefaultWindow, 1, stocks.MaxWindow)
		resp.Stocks = s.Stocks.Window(device.DeviceID, size)
	}
	writeJSON(w, http.StatusOK, resp)
}

func recordDeviceView(db *gorm.DB, deviceID string, itemID uint, now time.Time) {
	err := db.Clauses(clause.OnConflict{
		Columns: []clause.Column{{Name: "device_id"}, {Name: "item_id"}},
		DoUpdates: clause.Assignments(map[string]any{
			"last_shown_at": now,
			"show_count":    gorm.Expr("show_count + 1"),
		}),
	}).Create(&models.DeviceItemView{
		DeviceID: deviceID, ItemID: itemID, LastShownAt: now, ShowCount: 1,
	}).Error
	if err != nil {
		log.Printf("[exposure] 记录展示失败 device=%s item=%d: %v", deviceID, itemID, err)
	}
}

type deviceRatingRequest struct {
	ItemID uint  `json:"item_id"`
	Rating uint8 `json:"rating"`
}

func (s *Server) deviceRating(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}
	var req deviceRatingRequest
	if !decodeJSON(w, r, &req) {
		return
	}
	if req.ItemID == 0 || req.Rating < 1 || req.Rating > 5 {
		writeError(w, http.StatusBadRequest, "invalid_rating", "评分必须为 1~5，条目 ID 不能为空")
		return
	}
	var count int64
	s.DB.Model(&models.Subscription{}).
		Joins("JOIN items ON items.source_id = subscriptions.source_id").
		Where("subscriptions.user_id = ? AND items.id = ?", *device.UserID, req.ItemID).
		Count(&count)
	if count == 0 {
		writeError(w, http.StatusNotFound, "item_not_found", "条目不存在")
		return
	}
	err = s.DB.Clauses(clause.OnConflict{
		Columns: []clause.Column{{Name: "item_id"}, {Name: "device_id"}},
		DoUpdates: clause.Assignments(map[string]any{
			"rating": req.Rating, "updated_at": time.Now(),
		}),
	}).Create(&models.ItemRating{
		ItemID: req.ItemID, DeviceID: device.DeviceID, Rating: req.Rating, CreatedAt: time.Now(),
	}).Error
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item_id": req.ItemID, "rating": req.Rating, "device_id": device.DeviceID})
}

func (s *Server) health(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"ok": true, "service": "dibao", "time": time.Now().UTC(),
	})
}

func (s *Server) nfcRedirect(w http.ResponseWriter, r *http.Request) {
	slug := strings.TrimSpace(r.PathValue("slug"))
	if slug == "" {
		http.NotFound(w, r)
		return
	}
	var device models.Device
	if err := s.DB.Where("nfc_slug = ? AND status = ?", slug, "active").First(&device).Error; err != nil || device.UserID == nil || device.CurrentItemID == nil {
		http.NotFound(w, r)
		return
	}
	var item models.Item
	if err := s.DB.First(&item, *device.CurrentItemID).Error; err != nil || item.URL == "" {
		http.NotFound(w, r)
		return
	}
	var count int64
	s.DB.Model(&models.Subscription{}).Where("user_id = ? AND source_id = ?", *device.UserID, item.SourceID).Count(&count)
	if count == 0 {
		http.NotFound(w, r)
		return
	}
	http.Redirect(w, r, item.URL, http.StatusFound)
	recordNFCOpen(s.DB, device.DeviceID, item.ID, time.Now())
}

func recordNFCOpen(db *gorm.DB, deviceID string, itemID uint, now time.Time) {
	err := db.Clauses(clause.OnConflict{
		Columns: []clause.Column{{Name: "item_id"}, {Name: "device_id"}},
		DoUpdates: clause.Assignments(map[string]any{
			"open_count":   gorm.Expr("open_count + 1"),
			"last_open_at": now,
		}),
	}).Create(&models.ItemNfcOpen{
		ItemID: itemID, DeviceID: deviceID, OpenCount: 1, FirstOpenAt: now, LastOpenAt: now,
	}).Error
	if err != nil {
		log.Printf("[nfc] 记录打开失败 device=%s item=%d: %v", deviceID, itemID, err)
	}
}
