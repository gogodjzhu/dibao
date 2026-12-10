# AGENTS.md

## 项目概览

双组件项目：ESP32-S3 固件 + Go 多租户后端。

- **固件** (`framework/`)：PlatformIO + ESP-IDF，事件内核 + 单写者状态仓库 + 统一请求代理的分层架构，负责显示、WiFi 配网、设备注册/绑定、拉取 next 与评分、行情与久坐提醒。仓库唯一固件工程。
- **后端** (`backend/`)：同一二进制支持 `mode: server` / `mode: proxy`。server 管理用户、共享源、订阅、设备、评分、图片与页面；proxy 主动连接 server 执行 RSS/图片/翻译任务。

## 固件（framework/）

**工具链：** PlatformIO Core 6.2.0，`espressif32 @ 6.13.0`，`framework = espidf`（ESP-IDF 5.5.3），板型 `esp32-s3-devkitc-1`，LVGL 9.6.0。唯一环境 `esp32s3`，4MB flash + 2MB PSRAM（已启用；实机为带 in-package PSRAM 的 S3 模组）。

```sh
cd framework
pio run
pio run --target upload
CC=gcc python3 tools/run_host_tests.py --sanitize
python3 tools/check_firmware.py
```

- `build_spiffs.py` / `build_font.py` 负责把 `framework/data/www/` 与 `framework/assets/fonts/cjk_subset.ttf` 烧到 storage/font 分区。
- 分区表唯一基准 `framework/partitions_s3.csv`；NVS 在 `0x9000`，改固件版本不会清空用户凭证。
- 字体运行期由 `lib/cjk_font` mmap 到 LVGL Tiny TTF；QR 依赖 `LV_USE_QRCODE=1` 与 `LV_USE_CANVAS=1`。
- `lib/app_config` 只使用 schema 2（`config_v2`），不迁移旧项目键。配置变更序号由 `config_service` 广播，各域订阅 `EVT_CONFIG_CHANGED` 自清。
- BLE 使用 NimBLE + 软件共存，`sdkconfig.defaults` 打开 `CONFIG_BT_*` 与 `CONFIG_ESP_COEX_SW_COEXIST_ENABLE`；`sdkconfig.esp32s3` 仍是构建生成文件。
- PSRAM 已在 `sdkconfig.defaults` 打开（quad/40MHz），主任务 240MHz 并钉在 CPU1；`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` 让 TLS 使用 PSRAM，避免 BLE/WiFi 占满内部 RAM 后 `mbedtls_ssl_setup` 返回 `-0x7F00`。
- 运行所有权：`net_pool` 是唯一网络任务（五级车道，交互优先）；`media` 独立解码任务（PSRAM 双缓冲整帧）；`display_port` 唯一写屏出口，UI 任务只做指针交换与部件刷新；领域服务（link/content/market/focus）互不 include，只经事件总线通信；门户只读快照、发事件。
- `http_transport` 连接复用：同域请求共享一条 TCP+TLS 连接，响应完整收下才保留连接；无令牌请求（图片下载）显式清除残留 Authorization 头；诊断探测走 `http_transport_probe` 一次性句柄（临时大栈任务执行 TLS，避免小栈任务崩栈）。
- 配网门户是 `framework/data/www/` 下的单页应用：`/`、`/wifi`、`/settings`、`/pair`、`/status` 共用 `index.html`，底部 Tab 切换；`/server` 为设置页兼容别名。
- 设备注册/配对：`POST /v1/device/register` → token + 6 位配对码；`GET /v1/device/pairing` 轮询；用户在网页输入配对码后设备收到 `bound`。
- 设备 API 全部使用 `Authorization: Bearer <device_token>`；图片下载不携带令牌。
- 行情由独立 `market_svc` + `stock_snapshot` 维护：绑定后按 `GET /v1/device/stocks` 的节奏刷新本地缓存，新数据在下一张内容渲染时交给 banner；行情失败不参与内容连续失败重启计数。
- 久坐提醒由独立 `ble_presence` + `sit_reminder` + `focus_svc` 组件维护：BLE 一次性配对获取 iPhone IRK，运行期只做被动扫描解析 RPA；IRK 仅存设备 NVS，日志与接口只暴露指纹。在场即累计专注时长，超过用户配置的久坐阈值后全屏红色硬闪警报（单一红、亮灭各 2 秒、灭相露出内容，配中央秒表；持续到人走开）；心跳按 60 秒上报 `present/absent`，状态翻转立即上报，启动首跳延迟 60 秒防碎段。配对完成后设备主动断开连接，让 iPhone 回到空闲态恢复广播。
- BLE 配对用 legacy Just Works；`sm_our_key_dist` 只声明 ENC，`sm_their_key_dist` 为 ENC|ID。关闭 host privacy（`CONFIG_BT_NIMBLE_HS_PVCY=n`）时绝不能声明分发本机 ID/IRK：NimBLE 不会真的发送 Identity Information，手机会一直等本机 IRK，双方在 key exchange 阶段互等约 30 秒后断开。
- `framework/src/CMakeLists.txt` 只注册入口 `main.cpp`；业务组件由 `framework/lib/*/CMakeLists.txt` 自注册。关闭 PlatformIO LDF，新增库必须注册组件。
- `sdkconfig.esp32s3` 是生成文件，禁止手改；`sdkconfig.defaults` 是基准（改 defaults 后需删除生成物再构建）。
- `platformio.ini` 的 `build_unflags = -fuse-cxa-atexit` 是 ESP-IDF C++ ABI 必需配置，禁止删除。

