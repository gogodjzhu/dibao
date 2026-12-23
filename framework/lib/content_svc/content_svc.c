/* 内容服务实现：控制器内容段 + receive_results 的 next/reaction 分支移植。
 * 图片解码经 media 任务异步完成，UI 任务只消费“帧就绪”事件。
 * 候选相位机：NONE → META(拿到条目) → IMAGE_WAIT → FRAME_WAIT → READY。
 * 展示时长与夜间熄屏由设备配置整包（device_config）驱动。 */
#include "content_svc.h"
#include "config_service.h"
#include "config_sync.h"
#include "content_fsm.h"
#include "device_config.h"
#include "event_bus.h"
#include "kernel.h"
#include "link_svc.h"
#include "media.h"
#include "net_broker.h"
#include "restart_guard.h"
#include "state_store.h"
#include "system_state.h"
#include "time_service.h"

#include <esp_err.h>
#include <esp_log.h>
#include <sdkconfig.h>
#include <stdlib.h>
#include <string.h>

#define CONTENT_RETRY_MS        5000
#define CONTENT_NO_CONTENT_MS   30000
/* 夜间熄屏期间的拉取退避：时间到点后自动恢复 */
#define CONTENT_NIGHT_RETRY_MS  5000
/* 退役帧延迟释放：确保 LVGL 已完成一次带旧帧的渲染 */
#define FRAME_RETIRE_MS         600

static const char *TAG = "CONTENT";

/* 三元评价取值：索引与 content_fsm 的 rating 一一对应（1~3） */
static const char *const REACTION_VALUES[4] = {NULL, "like", "neutral", "dislike"};

enum { CAND_NONE = 0, CAND_META, CAND_IMAGE_WAIT, CAND_FRAME_WAIT, CAND_READY };

static struct {
    app_state_t fsm;                 /* 展示/评分状态机 */
    bool has_content;                 /* 屏上有内容 */
    bool no_content_hint;             /* 后端 204：等待页提示 */
    bool submit_ok;
    int last_error;                  /* esp_err_t 数值 */
    int last_http_status;
    int64_t last_success_ms;
    content_outcome_t outcome;
    content_item_t shown_item;       /* 屏上条目（发布给门户/UI） */

    /* 当前候选 */
    bool has_candidate;
    int cand_phase;
    content_item_t cand_item;
    int cand_image_err;
    int cand_decode_err;
    bool cand_frame_ready;
    int8_t cand_frame_slot;

    /* 屏上帧与待释放的退役帧 */
    int8_t shown_slot;
    bool has_frame;
    bool retire_pending;
    int8_t retire_slot;

    int64_t retry_at;
    int64_t shown_at;
    int progress;
    bool online;
} s;

static bool link_bound(void)
{
    link_snapshot_t link;
    if (!state_read(LINK_STATE_DOMAIN, &link, sizeof(link))) return false;
    return link.state == LINK_BOUND;
}

static bool online_now(void)
{
    system_state_t system;
    if (state_read(SYSTEM_STATE_DOMAIN, &system, sizeof(system))) s.online = system.online;
    return s.online;
}

/* 夜间熄屏窗口：只在绑定后生效；未校时（无 RTC）不熄屏，避免错误时段关屏。 */
static bool night_active(void)
{
    if (!link_bound()) return false;
    int64_t epoch_ms;
    if (!time_service_epoch_ms(&epoch_ms)) return false;
    device_cfg_t cfg;
    device_config_get(&cfg);
    return device_model_night_active(&cfg.display.night_off,
                                     device_model_minutes_utc8(epoch_ms));
}

static void publish(void)
{
    content_snapshot_t snapshot = {
        .view = s.fsm.view,
        .item_id = s.has_content ? s.shown_item.id : 0,
        .outcome = s.has_content ? s.outcome : CONTENT_OUTCOME_NONE,
        .last_error = s.last_error,
        .last_http_status = s.last_http_status,
        .last_success_ms = s.last_success_ms,
        .network_busy = broker_busy(NET_EP_NEXT) || s.fsm.view == APP_SUBMITTING,
        .has_content = s.has_content,
        .no_content = s.no_content_hint,
        .submit_ok = s.submit_ok,
        .progress = s.progress,
        .frame_slot = s.has_frame ? s.shown_slot : -1,
    };
    if (s.has_content) {
        snprintf(snapshot.title, sizeof(snapshot.title), "%s", s.shown_item.title);
        snprintf(snapshot.published_at, sizeof(snapshot.published_at), "%s", s.shown_item.published_at);
        snapshot.freshness_known = s.shown_item.freshness_known;
        snapshot.age_sec = s.shown_item.age_sec;
        snapshot.open_count = s.shown_item.open_count;
    }
    snapshot.rating = s.fsm.rating;
    state_publish(CONTENT_STATE_DOMAIN, &snapshot, sizeof(snapshot));
}

