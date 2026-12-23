# ESP32-S3 固件开发与验收

固件从后端拉取内容和 320×240 JPEG，提供 WiFi 配网、设备注册、配对码/二维码绑定、BOOT 键轮播/三元评价、服务端配置整包同步。正式构建入口是 PlatformIO；唯一固件工程在 `framework/`。

## 构建与烧录

```sh
cd framework
pio run
pio run --target upload          # 固件 + SPIFFS + 字体
CC=gcc python3 tools/run_host_tests.py --sanitize
python3 tools/check_firmware.py   # 构建契约 + 层依赖规则守卫
```

- PlatformIO Core 6.2.0，`espressif32 @ 6.13.0`（ESP-IDF 5.5.3），LVGL 9.6.0。
- `partitions_s3.csv`：NVS `0x9000`，factory `0x10000`（1.75MiB），storage `0x1D0000`（256KiB），font `0x210000`（1.9375MiB）。
- `build_spiffs.py` 打包 `data/www/`；`build_font.py` 烧录 `assets/fonts/cjk_subset.ttf`。
- `sdkconfig.esp32s3` 是生成文件，禁止手改；`sdkconfig.defaults` 为基准（改 defaults 后需删除生成物再构建）。
- 控制台走 USB-Serial/JTAG（`/dev/ttyACM*`，115200），日志与 dev console 同口。
- 若在未提交的 git 仓库中构建，ESP-IDF 的 git describe 可能失败；请确保仓库至少有一个提交，或在无 `.git` 的目录构建。

## 模块与所有权

| 模块 | 职责 |
| --- | --- |
| `main.cpp` | 进入 `app_core`；启动失败显示错误页 |
| `app_core` | 组合根：装配与启动顺序，无业务判断 |
| `kernel`（event_bus / state_store） | 类型化事件总线、单写者状态仓库（seqlock 快照） |
| `link_svc` / `config_sync` / `content_svc` / `market_svc` / `focus_svc` | 领域服务：链接、配置整包同步、内容轮播/评价、行情、久坐提醒；互不 include（config_sync 的 observe 视为基础设施），域间只经事件 |
| `device_config` / `app_config` | 设备配置整包纯模型 + NVS 缓存（`devcfg`，服务端权威）；连接与身份配置（`config_v2`：服务器地址/设备号/令牌/WiFi） |
| `net_broker` / `net_pool` / `net_api` | 端点单飞请求代理、唯一网络任务（五级车道）、按域类型化 API |
| `http_transport` | 有界 GET/POST，连接复用（keep-alive），TLS 证书包，禁止自动重定向；`probe` 供诊断一次性探测 |
| `media` | 独立解码任务，PSRAM 双缓冲整帧，完成后发帧就绪事件 |
| `ui_shell` / `banner_view` / `display_port` | LVGL 单一合成器、行情/标题部件、唯一写屏出口 |
| `portal` / `dev_console` | 配网门户（命令进总线、状态读快照）、串口控制台 |
| `ble_presence` / `sit_reminder` | BLE 被动扫描（IRK 解析 RPA）、久坐提醒状态段 |
| `sys`（config / time / restart_guard / metrics / sys_wifi） | 配置服务、SNTP、失败重启守卫、周期指标、WiFi 适配 |

`display_port` 是唯一写屏出口；UI 任务只做指针交换与部件刷新，解码在网络/媒体任务完成后经事件移交。图片下载不携带设备令牌。

## 配置存储

连接与身份走 `app_config/config_v2` 单个 NVS JSON：

```json
{
  "schema_version": 2,
  "api_base_url": "http://192.168.1.10:8088",
  "device_id": "db-xxxxxxxxxx",
  "device_token": "dbt_...",
  "wifi_ssid": "Home",
  "wifi_password": "..."
}
```

- 不迁移旧项目键；首次启动生成默认配置。
- `CONFIG_DEFAULT_SERVER_URL` 可作为首次配网页默认地址。
- 产线可用 `CONFIG_DEFAULT_WIFI_SSID/PASSWORD` 预置 WiFi；日常使用应在配网页面设置。
- 修改服务器地址会清空 device_id/token，强制重新注册。
- 存储损坏/读取失败时保留原值、以默认无凭证配置开放配网；只有显式保存才覆盖。

