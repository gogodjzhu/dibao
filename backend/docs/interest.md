# 按用户兴趣评分

server 使用 OpenRouter 原生 Decisions API 调用 Jev（默认 `~typesafe/jev-latest`），密钥从 `interest.api_key` 读取，不进入数据库或管理页响应。评分是**用户维度**：同一条共享条目对不同用户可以有不同分数。

## 开关与配置

1. 在 `config.yaml` 填写 `interest.api_key`，重启 server。
2. 用户在「兴趣」页填写偏好与阈值并保存。
3. 用户在自己的订阅源上开启「兴趣过滤」。关闭时该源的条目绕过兴趣条件。

- 阈值范围 0～5，默认 3；阈值 0 仍要求存在有效评分。
- 修改偏好或管理端模型会使旧策略失效并触发重评；只改阈值不重评。
- 「重新评分全部」递增该用户的策略修订号，旧结果立即失效。
- 偏好最多 2000 字；已有过滤订阅时不能清空偏好。

## 评分与推送语义

输入是原标题和该用户当前偏好，不等待翻译，不读正文。六个有序标准对应 0～5：

| 分数 | 含义 |
| --- | --- |
| 0 | 明确不感兴趣或命中排除主题 |
| 1 | 基本无关 |
| 2 | 弱相关 |
| 3 | 相关，可能愿意阅读 |
| 4 | 明显符合兴趣 |
| 5 | 高度符合核心兴趣 |

保存原始小数分数（如 `4.86`），以 `score >= threshold` 比较。待评分、失败、过期策略和未评分条目不推送；无可推送内容时 `next` 返回 204 + `Retry-After: 30`，设备保留画面并稍后重试。

## 后台与故障

- 入库事务提交后唤醒翻译与兴趣队列，不阻塞采集确认。
- 按用户扫描开启过滤的订阅源；领取任务使用租约，服务重启后可恢复。
- 网络错误/超时/服务端错误退避重试；429/503 进入服务级冷却并遵守 `Retry-After`。
- 401/402/403/400/404/422 暂停评分，修复账户、余额或模型后点击「重试失败」恢复。
- 失败不会写成 0 分；成功的 0 分不会因为“仅重试失败”再次调用。
- 关闭订阅过滤不会中断已发出的请求；结果保留但该源推送始终绕过兴趣条件。

## API

用户需登录：

- `GET /api/interest`：偏好、阈值、配置状态、队列状态、开启过滤的订阅数。
- `PUT /api/interest`：更新 `preferences`、`threshold`，可选 `rescore`。
- `GET /api/interest/status` / `POST /api/interest/retry` / `POST /api/interest/rescore`。

管理端隐藏路径下：

- `GET <admin>/api/interest/status`
- `POST <admin>/api/interest/retry`
- `POST <admin>/api/interest/rescore`

订阅接口 `POST /api/feeds`、`PATCH /api/feeds/{id}` 支持 `interest_filter_enabled`。条目列表返回 `interest_score`、`interest_status`、`interest_stale`、`interest_model`、`interest_error` 等字段。

## 验证

自动测试使用本地假评分器，不消耗余额；实机联调需在 `interest.api_key` 配置有效密钥。评分效果与成本由实际偏好和订阅量决定。