/* ---------- 帧槽生命周期 ---------- */

static void retire_fire(void *ctx)
{
    (void)ctx;
    if (s.retire_pending) {
        media_slot_release(s.retire_slot);
        s.retire_pending = false;
    }
}

/* ---------- 请求与展示 ---------- */

static void try_display(uint64_t now);

static void request_next(uint64_t now)
{
    if (!link_bound()) { s.fsm.next_requested = false; return; }
    if (!config_service_https_ready()) { s.retry_at = now + 2000; return; }
    /* 夜间熄屏：暂停拉取下一条（fsm.next_requested 保持，时间到点自动恢复） */
    if (night_active()) { s.retry_at = now + CONTENT_NIGHT_RETRY_MS; return; }
    s.fsm.next_requested = true;
    if (!online_now() || broker_busy(NET_EP_NEXT) || (int64_t)now < s.retry_at) return;
    if (!broker_request(NET_EP_NEXT, NULL, 0)) {
        s.retry_at = now + 1000;
        return;
    }
    /* 提交成功：结果回调推进相位机 */
}

static void clear_candidate(void)
{
    if (s.cand_phase == CAND_IMAGE_WAIT) broker_cancel(NET_EP_IMAGE);
    if (s.cand_phase == CAND_FRAME_WAIT) {
        /* 解码在途：其帧事件会被当作迟到丢弃并释放槽位 */
    }
    s.has_candidate = false;
    s.cand_phase = CAND_NONE;
    s.cand_image_err = 0;
    s.cand_decode_err = 0;
    s.cand_frame_ready = false;
    s.cand_frame_slot = -1;
}

static void clear_all(void)
{
    broker_cancel(NET_EP_NEXT);
    broker_cancel(NET_EP_IMAGE);
    broker_cancel(NET_EP_REACTION);
    clear_candidate();
    if (s.has_frame) {
        /* 屏上帧退役：等一拍让 LVGL 完成最后一次引用后归还 */
        if (s.retire_pending) media_slot_release(s.retire_slot);
        s.retire_slot = s.shown_slot;
        s.retire_pending = true;
    }
    s.has_frame = false;
    s.shown_slot = -1;
    s.has_content = false;
    s.no_content_hint = false;
    s.outcome = CONTENT_OUTCOME_NONE;
    s.fsm = (app_state_t){.view = APP_EMPTY};
    s.progress = 0;
    publish();
}

static void handle_action(app_action_t action, uint64_t now)
{
    if (action == APP_ACTION_NEXT) {
        request_next(now);
    } else if (action == APP_ACTION_RATING) {
        publish();   /* 视图进入评分态，shell 绘制评分条 */
    } else if (action == APP_ACTION_RESTORE) {
        publish();
    } else if (action == APP_ACTION_SUBMIT) {
        struct { uint32_t tag; char value[8]; } req = {0};
        req.tag = s.fsm.item_id;
        if (s.fsm.rating >= 1 && s.fsm.rating <= 3)
            snprintf(req.value, sizeof(req.value), "%s", REACTION_VALUES[s.fsm.rating]);
        if (online_now() && req.value[0]
            && broker_request(NET_EP_REACTION, &req, sizeof(req))) {
            publish();
        } else {
            restart_guard_record_failure();
            s.last_error = ESP_ERR_INVALID_STATE;
            app_state_rating_done(&s.fsm, now);
            s.submit_ok = false;
            publish();
        }
    }
}