## 后端

```sh
cd backend
make build
./bin/dibao --version
./bin/dibao --config config.yaml
./bin/dibao --config config.proxy.yaml
go test ./...
go test -race ./...
```

- 模块路径 `dibao/backend`，Go 1.22；SQLite 默认，MySQL 可选。每次启动 AutoMigrate。
- 多租户模型：`sources` 共享，`subscriptions` 每用户私有；`items` 共享；`user_item_interests` 按 `(user_id,item_id)` 隔离；设备/曝光/NFC/评分按设备。
- 认证：用户邮箱 + 邀请码 + 会话 Cookie；管理员独立账号、独立 Cookie、可配置隐藏路径（`admin.path`）。设备使用 Bearer device token，服务端只存 SHA-256。
- 新用户必须由管理员创建的邀请码注册；`app_settings.invite_required` / `registration_open` 可管理端调整。
- `next` 只从用户启用订阅且源启用的条目中选择；兴趣过滤开启时只放行当前策略有效且达到阈值的评分；无内容返回 204 + `Retry-After: 30`。
- 行情关注列表按用户存 `user_stocks`；`stocks.refresh_seconds` 只控制全局刷新，server 把全站关注代号去重后统一拉取，设备通过 `GET /v1/device/stocks` 独立刷新本地缓存；`next` 不再携带行情。
- 番茄专注已简化为「久坐提醒 + 在场心跳」：设备端只维护在场判定与连续累计（超阈值全屏红色硬闪警报，人走开即撤销），无会话、无历史段。`device_pomodoro_states` 仅存配对回执；在场统计由 `device_presence_segments` 状态段表推导（状态变化开新段，心跳推进 end，断档超 90 秒自动切段）。设备接口 `GET /v1/device/presence`（策略+配对命令）、`POST /v1/device/presence`（心跳，仅 `{"status":"present|absent"}`，配对回执借道附带）；旧 `pomodoro_sessions` 表废弃不读写。用户端「专注」页可远程下发配对命令（无需走到设备前）。IRK 不进入后端。
- 条目 ID 稳定；评分接口按设备+条目覆盖写，不推进设备当前条目。
- 图片使用随机 `image_key`/`cover_key` capability URL；NFC 使用随机 `nfc_slug`。
- 代理协议 v3：公共信封 + `payload`；任务类型 `fetch` / `preview` / `translate`；proxy 在 `hello` 声明 capabilities。
- 翻译在 proxy 侧执行，server 只维护队列；兴趣评分在 server 侧调用 OpenRouter Decisions，按用户偏好/阈值/策略隔离。
- 管理入口不在用户页面链接；管理端前端是独立 bundle，只在配置的隐藏路径提供。

## 代码规范

- 源文件注释统一使用**中文**。
- `framework/lib/` 下为纯 C；`framework/src/main.cpp` 是唯一 C++ 文件。
- 不在日志中输出 WiFi 密码、设备令牌、代理 token、OpenRouter Key。

## 测试与验收

- 后端：`go test ./...`、`CGO_ENABLED=1 go test -race ./...`；重点覆盖租户隔离、兴趣过滤、评分、翻译队列、行情关注与全局刷新、认证。
- 固件（`framework/`）：主机测试覆盖内核/代理、URL 构造与内容协议、传输（含连接复用与令牌清除）、配置存储（10 项，ASan/UBSan）；`tools/check_firmware.py` 校验构建契约与层依赖规则。
- 本轮已用 Playwright 跑通用户端与管理端页面，使用真实 proxy + 本地假 RSS 验证采集、图片、评分、NFC 与翻译。
- 实机硬件验收（配网、绑定、屏幕、按键、长稳）按 `docs/firmware.md` 执行；主机测试不能替代硬件验收。

## 注意

- 本地联调配置 `config.local.example.yaml` 允许私网 RSS；生产必须保持 `allow_private: false`。
- 修改服务器地址会清空设备令牌并重新注册；解绑/轮换令牌后设备需要重新配对。
- 生产部署前修改管理员密码、admin.path、proxy token，并配置 HTTPS 与 `cookie_secure`。
