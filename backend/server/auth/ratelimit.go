package auth

import (
	"sync"
	"time"
)

// Limiter 是进程内的固定窗口限流器，适合登录、注册、配对等低流量入口。
// 多实例部署时应换成 Redis 等共享存储；当前单 server 调度模型下足够。
type Limiter struct {
	mu      sync.Mutex
	entries map[string]*limitEntry
	lastGC  time.Time
}

type limitEntry struct {
	count int
	reset time.Time
}

func NewLimiter() *Limiter {
	return &Limiter{entries: make(map[string]*limitEntry), lastGC: time.Now()}
}

func (l *Limiter) Allow(key string, limit int, window time.Duration) bool {
	if limit <= 0 {
		return true
	}
	now := time.Now()
	l.mu.Lock()
	defer l.mu.Unlock()
	if now.Sub(l.lastGC) > 10*time.Minute {
		for k, entry := range l.entries {
			if entry.reset.Before(now) {
				delete(l.entries, k)
			}
		}
		l.lastGC = now
	}
	entry := l.entries[key]
	if entry == nil || entry.reset.Before(now) {
		l.entries[key] = &limitEntry{count: 1, reset: now.Add(window)}
		return true
	}
	if entry.count >= limit {
		return false
	}
	entry.count++
	return true
}