static void try_display(uint64_t now)
{
    if (!s.has_candidate || s.cand_phase != CAND_READY) return;
    if (!link_bound()) return;
    if (s.fsm.view != APP_NORMAL && s.fsm.view != APP_EMPTY) return;
    if (s.fsm.click_pending) return;

    content_outcome_t outcome = CONTENT_OUTCOME_IMAGE;
    if (!s.cand_item.image_url[0]) outcome = CONTENT_OUTCOME_NO_IMAGE;
    else if (s.cand_image_err != ESP_OK) outcome = CONTENT_OUTCOME_DOWNLOAD_FALLBACK;
    else if (!s.cand_frame_ready) outcome = CONTENT_OUTCOME_DECODE_FALLBACK;

    bool show_frame = outcome == CONTENT_OUTCOME_IMAGE;
    int8_t prev_slot = s.has_frame ? s.shown_slot : -1;
    s.shown_slot = show_frame ? s.cand_frame_slot : -1;
    s.has_frame = show_frame;

    /* 展示时长来自设备配置整包（服务端权威；5~120s 已在解析时收敛） */
    device_cfg_t device_cfg;
    device_config_get(&device_cfg);
    app_state_shown(&s.fsm, s.cand_item.id, now,
                    (uint32_t)device_cfg.display.next_interval_sec * 1000U);

    s.shown_item = s.cand_item;
    s.has_content = true;
    s.no_content_hint = false;
    s.outcome = outcome;
    s.last_error = outcome == CONTENT_OUTCOME_DOWNLOAD_FALLBACK ? s.cand_image_err
                 : outcome == CONTENT_OUTCOME_DECODE_FALLBACK ? s.cand_decode_err
                 : 0;
    s.last_http_status = 0;
    s.last_success_ms = (int64_t)now;
    s.progress = 0;
    s.shown_at = (int64_t)now;
    if (outcome == CONTENT_OUTCOME_IMAGE || outcome == CONTENT_OUTCOME_NO_IMAGE) {
        restart_guard_record_success();
    } else {
        restart_guard_record_failure();
    }
    publish();

    s.has_candidate = false;
    s.cand_phase = CAND_NONE;

    if (prev_slot >= 0) {
        if (s.retire_pending) media_slot_release(s.retire_slot);
        s.retire_slot = prev_slot;
        s.retire_pending = true;
    }
}

/* ---------- 代理结果处理 ---------- */

static void on_next_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;   /* 链接域善后 */

    if (status.http_status == 204) {
        clear_candidate();
        s.retry_at = now + CONTENT_NO_CONTENT_MS;
        if (!s.has_content) {
            s.no_content_hint = true;
            publish();
        }
        return;
    }
    if (status.err != ESP_OK || !resp) {
        clear_candidate();
        s.retry_at = now + CONTENT_RETRY_MS;
        s.last_error = status.err;
        s.last_http_status = status.http_status;
        restart_guard_record_failure();
        ESP_LOGW(TAG, "next 失败: err=%d HTTP=%d", (int)status.err, status.http_status);
        if (!s.has_content) {
            s.no_content_hint = false;
            publish();
        }
        return;
    }

    const content_item_t *item = resp;
    if (!item->image_url[0]) ESP_LOGW(TAG, "内容缺少图片 URL: item=%u", (unsigned)item->id);
    /* 配置版本发现：next 响应零成本携带，版本前进即触发整包拉取 */
    config_sync_observe(item->config_version);

    /* 采用新候选：旧候选连同其解码槽一起作废（迟到帧按条目 ID 丢弃） */
    clear_candidate();
    s.cand_item = *item;
    s.has_candidate = true;
    if (item->image_url[0]) {
        content_image_req_t req;
        snprintf(req.url, sizeof(req.url), "%s", item->image_url);
        req.tag = item->id;
        if (broker_request(NET_EP_IMAGE, &req, sizeof(req))) {
            s.cand_phase = CAND_IMAGE_WAIT;
        } else {
            /* 车道满：按下载失败降级，稍后随下一轮重试 */
            s.cand_image_err = ESP_ERR_INVALID_STATE;
            s.cand_phase = CAND_READY;
        }
    } else {
        s.cand_phase = CAND_READY;
    }
    try_display(now);
}

static void on_image_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep;
    uint64_t now = kernel_now();
    content_image_resp_t *image = (content_image_resp_t *)resp;

    bool for_current = s.has_candidate && s.cand_phase == CAND_IMAGE_WAIT;
    bool consumed = false;
    if (for_current && status.err == ESP_OK && image && image->data) {
        if (media_decode_submit(image->data, image->size, s.cand_item.id)) {
            s.cand_phase = CAND_FRAME_WAIT;
            consumed = true;
        }
    }
    if (!consumed && image && image->data) free(image->data);

    if (for_current && status.http_status != 401 && status.http_status != 403) {
        if (status.err != ESP_OK) {
            ESP_LOGW(TAG, "图片下载失败: err=%d HTTP=%d", (int)status.err, status.http_status);
            s.cand_image_err = status.err;
            s.cand_phase = CAND_READY;
        } else if (!consumed) {
            s.cand_image_err = ESP_ERR_NO_MEM;   /* 无空闲解码槽 */
            s.cand_phase = CAND_READY;
        }
        try_display(now);
    }
}