展示/专注/行情等设备配置不再进入 `config_v2`：由服务端整包（`GET /v1/device/config`，版本号单调递增）下发，`device_config` 组件缓存到 `app_config/devcfg`（自带 `{"schema":1,...}` 标记），`config_sync` 负责拉取/应用/回报（`POST /v1/device/config/ack`）。设备未收到配置包前使用固件内置默认值；`next`/`stocks` 响应携带的 `config_version` 大于本地时触发发现式拉取。

## 配网与绑定流程

```text
首次启动
  └─ AP: Dibao-XXXX（192.168.4.1）→ 配置 WiFi / 后端地址
  └─ POST /v1/device/register（hardware_id=esp32s3-<MAC>）
       ← device_id + device_token + 6 位配对码（10 分钟）
  └─ 屏幕显示配对码 + 二维码 <server>/pair?code=XXXXXX
  └─ 每 3 秒 GET /v1/device/pairing
用户
  └─ 手机连回正常 WiFi，打开 dibao App 输入配对码，或扫屏幕二维码
设备
  └─ 轮询到 bound → 保存 token → GET /v1/device/next
                                  └─ GET /v1/device/config（整包）→ 应用 → POST /v1/device/config/ack
                                  └─ GET /v1/device/stocks（独立刷新本地行情缓存）
```

- 设备不保存账号密码；token 就是设备登录凭证。
- 用户解绑/轮换令牌后，设备收到 401，自动清空注册信息并重新注册；收到 403 时进入配对页。
- 配对码过期自动刷新；门户页也可手动刷新。
- AP 在配网期间保持，WiFi 连接后仍可用 `192.168.4.1` 访问；断网超时进入 APSTA 救援模式。

## 门户接口

门户是单页应用：`/`、`/wifi`、`/settings`、`/pair`、`/status` 都返回同一个 `index.html`，由底部 Tab 切换；`/server` 是 `/settings` 的兼容别名。

| 路径 | 说明 |
| --- | --- |
| `GET /` | 状态页 |
| `GET /wifi` / `POST /api/wifi` | 网络页；`GET /api/wifi/scan` 扫描 |
| `GET /settings` / `POST /api/server` | 设置页：只保存后端地址（地址变化清空令牌重新注册）；展示/专注/行情配置由 App 经服务端整包下发 |
| `POST /api/server/test` | 设备侧请求 `/v1/health` 测试连通性 |
| `GET /pair` / `GET /api/pairing` | 配对码与绑定状态 |
| `POST /api/pairing/refresh` | 刷新配对码 |
| `GET /api/status` | WiFi、配置、链接、内容、设备配置摘要、堆、栈、错误 |
| `GET /reconnect` / `POST /api/reconnect` | 重新连接 WiFi |
| `GET /reset` / `POST /api/reset` | 恢复出厂并重启 |
| `/generate_204`、`/gen_204`、`/hotspot-detect.html`、`/library/test/success` | iOS/Android 配网探测抑制：按各平台期望应答（204 / Success），避免系统强弹自带配网页 |

## 设备 API 契约

```text
POST /v1/device/register   {hardware_id, model, firmware_version}
  → {device_id, device_token, pairing_code, pairing_expires_at, server_time}
GET  /v1/device/me         Bearer
GET  /v1/device/pairing    Bearer → {status: pending|bound|expired, ...}
POST /v1/device/pairing/refresh Bearer
GET  /v1/device/next       Bearer
GET  /v1/device/stocks     Bearer → {refresh_seconds, watch_count, config_version, stocks:[{code,name,alias?,change_pct}]}
POST /v1/device/reaction   Bearer {item_id, value: like|neutral|dislike}
GET  /v1/device/config     Bearer → {version, display{flip,next_interval_sec,night_off{enabled,start,end}}, focus{enabled,sit_minutes,rest_minutes,daily_goal}, market{enabled,red_up}}
POST /v1/device/config/ack Bearer {version}
```

