# dibao 重构整合方案书（iOS App + 桌面屏）

版本：2026-12-19 定版 · 2026-12-20 补充缺失页面/状态（配网绑定收尾与失败态、退出/注销确认、配置待同步态、每设备数据独立）· 2026-12-21 按代码核对修订（固定后端地址、内容接口、NFC 跳 App、配置同步与固件评估、取消 72h 清理、三元评价语义、口径补齐）· 基于现有 dibao 生产代码（backend Go + framework 固件，main 26268f7）整合，不推翻重来。
本次修订：固定后端地址烧录、补摘要/正文/阅读时长接口、NFC 跳 App 阅读页、设备配置同步与固件改造评估、取消条目 72h 清理、三元评价/设备端/撤销语义、补齐定版/专注/时区/注销/合规口径。

## 1. 产品定位

一句话：**桌面屏是主角，App 是控制端 + 阅读补充；同时 App 可独立当 RSS 阅读器用。**

- 桌面屏：ambient 显示，320×240 全屏封面图 + 底部 banner（左行情、右标题，中间竖线兼进度），右上专注角标，久坐全屏红闪提醒。信息量刻意小。
- App 三个身份，按优先级：① 设备控制端（配网、配置、专注、行情）；② 屏幕内容的延伸阅读（NFC 碰屏或 App 内点当前卡片，进 App 文章页读全文）；③ 独立 RSS 阅读器（没买设备的人也能刷卡、订阅、阅读，作为邀请制拉新入口）。
- 设计原则：**反时间杀手**。内容有「定版」和「已处理」状态，不做无限流；评价只做三元标注，不做社交、不做推荐流黑箱扩张。

## 2. 核心概念（数据模型）

| 概念 | 定义 | 现有资产 |
|---|---|---|
| 账号内容池 | 用户全部订阅源经兴趣过滤后的条目集合，全账号一份 | 共享 feed 池 + `interest_score` + 阈值（默认 3.0）已上线 |
| 今日邸报（定版批次） | 每天定版一次的固定条数批次，App 刷卡只刷当前批次；可显式加刊 | 新增 `editions` / `edition_items` |
| 设备游标 | 每台设备各自的展示进度（已展示集合、当前条目） | `DeviceItemView` + `current_item_id` 已有 |
| 条目内容 | 卡片简述、文章正文、预计阅读时长 | 新增 `items.summary/body_html/body_text/reading_minutes` 与详情接口 |
| 三元评价 | 喜欢 / 一般般 / 不喜欢，用户×条目唯一一条，记录来源（app/device） | 新建 `item_reactions`，取代旧 1–5 分 `item_ratings` |
| 设备配置 | 每台设备一份服务端整包配置，带版本号、应用回执 | 新增 `device_configs` + `config_version` 机制；关注列表保持账号级 `user_stocks`，不放进设备整包 |
| 专注循环 | 一次「连续在场达久坐阈值 + 离开达休息阈值」记 1 个循环 | BLE 在场 + presence 心跳已有，服务端按段计算 |

池子的真实结构（现有代码核对）：没有物化的「池」表，是四层查询视图——
① 全站共享源池 `sources`/`items`（同 URL 只抓一次，多用户共享）；
② 账号候选池 = 已启用订阅 ∩（该源关闭兴趣过滤，或 `user_item_interests` 评分成功且 ≥ 阈值）∩ 72 小时时间窗；
③ 设备待展示池 = 账号候选池 − 该设备 `device_item_views` 已展示集合，按发布时间倒序取；耗尽后走历史兜底（已展示中挑最久未展示的，放宽时间窗、兴趣条件不变）；
④ 今日定版 = 从账号候选池按 §3 规则取 Top N 的物化快照（新增）。
被过滤条目 = 已订阅但兴趣分低于阈值（或尚未评分成功，两者在轨迹里应区分）。

**清理与保留**：当前 collector 每小时按 `max_age_hours`（默认 72h）调用 `database.Cleanup` 删除过期 `items`，并级联删除 `device_item_views`、`item_ratings`、`item_nfc_opens`、`user_item_interests`，再回收图片文件。为保留阅读轨迹、今日定版与喜欢找回，**本期取消 items 清理**（只保留过期 session / 过期 pending pairing 的清理与图片 GC）。72 小时仅作为候选池与 `next` 的查询窗口，不再删除历史条目。

关键关系：**池子是账号级的，进度是设备级的。** 多台设备从同一账号候选池按各自游标拉取（现有 `GET /v1/device/next` 逻辑不变）。今日定版与 App 处理进度是账号级，桌面屏展示序列是设备级；屏和 App 是两个独立消费面：屏可展示定版外条目，NFC 打开的当前条不受定版限制；屏端展示不改变 App 定版进度，设备端三元评价计入账号评价，若该条目在今日定版中则同步视为已处理。

