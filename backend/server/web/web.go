// Package web 嵌入管理端静态资源。用户端 Web 已随产品改版移除，
// 站点不再有公开首页；管理端 bundle 只在配置的隐藏路径提供。
package web

import (
	"embed"
	"io/fs"
	"net/http"
	"strings"
)

//go:embed static
var embedded embed.FS

func Mount(mux *http.ServeMux, adminPath string) {
	sub, err := fs.Sub(embedded, "static")
	if err != nil {
		panic(err)
	}
	files := http.FileServer(http.FS(sub))

	// 管理端 bundle 的静态资源。
	mux.Handle("GET /assets/", noCache(files))

	// 管理端入口只通过隐藏路径提供；其余路径（含 / 与 admin.html 直达）
	// 一律 404，不暴露任何公开页面。
	admin := func(w http.ResponseWriter, r *http.Request) {
		serveAdminHTML(sub, w, adminPath)
	}
	mux.HandleFunc("GET "+adminPath, admin)
	mux.HandleFunc("GET "+adminPath+"/", admin)
}

func serveAdminHTML(sub fs.FS, w http.ResponseWriter, adminPath string) {
	data, err := fs.ReadFile(sub, "admin.html")
	if err != nil {
		http.Error(w, "前端资源未构建", http.StatusNotFound)
		return
	}
	body := strings.ReplaceAll(string(data), "__ADMIN_BASE__", adminPath)
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("X-Robots-Tag", "noindex, nofollow")
	w.Write([]byte(body))
}

func noCache(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, ".html") || strings.HasSuffix(r.URL.Path, "/") {
			w.Header().Set("Cache-Control", "no-cache")
		}
		next.ServeHTTP(w, r)
	})
}
