/* 页面路由实现。
 * 节拍自适应：LVGL 动画运行期间 ~60fps，空闲时退到 100ms 级别，
 * 由 kernel 的一次性定时器自续期，替代旧的 40ms 固定轮询。
 * 夜间熄屏：ui_tick 周期判定夜间窗口，跨越边界时切换
 * display_port 熄屏开关并重算页面；窗口内屏入睡眠、渲染丢弃。 */
#include "ui_shell.h"
#include "banner_view.h"
#include "config_sync.h"
#include "content_svc.h"
#include "device_model.h"
#include "display_port.h"
#include "event_bus.h"
#include "focus_svc.h"
#include "kernel.h"
#include "link_svc.h"
#include "market_svc.h"
#include "page_content.h"
#include "pages.h"
#include "state_store.h"
#include "system_state.h"
#include "time_service.h"

#include <sdkconfig.h>
#include <stdio.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <lvgl.h>

typedef enum {
    PAGE_NONE = 0,
    PAGE_BOOT,
    PAGE_NO_NETWORK,
    PAGE_CONNECTING,
    PAGE_PAIRING,
    PAGE_CONTENT,
    PAGE_NO_CONTENT,
    PAGE_ERROR,
    PAGE_NIGHT,
} page_id_t;

static page_id_t s_page = PAGE_NONE;
static link_snapshot_t s_link;
static content_snapshot_t s_content;
static system_state_t s_system;
static stock_snapshot_t s_market;
static focus_snapshot_t s_focus;
static config_snapshot_t s_config;

/* 夜间熄屏判定（与内容服务的拉取门控同一规则）：
 * 只在绑定后生效；未校时（无 RTC）不熄屏，避免错误时段关屏。 */
static bool night_active(void)
{
    if (s_link.state != LINK_BOUND || !s_config.night_enabled) return false;
    int64_t epoch_ms;
    if (!time_service_epoch_ms(&epoch_ms)) return false;
    device_night_t night = {
        .enabled = s_config.night_enabled,
        .start_min = s_config.night_start_min,
        .end_min = s_config.night_end_min,
    };
    return device_model_night_active(&night, device_model_minutes_utc8(epoch_ms));
}

static page_id_t compute_page(void)
{
    if (night_active()) return PAGE_NIGHT;
    if (s_link.state == LINK_BOUND) {
        if (s_content.has_content) return PAGE_CONTENT;
        if (s_content.no_content) return PAGE_NO_CONTENT;
        if (s_content.last_error) return PAGE_ERROR;
        return PAGE_BOOT;
    }
    /* 与旧行为一致：断网时内容页让位给链接页，重新联网后自动恢复 */
    if (s_content.has_content) return PAGE_PAIRING;
    if (s_link.state == LINK_OFFLINE || !s_system.online) {
        return s_system.wifi_mode == 1 ? PAGE_NO_NETWORK : PAGE_CONNECTING;
    }
    if (s_system.wifi_mode == 1 && s_link.state != LINK_SETUP) return PAGE_NO_NETWORK;
    return PAGE_PAIRING;
}

static const char *page_name(page_id_t page)
{
    switch (page) {
    case PAGE_BOOT: return "boot";
    case PAGE_NO_NETWORK: return "no_network";
    case PAGE_CONNECTING: return "connecting";
    case PAGE_PAIRING: return "pairing";
    case PAGE_CONTENT: return "content";
    case PAGE_NO_CONTENT: return "no_content";
    case PAGE_ERROR: return "error";
    case PAGE_NIGHT: return "night";
    default: return "?";
    }
}

static void rebuild(page_id_t page)
{
    s_page = page;
    ESP_LOGI("UI", "切页 -> %s", page_name(page));
    /* 熄屏先行：夜间入睡眠丢弃后续渲染；唤醒先亮屏再重建（120ms 等待） */
    display_port_set_screen_off(page == PAGE_NIGHT);
    char firmware[16];
    snprintf(firmware, sizeof(firmware), "v%d", CONFIG_FIRMWARE_VERSION);

    switch (page) {
    case PAGE_BOOT:
        pages_build_boot();
        break;
    case PAGE_NO_NETWORK:
        pages_build_no_network(s_system.ap_ssid);
        break;
    case PAGE_CONNECTING:
        pages_build_connecting(firmware, s_system.ssid, s_system.ip, s_link.server_url);
        break;
    case PAGE_PAIRING:
        pages_build_pairing(&s_link);
        break;
    case PAGE_CONTENT:
        page_content_build();
        /* 行情关闭时传 NULL：banner 左栏整体隐藏 */
        page_content_apply(&s_content,
                           s_config.market_enabled ? &s_market : NULL, &s_focus);
        break;
    case PAGE_NO_CONTENT:
        pages_build_no_content();
        break;
    case PAGE_ERROR:
        pages_build_error();
        break;
    case PAGE_NIGHT:
        pages_build_night();
        break;
    default:
        break;
    }
}