刷卡评价（含不喜欢）纯记录，不出池、不影响任何选取（2026-12-19 定版口径：过滤只基于兴趣描述）。NFC 语义是「打开屏幕此刻显示的这一条」的 **App 阅读页**（见 §7），不查池子与评价；只校验设备绑定状态与有效 `current_item_id`，去掉现有实现对订阅存在的检查（取消订阅后屏上当前条碰 NFC 不应 404）；未安装 App 时落到移动网页文章页，再引导下载 App。

## 3. 今日邸报：解决「永远刷不完」

借报纸「定版」机制，而不是信息流：

- **定版时间与时区**：按用户本地时区自然日计算（`user_settings.timezone`，IANA，默认 `Asia/Shanghai`；服务端存 UTC 时间戳与 `edition_date`）。每天到用户设定时间（默认 08:00）由服务端定时任务生成；若用户当天在设定时间前首次打开 App，则立即生成并冻结，到设定时间不重生成；即使当天不开 App，服务端也在设定时间生成（用于跨日过期与轨迹）。修改定版时间仅对次日生效（当天尚未定版可立即生效）。`GET /api/edition/today` 幂等：无当日版时按规则生成一次，`(user_id, edition_date, seq)` 唯一约束保证并发只生成一版。
- **定版条目**：从生成时刻「账号候选池 − 该账号已三元评价条目」中取 Top N。排序：兴趣分降序（关闭兴趣过滤/无有效评分的条目排在已评分条目之后）→ 发布时间倒序 → `item_id` 升序。条数 = min(N, 可用条数)，进度条分母 = 实际条数。默认 N=20，可配 10/20/30。不排除桌面屏已展示条目（屏与 App 独立，避免屏一轮轮播把池子抽干）。
- **冻结规则**：`edition_items` 保存展示快照（`item_id/source_id/source_name/title/summary/cover_url/published_at/interest_score/position`）。定版后源更新/删文、改偏好/TAG/严格度、rescore、取消订阅、修改 N 均不增删、不替换、不改写已定版条目和分母，只对下一次定版/加刊生效。条目原文失效时保留快照并显示「原文已失效」。
- **状态口径**：条目在批次中为 `未处理` → `已读未评价`（打开过文章页但未评价）或 `已处理`（三元评价为喜欢/一般般/不喜欢任一种）。顶部阅读条 = 已处理数 / 当前批次总数；完成页条件 = 当前批次全部条目已评价（未评价条目可点「跳过并标一般般」）；仅打开文章页不增加已处理数。
- **读完即止**：刷完当前批次显示完成页「今日邸报已读完」，不自动续杯、不推荐「猜你喜欢」。
- **加刊（显式）**：仅当前批次全部已处理后，完成页提供「加刊一版」。每次加刊生成独立追加批次（同一自然日 `seq = 1,2,...`，默认条数同 N），从「候选池 − 今日所有批次已包含条目 − 已评价条目」按与定版相同规则取 Top N；每个批次有独立固定分母与完成页，顶部标注「加刊第 k 版」，主版进度保持完成。每个自然日最多加刊 2 次；跨 00:00 后不能为前一自然日加刊；轨迹按批次标记。
- **不滚存债务**：次日 00:00（用户时区）旧版未处理/已读未评价条目自动过期，进阅读轨迹留档（记为未评价/过期），不累积欠账。
- 桌面屏不受定版约束：屏按自己的节奏从池子轮播（ambient 本来就不需要读完）；定版只约束 App 刷卡。

## 4. 三 Tab 信息架构

### 4.1 邸报（刷卡 + 阅读）

- 顶部：当前批次阅读条（已处理/定版总数，固定分母）+ 定版时间；加刊批次显示批次号。
- 卡片：来源·时间、封面图（可选）、标题、简述（`summary`，无则省略）、预计阅读时长（左下）、**匹配分**（即原兴趣分，基于兴趣描述算出的一位小数，如 4.2；未评分或该源关闭兴趣过滤时不显示；仅作参考，阈值判定用内部原始分，避免四舍五入边界歧义）。匹配分与用户三元评价命名严格区分。
- 三元评价：右滑=喜欢（红心）、左滑=不喜欢（点踩）、上滑或点中间按钮=一般般（已处理、无强信号）。底部三按钮与手势等价。评价界面提示「评价只记录在你的轨迹中，不影响为你生成的内容」。**撤销**：App 内仅可撤销本客户端最近一次评价一次（提交后 5 秒 Snackbar 或完成页前；撤销 = 恢复评价前状态：无旧评价则删行并回到未处理，有旧评价则恢复旧值），不支持撤销更早历史或跨端撤销；设备端评价不可撤销，重新评价覆盖。
- 点卡片进文章页：数据来自 `GET /api/items/{id}`（封面、来源、时间·时长、标题、正文、三元评价同一份数据）。正文来源：优先 RSS `content:encoded`，没有则用 `description` 摘要并标注「该源仅提供摘要」；不做网页正文抓取。预计阅读时长按正文纯文本长度估算（中文 400 字/分钟、英文 200 词/分钟，向上取整，最小 1 分钟；有译文按译文估算并标注）。「阅读原文」用 `SFSafariViewController`/受限 `WKWebView` 打开原文（可返回正文页）。状态含加载中、失败重试、404/原文已失效。
- 空状态按原因区分：无订阅→引导去「我」添加/推荐源；今日无新条目→提示今天没有新内容；池子被过滤空→展示「过滤后 x/y 条」并提示放宽严格度/调偏好；评分中→提示稍后；今日已读完→完成页+加刊。

