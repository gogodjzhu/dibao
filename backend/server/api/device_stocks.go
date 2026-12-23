package api

// 设备行情接口：与 /next 完全解耦。设备绑定后按服务端建议的间隔拉取
// 自己的关注列表（关注跟着设备走），本地缓存并决定展示节奏；
// 响应同时携带 config_version，让设备零成本发现配置整包变化。

import (
	"net/http"
	"time"

	"dibao/backend/server/stocks"
)

func (s *Server) deviceStocks(w http.ResponseWriter, r *http.Request) {
	device, err := s.authenticateDevice(r, false)
	if err != nil {
		s.writeDeviceAuthError(w, err)
		return
	}

	if s.Stocks == nil {
		writeJSON(w, http.StatusOK, stocks.Snapshot{Stocks: []stocks.DeviceQuote{}})
		return
	}

	snapshot, err := s.Stocks.SnapshotForDevice(r.Context(), device.DeviceID, stocks.MaxDeviceStocks)
	if err != nil {
		internalError(w, err)
		return
	}
	snapshot.ConfigVersion = deviceConfigVersion(s.DB, device.DeviceID)
	s.DB.Model(device).Update("last_seen", time.Now())
	writeJSON(w, http.StatusOK, snapshot)
}
