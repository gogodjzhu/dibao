package api

import (
	"net/http"
	"strings"

	"dibao/backend/server/auth"
	"dibao/backend/server/collector"
	"dibao/backend/server/config"
	"dibao/backend/server/interest"
	"dibao/backend/server/stocks"
	"dibao/backend/server/translate"
	"dibao/backend/server/watchlist"
	"gorm.io/gorm"
)

// Server 汇总 HTTP 处理器依赖。采集代理、兴趣评分和翻译都是后台服务，
// API 只做鉴权、租户范围校验和持久化编排。
type Server struct {
	DB        *gorm.DB
	Cfg       *config.Config
	Auth      *auth.Manager
	Collector *collector.Service
	Interest  *interest.Service
	Translate *translate.Service
	Stocks    *stocks.Service
	Watchlist *watchlist.Service
	ImageDir  string
	Limiter   *auth.Limiter
}

func NewServer(db *gorm.DB, cfg *config.Config, authMgr *auth.Manager, collectorSvc *collector.Service, interestSvc *interest.Service, translateSvc *translate.Service, imageDir string, limiter *auth.Limiter) *Server {
	return &Server{
		DB: db, Cfg: cfg, Auth: authMgr, Collector: collectorSvc,
		Interest: interestSvc, Translate: translateSvc, ImageDir: imageDir, Limiter: limiter,
	}
}

func (s *Server) Register(mux *http.ServeMux) {
	s.registerPublic(mux)
	s.registerUser(mux)
	s.registerDevice(mux)
	s.registerAdmin(mux)
}

func (s *Server) registerPublic(mux *http.ServeMux) {
	mux.HandleFunc("GET /v1/health", s.health)
	mux.HandleFunc("GET /api/auth/config", s.authConfig)
	mux.HandleFunc("POST /api/auth/register", s.mutating(s.register))
	mux.HandleFunc("POST /api/auth/login", s.mutating(s.login))
	mux.HandleFunc("POST /api/auth/logout", s.mutating(s.logout))
	// /n/{slug} 302 跳原文只是未装 App 的兜底；iOS App 经 Universal Links
	// 调 /api/nfc/{slug} 解析当前条目。
	mux.HandleFunc("GET /n/{slug}", s.nfcRedirect)
	mux.HandleFunc("GET /api/nfc/{slug}", s.resolveNFC)
	mux.HandleFunc("GET /.well-known/apple-app-site-association", s.appleAppSiteAssociation)
	mux.Handle("GET /image/", s.imageHandler())
}