### 4.2 设备（多设备管理）

- 设备列表：每台一张卡（状态点、名称、状态名、当前显示标题/封面缩略图）。点进单设备详情。右上「添加设备」。
- 单设备详情：
  - 状态与当前显示（封面+标题+数据时间戳，离线时明示「最后在线 xx」与旧数据标识）
  - 今日专注：循环格 UI（见 §6）+ 按月热力图（按循环数/目标着色）
  - 设置（单页分组）：通用（名称、翻转显示、夜间熄屏开关与时段）/ 显示（轮播间隔 10–120s）/ 专注（开关、久坐阈值、休息阈值、每日循环目标）/ 行情（开关、红涨绿跌切换、股票搜索添加、关注列表滑动删除）
  - 固件版本（只展示，不做 OTA）、复制 NFC 链接、解绑设备
- 关注列表是**账号级**（`user_stocks`），任一设备页的增删改对账号下所有设备生效，不属于设备配置整包。
- 无设备时：添加入口 + 产品介绍（拉新），App 其余功能照常可用。
- 每台设备数据独立：当前显示、专注循环、热力图、设置值、固件版本均为该设备自身数据，不共用样本；离线设备详情明示数据时间戳（最后在线时间），不呈现为实时。

### 4.3 我（账号 + 订阅 + 轨迹）

- 个人信息：头像/昵称/订阅数/阅读数（累计打开文章页去重条目数），点击进编辑页（头像、昵称、邮箱；不收集手机号）。改邮箱需向新邮箱发验证链接，验证成功后替换并注销旧会话，旧邮箱通知。
- RSS 订阅：偏好描述（文本）、兴趣 TAG（正向/反向，新增字段与接口）、过滤严格度三档（宽松 2.5 / 均衡 3.0 / 严格 3.5，写死），实时预览「今日过滤后 x/y 条」（新增 `GET /api/interest/preview`）。订阅源列表（封面、标题、「今日新增 n 条」——仅统计当日 00:00 起发布且进候选池的条目，次日清零不累计欠账；滑动取消订阅）→ 单源页（改名、地址校验三态、兴趣过滤开关、推荐源）。
- 阅读轨迹：全部 / 阅读过（打开过文章页或 NFC 打开过）/ 被过滤（未进入候选池：未评分/评分失败/低于阈值）三个过滤开关；列表项含封面、标题、来源、时间、三元评价、被过滤蒙版标识；点进文章页。喜欢过的条目可在此找回（评价的可见回报）。
- 账号：邮箱+邀请码注册/登录（`registration_open`/`invite_required` 由管理端控制；本期按邀请制拉新，若开放注册由管理端开启并提示）。
  - 退出登录：二次确认弹窗（说明设备与订阅数据保留在账号下，重新登录恢复），确认后回登录页。
  - 注销账号：App Store 硬性要求，「我 → 账号 → 注销账号」两级可达；独立确认页，明示后果（全部设备解绑、个人数据删除、不可恢复），需输入密码或验证码确认后执行 `DELETE /api/me`（事务删除个人数据并 revoke 全部设备）；失败留在确认页报错，不静默退出。
- 合规：App 内提供隐私政策/用户协议入口；提供「举报此文章 / 屏蔽此来源」；Info.plist 补齐 Bluetooth、Local Network、HotSpot Configuration 权限文案与本地 HTTP 的 ATS 例外；内容为第三方 RSS，需有 UGC 处置入口。

## 5. 配网与绑定

**固定后端地址**：后端根地址 `CONFIG_DEFAULT_SERVER_URL` 在编译期烧录进固件（写入 `sdkconfig.defaults` 的生产地址），不允许用户/App/门户覆盖修改。首次启动与恢复出厂都使用该值；移除门户 `/api/server` 对服务器地址的编辑（改为只读展示）及 `link_svc` 中 `LINK_SETUP`「请打开配网页面填写后端地址」分支。设备联网并通过 SNTP 校时后自动 `/v1/device/register`，随后屏幕显示配对码/QR。

