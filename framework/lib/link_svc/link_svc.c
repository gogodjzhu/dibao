/* 链接服务实现：控制器链接段（~400 行）的状态机移植。
 * 401/403 由代理单点广播，这里统一善后；跨域触发只发事件。 */
#include "link_svc.h"
#include "app_config.h"
#include "config_service.h"
#include "event_bus.h"
#include "kernel.h"
#include "net_broker.h"
#include "restart_guard.h"
#include "state_store.h"
#include "system_state.h"

#include <sdkconfig.h>
#include <stdio.h>
#include <string.h>

#define LINK_RETRY_MS 5000

static link_snapshot_t s_link;
static int64_t s_retry_at;
static char s_hardware[CONFIG_DEVICE_MAX];
static bool s_online;

static bool online_now(void)
{
    system_state_t system;
    if (state_read(SYSTEM_STATE_DOMAIN, &system, sizeof(system))) s_online = system.online;
    return s_online;
}

static void publish(void)
{
    /* server_url 跟随当前配置，门户状态页依赖该字段 */
    app_config_t config;
    config_service_get(&config);
    snprintf(s_link.server_url, sizeof(s_link.server_url), "%s", config.api_base_url);
    state_publish(LINK_STATE_DOMAIN, &s_link, sizeof(s_link));
}

static void set_link(link_state_t state, const char *message)
{
    /* 发布去重：状态/配对码/提示都未变化时不广播，避免每拍空转刷新 UI */
    link_snapshot_t before = s_link;
    s_link.state = state;
    snprintf(s_link.message, sizeof(s_link.message), "%s", message ? message : "");
    if (before.state == s_link.state
        && strcmp(before.message, s_link.message) == 0
        && strcmp(before.pairing_code, s_link.pairing_code) == 0) return;
    publish();
}

/* ---------- 请求调度（泵任务内） ---------- */

static void request_register(uint64_t now)
{
    app_config_t config;
    config_service_get(&config);
    if (!config_service_https_ready() || !online_now()) { s_retry_at = now + 2000; return; }
    if (!config.api_base_url[0] || broker_busy(NET_EP_REGISTER)) return;
    if ((int64_t)now < s_retry_at) return;

    struct {
        char hardware_id[CONFIG_DEVICE_MAX];
        char model[48];
        char firmware[16];
    } req;
    snprintf(req.hardware_id, sizeof(req.hardware_id), "%s", s_hardware);
    snprintf(req.model, sizeof(req.model), "%s", CONFIG_DEVICE_MODEL);
    snprintf(req.firmware, sizeof(req.firmware), "v%d", CONFIG_FIRMWARE_VERSION);
    if (broker_request(NET_EP_REGISTER, &req, sizeof(req))) {
        s_retry_at = now + 10000;
        set_link(LINK_REGISTERING, "正在向服务器注册设备…");
    } else {
        s_retry_at = now + 1000;
    }
}

static void request_me(uint64_t now)
{
    app_config_t config;
    config_service_get(&config);
    if (!config_service_https_ready() || !online_now()) { s_retry_at = now + 2000; return; }
    if (!config.device_token[0] || broker_busy(NET_EP_ME)) return;
    if ((int64_t)now < s_retry_at) return;
    if (broker_request(NET_EP_ME, NULL, 0)) {
        s_retry_at = now + 10000;
        if (s_link.state != LINK_PAIRING) set_link(LINK_REGISTERING, "正在校验设备绑定状态…");
    } else {
        s_retry_at = now + 1000;
    }
}

static void request_pairing(uint64_t now)
{
    app_config_t config;
    config_service_get(&config);
    if (!config_service_https_ready() || !online_now()) { s_retry_at = now + 2000; return; }
    if (!config.device_token[0] || broker_busy(NET_EP_PAIRING_POLL)) return;
    if ((int64_t)now < s_retry_at) return;
    if (broker_request(NET_EP_PAIRING_POLL, NULL, 0)) {
        s_retry_at = now + LINK_PAIRING_POLL_MS;
    } else {
        s_retry_at = now + 1000;
    }
}

