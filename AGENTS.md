## 项目概览

双组件项目：ESP32-S3 固件 + Go 多租户后端。

- **固件** (`framework/`)：PlatformIO + ESP-IDF，事件内核 + 单写者状态仓库 + 统一请求代理的分层架构，负责显示、WiFi 配网、设备注册/绑定、拉取 next 与三元评价、行情与久坐提醒、服务端配置整包同步。仓库唯一固件工程。
- **后端** (`backend/`)：同一二进制支持 `mode: server` / `mode: proxy`。server 管理用户、共享源、订阅、设备、三元评价、行情关注、设备配置整包、图片与管理页面；proxy 主动连接 server 执行 RSS/图片/翻译任务。
- 用户前端只有 iOS App（NFC 碰屏、配对码与 `/pair/*` 均走 Universal Links）；Web 用户端已整体删除，Web 仅剩管理端。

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
- `lib/app_config` 只存连接与身份（服务器地址、设备号/令牌、WiFi），schema 2（`config_v2`）不迁移旧项目键；配置变更序号由 `config_service` 广播，各域订阅 `EVT_CONFIG_CHANGED` 自清。
- **设备配置单一权威**：展示/专注/行情等设备配置全部由服务端整包下发。链路：`GET /v1/device/config`（version 单调递增）→ `lib/device_config` 应用并缓存（NVS key `devcfg`，自带 `{"schema":1}` 标记）→ `POST /v1/device/config/ack` 回报。`lib/config_sync` 服务负责该链路：`next`/`stocks` 响应携带 `config_version`，版本前进或本端未同步即发现式拉取（`config_sync_observe`，基础设施调用）；`EVT_LINK_BOUND` 强制拉取（换绑后服务端版本可能回退，版本比较不可靠）；解绑/403 先复位整包再广播；拉取失败退避 30 秒、旧配置始终保留。应用成功发布 CONFIG_STATE_DOMAIN(5) 快照并广播 `EVT_DEVICE_CONFIG`；翻转位与启动时固化值不同时排定 1800ms 延迟重启。
- 事件分发按订阅顺序执行、订阅顺序=初始化顺序：组合根 stage7 必须让 `config_sync_init` 先于 `focus_svc_init`——解绑事件里 config_sync 先复位设备配置整包，focus_svc 随后按内置默认值重应用。
- BLE 使用 NimBLE + 软件共存，`sdkconfig.defaults` 打开 `CONFIG_BT_*` 与 `CONFIG_ESP_COEX_SW_COEXIST_ENABLE`；`sdkconfig.esp32s3` 仍是构建生成文件。
- PSRAM 已在 `sdkconfig.defaults` 打开（quad/40MHz），主任务 240MHz 并钉在 CPU1；`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` 让 TLS 使用 PSRAM，避免 BLE/WiFi 占满内部 RAM 后 `mbedtls_ssl_setup` 返回 `-0x7F00`。
- 运行所有权：`net_pool` 是唯一网络任务（五级车道，交互优先）；`media` 独立解码任务（PSRAM 双缓冲整帧）；`display_port` 唯一写屏出口，UI 任务只做指针交换与部件刷新；领域服务（link/config_sync/content/market/focus）互不 include，只经事件总线通信；门户只读快照、发事件。
- `http_transport` 连接复用：同域请求共享一条 TCP+TLS 连接，响应完整收下才保留连接；无令牌请求（图片下载）显式清除残留 Authorization 头；诊断探测走 `http_transport_probe` 一次性句柄（临时大栈任务执行 TLS，避免小栈任务崩栈）。
- 配网门户是 `framework/data/www/` 下的单页应用：`/`、`/wifi`、`/settings`、`/pair`、`/status` 共用 `index.html`，底部 Tab 切换；`/server` 为设置页兼容别名。`POST /api/server` 只保存服务器地址（地址变化清空令牌重新注册）。`/generate_204`、`/gen_204` 返回 204，`/hotspot-detect.html`、`/library/test/success` 返回 "Success"——抑制 iOS/Android 系统强制弹出的自带配网页，门户 SPA 由用户主动打开。
- 设备注册/配对：`POST /v1/device/register` → token + 6 位配对码；`GET /v1/device/pairing` 轮询；用户在 dibao App 输入配对码或扫屏幕二维码后设备收到 `bound`。二维码 URL 仍为 `{server}/pair?code={code}`，由 App 经 Universal Links 接管。
- 设备 API 全部使用 `Authorization: Bearer <device_token>`；图片下载不携带令牌。三元评价 `POST /v1/device/reaction` `{item_id, value: like|neutral|dislike}`。
- 三元评价：BOOT 双击进入，单击循环 喜欢→一般→不喜欢→取消（`(rating+1)%4`），5 秒无操作未选恢复轮播、已选提交；底部评价条 3 段（未选底色/绿/黄/红高亮当前档）。
- 行情由独立 `market_svc` + `stock_snapshot` 维护：开关、涨跌配色（`red_up`，默认绿涨红跌）与轮询节奏下限（`next_interval_sec`）由设备配置整包驱动；关闭时停止轮询并隐藏 banner 左栏。行情失败不参与内容连续失败重启计数。
- 久坐提醒由独立 `ble_presence` + `sit_reminder` + `focus_svc` 组件维护：BLE 一次性配对获取 iPhone IRK，运行期只做被动扫描解析 RPA；IRK 仅存设备 NVS，日志与接口只暴露指纹。在场即累计专注时长，超过久坐阈值后全屏红色硬闪警报（持续到人走开）；心跳按 60 秒上报 `present/absent`，状态翻转立即上报，启动首跳延迟 60 秒防碎段。**启停与久坐阈值来自设备配置 focus 组**（`EVT_DEVICE_CONFIG` 即时生效）；离场判定秒数与 RSSI 阈值保留设备本地（sit_reminder_store），不随租户迁移。配对完成后设备主动断开连接，让 iPhone 回到空闲态恢复广播。
- BLE 配对用 legacy Just Works；`sm_our_key_dist` 只声明 ENC，`sm_their_key_dist` 为 ENC|ID。关闭 host privacy（`CONFIG_BT_NIMBLE_HS_PVCY=n`）时绝不能声明分发本机 ID/IRK：NimBLE 不会真的发送 Identity Information，手机会一直等本机 IRK，双方在 key exchange 阶段互等约 30 秒后断开。
- 夜间熄屏：仅绑定后生效，固定 UTC+8 折算（`device_model_minutes_utc8`，设备无时区配置），跨零点合法、起止相同视为无效。ST7789 进入睡眠 0x10 / 唤醒 0x11（幂等，唤醒含 120ms 稳定等待）；`display_port_set_screen_off` 在熄屏期间丢弃 LVGL flush（同泵任务无竞态）；`content_svc` 夜间暂停 `next` 拉取，行情/在场/配置同步不受影响；`ui_shell` 跨越窗口边界时切 PAGE_NIGHT 并在唤醒后全量重绘。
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
- 多租户模型：`sources` 共享，`subscriptions` 每用户私有；`items` 共享；`user_item_interests` 按 `(user_id,item_id)` 隔离；三元评价 `item_reactions` 按 `(user_id,item_id)` 唯一覆盖写；设备关注列表 `device_stocks` 按设备；设备配置 `device_configs` 每设备一行（version 单调递增）。设备/曝光/NFC/评价按设备。
- 认证：用户邮箱 + 邀请码 + 会话 Cookie；管理员独立账号、独立 Cookie、可配置隐藏路径（`admin.path`）。设备使用 Bearer device token，服务端只存 SHA-256。
- 新用户必须由管理员创建的邀请码注册；`app_settings.invite_required` / `registration_open` 可管理端调整。
- `next` 只从用户启用订阅且源启用的条目中选择；兴趣过滤开启时只放行当前策略有效且达到阈值的评分；无内容返回 204 + `Retry-After: 30`。`next` 与 `stocks` 响应携带 `config_version`（0=无配置行）。
- 设备配置：`GET /v1/device/config` 返回整包（`display`{flip,next_interval_sec,night_off{enabled,start,end}} / `focus`{enabled,sit_minutes,rest_minutes,daily_goal} / `market`{enabled,red_up} + `version`）；`POST /v1/device/config/ack` `{version}`。首次访问懒建默认 v1，重绑重置回 v1。
- 三元评价接口按设备+条目覆盖写，不推进设备当前条目。
- 图片使用随机 `image_key`/`cover_key` capability URL；NFC 使用随机 `nfc_slug`。NFC 跳转与 `/pair/*` 均为 Universal Links：`ios.app_id`（TEAMID.bundle）配置后服务 `/.well-known/apple-app-site-association`；未配置时 404 属预期，App 深链待配置后生效。
- 行情：关注列表按设备存 `device_stocks`（App 添加/删除）；`stocks.refresh_seconds` 只控制全局刷新节奏，server 把全站关注代号去重后统一拉取，设备通过 `GET /v1/device/stocks` 独立刷新本地缓存；`next` 不携带行情。
- 在场专注已简化为「久坐提醒 + 在场心跳」：设备端只维护在场判定与连续累计（超阈值全屏红色硬闪警报，人走开即撤销）。`device_presence_segments` 状态段表推导统计（状态变化开新段，心跳推进 end，断档超 90 秒自动切段）。`GET /v1/device/presence` 只返回配对命令（enroll_requested/enroll_nonce/enroll_expires_at/clear_pairing/server_time），不返回任何策略参数；`POST /v1/device/presence` 心跳仅 `{"status":"present|absent"}`，配对回执借道附带。用户端配对命令在 App 下发。IRK 不进入后端。
- 代理协议 v3：公共信封 + `payload`；任务类型 `fetch` / `preview` / `translate`；proxy 在 `hello` 声明 capabilities。
- 翻译在 proxy 侧执行，server 只维护队列；兴趣评分在 server 侧调用 OpenRouter Decisions，按用户偏好/阈值/策略隔离。
- 管理入口不在用户页面链接；管理端前端是独立 bundle，只在配置的隐藏路径提供。Web 用户端与 `/pair` 网页已删除，用户一切操作在 iOS App。