现有固件链路：无网→开热点 `Dibao-XXXX`（WPA2，默认密码 `dibao1234`，编译期固定）+ portal；联网→向后端注册→屏幕显示配对码+QR（`{server}/pair?code=xxxxxx`）；用户 claim 绑定。App 流程顺着它走，不另造：

1. 点「添加设备」→ 引导页：按设备屏幕显示分叉（未配网显示热点 / 已联网显示配对码/QR），不做「先 ping 192.168.4.1 猜状态」。已配网设备断网后 60s 才开救援热点，App 引导区分。
2. **屏幕显示热点名（未配网）**：
   - 屏幕与 App 引导同时展示热点名与密码（默认 `dibao1234`；iOS 加入 WPA2 热点必须提供密码）。
   - App 用 `NEHotspotConfiguration` 弹出系统确认加入 `Dibao-XXXX`（需 Hotspot Configuration 能力、Local Network 权限、ATS 允许 `http://192.168.4.1`）。
   - 加入后 App 原生页面串行调用 portal API：`GET http://192.168.4.1/api/wifi/scan`（同步阻塞约 2–4s，需解析 HTTP 200 下的 `error` 字段）→ `POST /api/wifi {ssid,password}`（异步立即返回 ok）。
   - App 每秒轮询 `GET /api/status` 最多 20 次，直到 `wifi_status == 2 && ssid == 目标`；超时提示密码错误/重试。
   - **固件修改**：STA 拿到 IP 后延迟约 2 秒把 WiFi 模式从 APSTA 切回 STA（关闭热点），手机自动回到家庭 Wi-Fi/蜂窝网络；STA 60s 内断开仍按现有逻辑开启救援 AP。App 成功后可调用 `removeConfiguration` 清除热点配置。配网完成后门户停止或为 `/api/reset` 等写接口加一次性 token 保护。
3. **屏幕显示配对码/QR（已联网未绑定）**：6 位配对码 10 分钟 TTL（过期设备自动 `pairing/refresh` 12/min 限流）+ QR `{server}/pair?code=xxxxxx`（固件需开 quiet zone 或全屏展示，提升可扫性）。App 扫 QR 解析 code 或手输 6 位码 → 确认页（待绑定接口不返回设备名，确认页允许输入/确认设备名并随 claim 提交；可显示型号与硬件标识后缀）→ `POST /api/devices/claim`（登录态、一次性、20/min/IP 限流；404/410 给出重试提示）完成绑定。
4. 绑定后进入该设备详情，提示做 BLE 在场配对（专注功能，现有 enroll 流程，可跳过）。注意 AP 与 BLE 名称后缀来自不同 MAC 可能不一致；iPhone 需去系统蓝牙设置手动配对，设备开窗 120s、后端命令 TTL 5min，窗口开启约 1 分钟内延迟；保留可跳过。

两条路径的收尾与失败态（设计稿必须覆盖，不许断头）：

- **配网中/失败**：提交 Wi-Fi 后进等待页（设备连接中，超时上限明示；配合每 1s 轮询 `/api/status`、最多 20 次）；密码为空时提交按钮禁用。失败分因提示：密码错误（回密码页重试）、信号太弱/5G 不兼容（提示选 2.4G 网络）、超时未连上（引导看设备屏幕是否仍显示热点名，重新加入热点再试）；失败不丢已选 SSID。
- **配网成功**：设备联网注册、屏幕切配对码后，App 自动衔接到绑定确认（第 3 步），不让用户自己找入口；衔接超时则提示手动扫码/输码。
- **绑定失败**：配对码过期/已被使用/输错分别提示，过期时引导看设备屏幕上的新码（固件 `pairing-refresh` 已有），不要求重启设备。
- **绑定成功**：成功页给设备命名（默认名可改，如「办公室」），确认后落点为该设备详情，并衔接 BLE 在场配对提示（可跳过）。

## 6. 专注：奖励循环，不奖励久坐