static void on_reaction_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep; (void)resp;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;
    if (status.tag != s.fsm.item_id) return;          /* 条目已切换：迟到结果丢弃 */
    if (status.err != ESP_OK) restart_guard_record_failure();
    s.last_error = status.err;
    s.last_http_status = status.http_status;
    s.submit_ok = status.err == ESP_OK;
    app_state_rating_done(&s.fsm, now);
    publish();
}

static void on_media_frame(const event_t *event, void *ctx)
{
    (void)ctx;
    const evt_media_frame_t *frame = (const evt_media_frame_t *)event->payload;
    uint64_t now = kernel_now();
    if (!s.has_candidate || frame->item_id != s.cand_item.id) {
        /* 迟到帧：释放槽位 */
        if (frame->err == ESP_OK) media_slot_release(frame->slot);
        return;
    }
    if (frame->err == ESP_OK) {
        s.cand_frame_ready = true;
        s.cand_frame_slot = frame->slot;
    } else {
        s.cand_decode_err = frame->err;
        s.cand_frame_ready = false;
        ESP_LOGW(TAG, "解码失败: err=%d", (int)frame->err);
    }
    s.cand_phase = CAND_READY;
    try_display(now);
}

/* ---------- 事件与节奏 ---------- */

static void on_button(const evt_button_t *button)
{
    if (!s.has_content || button->timestamp_ms < s.shown_at) return;
    uint64_t ts = (uint64_t)button->timestamp_ms;
    handle_action(app_state_button(&s.fsm, ts), ts);
    handle_action(app_state_tick(&s.fsm, ts), ts);
}

static void on_event(const event_t *event, void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();
    switch (event->type) {
    case EVT_BUTTON:
        on_button((const evt_button_t *)event->payload);
        break;
    case EVT_MEDIA_FRAME:
        on_media_frame(event, ctx);
        break;
    case EVT_LINK_BOUND:
        s.retry_at = now;
        request_next(now);
        break;
    case EVT_LINK_RESET:
    case EVT_CONFIG_CHANGED:
        clear_all();
        s.retry_at = now;
        break;
    case EVT_WIFI_CHANGED: {
        bool was_online = s.online;
        if (!online_now() && was_online) {
            /* 断网：放弃在途请求，屏上内容保留 */
            broker_cancel(NET_EP_NEXT);
            broker_cancel(NET_EP_IMAGE);
            broker_cancel(NET_EP_REACTION);
            s.retry_at = now;
        }
        break;
    }
    default:
        break;
    }
}

static void tick(void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();

    handle_action(app_state_tick(&s.fsm, now), now);

    int progress = app_state_progress(&s.fsm, now);
    if (progress != s.progress) {
        s.progress = progress;
        publish();
    }

    try_display(now);

    /* 展示到点/按钮触发后拉取下一条；评分期间不打断。
     * 候选在途（等图片/等解码）时绝不重发 next：新候选会作废旧候选的图片请求。 */
    if (link_bound() && !s.has_candidate
        && (!s.has_content || s.fsm.next_requested)
        && s.fsm.view != APP_RATING && s.fsm.view != APP_SUBMITTING && s.fsm.view != APP_FEEDBACK) {
        request_next(now);
    }
}

void content_svc_init(void)
{
    s.fsm = (app_state_t){.view = APP_EMPTY};
    s.shown_slot = -1;
    s.cand_frame_slot = -1;
    publish();

    broker_set_handler(NET_EP_NEXT, on_next_result, NULL);
    broker_set_handler(NET_EP_IMAGE, on_image_result, NULL);
    broker_set_handler(NET_EP_REACTION, on_reaction_result, NULL);

    event_subscribe((1u << EVT_BUTTON) | (1u << EVT_MEDIA_FRAME)
                    | (1u << EVT_LINK_BOUND) | (1u << EVT_LINK_RESET)
                    | (1u << EVT_CONFIG_CHANGED) | (1u << EVT_WIFI_CHANGED), on_event, NULL);
    kernel_timer_every(100, tick, NULL);
    kernel_timer_every(FRAME_RETIRE_MS, retire_fire, NULL);
}
