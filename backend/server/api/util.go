package api

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"net"
	"net/http"
	"net/url"
	"strconv"
	"strings"
	"time"

	"dibao/backend/server/auth"
	"dibao/backend/server/config"
	"dibao/backend/server/cover"
	"dibao/backend/server/models"
)

func randomKey(bytes int) string {
	buf := make([]byte, bytes)
	if _, err := rand.Read(buf); err != nil {
		panic(err)
	}
	return hex.EncodeToString(buf)
}

// cleanFeedURL 校验并归一化用户提交的订阅地址。默认拒绝私网地址，
// 本地联调可在配置中显式放开。
func cleanFeedURL(raw string, allowPrivate bool) (string, error) {
	raw = strings.TrimSpace(raw)
	if raw == "" || len(raw) > 2048 {
		return "", fmt.Errorf("订阅地址为空或过长")
	}
	u, err := url.Parse(raw)
	if err != nil {
		return "", fmt.Errorf("订阅地址格式不正确")
	}
	if u.Scheme != "http" && u.Scheme != "https" {
		return "", fmt.Errorf("订阅地址必须使用 http 或 https")
	}
	if u.Host == "" || u.User != nil {
		return "", fmt.Errorf("订阅地址缺少主机或包含凭证")
	}
	if !allowPrivate && isPrivateHost(u.Hostname()) {
		return "", fmt.Errorf("不允许订阅私网地址")
	}
	u.Fragment = ""
	return u.String(), nil
}

func isPrivateHost(host string) bool {
	host = strings.ToLower(strings.Trim(host, "[]"))
	if host == "localhost" || strings.HasSuffix(host, ".localhost") || host == "metadata.google.internal" {
		return true
	}
	if strings.HasSuffix(host, ".local") || strings.HasSuffix(host, ".internal") {
		return true
	}
	if ip := net.ParseIP(host); ip != nil {
		return ip.IsPrivate() || ip.IsLoopback() || ip.IsLinkLocalUnicast() || ip.IsUnspecified() || ip.IsMulticast()
	}
	switch {
	case strings.HasPrefix(host, "127."), strings.HasPrefix(host, "10."),
		strings.HasPrefix(host, "192.168."), strings.HasPrefix(host, "169.254."):
		return true
	case strings.HasPrefix(host, "172."):
		parts := strings.Split(host, ".")
		if len(parts) >= 2 {
			if n, err := strconv.Atoi(parts[1]); err == nil && n >= 16 && n <= 31 {
				return true
			}
		}
	}
	return false
}

// absoluteURL 生成设备可访问的绝对地址；反向代理部署时可设置 public_url。
func absoluteURL(r *http.Request, path string) string {
	if base := config.PublicBase(); base != "" {
		return base + path
	}
	scheme := "http"
	if r.TLS != nil {
		scheme = "https"
	}
	if proto := strings.TrimSpace(r.Header.Get("X-Forwarded-Proto")); proto == "http" || proto == "https" {
		scheme = proto
	}
	return scheme + "://" + r.Host + path
}

// coverURL 返回条目无图时应该使用的订阅封面地址。
func coverURL(item *models.Item, sub *models.Subscription, source *models.Source) string {
	if item.ImageKey != "" {
		return "/image/" + item.ImageKey + ".jpg"
	}
	if sub != nil && sub.CoverKey != "" {
		return "/image/cover/" + sub.CoverKey + ".jpg"
	}
	if source != nil && source.CoverKey != "" {
		return "/image/cover/" + source.CoverKey + ".jpg"
	}
	return ""
}

// generatedCoverName 返回按名称生成的封面，保证任何源都有兜底图。
func generatedCoverName(source *models.Source) string {
	if source == nil || source.Name == "" {
		return "RSS"
	}
	return source.Name
}

// newCover 生成一张按名称的封面并返回相对路径；失败时返回空串。
func newCover(imageDir, name string) string {
	path, err := cover.EnsureGenerated(imageDir, name)
	if err != nil {
		return ""
	}
	return path
}

// issueSession 是测试可复用的会话创建入口。
func issueSession(m *auth.Manager, userID *uint, ip, ua string) (string, error) {
	return m.NewSession("user", userID, "", ip, ua)
}

func formatTime(t *time.Time) string {
	if t == nil {
		return ""
	}
	return t.Local().Format("2006-01-02 15:04")
}