- 在场判定沿用 BLE：手机在屏附近 = 人在桌边工作（防抖 3s、`away_timeout_seconds` 默认 60s 为离开判定，不是休息阈值）。UI/文案注明「基于手机在附近的估算，不构成考勤」。
- **循环定义**：连续在场 ≥ 久坐阈值（`sit_minutes`，默认 45）→「已坐满」（屏端开始红闪）；离开判定成立后进入「休息中」，红闪停止并开始休息倒计时；连续休息 ≥ 休息阈值（`rest_minutes`，默认 5 分钟）记 1 个完整循环，回到空闲。提前离开（未达久坐阈值）不计数不惩罚，重新累计；坐满后休息不足阈值又回来：本次休息取消，重新从 0 累计在场。提醒中离开并休息够，同样计数。
- **断档/离线**：现有心跳 60s、启动首跳延迟 60s、状态翻转立即上报、服务端断档超 90s 切新段。断档超 90s、设备离线、专注未配对/关闭期间视为数据缺失：关闭当前段，不补计在场/休息/循环；重新上线从零计时。App 显示「数据缺失」与最新同步时间；未配对时专注区显示去配对入口，不展示 0 循环误导。
- **跨午夜**：循环归属休息完成时刻的自然日（用户本地时区）；在场时长按实际分钟切分到两日。
- **屏端红闪**：久坐阈值到达即全屏红闪（2s 亮/2s 灭）直到离开判定成立（absent 防抖，约 60s），与 5 分钟休息倒计时互相独立。
- 每日循环目标可配（`daily_goal`，默认 6），放在设备设置「专注」组；当日目标在用户本地时区 00:00 定格为快照（`device_focus_daily.goal_snapshot`），当天改目标仅对次日生效，历史按当时目标定格。
- **UI 不用圆环**（圆环天然表达「总量越多越好」），改**循环格**：一排 N 个圆角段格（N=目标数），已完成=实心绿，当前段=格内填充比例表示本段在场进度（已坐满未离开满格闪烁/变色），休息中=当前格转蓝并显示休息倒计时；超过目标在最后一格显示「+k」溢出角标。格下小字：本段已坐 xx 分钟 · 今日在场共 x 小时（次要信息）。
- 热力图：按当日 `循环数/当日目标快照` 着色：0=空白、1–49% 浅、50–99% 中、100% 达标、>100% 超标记（同深色+角标，颜色与标记双编码）；提供 `GET /api/devices/{id}/focus?month=YYYY-MM`。心跳粒度 60s，循环统计验收容差 ±2 分钟/段。
- 屏端表现保持现状：右上「专注 mm:ss / 离开」角标；久坐触发全屏红闪（2s 亮/2s 灭）直到离开判定成立。

## 7. 设备状态机、配置同步与 NFC

**设备状态（仅已绑定设备进入列表）**：未配网、待绑定属于 §5 添加流程引导步骤，不出现在设备列表。已绑定设备按优先级判定：
| 状态 | 判定 | App 表现 |
|---|---|---|
| 异常 | 配置应用连续失败 ≥3 次、注册冲突(409) 或固件版本低于最低支持版本 | 黄点+原因+处理入口（重试/重新绑定/提示 USB 升级） |
| 离线 | 最近心跳超时（`last_seen > 180s`） | 红点，显示最后在线时间与最后显示画面（标注旧数据） |
| 夜间熄屏 | 在线且设备本地时间处于熄屏时段 | 灰点+月亮标，配置照常可改 |
| 在线 | 最近心跳/config 轮询/next 在 180s 内 | 绿点，当前显示实时 |

被解绑（401/403）后固件按现有逻辑清注册信息自动重新注册进入待绑定，旧设备记录从列表移除并提示重新添加；异常原因由设备心跳/ack 上报与后端状态记录。

**配置同步（整包 + 版本号）**：
- 后端每台设备存一份 `device_configs`：业务配置 JSON + 单调递增 `config_version` + `applied_version` + `sync_state` + `last_config_error`。
- 整包字段（只含用户可配与设备行为项，JSON 含 `schema_version/config_version/updated_at`）：`display {flip, next_interval_s}`（间隔统一 **10–120s**，原稿 5–120s 与固件 10–600s 冲突，取折中并修改固件上限）、`night_sleep {enabled, start, end}`、`focus {enabled, sit_minutes, rest_minutes, away_timeout_seconds, rssi_threshold, daily_goal}`、`market {enabled, red_up}`。设备名称仍走 `PATCH /api/devices/{id}`；关注列表走账号级 `/api/stocks`。
- **绝不进入整包**：`api_base_url`、`wifi_ssid/password`、`device_id/token` 等本地凭证；设备门户不再本地修改显示项，避免与服务端双写。
- 同步流程：设备绑定后每 60s 发独立心跳 `POST /v1/device/heartbeat`（返回 `config_version/server_time`）；设备发现版本不一致 → `GET /v1/device/config` 拉整包 → 校验应用并持久化 → `POST /v1/device/config/ack {config_version, ok, error}`；失败保留旧配置并下次心跳重试。App 修改任一项即生成新版本，页面显示 待同步（离线排队）/ 同步中 / 已同步 / 同步失败；离线改配置不报错，上线后自动下发。翻转显示、行情配色、熄屏等由新固件运行时应用，不再重启；配置改动一个心跳周期（约 60s）内生效。
- **待同步态必须可见**：`config_version > applied_version` 时，设备列表卡与设备设置页顶部显示「配置待同步（设备上线后自动下发）」；同步失败显示失败原因与重试入口。离线设备改设置不拦截，但保存后立即出现待同步提示，不让用户误以为已生效。
- 旧固件兼容：本期不做 OTA，旧固件不支持配置同步与三元评价；App 在设备详情检测 `firmware_version` 低于最低支持版本时提示 USB 烧录升级。

