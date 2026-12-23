/* 请求代理实现。
 *
 * 数据路径安全性（无需跨任务锁）：
 * - 网络池是唯一执行者且串行：同端点的第二次执行只会在“服务放弃等待并重新
 *   提交”之后发生，而重新提交必然更换 request_id，迟到结果按 id 不匹配被
 *   丢弃且不触碰响应槽——泵任务读槽与网络任务写槽因此天然互斥。
 * - 请求槽的写入/读取仍可能并发（取消后立即重交），用短临界区保护。
 */
#include "net_broker.h"
#include "app_config.h"
#include "kernel.h"

#include <esp_log.h>
#include <string.h>

typedef struct {
    bool active;             /* 服务在等待结果 */
    uint32_t id;
    uint64_t timeout_at;
} slot_state_t;

static slot_state_t s_state[NET_EP_COUNT];
static net_result_fn s_handlers[NET_EP_COUNT];
static void *s_ctx[NET_EP_COUNT];
static uint32_t s_next_id;
static net_submit_fn s_submit;
static net_blob_release_fn s_release;

/* ---------- 每端点类型化的请求/响应静态槽 ---------- */
typedef struct {
    char hardware_id[CONFIG_DEVICE_MAX];
    char model[48];
    char firmware[16];
} register_req_t;
typedef struct { uint32_t tag; char value[8]; } reaction_req_t;

static register_req_t s_req_register;
static link_register_resp_t s_resp_register;
static link_me_resp_t s_resp_me;
static link_pairing_resp_t s_resp_pairing;
static content_item_t s_resp_next;
static content_image_req_t s_req_image;
static content_image_resp_t s_resp_image;
static reaction_req_t s_req_reaction;
static stock_snapshot_t s_resp_stocks;
static config_resp_t s_resp_config;
static config_ack_req_t s_req_config_ack;
static focus_config_resp_t s_resp_focus_config;
static focus_report_req_t s_req_focus_report;

static void *resp_slot(net_ep_t ep)
{
    switch (ep) {
    case NET_EP_REGISTER: return &s_resp_register;
    case NET_EP_ME: return &s_resp_me;
    case NET_EP_PAIRING_POLL:
    case NET_EP_PAIRING_REFRESH: return &s_resp_pairing;
    case NET_EP_NEXT: return &s_resp_next;
    case NET_EP_IMAGE: return &s_resp_image;
    case NET_EP_STOCKS: return &s_resp_stocks;
    case NET_EP_CONFIG: return &s_resp_config;
    case NET_EP_PRESENCE_CONFIG: return &s_resp_focus_config;
    default: return NULL;   /* reaction/ack/health/report 无响应体 */
    }
}

net_lane_t net_ep_lane(net_ep_t ep)
{
    switch (ep) {
    case NET_EP_REACTION:
    case NET_EP_PAIRING_REFRESH:
    case NET_EP_HEALTH:
        return NET_LANE_INTERACTIVE;
    case NET_EP_REGISTER:
    case NET_EP_ME:
    case NET_EP_PAIRING_POLL:
    case NET_EP_CONFIG:
    case NET_EP_CONFIG_ACK:
        return NET_LANE_LINK;
    case NET_EP_NEXT:
        return NET_LANE_CONTENT;
    case NET_EP_IMAGE:
        return NET_LANE_IMAGE;
    default:
        return NET_LANE_POLL;
    }
}

uint32_t net_ep_timeout_ms(net_ep_t ep)
{
    /* 兜底只用于识别“彻底丢失”的请求，不是排队超时。网络任务串行执行，
     * 慢请求（TLS 握手 + 大图）会把低优先级车道压后十几秒——轮询车道
     * 的兜底必须覆盖排队等待；图片按无进度判超时，慢速大图可到 20s+。 */
    switch (ep) {
    case NET_EP_IMAGE:
        return 15000 + 15000;
    case NET_EP_STOCKS:
    case NET_EP_PRESENCE_CONFIG:
    case NET_EP_PRESENCE_REPORT:
        return 45000;
    case NET_EP_REACTION:
    case NET_EP_HEALTH:
        return 8000 + 6000;
    default:
        return 10000 + 6000;
    }
}

