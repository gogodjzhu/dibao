# 采集代理协议 v3

server 不抓取 RSS、文章或条目原图。proxy 主动通过 WebSocket 连接 server，领取任务、上传处理后的 JPEG、提交结果。proxy 不知道租户：任务只携带共享源 ID、URL 和内容规格。

## 部署

server `config.yaml`：

```yaml
mode: server
openapi:
  proxies:
    - id: proxy-01
      token: "replace-with-your-shared-token"
```

proxy 机器使用同一二进制：

```yaml
mode: proxy
proxy:
  server_url: https://rss.example.com
  id: proxy-01
  token: "replace-with-your-shared-token"
  concurrency: 4
  state_dir: data/proxy
  max_cache_mb: 128
  allow_private: false
```

proxy 不需要开放监听端口，只需能向 server 建立出站 WSS/HTTPS，并能访问目标 RSS、文章和图片站点。`server_url` 可以带部署前缀，后面自动追加 `/openapi/v1/...`。

## 认证与连接

- `GET /openapi/v1/proxy/ws` 使用 `Authorization: Bearer <token>`，禁止浏览器 Origin。
- 首消息 `hello`：`{"version":3,"type":"hello","proxy_id":"proxy-01","capacity":4,"capabilities":["fetch","preview","translate"]}`。
- server 校验身份后返回 `welcome`。同一身份只允许一个连接；server 按能力分配任务，同类任务共享该节点的并发容量。
- 心跳为 WebSocket ping/pong（25 秒）；任务进度消息约每 20 秒一次。90 秒无任务进度可回收。

## 任务

| kind | 说明 | 硬截止 |
| --- | --- | --- |
| `fetch` | 抓取一个共享源，返回最多 100 条新条目与处理后图片 | 5 分钟 |
| `preview` | 新增订阅前的真实抓取校验，返回标题、描述、样例条目 | 25 秒 |
| `translate` | 把一批标题交给 proxy 的翻译接口，逐条返回结果 | 30 秒 |

任务公共字段：`id`、`kind`、`lease`、`deadline`、`url`、图片规格、`known_urls`、条件请求头。类型专属数据放在 `payload`。新增类型只需：

1. 在 `internal/protocol` 定义 payload 与常量；
2. proxy 侧 `fetcher.Register(kind, executor)`；
3. server 侧 `collector.kindHandlers` 注册 `validate` / `apply`。

## 结果与重试

- 结果 `id` 在重试时保持不变；server 用任务租约、结果 ID 与内容摘要幂等确认。
- 成功结果：`items`（标题、URL、发布时间、asset）、`images`、`preview` 或 `payload`。
- 图片先 `POST /openapi/v1/assets`（`X-Task-ID`、`X-Task-Lease`）上传，返回 SHA-256 asset；结果只能引用当前任务上传的 asset。
- 无变化的条件请求返回 `not_modified: true`；server 仅在完整结果持久化后保存 ETag/Last-Modified。
- ACK：`accepted` 或 `terminal` 为 true 时 proxy 清理本地缓存；503 表示暂未持久化，应保留并重试；409 表示任务失效，可终止重传。
- proxy 在 `state_dir` 持久缓存未确认结果和图片，连接断开不取消在途采集；重启后恢复上传。

## 安全

- 生产保持 `proxy.allow_private: false`，禁止访问 localhost、私网、链路本地和云元数据地址。
- 图片上传上限 2 MiB，结果消息上限 2 MiB；前置反向代理不能设置更小的请求体限制。
- 反向代理必须放行 `/openapi/v1/proxy/ws` 的 Upgrade，空闲超时至少 90 秒。