static void refresh_content_page(void)
{
    if (s_page == PAGE_CONTENT)
        page_content_apply(&s_content,
                           s_config.market_enabled ? &s_market : NULL, &s_focus);
}

static void recompute(void)
{
    page_id_t page = compute_page();
    if (page != s_page) rebuild(page);
    else refresh_content_page();
}

static void on_state_changed(const event_t *event, void *ctx)
{
    (void)ctx;
    if (event->size < sizeof(evt_state_changed_t)) return;
    const evt_state_changed_t *changed = (const evt_state_changed_t *)event->payload;

    switch (changed->domain) {
    case LINK_STATE_DOMAIN:
        state_read(LINK_STATE_DOMAIN, &s_link, sizeof(s_link));
        recompute();
        break;
    case CONTENT_STATE_DOMAIN:
        state_read(CONTENT_STATE_DOMAIN, &s_content, sizeof(s_content));
        recompute();
        break;
    case SYSTEM_STATE_DOMAIN:
        state_read(SYSTEM_STATE_DOMAIN, &s_system, sizeof(s_system));
        recompute();
        break;
    case MARKET_STATE_DOMAIN:
        state_read(MARKET_STATE_DOMAIN, &s_market, sizeof(s_market));
        refresh_content_page();
        break;
    case FOCUS_STATE_DOMAIN:
        state_read(FOCUS_STATE_DOMAIN, &s_focus, sizeof(s_focus));
        refresh_content_page();
        break;
    case CONFIG_STATE_DOMAIN:
        state_read(CONFIG_STATE_DOMAIN, &s_config, sizeof(s_config));
        /* 涨跌配色即时生效；行情开关/夜间窗口经 recompute 反映 */
        banner_view_set_red_up(s_config.red_up);
        recompute();
        break;
    default:
        break;
    }
}

static void ui_tick(void *ctx)
{
    (void)ctx;
    /* LVGL 返回到下次刷新的建议等待；动画期间 ~16ms，空闲时拉长到 100ms */
    uint64_t started = kernel_now();
    uint32_t wait = lv_timer_handler();
    uint64_t elapsed = kernel_now() - started;
    if (elapsed > 250) {
        display_port_stats_t stats;
        display_port_stats(&stats);
        ESP_LOGW("UI", "lv_timer_handler %ums：flush %u 块/%ums（单块最大 %uus）",
                  (unsigned)elapsed, stats.chunks, stats.flush_us / 1000,
                  stats.max_chunk_us);
        display_port_stats_reset();
    } else {
        display_port_stats_reset();
    }

    /* 夜间窗口边界跨越：其余切页由状态事件驱动，只有时间流逝需要轮询 */
    static bool s_night = false;
    bool night = night_active();
    if (night != s_night) {
        s_night = night;
        ESP_LOGI("UI", "夜间窗口%s", night ? "开始：熄屏" : "结束：唤醒");
        recompute();
    }

    if (wait < 16) wait = 16;
    if (wait > 100) wait = 100;
    kernel_timer_at(kernel_now() + wait, ui_tick, NULL);
}

void ui_shell_init(void)
{
    state_read(LINK_STATE_DOMAIN, &s_link, sizeof(s_link));
    state_read(CONTENT_STATE_DOMAIN, &s_content, sizeof(s_content));
    state_read(SYSTEM_STATE_DOMAIN, &s_system, sizeof(s_system));
    state_read(MARKET_STATE_DOMAIN, &s_market, sizeof(s_market));
    state_read(FOCUS_STATE_DOMAIN, &s_focus, sizeof(s_focus));
    state_read(CONFIG_STATE_DOMAIN, &s_config, sizeof(s_config));
    banner_view_set_red_up(s_config.red_up);

    rebuild(compute_page());
    event_subscribe(1u << EVT_STATE_CHANGED, on_state_changed, NULL);
    kernel_timer_at(kernel_now(), ui_tick, NULL);
}
