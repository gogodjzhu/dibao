package proxy

import "dibao/backend/internal/fetcher"

// 测试使用 httptest 本地服务器；生产配置会覆盖为 allow_private=false。
func init() { fetcher.SetAllowPrivate(true) }