size_t broker_req_size(net_ep_t ep)
{
    switch (ep) {
    case NET_EP_REGISTER: return sizeof(register_req_t);
    case NET_EP_IMAGE: return sizeof(content_image_req_t);
    case NET_EP_REACTION: return sizeof(reaction_req_t);
    case NET_EP_CONFIG_ACK: return sizeof(config_ack_req_t);
    case NET_EP_PRESENCE_REPORT: return sizeof(focus_report_req_t);
    default: return 0;
    }
}

bool broker_bind(net_submit_fn submit, net_blob_release_fn release)
{
    s_submit = submit;
    s_release = release;
    return true;
}

void broker_set_handler(net_ep_t ep, net_result_fn fn, void *ctx)
{
    if (ep < NET_EP_COUNT) {
        s_handlers[ep] = fn;
        s_ctx[ep] = ctx;
    }
}

bool broker_busy(net_ep_t ep)
{
    return ep < NET_EP_COUNT && s_state[ep].active;
}

bool broker_request(net_ep_t ep, const void *req, size_t size)
{
    if (ep >= NET_EP_COUNT || !s_submit) return false;
    if (s_state[ep].active) return false;
    if (size != broker_req_size(ep)) return false;

    /* 请求槽拷贝在短临界区内，避免与执行方并发的撕裂读 */
    if (size && req) {
        kernel_lock();
        switch (ep) {
        case NET_EP_REGISTER: s_req_register = *(const register_req_t *)req; break;
        case NET_EP_IMAGE: s_req_image = *(const content_image_req_t *)req; break;
        case NET_EP_REACTION: s_req_reaction = *(const reaction_req_t *)req; break;
        case NET_EP_CONFIG_ACK: s_req_config_ack = *(const config_ack_req_t *)req; break;
        case NET_EP_PRESENCE_REPORT: s_req_focus_report = *(const focus_report_req_t *)req; break;
        default: break;
        }
        kernel_unlock();
    }

    uint32_t id = ++s_next_id;
    if (!s_submit(ep, id)) return false;
    s_state[ep] = (slot_state_t){.active = true, .id = id,
        .timeout_at = kernel_now() + net_ep_timeout_ms(ep)};
    return true;
}

void broker_cancel(net_ep_t ep)
{
    if (ep < NET_EP_COUNT) s_state[ep].active = false;
}

void broker_handle_net_result(const evt_net_result_t *evt)
{
    if (!evt || evt->ep >= NET_EP_COUNT) return;
    slot_state_t *slot = &s_state[evt->ep];
    if (!slot->active || slot->id != evt->id) {
        /* 迟到/已取消的结果：图片 blob 由此处统一释放 */
        ESP_LOGW("BROKER", "结果丢弃 ep=%u id=%u（active=%d slot_id=%u）",
                 evt->ep, evt->id, slot->active, slot->id);
        if (evt->has_blob && s_release) s_release(evt->blob_data);
        return;
    }
    slot->active = false;

    /* 401/403 单点处理：代理广播，链接域负责善后 */
    if (evt->http_status == 401) event_publish_payload(EVT_AUTH_EXPIRED, NULL, 0);
    if (evt->http_status == 403) event_publish_payload(EVT_FORBIDDEN, NULL, 0);

    if (evt->ep == NET_EP_IMAGE) {
        s_resp_image = (content_image_resp_t){.data = evt->blob_data, .size = evt->blob_size};
    }
    net_status_t status = {.err = evt->err, .http_status = evt->http_status, .tag = evt->tag};
    if (s_handlers[evt->ep]) s_handlers[evt->ep](s_ctx[evt->ep], evt->ep, resp_slot(evt->ep), status);
}