**NFC**：
- NFC 物理标签写死固定 302 地址 `/n/{slug}`（不改），`slug` 绑定物理设备，解绑/换主清空当前指向、重新绑定同一设备复用 `slug`。
- 302 目标从「原文 URL」改为 **App 阅读页**（Universal Link，如 `https://{server}/a/{item_id}`；未安装 App 时落移动网页文章页，登录后可读全文并引导下载）。
- 只校验设备 `status=active` + 已绑定 + `current_item_id` 指向有效条目，不查订阅是否存在；条目无效/已解绑返回 404 或提示页。记录 `item_nfc_opens`；在 App 内打开计入轨迹「阅读过」，若条目在今日定版中同步记已读（不改变已处理数）。
- 设备通过 `POST /v1/device/current {item_id, shown_at}` 回报实际渲染条目（next 下发记录 `current_item_id` 并保留兼容），App 展示真实当前显示。

## 8. 过滤与评价的边界（本期定死）

- 过滤只基于兴趣描述 + 正向/反向 TAG + 严格度（阈值写死 宽松 2.5 / 均衡 3.0 / 严格 3.5，`score >= 阈值` 通过；现有 interest 服务扩展）。算法保持黑箱；卡片与轨迹展示「匹配分」（0–5 一位小数，仅参考，内部原始分判定阈值）。偏好/TAG/严格度修改只影响下一次定版/加刊，不改已冻结批次；`GET /api/interest/preview` 实时返回「今日过滤后 x/y 条」（注明时区与口径）。未评分/评分中/评分失败不展示匹配分。
- 三元评价本期只做记录与列表展示（轨迹可查、喜欢可找回），不参与过滤与排序；UI 明示该口径。schema：`item_reactions(user_id, item_id, reaction ENUM(like,meh,dislike), source ENUM(app,device), device_id nullable, created_at, updated_at)`，唯一键 `(user_id,item_id)`，最新评价覆盖并更新来源/时间；设备端不允许撤销。
- **设备端接口与单键交互**：废除 `/v1/device/rating`（旧 1–5 分、同设备同条目唯一），新增 `POST /v1/device/reaction {item_id, reaction}`（Device Bearer，服务端由设备反查 `user_id`，校验条目存在且属于该用户当前条目/订阅，写入 source=device，覆盖同用户同条目评价）。单 BOOT 键：单击下一条不变；400ms 内双击进入评价态（暂停轮播）；评价态每次单击（间隔≥200ms）在 `喜欢 → 一般般 → 不喜欢 → 取消(退出)` 循环；5s 无操作：选中非取消态则提交，取消/0 退出恢复轮播；提交后 1s 反馈恢复。底部 2px 评分条改为 3 段（喜欢红、一般般灰、不喜欢蓝）显示当前选择。
- 产品未上线，数据库完全重建：先确认线上无待保留真实用户数据与在线设备；清库范围含用户、邀请码、会话、订阅、设备/游标、评价、presence 等，管理员与共享源按需重建；所有设备需重新配网注册，已贴 NFC 标签随设备重新绑定复用 slug。代码不保留旧 `item_ratings`、旧 `/v1/device/rating`、旧 pomodoro 兼容字段与协议分支；现有 Web 用户端/管理端同步改造，协议版本递增，旧固件须 USB 烧录升级。

## 9. 后端增量

**完全复用/小幅扩展（路径以现有代码为准）**：auth（`GET /api/auth/config`、`POST /api/auth/register|login|logout`、`GET /api/me`、`POST /api/me/password`；Cookie 会话 `dibao_session`，App 用 Cookie jar，写请求带/省略 Origin 均按现有 SameOrigin 规则）、feeds（`GET/POST /api/feeds`、`POST /api/feeds/preview`、`PATCH/DELETE /api/feeds/{id}`（PATCH 改 alias/enabled/interest_filter_enabled，不含 URL）、`POST /api/feeds/{id}/refresh`、`GET /api/feeds/{id}/items`、`POST/DELETE /api/feeds/{id}/cover`）、devices（`GET /api/devices`、`POST /api/devices/claim`、`PATCH /api/devices/{id}`、`POST /api/devices/{id}/unbind`）、interest（`GET/PUT /api/interest`、`GET /api/interest/status`、`POST /api/interest/retry|rescore`）、stocks（`GET/POST /api/stocks`、`PATCH/DELETE /api/stocks/{id}`）、pomodoro/presence（`GET/PUT /api/devices/{id}/pomodoro`、enroll 相关；设备 `GET/POST /v1/device/presence`）、设备 register/me/pairing/pairing-refresh/next/stocks、NFC 302。`openapi.yaml` 需补全用户/设备 API，不再只有 proxy 协议。

