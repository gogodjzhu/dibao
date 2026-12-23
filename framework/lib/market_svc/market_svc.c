/* 行情服务实现：控制器行情段移植。快照结构原样保留（banner 与门户共用）。
 * 行情开关与轮播下限由设备配置整包驱动：关闭时停轮询并隐藏 banner 左栏。 */
#include "market_svc.h"
#include "config_service.h"
#include "config_sync.h"
#include "device_config.h"
#include "event_bus.h"
#include "kernel.h"
#include "link_svc.h"
#include "net_broker.h"
#include "state_store.h"
#include "system_state.h"

#include <esp_log.h>

static const char *TAG = "MARKET";

static stock_snapshot_t s_stocks;
static int64_t s_retry_at;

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

static bool market_enabled(void)
{
    device_cfg_t cfg;
    device_config_get(&cfg);
    return cfg.market.enabled;
}

static void publish(void)
{
    state_publish(MARKET_STATE_DOMAIN, &s_stocks, sizeof(s_stocks));
}

static void request_stocks(uint64_t now)
{
    if (!link_bound() || !market_enabled()) return;
    app_config_t config;
    config_service_get(&config);
    if (!config_service_https_ready()) { s_retry_at = now + 2000; return; }
    if (!online_now() || !config.device_token[0] || broker_busy(NET_EP_STOCKS)) return;
    if ((int64_t)now < s_retry_at) return;
    if (broker_request(NET_EP_STOCKS, NULL, 0)) {
        /* 成功后的节奏由响应回调决定 */
    } else {
        s_retry_at = now + 1000;
    }
}

static void on_stocks_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;   /* 链接域善后 */
    if (status.err == ESP_OK && resp) {
        const stock_snapshot_t *snapshot = resp;
        /* 配置版本发现：stocks 响应零成本携带 */
        config_sync_observe(snapshot->config_version);
        stock_snapshot_apply(&s_stocks, snapshot);
        /* 轮询间隔不短于内容展示周期：服务端按请求轮换窗口，
         * 避免关注数超过单屏上限时跳过某些股票。 */
        int64_t interval = (int64_t)stock_snapshot_refresh_ms(&s_stocks);
        device_cfg_t cfg;
        device_config_get(&cfg);
        int64_t display = (int64_t)cfg.display.next_interval_sec * 1000;
        if (interval < display) interval = display;
        s_retry_at = now + interval;
        publish();
        return;
    }
    /* 行情失败不参与内容失败计数，避免行情源异常拖垮设备 */
    ESP_LOGW(TAG, "行情刷新失败: err=%d HTTP=%d", (int)status.err, status.http_status);
    s_retry_at = now + MARKET_FAILURE_RETRY_MS;
}

static void on_event(const event_t *event, void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();
    switch (event->type) {
    case EVT_LINK_BOUND:
        s_retry_at = now;
        break;
    case EVT_DEVICE_CONFIG:
        /* 行情被关闭：清空左栏数据；重新开启：立即轮询一次。
         * banner 左栏的显隐由 UI 按配置状态域快照处理。 */
        if (!market_enabled()) {
            stock_snapshot_clear(&s_stocks);
            publish();
        }
        s_retry_at = now;
        break;
    case EVT_LINK_RESET:
    case EVT_CONFIG_CHANGED:
        stock_snapshot_clear(&s_stocks);
        s_retry_at = now;
        publish();
        break;
    case EVT_FORBIDDEN:
        /* 设备解绑：行情属于上一租户，立即清空 */
        stock_snapshot_clear(&s_stocks);
        publish();
        break;
    default:
        break;
    }
}

static void tick(void *ctx)
{
    (void)ctx;
    request_stocks(kernel_now());
}

void market_svc_init(void)
{
    stock_snapshot_clear(&s_stocks);
    publish();

    broker_set_handler(NET_EP_STOCKS, on_stocks_result, NULL);
    event_subscribe((1u << EVT_LINK_BOUND) | (1u << EVT_LINK_RESET)
                    | (1u << EVT_DEVICE_CONFIG) | (1u << EVT_CONFIG_CHANGED)
                    | (1u << EVT_FORBIDDEN), on_event, NULL);
    kernel_timer_every(1000, tick, NULL);
}