void broker_check_timeouts(uint64_t now)
{
    for (int ep = 0; ep < NET_EP_COUNT; ep++) {
        slot_state_t *slot = &s_state[ep];
        if (!slot->active || now < slot->timeout_at) continue;
        slot->active = false;
        net_status_t status = {.err = ESP_ERR_TIMEOUT};
        if (s_handlers[ep]) s_handlers[ep](s_ctx[ep], (net_ep_t)ep, NULL, status);
    }
}

/* ---------- 网络任务侧：端点执行 ---------- */

static void publish_result(net_ep_t ep, uint32_t id, const net_result_t *api,
                           uint8_t *blob_data, uint32_t blob_size, uint32_t tag)
{
    ESP_LOGI("BROKER", "端点完成 ep=%u id=%u err=%d http=%d blob=%u",
             (unsigned)ep, id, api->error, api->http_status, blob_size);
    evt_net_result_t evt = {
        .ep = (uint8_t)ep,
        .has_blob = blob_data != NULL,
        .id = id,
        .err = api->error,
        .http_status = api->http_status,
        .tag = tag,
        .blob_data = blob_data,
        .blob_size = blob_size,
    };
    event_publish_payload(EVT_NET_RESULT, &evt, sizeof(evt));
}

void broker_execute(net_ep_t ep, uint32_t id)
{
    if (ep >= NET_EP_COUNT) return;
    /* 每次任务读取最新配置：注册成功后立即使用新令牌，无需重启。 */
    app_config_t config;
    app_config_get_active(&config);
    net_result_t api = {.error = ESP_ERR_INVALID_ARG};
    uint32_t tag = 0;

    switch (ep) {
    case NET_EP_REGISTER: {
        register_req_t req;
        kernel_lock();
        req = s_req_register;
        kernel_unlock();
        api = link_api_register(&config, req.hardware_id, req.model, req.firmware, &s_resp_register);
        if (api.error == ESP_OK) {
            /* 与旧网络任务保持一致：注册结果落盘后配置代际推进 */
            esp_err_t err = app_config_save_registration(s_resp_register.device_id,
                                                         s_resp_register.device_token);
            if (err != ESP_OK) api.error = err;
        }
        publish_result(ep, id, &api, NULL, 0, 0);
        return;
    }
    case NET_EP_ME:
        api = link_api_me(&config, &s_resp_me);
        break;
    case NET_EP_PAIRING_POLL:
        api = link_api_pairing(&config, &s_resp_pairing);
        break;
    case NET_EP_PAIRING_REFRESH:
        api = link_api_pairing_refresh(&config, &s_resp_pairing);
        break;
    case NET_EP_NEXT:
        api = content_api_next(&config, &s_resp_next);
        break;
    case NET_EP_IMAGE: {
        content_image_req_t req;
        content_image_resp_t resp = {0};
        kernel_lock();
        req = s_req_image;
        kernel_unlock();
        api = content_api_image(&config, req.url, &resp);
        publish_result(ep, id, &api, resp.data, resp.size, req.tag);
        return;
    }
    case NET_EP_REACTION: {
        reaction_req_t req;
        kernel_lock();
        req = s_req_reaction;
        kernel_unlock();
        tag = req.tag;
        api = content_api_reaction(&config, req.tag, req.value);
        break;
    }
    case NET_EP_STOCKS:
        api = market_api_stocks(&config, &s_resp_stocks);
        break;
    case NET_EP_HEALTH:
        api = link_api_health(&config);
        break;
    case NET_EP_CONFIG:
        api = config_api_get(&config, &s_resp_config);
        break;
    case NET_EP_CONFIG_ACK: {
        config_ack_req_t req;
        kernel_lock();
        req = s_req_config_ack;
        kernel_unlock();
        api = config_api_ack(&config, req.version);
        break;
    }
    case NET_EP_PRESENCE_CONFIG:
        api = focus_api_config(&config, &s_resp_focus_config);
        break;
    case NET_EP_PRESENCE_REPORT: {
        focus_report_req_t req;
        kernel_lock();
        req = s_req_focus_report;
        kernel_unlock();
        api = focus_api_report(&config, &req);
        break;
    }
    default:
        return;
    }
    publish_result(ep, id, &api, NULL, 0, tag);
}