**新增/修改**：
- **内容字段与接口**：`items` 增加 `summary`（RSS description 纯文本摘要）、`body_html`（content:encoded/description）、`body_text`（纯文本，用于阅读与估算）、`reading_minutes`；扩展采集/代理同步协议携带这些字段并入库（翻译暂只译标题）；新增 `GET /api/items/{id}` 返回条目详情（含 `summary/body_html/body_text/reading_minutes/cover_url/source_name/published_at/translation_status/reaction/read_at`）；`GET /api/feeds/{id}/items` 列表补 `summary/reading_minutes`。
- **今日定版**：`GET /api/edition/today`（幂等）、`POST /api/edition/extra`（加刊）；表 `editions(id,user_id,local_date,seq,kind,target_n,generated_at,status)`、`edition_items(edition_id,item_id,position,snapshot_json,state,processed_at)`。
- **评价与轨迹**：`POST /api/items/{id}/reaction`、`DELETE /api/items/{id}/reaction`（撤销最近一次 App 评价）、`GET /api/history?filter=all|read|filtered`。
- **设备配置与心跳**：`GET/PUT /api/devices/{id}/config`；设备侧 `POST /v1/device/heartbeat`、`GET /v1/device/config`、`POST /v1/device/config/ack`、`POST /v1/device/reaction`、`POST /v1/device/current`。`devices` 表增加 `config_version/applied_version/config_sync_state/last_config_error/current_shown_at` 或独立 `device_configs`。
- **专注**：`user_settings`/设备设置增加 `rest_minutes`(默认5)、`daily_goal`(默认6)；新增表 `device_focus_daily(device_id,date,goal_snapshot,cycles,present_seconds,...)` 与循环明细/聚合；`GET /api/devices/{id}/focus?month=YYYY-MM`。presence 设置的唯一来源改为设备配置整包，`GET /v1/device/presence` 只保留配对命令与状态，`POST /v1/device/presence` 只报 `{status}`+配对回执（协议版本递增）。
- **账号/资料**：`PATCH /api/me`（昵称/头像）、`POST /api/me/avatar`、`POST /api/me/email/change`+确认；`DELETE /api/me`（密码校验，事务按依赖顺序删除 users/sessions/user_settings/subscriptions/user_stocks/user_item_interests/devices/device_item_views/item_nfc_opens/item_reactions/device_configs/device_pomodoro_*/device_presence_segments/device_focus_daily/editions 等，调用 `RecomputeSourceEnabled`，清理自定义封面文件，并 revoke 全部设备）。
- **偏好与行情**：`GET /api/interest/preview`；`user_settings` 增加 `timezone/edition_time/top_n/interest_tags_pos/interest_tags_neg/strictness/rest/daily_goal`；`GET /api/stocks/search?q=`。
- **NFC**：`/n/{slug}` 302 目标改为 App Universal Link/移动文章页（见 §7）。
- **清理策略**：移除 collector 对 `items` 的 72h `Cleanup` 删除及级联删除，保留过期 session/pending pairing 清理与图片 GC；72h 仅用于候选池/next 查询。
- **表结构重建**：按新 schema 重建（items 新字段、editions/edition_items/item_reactions/device_configs/device_focus_daily、user_settings/devices 新字段、删除 item_ratings 与旧 pomodoro 字段）；不保留兼容/适配逻辑；SQLite/MySQL 均提供重建脚本（不能只依赖 AutoMigrate 删列）。

## 10. 非目标（本期不做）

OTA 升级、订阅源快速添加入口优化、原文网页正文抓取（正文仅来自 RSS content:encoded/description）、行情数据可靠性/授权、阅读轨迹搜索、评价驱动推荐、多人共享设备、旧固件兼容迁移。

## 11. 落地顺序与验收

1. **后端/协议**：items 内容字段与 `GET /api/items/{id}` + 协议扩展；数据库按新 schema 重建（定版/三元评价/轨迹/设备配置/专注表）；取消 72h 清理；NFC 跳 App；账号资料与注销。验收：无兼容代码残留；定版分母固定、跨日过期正确、并发幂等；72h 外历史轨迹与喜欢找回仍可查；内容字段入库且详情接口可用。
2. **固件改造**（见 §12）：固定后端地址与配网热点关闭、二维码静区、配置整包拉取/应用/ack/心跳、运行时翻转、熄屏、行情配色/开关、轮播范围、三元评价、当前显示回报。验收：配置改动一个心跳周期内生效、失败保留旧配置并重试；热点成功关闭且断网恢复救援；三元评价/撤销链路；NVS/分区余量与 `check_firmware.py` 通过。
3. **iOS App**：三 Tab + 刷卡/文章页 + 设备列表/详情/设置 + 配网分叉流程。验收：无设备可独立阅读；有设备全流程走通；离线改配置上线自动同步；注销与举报入口可达。
4. **专注循环**：服务端循环计算 + 循环格 UI + 热力图。验收：模拟在场段算出的循环数与人工预期一致（容差 ±2 分钟/段），断档/休息不足/跨午夜用例通过。