func (s *Server) registerUser(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/me", s.Auth.RequireUser(s.me))
	mux.HandleFunc("PATCH /api/me", s.Auth.RequireUser(s.mutating(s.patchMe)))
	mux.HandleFunc("DELETE /api/me", s.Auth.RequireUser(s.mutating(s.deleteMe)))
	mux.HandleFunc("POST /api/me/password", s.Auth.RequireUser(s.mutating(s.changePassword)))
	mux.HandleFunc("GET /api/overview", s.Auth.RequireUser(s.overview))
	mux.HandleFunc("GET /api/feeds", s.Auth.RequireUser(s.listFeeds))
	mux.HandleFunc("POST /api/feeds", s.Auth.RequireUser(s.mutating(s.createFeed)))
	mux.HandleFunc("POST /api/feeds/preview", s.Auth.RequireUser(s.mutating(s.previewFeed)))
	mux.HandleFunc("PATCH /api/feeds/{id}", s.Auth.RequireUser(s.mutating(s.updateFeed)))
	mux.HandleFunc("DELETE /api/feeds/{id}", s.Auth.RequireUser(s.mutating(s.deleteFeed)))
	mux.HandleFunc("POST /api/feeds/{id}/refresh", s.Auth.RequireUser(s.mutating(s.refreshFeed)))
	mux.HandleFunc("GET /api/feeds/{id}/items", s.Auth.RequireUser(s.listFeedItems))
	mux.HandleFunc("POST /api/feeds/{id}/cover", s.Auth.RequireUser(s.mutating(s.uploadFeedCover)))
	mux.HandleFunc("DELETE /api/feeds/{id}/cover", s.Auth.RequireUser(s.mutating(s.deleteFeedCover)))
	// 今日邸报（定版）与阅读轨迹。
	mux.HandleFunc("GET /api/edition/today", s.Auth.RequireUser(s.getEditionToday))
	mux.HandleFunc("POST /api/edition/extra", s.Auth.RequireUser(s.mutating(s.postEditionExtra)))
	mux.HandleFunc("GET /api/history", s.Auth.RequireUser(s.listHistory))
	mux.HandleFunc("GET /api/items/{id}", s.Auth.RequireUser(s.getItemDetail))
	mux.HandleFunc("POST /api/items/{id}/reaction", s.Auth.RequireUser(s.mutating(s.setItemReaction)))
	mux.HandleFunc("DELETE /api/items/{id}/reaction", s.Auth.RequireUser(s.mutating(s.deleteItemReaction)))
	// 设备：基础管理、配置整包、专注、行情关注、在场配对。
	mux.HandleFunc("GET /api/devices", s.Auth.RequireUser(s.listDevices))
	mux.HandleFunc("POST /api/devices/claim", s.Auth.RequireUser(s.mutating(s.claimDevice)))
	mux.HandleFunc("PATCH /api/devices/{id}", s.Auth.RequireUser(s.mutating(s.updateDevice)))
	mux.HandleFunc("POST /api/devices/{id}/unbind", s.Auth.RequireUser(s.mutating(s.unbindDevice)))
	mux.HandleFunc("GET /api/devices/{id}/config", s.Auth.RequireUser(s.getDeviceConfig))
	mux.HandleFunc("PUT /api/devices/{id}/config", s.Auth.RequireUser(s.mutating(s.putDeviceConfig)))
	mux.HandleFunc("GET /api/devices/{id}/focus", s.Auth.RequireUser(s.getDeviceFocus))
	mux.HandleFunc("GET /api/devices/{id}/stocks", s.Auth.RequireUser(s.listDeviceStocks))
	mux.HandleFunc("POST /api/devices/{id}/stocks", s.Auth.RequireUser(s.mutating(s.addDeviceStock)))
	mux.HandleFunc("PATCH /api/devices/{id}/stocks/{stock_id}", s.Auth.RequireUser(s.mutating(s.updateDeviceStock)))
	mux.HandleFunc("DELETE /api/devices/{id}/stocks/{stock_id}", s.Auth.RequireUser(s.mutating(s.deleteDeviceStock)))
	mux.HandleFunc("POST /api/devices/{id}/presence/enroll", s.Auth.RequireUser(s.mutating(s.startPresenceEnroll)))
	mux.HandleFunc("DELETE /api/devices/{id}/presence/enroll", s.Auth.RequireUser(s.mutating(s.cancelPresenceEnroll)))
	mux.HandleFunc("DELETE /api/devices/{id}/presence/pairing", s.Auth.RequireUser(s.mutating(s.clearPresencePairing)))
	// 兴趣与阅读偏好。
	mux.HandleFunc("GET /api/interest", s.Auth.RequireUser(s.getInterest))
	mux.HandleFunc("PUT /api/interest", s.Auth.RequireUser(s.mutating(s.updateInterest)))
	mux.HandleFunc("GET /api/interest/status", s.Auth.RequireUser(s.interestStatus))
	mux.HandleFunc("POST /api/interest/retry", s.Auth.RequireUser(s.mutating(s.retryInterest)))
	mux.HandleFunc("POST /api/interest/rescore", s.Auth.RequireUser(s.mutating(s.rescoreInterest)))
	mux.HandleFunc("GET /api/settings", s.Auth.RequireUser(s.getUserSettings))
	mux.HandleFunc("PUT /api/settings", s.Auth.RequireUser(s.mutating(s.updateUserSettings)))
}

func (s *Server) registerDevice(mux *http.ServeMux) {
	mux.HandleFunc("POST /v1/device/register", s.deviceRegister)
	mux.HandleFunc("GET /v1/device/me", s.deviceMe)
	mux.HandleFunc("GET /v1/device/pairing", s.devicePairing)
	mux.HandleFunc("POST /v1/device/pairing/refresh", s.devicePairingRefresh)
	mux.HandleFunc("GET /v1/device/next", s.deviceNext)
	mux.HandleFunc("GET /v1/device/stocks", s.deviceStocks)
	mux.HandleFunc("GET /v1/device/config", s.deviceConfigGet)
	mux.HandleFunc("POST /v1/device/config/ack", s.deviceConfigAck)
	mux.HandleFunc("POST /v1/device/reaction", s.deviceReaction)
	mux.HandleFunc("GET /v1/device/presence", s.devicePresenceConfig)
	mux.HandleFunc("POST /v1/device/presence", s.devicePresenceReport)
}