static void request_pairing_refresh(uint64_t now)
{
    app_config_t config;
    config_service_get(&config);
    if (!config_service_https_ready() || !online_now()) return;
    if (!config.device_token[0] || broker_busy(NET_EP_PAIRING_REFRESH)) return;
    if (broker_request(NET_EP_PAIRING_REFRESH, NULL, 0)) {
        s_retry_at = now + LINK_PAIRING_POLL_MS;
        set_link(LINK_PAIRING, "正在刷新配对码…");
    }
}

/* ---------- 绑定/重置的跨域广播 ---------- */

static void enter_bound(const char *user_name, const char *device_name)
{
    snprintf(s_link.user_name, sizeof(s_link.user_name), "%s", user_name ? user_name : "");
    snprintf(s_link.device_name, sizeof(s_link.device_name), "%s", device_name ? device_name : "");
    s_link.pairing_code[0] = '\0';
    s_link.pairing_expires[0] = '\0';
    set_link(LINK_BOUND, "");
    event_publish_payload(EVT_LINK_BOUND, NULL, 0);
}

static void reset_registration(void)
{
    /* 令牌失效：清注册信息，通知各域清空本地数据后重新注册 */
    app_config_clear_registration();
    broker_cancel(NET_EP_ME);
    broker_cancel(NET_EP_PAIRING_POLL);
    broker_cancel(NET_EP_PAIRING_REFRESH);
    event_publish_payload(EVT_LINK_RESET, NULL, 0);
    s_link.device_id[0] = '\0';
    s_link.pairing_code[0] = '\0';
    s_link.pairing_expires[0] = '\0';
    set_link(LINK_REGISTERING, "设备令牌已失效，正在重新注册…");
}

/* ---------- 代理结果处理 ---------- */

static void on_register(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep;
    uint64_t now = kernel_now();
    if (status.err == ESP_OK) {
        const link_register_resp_t *reg = resp;
        snprintf(s_link.device_id, sizeof(s_link.device_id), "%s", reg->device_id);
        snprintf(s_link.pairing_code, sizeof(s_link.pairing_code), "%s", reg->pairing_code);
        snprintf(s_link.pairing_expires, sizeof(s_link.pairing_expires), "%s", reg->pairing_expires);
        s_link.user_name[0] = '\0';
        s_link.device_name[0] = '\0';
        set_link(LINK_PAIRING, "等待用户在网页绑定");
        s_retry_at = now;   /* 立即开始配对轮询 */
        return;
    }
    if (status.http_status == 401 || status.http_status == 403) return;   /* 代理广播善后 */
    if (status.http_status == 409) {
        set_link(LINK_ERROR, "设备已绑定，请先在用户平台解绑后重启设备");
        s_retry_at = now + 60000;
        return;
    }
    restart_guard_record_failure();
    set_link(LINK_ERROR, "注册失败，正在重试…");
    s_retry_at = now + LINK_RETRY_MS;
}

static void on_me(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;   /* 代理广播善后 */
    if (status.err == ESP_OK && resp) {
        const link_me_resp_t *me = resp;
        if (me->bound) {
            enter_bound(me->user_name, me->device_name);
            s_retry_at = now;
            return;
        }
        set_link(LINK_PAIRING, "设备尚未绑定，请在用户平台输入配对码");
        s_retry_at = now;
        return;
    }
    restart_guard_record_failure();
    set_link(LINK_ERROR, "服务器连接失败，正在重试…");
    s_retry_at = now + LINK_RETRY_MS;
}