## 12. 固件改造评估（framework/）

现状资源约束：4MB flash（factory 余量约 251KB）、NVS 24KB、字体分区余量约 625KB；`check_firmware.py` 固定板型/分区/组件注册与层规则（服务层不得跨服务调用、组件需在 CMakeLists 自注册）；无 OTA，需 USB 烧录。

| 项目 | 现状 | 改造内容 | 规模 | 风险/说明 |
|---|---|---|---|---|
| 固定后端地址 | Kconfig 已有 `DEFAULT_SERVER_URL` 但默认空；门户 `/api/server` 可改 URL 并清 token；`link_svc` 有 `LINK_SETUP` 分支 | 生产 `sdkconfig.defaults` 烧录地址；门户服务器地址只读/移除编辑；删除 LINK_SETUP 分支；URL 变更不再清 token | S | 恢复出厂需回落到烧录地址 |
| 配网热点与密码 | AP 常驻 APSTA，屏幕不显示密码；QR 96×96 无 quiet zone | STA 拿到 IP 延迟约 2s 切 STA 关闭 AP（断网 60s 恢复救援 AP）；屏幕/App 显示固定密码 `dibao1234`；QR 开 quiet zone 或全屏；门户写接口加保护 | M | 需实机验证 iOS 加入/回原网络时序 |
| 配置同步整包 | 仅本地 `config_v2`（display_flip/next_interval_ms）；无版本/ack/心跳响应 | 扩展本地配置模型/存储（新增字段与 `config_version/applied_version`）；`net_api/link_svc` 新增 heartbeat/config/ack 端点、lane 与超时；应用失败保留旧配置重试；NVS 保存 | M–L | NVS 24KB 需容量预算；组件 CMakeLists 与层规则 |
| 运行时翻转 | `display_flip` 启动初始化 MADCTL，保存后 1.8s 重启 | `display_driver` 增加运行时写 `0x36` MADCTL 并重绘当前屏；`config_service` 事件触发 | S–M | 需确认 LVGL 坐标与刷新一致性 |
| 轮播间隔范围 | 校验 10–600s，spec 原写 5–120s | 统一为 10–120s：改校验上限、旧值 clamp 到 120s；保留 10s 下限与 20 条行情静态预算（默认 60s） | S | 若产品坚持 5s 需重算 `ui_limits.h` 行情条数 |
| 夜间熄屏 | 无熄屏配置/时区/显示关闭；无背光 GPIO | 增加本地时区（SNTP + 配置偏移/时区）与时段判断；发送 Display Off/黑帧休眠；熄屏期间保持联网心跳/专注统计；按键/久坐红闪/配对/错误页唤醒 | M | 无背光脚时只能黑屏/Display Off，功耗收益有限，需实机确认 |
| 行情开关/红涨绿跌 | 颜色写死绿涨红跌；无开关；关注列表账号级 | `banner_view` 按配置着色、按 `market.enabled` 隐藏/显示行情区；服务端 stocks 保持账号级 | S–M | 配网门户股票页同步配色说明 |
| 三元评价 | 1–5 分、5 段条、`content_api_rate`、单键 0–5 循环 | FSM 改 喜欢/一般般/不喜欢/取消；`page_content` 3 段条（红/灰/蓝）；`content_api` 改 `/v1/device/reaction` | S–M | 保留双击进入、5s 提交、1s 反馈、暂停轮播 |
| 当前显示回报 | 仅 next 时服务端写 `current_item_id` | 渲染完成后 `POST /v1/device/current {item_id, shown_at}` | S | 离线重试不阻塞展示 |
| 专注配置迁移 | 设置走 `/v1/device/presence` 四字段；无 rest/daily_goal | 专注配置改由设备配置整包下发（含 rest_minutes/daily_goal），presence 仅报心跳与配对回执 | S–M | 协议断代，旧固件需升级 |
| 二维码/引导页 | QR 无静区；屏幕未显示热点密码 | 开 quiet zone 或调整布局/字号；热点页显示密码；补充屏幕状态文案 | S | 需 iOS 相机实测扫码率 |

固件整体约 **10–15 人日**（不含实机验收与 iOS 联调），其中配置同步占大头；升级后必须运行 `pio run`/`check_firmware.py` 并留足 flash/font/NVS 余量。App 与固件需同步发版，旧固件由 App 提示 USB 烧录升级。
