# dibao backend

同一二进制支持 `server` 和 `proxy` 两种模式。server 负责多租户数据、调度、存储和页面；proxy 主动连接 server，执行 RSS/图片/翻译任务。**server 不在本地抓取 RSS。**

## 构建与运行

```sh
make build
./bin/dibao --version
./bin/dibao --config config.yaml            # server
./bin/dibao --config config.proxy.yaml      # proxy
```

本地联调：

```sh
cp config.local.example.yaml config.yaml
cp config.proxy.local.example.yaml config.proxy.yaml
make build
./bin/dibao --config config.yaml &
./bin/dibao --config config.proxy.yaml &
```

- 用户平台：`/`
- 管理平台：`<admin.path>`，示例为 `/ops-local/`；用户页面不出现链接。
- 默认管理员来自 `admin.username/password`；生产必须修改。
- `go test ./...`、`CGO_ENABLED=1 go test -race ./...`。

## 多租户模型

| 表 | 作用 |
| --- | --- |
| `users` / `invites` / `sessions` | 用户、邀请码、会话 |
| `user_settings` | 每用户兴趣偏好、阈值、译文偏好 |
| `sources` | 共享 RSS 源，URL 唯一 |
| `subscriptions` | `(user_id, source_id)`，别名、启停、兴趣过滤、自定义封面 |
| `items` | 共享条目，按 `(source_id, url_hash)` 去重 |
| `user_item_interests` | `(user_id, item_id)` 兴趣分数、策略、冷却 |
| `devices` | 设备、归属用户、token hash、配对码、NFC slug |
| `device_item_views` / `item_nfc_opens` / `item_ratings` | 按设备的曝光、NFC、评分 |
| `fetch_jobs` | 代理任务、租约、幂等结果 |
| `app_settings` | 管理端全局运行期配置 |
| `audit_logs` | 管理端操作审计 |

相同 URL 全站只抓取一次；用户只能通过自己的订阅看到条目。兴趣评分和人工评分都是用户/设备维度。

## 认证

- 用户：邮箱 + 邀请码注册；bcrypt 密码；HttpOnly 会话 Cookie；`SameSite=Lax`，写请求校验 Origin。
- 管理员：独立账号（`config.yaml`），独立 Cookie，页面挂在可配置隐藏路径下。
- 设备：`POST /v1/device/register` 返回一次性 device token + 6 位配对码；服务端只存 token 的 SHA-256。设备后续请求使用 `Authorization: Bearer <token>`。
- 注册/登录/绑定/设备注册有进程内限流。

## 设备 API

```text
POST /v1/device/register        {hardware_id, model, firmware_version}
GET  /v1/device/me              Bearer
GET  /v1/device/pairing         Bearer，轮询 pending/bound/expired
POST /v1/device/pairing/refresh Bearer
GET  /v1/device/next            Bearer，返回内容；204 表示暂无内容
GET  /v1/device/stocks          Bearer，返回用户关注列表的行情快照
POST /v1/device/rating          Bearer，{item_id, rating}
GET  /n/{nfc_slug}              公开跳转当前条目
GET  /image/{image_key}.jpg     条目图片/封面 capability URL
GET  /image/cover/{key}.jpg     订阅或个人封面
```

设备未绑定时 `next` 返回 403 `device_unbound`；令牌失效返回 401，设备重新注册。解绑会轮换令牌。

## 用户 API（节选）

```text
POST /api/auth/register /api/auth/login /api/auth/logout
GET  /api/me
GET  /api/overview
GET/POST/PATCH/DELETE /api/feeds
POST /api/feeds/preview
POST /api/feeds/{id}/refresh
GET  /api/feeds/{id}/items
POST/DELETE /api/feeds/{id}/cover
GET  /api/devices
POST /api/devices/claim
PATCH /api/devices/{id}
POST /api/devices/{id}/unbind
GET/PUT /api/interest
GET/PUT /api/settings
GET/POST /api/stocks; PATCH/DELETE /api/stocks/{id}
```

## 管理 API（节选，前缀 `<admin.path>/api`）

```text
POST /login /logout; GET /me
GET  /overview
GET  /users; PATCH /users/{id}
GET/POST /invites; DELETE /invites/{id}
GET /sources; PATCH /sources/{id}; POST /sources/{id}/refresh; DELETE /sources/{id}
GET /sources/{id}/items
GET/PUT /config
GET /proxies
GET/POST /translation/status|retry
GET/POST /interest/status|retry|rescore
GET /devices; POST /devices/{id}/unbind
GET /audit; GET /jobs
```

## 后台服务

- **collector**：共享源调度、任务租约、结果幂等入库、代理连接、图片暂存、清理。
- **translate**：待翻译队列；通过 proxy 的 `translate` 任务执行；单条失败冷却、整批失败服务级冷却。
- **interest**：按用户扫描开启过滤的订阅，调用 OpenRouter Decisions；策略包含偏好 + 模型 + 规则版本 + 用户修订号。
- **stocks**：腾讯行情；每个用户在 `/api/stocks` 维护关注列表，服务端按 `config.yaml` 的 `stocks.refresh_seconds` 定期把全站关注代号去重后统一刷新，设备通过 `/v1/device/stocks` 独立拉取。`next` 不再携带行情。
- **image/cover**：条目图片与兜底封面，随机 key URL。
- **web**：嵌入用户端和管理端构建产物；管理员入口只在 `admin.path` 提供。

代理协议见 [docs/proxy.md](docs/proxy.md)，兴趣评分见 [docs/interest.md](docs/interest.md)，版本见 [docs/versioning.md](docs/versioning.md)。

## 前端

```sh
cd web
npm install
npm run build   # 输出到 ../server/web/static，随后重新 make build 以嵌入二进制
```

Vite 多入口：`index.html` 用户端，`admin.html` 管理端。管理端 HTML 中的 `__ADMIN_BASE__` 由 server 在响应时替换为当前 `admin.path`。
