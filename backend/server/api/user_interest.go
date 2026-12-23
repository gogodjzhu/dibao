package api

import (
	"errors"
	"net/http"
	"strings"

	"dibao/backend/server/auth"
	"dibao/backend/server/database"
	"dibao/backend/server/interest"
	"dibao/backend/server/models"
)

type interestView struct {
	Preferences   string          `json:"preferences"`
	Threshold     float64         `json:"threshold"`
	Configured    bool            `json:"configured"`
	Model         string          `json:"model"`
	Status        interest.Status `json:"status"`
	FilteredFeeds int64           `json:"filtered_feeds"`
}

func (s *Server) getInterest(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	settings, err := database.GetUserSettings(s.DB, user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	global, err := database.GetSettings(s.DB)
	if err != nil {
		internalError(w, err)
		return
	}
	status, err := s.Interest.StatusForUser(user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	var filtered int64
	s.DB.Model(&models.Subscription{}).Where("user_id = ? AND interest_filter_enabled = ?", user.ID, true).Count(&filtered)
	writeJSON(w, http.StatusOK, interestView{
		Preferences: settings.InterestPreferences, Threshold: settings.InterestThreshold,
		Configured: s.Interest.Configured(), Model: global.InterestModel,
		Status: status, FilteredFeeds: filtered,
	})
}

type interestPatch struct {
	Preferences *string  `json:"preferences"`
	Threshold   *float64 `json:"threshold"`
	Rescore     *bool    `json:"rescore"`
}

func (s *Server) updateInterest(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	var req interestPatch
	if !decodeJSON(w, r, &req) {
		return
	}
	_, err := database.UpdateUserSettings(s.DB, user.ID, database.UserPatch{
		InterestPreferences: req.Preferences, InterestThreshold: req.Threshold,
	})
	if err != nil {
		if err == database.ErrPreferencesRequired || err == database.ErrInvalidSettings {
			writeError(w, http.StatusBadRequest, "invalid_settings", err.Error())
			return
		}
		internalError(w, err)
		return
	}
	if req.Rescore != nil && *req.Rescore {
		if err := s.Interest.Rescore(user.ID); err != nil {
			internalError(w, err)
			return
		}
	} else {
		s.Interest.Notify()
	}
	s.getInterest(w, r)
}

func (s *Server) interestStatus(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	status, err := s.Interest.StatusForUser(user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, status)
}

func (s *Server) retryInterest(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	if err := s.Interest.Retry(user.ID); err != nil {
		internalError(w, err)
		return
	}
	status, err := s.Interest.StatusForUser(user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, status)
}

func (s *Server) rescoreInterest(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	if err := s.Interest.Rescore(user.ID); err != nil {
		internalError(w, err)
		return
	}
	status, err := s.Interest.StatusForUser(user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, status)
}

func (s *Server) getUserSettings(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	settings, err := database.GetUserSettings(s.DB, user.ID)
	if err != nil {
		internalError(w, err)
		return
	}
	global, err := database.GetSettings(s.DB)
	if err != nil {
		internalError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"translation_display": settings.TranslationDisplay,
		"translation_enabled": global.TranslationEnabled,
		"edition_size":        settings.EditionSize,
	})
}

func (s *Server) updateUserSettings(w http.ResponseWriter, r *http.Request) {
	user := auth.UserFrom(r)
	var req struct {
		TranslationDisplay *bool `json:"translation_display"`
		// EditionSize 是今日邸报单批条数，只允许 10/20/30，次日定版生效。
		EditionSize *int `json:"edition_size"`
	}
	if !decodeJSON(w, r, &req) {
		return
	}
	patch := database.UserPatch{TranslationDisplay: req.TranslationDisplay, EditionSize: req.EditionSize}
	if _, err := database.UpdateUserSettings(s.DB, user.ID, patch); err != nil {
		if errors.Is(err, database.ErrInvalidSettings) {
			writeError(w, http.StatusBadRequest, "invalid_settings", "设置不合法：定版条数只允许 10/20/30")
			return
		}
		internalError(w, err)
		return
	}
	s.getUserSettings(w, r)
}

// 让字符串工具保持显式引用，避免后续重构误删。
var _ = strings.TrimSpace
