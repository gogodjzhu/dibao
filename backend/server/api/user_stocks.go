package api

// 用户端行情关注列表接口。所有查询与删除都带 user_id，
// 关注项是租户私有数据，不能跨用户读取或修改。

import (
	"errors"
	"net/http"
	"strconv"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/quote"
	"dibao/backend/server/watchlist"
	"gorm.io/gorm"
)

type userStockView struct {
	ID        uint     `json:"id"`
	Code      string   `json:"code"`
	Name      string   `json:"name"`
	Alias     string   `json:"alias"`
	HasQuote  bool     `json:"has_quote"`
	ChangePct *float64 `json:"change_pct,omitempty"`
}

type userStocksResponse struct {
	RefreshSeconds int             `json:"refresh_seconds"`
	Stocks         []userStockView `json:"stocks"`
}

func (s *Server) listUserStocks(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	items, err := s.Watchlist.List(r.Context(), user.ID)
	if err != nil {
		internalError(w, err)
		return
	}

	codes := make([]string, 0, len(items))
	for _, item := range items {
		codes = append(codes, item.Code)
	}
	quotes := map[string]quote.Quote{}
	refresh := 0
	if s.Stocks != nil {
		quotes = s.Stocks.QuotesFor(codes)
		refresh = s.Stocks.RefreshSeconds()
	}

	out := make([]userStockView, 0, len(items))
	for _, item := range items {
		view := userStockView{ID: item.ID, Code: item.Code, Name: item.Name, Alias: item.Alias}
		if price, ok := quotes[item.Code]; ok {
			pct := price.ChangePct
			view.HasQuote = true
			view.ChangePct = &pct
			if price.Name != "" {
				view.Name = price.Name
			}
		}
		out = append(out, view)
	}

	writeJSON(w, http.StatusOK, userStocksResponse{RefreshSeconds: refresh, Stocks: out})
}

type addUserStockRequest struct {
	Market string `json:"market"`
	Code   string `json:"code"`
	Alias  string `json:"alias"`
}

func (s *Server) addUserStock(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	if !s.Limiter.Allow("stock-add:"+strconv.FormatUint(uint64(user.ID), 10), 20, time.Minute) {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "添加行情过于频繁")
		return
	}

	var req addUserStockRequest
	if !decodeJSON(w, r, &req) {
		return
	}

	item, price, err := s.Watchlist.Add(r.Context(), user.ID, quote.Market(req.Market), req.Code, req.Alias)
	switch {
	case errors.Is(err, quote.ErrInvalidCode):
		writeError(w, http.StatusBadRequest, "invalid_stock_code", err.Error())
		return
	case errors.Is(err, quote.ErrNotFound):
		writeError(w, http.StatusBadRequest, "stock_not_found", "未找到该股票的行情，请检查市场和代码")
		return
	case errors.Is(err, watchlist.ErrDuplicate):
		writeError(w, http.StatusConflict, "stock_exists", "该股票已在关注列表中")
		return
	case errors.Is(err, watchlist.ErrLimitReached):
		writeError(w, http.StatusBadRequest, "stock_limit", "关注列表已达上限")
		return
	case errors.Is(err, watchlist.ErrAliasTooLong):
		writeError(w, http.StatusBadRequest, "alias_too_long", err.Error())
		return
	case errors.Is(err, quote.ErrUpstream):
		writeError(w, http.StatusBadGateway, "quote_unavailable", "行情源暂时不可用，请稍后重试")
		return
	case err != nil:
		internalError(w, err)
		return
	}

	// 校验阶段已经拿到实时行情，直接填充缓存，用户无需等待下一轮全局刷新。
	if s.Stocks != nil {
		s.Stocks.PutQuote(price)
		s.Stocks.Notify()
	}

	pct := price.ChangePct
	writeJSON(w, http.StatusCreated, userStockView{
		ID: item.ID, Code: item.Code, Name: item.Name, Alias: item.Alias,
		HasQuote: true, ChangePct: &pct,
	})
}

func (s *Server) updateUserStock(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "关注项 ID 不合法")
		return
	}

	var req struct {
		Alias string `json:"alias"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}

	item, err := s.Watchlist.UpdateAlias(r.Context(), user.ID, id, req.Alias)
	switch {
	case errors.Is(err, watchlist.ErrAliasTooLong):
		writeError(w, http.StatusBadRequest, "alias_too_long", err.Error())
		return
	case errors.Is(err, gorm.ErrRecordNotFound):
		writeError(w, http.StatusNotFound, "stock_not_found", "关注项不存在")
		return
	case err != nil:
		internalError(w, err)
		return
	}

	view := userStockView{ID: item.ID, Code: item.Code, Name: item.Name, Alias: item.Alias}
	if s.Stocks != nil {
		if price, ok := s.Stocks.QuotesFor([]string{item.Code})[item.Code]; ok {
			pct := price.ChangePct
			view.HasQuote = true
			view.ChangePct = &pct
			if price.Name != "" {
				view.Name = price.Name
			}
		}
	}
	writeJSON(w, http.StatusOK, view)
}

func (s *Server) deleteUserStock(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	id, ok := pathID(r, "id")
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_id", "关注项 ID 不合法")
		return
	}

	err := s.Watchlist.Remove(r.Context(), user.ID, id)
	if errors.Is(err, gorm.ErrRecordNotFound) {
		writeError(w, http.StatusNotFound, "stock_not_found", "关注项不存在")
		return
	}
	if err != nil {
		internalError(w, err)
		return
	}
	if s.Stocks != nil {
		s.Stocks.Notify()
	}
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}