static void on_pairing(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;   /* 代理广播善后 */
    if (status.err == ESP_OK && resp) {
        const link_pairing_resp_t *pairing = resp;
        snprintf(s_link.pairing_code, sizeof(s_link.pairing_code), "%s", pairing->pairing_code);
        snprintf(s_link.pairing_expires, sizeof(s_link.pairing_expires), "%s", pairing->expires);
        if (strcmp(pairing->status, "bound") == 0) {
            enter_bound(pairing->user_name, pairing->device_name);
            s_retry_at = now;
        } else if (strcmp(pairing->status, "expired") == 0) {
            set_link(LINK_PAIRING, "配对码已过期，正在刷新…");
            request_pairing_refresh(now);
        } else {
            set_link(LINK_PAIRING, "等待用户在网页输入配对码");
            s_retry_at = now + LINK_PAIRING_POLL_MS;
        }
        return;
    }
    restart_guard_record_failure();
    set_link(LINK_PAIRING, "查询绑定状态失败，正在重试…");
    s_retry_at = now + LINK_RETRY_MS;
}

/* ---------- 事件与节奏 ---------- */

static void on_event(const event_t *event, void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();
    switch (event->type) {
    case EVT_CONFIG_CHANGED:
        /* 服务器地址/展示设置变化：放弃在途链接请求，按新配置重新起步 */
        broker_cancel(NET_EP_REGISTER);
        broker_cancel(NET_EP_ME);
        broker_cancel(NET_EP_PAIRING_POLL);
        broker_cancel(NET_EP_PAIRING_REFRESH);
        s_retry_at = now;
        s_link.device_id[0] = '\0';
        s_link.pairing_code[0] = '\0';
        s_link.pairing_expires[0] = '\0';
        set_link(LINK_REGISTERING, "配置已更新，正在重新同步…");
        break;
    case EVT_AUTH_EXPIRED:
        reset_registration();
        s_retry_at = now;
        break;
    case EVT_FORBIDDEN:
        /* 令牌仍在但设备被解绑：回到配对页并广播，番茄域清除本地配对 */
        event_publish_payload(EVT_LINK_RESET, NULL, 0);
        if (s_link.state == LINK_BOUND) {
            set_link(LINK_PAIRING, "设备尚未绑定，请在用户平台输入配对码");
        } else {
            set_link(LINK_PAIRING, "设备尚未绑定，请在用户平台输入配对码");
        }
        s_retry_at = now;
        break;
    case EVT_CMD_PAIRING_REFRESH:
        request_pairing_refresh(now);
        break;
    default:
        break;
    }
}

static void tick(void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();
    app_config_t config;
    config_service_get(&config);
    bool ap_mode = false;

    system_state_t system;
    if (state_read(SYSTEM_STATE_DOMAIN, &system, sizeof(system))) {
        s_online = system.online;
        ap_mode = system.wifi_mode == 1;   /* MODE_AP */
    }

    if (!s_online) {
        set_link(LINK_OFFLINE, ap_mode ? "请连接设备热点完成配网" : "等待 WiFi 连接");
        return;
    }
    if (!config.api_base_url[0]) {
        set_link(LINK_SETUP, "请打开配网页面填写后端地址");
        return;
    }
    if (!config_service_https_ready()) {
        set_link(LINK_REGISTERING, "正在同步网络时间…");
        return;
    }
    if (!config.device_token[0]) {
        request_register(now);
        return;
    }
    if (s_link.state == LINK_PAIRING) {
        request_pairing(now);
        return;
    }
    if (s_link.state != LINK_BOUND) {
        request_me(now);
        return;
    }
}

void link_svc_init(const char *hardware_id)
{
    snprintf(s_hardware, sizeof(s_hardware), "%s", hardware_id ? hardware_id : "");
    snprintf(s_link.hardware_id, sizeof(s_link.hardware_id), "%s", s_hardware);
    s_link.state = LINK_OFFLINE;
    publish();

    broker_set_handler(NET_EP_REGISTER, on_register, NULL);
    broker_set_handler(NET_EP_ME, on_me, NULL);
    broker_set_handler(NET_EP_PAIRING_POLL, on_pairing, NULL);
    broker_set_handler(NET_EP_PAIRING_REFRESH, on_pairing, NULL);

    event_subscribe((1u << EVT_CONFIG_CHANGED) | (1u << EVT_AUTH_EXPIRED)
                    | (1u << EVT_FORBIDDEN) | (1u << EVT_CMD_PAIRING_REFRESH), on_event, NULL);
    kernel_timer_every(250, tick, NULL);
}
