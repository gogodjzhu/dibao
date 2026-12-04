// Package web 嵌入用户端和管理端静态资源。两个入口共用一个 Vite 构建产物，
// 但用户 bundle 不引用管理端页面；管理端只在配置的隐藏路径提供。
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

	mux.Handle("GET /assets/", noCache(files))

	user := func(w http.ResponseWriter, r *http.Request) {
		path := strings.TrimPrefix(r.URL.Path, "/")
		// 管理端入口只通过配置的隐藏路径提供，不直接暴露 admin.html。
		if path == "admin.html" {
			http.NotFound(w, r)
			return
		}
		if path != "" && !strings.HasSuffix(path, "/") {
			if file, err := sub.Open(path); err == nil {
				file.Close()
				files.ServeHTTP(w, r)
				return
			}
		}
		serveHTML(sub, w, "index.html")
	}
	mux.HandleFunc("GET /", user)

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

func serveHTML(sub fs.FS, w http.ResponseWriter, name string) {
	data, err := fs.ReadFile(sub, name)
	if err != nil {
		http.Error(w, "前端资源未构建", http.StatusNotFound)
		return
	}
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Write(data)
}

func noCache(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, ".html") || strings.HasSuffix(r.URL.Path, "/") {
			w.Header().Set("Cache-Control", "no-cache")
		}
		next.ServeHTTP(w, r)
	})
}
