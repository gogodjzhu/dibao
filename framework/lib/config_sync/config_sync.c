/* 配置同步服务实现：版本发现 → 拉取 → 应用 → 回报。
 * 单飞端点 + 退避重试；ack 失败由 tick 兜底重发，服务端 pending
 * 只是观测口径，不阻塞下一次版本应用。 */
#include "config_sync.h"
#include "app_config.h"
#include "config_service.h"
#include "device_config.h"
#include "event_bus.h"
#include "kernel.h"
#include "link_svc.h"
#include "net_broker.h"
#include "net_api.h"
#include "state_store.h"
#include "system_state.h"

#include <esp_log.h>
#include <string.h>

static const char *TAG = "CFGSYNC";

static struct {
    bool want_pull;        /* 需要拉取整包：版本漂移或绑定触发 */
    bool synced;           /* 至少成功同步过一次 */
    bool boot_flip;        /* 显示初始化时固化的翻转位：变更是重启级变更 */
    int64_t retry_at;      /* 拉取退避 */
    bool ack_pending;      /* ack 未送达服务端 */
    uint32_t ack_version;
    int64_t ack_retry_at;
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
    return state_read(SYSTEM_STATE_DOMAIN, &system, sizeof(system)) && system.online;
}

static void publish_snapshot(void)
{
    device_cfg_t cfg;
    device_config_get(&cfg);
    config_snapshot_t snapshot = {
        .version = cfg.version,
        .flip = cfg.display.flip,
        .next_interval_sec = cfg.display.next_interval_sec,
        .night_enabled = cfg.display.night_off.enabled,
        .night_start_min = cfg.display.night_off.start_min,
        .night_end_min = cfg.display.night_off.end_min,
        .market_enabled = cfg.market.enabled,
        .red_up = cfg.market.red_up,
        .focus_enabled = cfg.focus.enabled,
    };
    state_publish(CONFIG_STATE_DOMAIN, &snapshot, sizeof(snapshot));
}

static void request_config(uint64_t now)
{
    if (!link_bound()) return;
    if (!config_service_https_ready() || !online_now()) { s.retry_at = now + 2000; return; }
    app_config_t config;
    config_service_get(&config);
    if (!config.device_token[0] || broker_busy(NET_EP_CONFIG)) return;
    if ((int64_t)now < s.retry_at) return;
    if (!broker_request(NET_EP_CONFIG, NULL, 0)) s.retry_at = now + 1000;
}

static void post_ack(uint64_t now, uint32_t version)
{
    s.ack_version = version;
    if (broker_busy(NET_EP_CONFIG_ACK)) {
        s.ack_pending = true;
        s.ack_retry_at = now + 5000;
        return;
    }
    config_ack_req_t req = {.version = version};
    if (broker_request(NET_EP_CONFIG_ACK, &req, sizeof(req))) s.ack_pending = false;
    else {
        s.ack_pending = true;
        s.ack_retry_at = now + 5000;
    }
}

static void on_config_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep;
    uint64_t now = kernel_now();
    /* 401/403 由链接域善后：重新注册绑定后 LINK_BOUND 会再次强制拉取。 */
    if (status.http_status == 401 || status.http_status == 403) return;
    if (status.err != ESP_OK || !resp) {
        ESP_LOGW(TAG, "配置整包拉取失败: err=%d HTTP=%d", (int)status.err, status.http_status);
        s.retry_at = now + CONFIG_SYNC_RETRY_MS;   /* want_pull 保持，tick 兜底重试 */
        return;
    }

    const config_resp_t *config = resp;
    device_cfg_t before;
    device_config_get(&before);
    if (!device_config_apply(config->body)) {
        s.retry_at = now + CONFIG_SYNC_RETRY_MS;
        return;
    }
    device_cfg_t after;
    device_config_get(&after);
    s.synced = true;
    s.want_pull = false;

    if (after.version != before.version || !device_model_same(&before, &after)) {
        publish_snapshot();
        evt_device_config_t payload = {.version = after.version};
        event_publish_payload(EVT_DEVICE_CONFIG, &payload, sizeof(payload));
        /* 屏幕方向位在显示初始化时固化，翻转变更安排重启生效。 */
        if (after.display.flip != s.boot_flip) {
            evt_cmd_restart_t restart = {.delay_ms = 1800};
            event_publish_payload(EVT_CMD_RESTART, &restart, sizeof(restart));
            ESP_LOGI(TAG, "翻转配置变更，安排重启生效");
        }
    }
    post_ack(now, after.version);
}

static void on_ack_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep; (void)resp;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;
    if (status.err == ESP_OK) {
        s.ack_pending = false;
        return;
    }
    ESP_LOGW(TAG, "配置 ack 失败: err=%d HTTP=%d", (int)status.err, status.http_status);
    s.ack_pending = true;
    s.ack_retry_at = now + 10000;
}

static void on_event(const event_t *event, void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();
    switch (event->type) {
    case EVT_LINK_BOUND:
        /* 绑定/换绑后立即拉整包：换绑时服务端整行重置（版本可能回退），
         * 版本号比较不足以发现，必须强制拉取一次。 */
        s.want_pull = true;
        s.retry_at = (int64_t)now;
        break;
    case EVT_LINK_RESET:
    case EVT_FORBIDDEN:
        /* 设备解绑：配置属于上一租户，回到未同步状态。 */
        device_config_reset();
        s.synced = false;
        s.want_pull = false;
        s.ack_pending = false;
        publish_snapshot();
        break;
    default:
        break;
    }
}

static void tick(void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();
    if (s.want_pull) request_config(now);
    if (s.ack_pending && (int64_t)now >= s.ack_retry_at && !broker_busy(NET_EP_CONFIG_ACK)) {
        config_ack_req_t req = {.version = s.ack_version};
        if (broker_request(NET_EP_CONFIG_ACK, &req, sizeof(req))) s.ack_pending = false;
        else s.ack_retry_at = (int64_t)now + 5000;
    }
}

void config_sync_observe(uint32_t server_version)
{
    uint32_t local = device_config_version();
    /* 版本前进即拉取；本端从未同步过（含刚绑定未拉到）也拉取。
     * 版本回退只发生在换绑，由 EVT_LINK_BOUND 强制拉取覆盖。 */
    if (server_version > local || !s.synced) {
        s.want_pull = true;
        uint64_t now = kernel_now();
        if ((int64_t)now >= s.retry_at) s.retry_at = (int64_t)now;   /* 不前移退避 */
    }
}

void config_sync_init(void)
{
    device_cfg_t cfg;
    device_config_get(&cfg);
    memset(&s, 0, sizeof(s));
    s.boot_flip = cfg.display.flip;

    publish_snapshot();
    broker_set_handler(NET_EP_CONFIG, on_config_result, NULL);
    broker_set_handler(NET_EP_CONFIG_ACK, on_ack_result, NULL);
    event_subscribe((1u << EVT_LINK_BOUND) | (1u << EVT_LINK_RESET)
                    | (1u << EVT_FORBIDDEN), on_event, NULL);
    kernel_timer_every(1000, tick, NULL);
    ESP_LOGI(TAG, "配置同步就绪：本地 version=%u", (unsigned)cfg.version);
}