`next` 支持 `item_id`、`title`、`image_url`、`source`、`published_at`、`age_sec`、`open_count`、`config_version`。HTTP 204 表示暂无内容：保留画面、丢弃候选、30 秒后重试，不累计失败。图片必须是 320×240 JPEG，上限 32KiB；失败回退纯色标题。夜间熄屏窗口内（仅绑定后）暂停 `next` 拉取，stocks/presence/config 同步不受影响。

`stocks` 与内容轮播完全独立：设备绑定成功后立即拉取，之后按响应中的 `refresh_seconds`（最小 30 秒）刷新；`watch_count == 0` 时清空本地行情，`watch_count > 0` 但 `stocks` 为空时保留旧缓存。行情请求失败只退避重试，不计入内容连续失败重启计数。新行情在下一张内容渲染时应用。

## 显示与交互

- 1.3/1.9 寸 ST7789 320×240；BOOT 键（GPIO0）单击下一条、双击进入三元评价（喜欢→一般→不喜欢→取消 循环，5 秒无操作：未选恢复轮播、已选提交）。
- 评价暂停轮播，提交反馈 1 秒后恢复；评价期间候选内容等待；底部评价条 3 段（绿/黄/红高亮当前档）。
- 配对页：标题、二维码、配对码、服务器地址、等待提示；二维码依赖 `LV_USE_QRCODE` 与 `LV_USE_CANVAS`。
- 行情左栏逐条滚动，右侧时间+标题；蓝色竖线表示轮播进度。行情来自独立快照，刷新不阻塞内容轮播，新数据在下一张内容渲染时生效。有别名时优先显示别名；涨跌配色与行情开关由配置整包下发（关闭时隐藏左栏、停止轮询）。
- 180° 翻转与轮播间隔来自配置整包（`display.flip` / `next_interval_sec`）：翻转与启动值不同时排定延迟重启，间隔即时生效。
- 夜间熄屏（`display.night_off`）：仅绑定后生效，固定按 UTC+8 折算（可跨零点），窗口内屏幕进入睡眠（SLPIN/SLPOUT）、渲染丢弃、`next` 暂停；窗口结束自动唤醒并全量重绘。行情/在场/配置同步不受影响。

## 诊断

`GET /api/status` 提供：`wifi_status`、`wifi_mode`、`ip`、`ssid`、`ap_ssid`、`config_state`、`config_version`、`display_flip`、`next_interval_sec`、`night_enabled`、`night_window`、`market_enabled`、`red_up`、`screen_off`、`device_id`、`hardware_id`、`pairing`（state/code/expires/user/server）、当前内容、`failures`、`last_error`、`last_http_status`、`heap`、`min_heap`、`largest_free_block`、`ui_stack_free`、`network_stack_free`。

## 验收清单

已完成的软件侧验证：

- 固件构建、主机测试（配置保存/损坏/读取失败/存储不可用、URL 构造、内容协议、状态机、传输故障）、`tools/check_firmware.py`。
- 设备烧录后可连接 WiFi、读取配置并向服务器发起注册（开发机与热点网段不通，实机通信按用户决定暂缓）。

实机待验收：

1. 首次无凭证启动：AP `Dibao-XXXX`、门户可访问、WiFi 保存后保持热点并连接。
2. 服务器地址测试通过，设备注册并显示 6 位配对码 + 二维码；App 输入配对码后设备开始轮播。
3. 单击/双击边界、三元循环与取消（回到未选恢复轮播）、评价提交失败/恢复、评价期间候选等待。
4. 图片 404、超限、尺寸错误、损坏、慢响应；204 保留画面；401 重新注册；403 回到配对。
5. 解绑/轮换令牌后设备回到配对；重新绑定成功。
6. 恢复出厂后回到 AP 配网；固件升级保留 NVS 凭证。
7. 24 小时轮播与断网恢复，观察堆、最大连续块、失败数、丢键数。
8. 配置整包链路（App 改配置 → 设备拉取应用 → 回报版本）、翻转重启生效、夜间熄屏窗口、行情开关与红涨配色；字体分区缺失降级、NFC 碰一碰经 Universal Links 打开 App 当前条目。
