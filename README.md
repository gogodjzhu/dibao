# dibao

多租户 RSS 显示平台：Go 后端 + ESP32-S3 固件。

- **用户平台**：邮箱 + 邀请码注册、订阅 RSS、绑定设备、兴趣偏好、评分与译文展示。
- **管理平台**：隐藏 URL、独立管理员账号；用户/邀请码/共享源/代理/全局配置/审计。
- **采集代理**：server 与 proxy 分离，proxy 主动通过 WebSocket 领任务；RSS、图片和翻译都在 proxy 侧执行。
- **共享源池**：相同 RSS URL 全站只抓取一次，用户各自订阅、别名、兴趣评分与设备数据。
- **设备接入**：ESP32 首次配网后注册设备，屏幕显示 6 位配对码和二维码；用户在网页输入配对码完成绑定，设备拿到 device token 后开始拉取内容。

## 目录

```text
dibao/
├── framework/                        ESP32-S3 固件（PlatformIO + ESP-IDF + LVGL，唯一固件工程）
├── docs/firmware.md                  固件开发与验收
└── backend/
    ├── cmd/server/                   server / proxy 唯一入口
    ├── internal/                     protocol、fetcher、proxy、translator
    ├── server/                       auth、api、collector、interest、translate、web
    ├── web/                          Vite + React + Ant Design（用户端 + 管理端）
    ├── config.yaml / config.proxy.yaml
    └── docs/                         代理协议、兴趣评分、版本说明
```

## 开发环境（devcontainer）

仓库自带 `.devcontainer/`：在 VS Code 里打开 `dibao.code-workspace` 后执行
**Reopen in Container**，即可获得 Go 1.22 + Node 22 + Python + PlatformIO 6.2.0
的完整环境。固件用的 ESP32 串口在容器内按需动态创建，不映射宿主目录。用工作区
文件打开，是为了让 PlatformIO 插件识别 `framework/` 子目录里的固件工程。组成与
串口方案详见 [`.devcontainer/README.md`](.devcontainer/README.md)。

## 快速启动（本地）

```sh
cd backend
cp config.local.example.yaml config.yaml
cp config.proxy.local.example.yaml config.proxy.yaml
make build

# 终端 1：server
./bin/dibao --config config.yaml

# 终端 2：proxy（本机可访问 RSS 即可）
./bin/dibao --config config.proxy.yaml
```

- 用户平台：`http://localhost:8088/`
- 管理平台：`http://localhost:8088/ops-local/`（路径由 `admin.path` 决定，不在用户页面链接）
- 默认管理员：`admin / local-dev-password`（示例配置；生产务必修改）
- 首个用户：管理员登录后创建邀请码，再用邀请码注册。

本地联调示例允许私网 RSS（`rss.allow_private: true`、`proxy.allow_private: true`）。生产配置默认关闭，避免 SSRF。

## 设备接入

1. 烧录固件：`cd framework && pio run --target upload`。
2. 首次启动进入 AP 配网，热点名形如 `Dibao-XXXX`。
3. 手机连接热点，打开 `http://192.168.4.1/`，配置 WiFi 和后端地址。
4. 设备注册成功后屏幕显示 6 位配对码与二维码。
5. 手机连回正常 WiFi，登录用户平台，在「设备」页输入配对码，或打开 `<后端>/pair?code=XXXXXX`。
6. 绑定成功后设备保存 device token，开始请求 `/v1/device/next`。

设备端不保存账号密码；解绑或轮换令牌后，设备会收到 401 并重新进入注册/配对流程。

## 测试

```sh
# 后端
cd backend
make build
go test ./...
CGO_ENABLED=1 go test -race ./...

# 固件
cd framework
pio run
CC=gcc python3 tools/run_host_tests.py --sanitize
python3 tools/check_firmware.py

# 前端
cd backend/web && npm install && npm run build
```

本轮交付已完成软件侧全链路：真实 proxy + 本地假 RSS 的采集/图片/评分/NFC、用户与管理员页面 Playwright E2E、多租户隔离测试、翻译队列实机代理验证。实机硬件 E2E 按用户决定暂缓，设备已烧录过验证固件；验收步骤见 `docs/firmware.md`。

## 安全与部署

- 修改 `admin.path`、管理员密码、`openapi.proxies[].token` 与 `proxy.token`。
- 生产保持 `rss.allow_private: false`、`proxy.allow_private: false`；如需 HTTPS，设置 `server.public_url` 和 `server.cookie_secure: true`，反向代理需放行 WebSocket Upgrade。
- 兴趣评分密钥只放在 `interest.api_key`，不进入数据库或管理页响应。
- 设备令牌只在注册响应返回一次，服务端只存 SHA-256；图片与 NFC 使用随机 capability URL，避免自增 ID 枚举。