func (s *Server) registerAdmin(mux *http.ServeMux) {
	base := s.Cfg.Admin.Path
	mux.HandleFunc("POST "+base+"/api/login", s.mutating(s.adminLogin))
	mux.HandleFunc("POST "+base+"/api/logout", s.mutating(s.adminLogout))
	mux.HandleFunc("GET "+base+"/api/me", s.Auth.RequireAdmin(s.adminMe))
	mux.HandleFunc("GET "+base+"/api/overview", s.Auth.RequireAdmin(s.adminOverview))
	mux.HandleFunc("GET "+base+"/api/users", s.Auth.RequireAdmin(s.adminUsers))
	mux.HandleFunc("PATCH "+base+"/api/users/{id}", s.Auth.RequireAdmin(s.mutating(s.adminUpdateUser)))
	mux.HandleFunc("GET "+base+"/api/invites", s.Auth.RequireAdmin(s.adminInvites))
	mux.HandleFunc("POST "+base+"/api/invites", s.Auth.RequireAdmin(s.mutating(s.adminCreateInvite)))
	mux.HandleFunc("DELETE "+base+"/api/invites/{id}", s.Auth.RequireAdmin(s.mutating(s.adminRevokeInvite)))
	mux.HandleFunc("GET "+base+"/api/sources", s.Auth.RequireAdmin(s.adminSources))
	mux.HandleFunc("PATCH "+base+"/api/sources/{id}", s.Auth.RequireAdmin(s.mutating(s.adminUpdateSource)))
	mux.HandleFunc("POST "+base+"/api/sources/{id}/refresh", s.Auth.RequireAdmin(s.mutating(s.adminRefreshSource)))
	mux.HandleFunc("DELETE "+base+"/api/sources/{id}", s.Auth.RequireAdmin(s.mutating(s.adminDeleteSource)))
	mux.HandleFunc("GET "+base+"/api/sources/{id}/items", s.Auth.RequireAdmin(s.adminSourceItems))
	mux.HandleFunc("GET "+base+"/api/config", s.Auth.RequireAdmin(s.adminGetConfig))
	mux.HandleFunc("PUT "+base+"/api/config", s.Auth.RequireAdmin(s.mutating(s.adminPutConfig)))
	mux.HandleFunc("GET "+base+"/api/proxies", s.Auth.RequireAdmin(s.adminProxies))
	mux.HandleFunc("GET "+base+"/api/translation/status", s.Auth.RequireAdmin(s.adminTranslationStatus))
	mux.HandleFunc("POST "+base+"/api/translation/retry", s.Auth.RequireAdmin(s.mutating(s.adminTranslationRetry)))
	mux.HandleFunc("GET "+base+"/api/interest/status", s.Auth.RequireAdmin(s.adminInterestStatus))
	mux.HandleFunc("POST "+base+"/api/interest/retry", s.Auth.RequireAdmin(s.mutating(s.adminInterestRetry)))
	mux.HandleFunc("POST "+base+"/api/interest/rescore", s.Auth.RequireAdmin(s.mutating(s.adminInterestRescore)))
	mux.HandleFunc("GET "+base+"/api/devices", s.Auth.RequireAdmin(s.adminDevices))
	mux.HandleFunc("POST "+base+"/api/devices/{id}/unbind", s.Auth.RequireAdmin(s.mutating(s.adminUnbindDevice)))
	mux.HandleFunc("GET "+base+"/api/audit", s.Auth.RequireAdmin(s.adminAudit))
	mux.HandleFunc("GET "+base+"/api/jobs", s.Auth.RequireAdmin(s.adminJobs))
}

// mutating 拒绝跨站写请求；浏览器同源请求通常带 Origin，跨站则一定带。
func (s *Server) mutating(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		switch r.Method {
		case http.MethodGet, http.MethodHead, http.MethodOptions:
		default:
			if !auth.SameOrigin(r) {
				writeError(w, http.StatusForbidden, "cross_origin", "不允许跨站请求")
				return
			}
		}
		next(w, r)
	}
}

func bearerToken(r *http.Request) string {
	raw := r.Header.Get("Authorization")
	if !strings.HasPrefix(raw, "Bearer ") {
		return ""
	}
	return strings.TrimSpace(strings.TrimPrefix(raw, "Bearer "))
}