## 代码规范

- 源文件注释统一使用**中文**。
- `framework/lib/` 下为纯 C；`framework/src/main.cpp` 是唯一 C++ 文件。
- 不在日志中输出 WiFi 密码、设备令牌、代理 token、OpenRouter Key。

## 测试与验收

- 后端：`go test ./...`、`CGO_ENABLED=1 go test -race ./...`（arm64 内核需 `sudo sysctl vm.mmap_rnd_bits=32`，否则 TSan 拒绝启动）；重点覆盖租户隔离、兴趣过滤、三元评价、设备配置整包与 ack、行情按设备、在场切段、认证。
- 固件（`framework/`）：主机测试覆盖内核/代理（含 reaction/config/config-ack 端点）、URL 构造与内容协议（含 config_version）、传输（连接复用与令牌清除）、配置存储、设备配置整包模型（解析/越界收敛/NVS 往返/夜间窗口/UTC+8 折算）、三元评价状态机、久坐状态机；ASan/UBSan。`tools/check_firmware.py` 校验构建契约与层依赖规则（服务元组含 config_sync）。
- 实机硬件验收（配网、绑定、屏幕、按键、长稳、夜间熄屏）按 `docs/firmware.md` 执行；主机测试不能替代硬件验收。

## 注意

- 部署：生产服务器为 **amd64**；本机为 arm64 时必须交叉构建——`GOOS=linux GOARCH=amd64 CGO_ENABLED=0 go build` + 无 RUN 步骤的打包 Dockerfile（或 QEMU 可用时 `docker buildx --platform linux/amd64`）。直接 `docker build` 会产出 arm64 镜像，在服务器上 `exec format error`。Docker Hub 未登录时用 `docker save | scp | docker load` 直传，`tools/deploy_dibao_dev.sh` 只要求镜像在服务器上存在。
- `IMAGE_TAG=<tag> tools/deploy_dibao_dev.sh --deploy` 切换生产（自带 DB/配置备份与回滚命令）。
- 生产 `config.yaml` 的 `stocks:` 只接受 `refresh_seconds`（配置解析 KnownFields 严格模式，多余字段直接拒绝启动）。
- app-redesign 重放为**零兼容**：旧库已删除重建、全部设备令牌失效——设备自动重新注册并需在 App 重新配对；旧用户与邀请码需管理员重建。
- 本地联调配置 `config.local.example.yaml` 允许私网 RSS；生产必须保持 `allow_private: false`。
- 修改服务器地址会清空设备令牌并重新注册；解绑/轮换令牌后设备需要重新配对。
- 生产部署前修改管理员密码、admin.path、proxy token，并配置 HTTPS 与 `cookie_secure`；`ios.app_id` 待 App 上架信息确定后配置。
