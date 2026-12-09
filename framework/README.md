# Dibao Framework 固件（架构重构版）

> `refactor-final` 方案的完整落地：事件内核 + 单写者状态仓库 + 统一请求代理 +
> 四个领域服务 + 独立解码任务 + LVGL 单一合成器。对外协议、配网门户与
> 分区布局与主工程完全一致（NVS schema 2 可直接继承既有注册与配对）。

## 与主工程的差异

| 维度 | 主工程（lib/app_controller） | framework |
| --- | --- | --- |
| 编排 | 1141 行上帝模块 + 40ms 轮询 | `app_core` 组合根只装配；事件泵 + 最近 deadline |
| 跨任务通信 | volatile 标志 + portMUX 快照 | `event_bus`（类型化）+ `state_store`（单写者 seqlock） |
| 请求簿记 | 11 种 job 的 64 处 pending/id/retry | `net_broker`（端点单飞、超时、401/403 单点广播、按域类型化消息、五级车道） |
| 图片管线 | UI 任务内逐行解码直写 | `media` 任务解码 PSRAM 整帧 → `CONTENT_FRAME_READY` → LVGL 捇指针 |
| 绘制栈 | LVGL 页面 + banner 直写两套 | `display_port` 唯一写屏；banner 为 LVGL 部件 |
| 领域逻辑 | 全部内联在控制器 | `link_svc` / `content_svc` / `market_svc` / `focus_svc`，域间只经事件 |
| 门户 | httpd 直调控制器内部 | `portal` 适配器：命令进总线、状态读快照 |
| 测试 | 4 个纯模型主机测试 | 内核/代理 + 模型 + 传输 + 配置存储（10 项，ASan/UBSan 绿） |

## 构建与验收

```sh
cd framework
~/.platformio/penv/bin/pio run                # 固件 + SPIFFS 门户 + 字体分区
~/.platformio/penv/bin/pio run --target upload
CC=gcc python3 tools/run_host_tests.py --sanitize
python3 tools/check_firmware.py               # 构建契约 + 层依赖规则守卫
```

- 分区表与主工程同一份 `partitions_s3.csv`；NVS 在 `0x9000`，可无损互换。
- 控制台走 USB-Serial/JTAG（`/dev/ttyACM*`，115200），日志与 dev console 同口。
- `sdkconfig.esp32s3` 为生成物；改 `sdkconfig.defaults` 后需删除它再构建。

## dev console（联调自动化入口）

```
wifi <ssid> <pass>   配网（等价门户 /api/wifi）
server <url>         设置后端根地址（仅地址变化时清空令牌重新注册）
testurl <url>        从设备侧同步探测 <url>/v1/health
press                注入一次按键（双击进入评分，单击调分值，5s 超时提交）
enroll               打开 BLE 配对窗口（120s）
refresh              刷新配对码
restart / reset      延迟重启 / 恢复出厂并重启
status               概要状态（不含任何凭证）
```

## 分层与依赖规则（check_firmware.py 强制）

```
main.cpp ─► app_core（组合根：装配 + 启动顺序，无业务判断）
              │
   ┌──────────┼───────────────┬──────────────┐
   ▼          ▼               ▼              ▼
 kernel    sys 服务        领域服务        展示层
(纯C可测) time/config/   link/content/   ui_shell+pages
 event_bus restart_guard  market/focus   banner_view(LVGL)
 state_store metrics      （互不 include） display_port(唯一写屏)
   │          │               │              │
   └──── 事件/快照 ────────────┴──── 命令 ────┘
              ▼
   net_broker ─► net_pool(唯一网络任务,五级车道) ─► net_api(按域类型化)
   media(解码任务,PSRAM 双缓冲整帧)
   适配器: wifi / ble_presence / http_transport / portal / nvs / display_driver
```

1. `kernel` 零 `esp_*` 依赖（主机可测）；
2. 领域服务只允许 `esp_log/esp_err`，禁止互相调用；
3. 展示层不直接写屏、不调领域与网络函数；
4. 门户只读快照、发事件、调配网适配器（server/test 诊断端点除外）。

## 关键事件流

- **内容**：`LINK_BOUND → next → IMAGE(图片车道) → media 解码 → FRAME_READY →
  content_svc 发布快照 → ui_shell 换指针 + banner 部件重建`。
  候选在途（等图/等解码）绝不重发 next——这是图片结果按条目 ID 匹配的前提。
- **401/403**：net_broker 单点广播 `AUTH_EXPIRED/FORBIDDEN`，link_svc 统一善后
  （清注册、回配对页），content/market/focus 订阅 `LINK_RESET` 自清。
- **兜底超时**只识别“彻底丢失”的请求：网络任务串行，慢图与大请求会把低优先级
  车道压后十几秒，轮询类端点兜底 45s，图片 30s。

## 实机验收记录（ESP32-S3 + 生产开发服务器）

- 启动 → WiFi → SNTP → me(200) → 绑定态 → 内容页：next→图→解码→banner ≈ 20s；
- 评分闭环：注入双击 → 评分条 → 调分 → 超时提交 → rate(200) → 切下一条；
- 行情 6 只滚动条、番茄配置/状态上报(200)、BLE IRK 恢复 + 被动扫描 + 配对广播；
- 恢复出厂：全配置清除 → AP 模式 + no_network 页；NVS 备份/恢复（esptool）往返无损；
- 60s 周期指标：事件丢弃 0，应用任务栈余量 ~5300 words，内部堆 ~121KB 稳定。

## 已知边界

- `NimBLE: failed to configure restored IRK`：NimBLE 对恢复的 IRK 打印的错误，
  与主工程同版本驱动行为一致（非本轮引入），不影响扫描与配对。
- BLE 与 iPhone 的完整配对（获取新 IRK）需要真机手机操作，本轮以
  “IRK 恢复 + 被动扫描 + 配对窗口广播”验证到软件边界。
- 注册 409（已绑定硬件重注册）分支经代码审查与传输层主机测试覆盖；
  生产服务器上的既有绑定不允许在线上演练该分支。
