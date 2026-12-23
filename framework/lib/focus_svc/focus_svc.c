/* 在场专注服务实现：BLE 在场信号 → 久坐状态机 → 心跳上报 + 提醒横幅。
 * 心跳只有一个 status 字段；配对命令回执借道心跳顺带上报。
 * 久坐启停与阈值来自设备配置整包（device_config，服务端权威）；
 * 离场判定秒数与 RSSI 阈值保持设备本地，不随租户迁移。
 * BLE 与存储全部经 env 注入；跨域只在绑定/解绑事件上联动。 */
#include "focus_svc.h"
#include "config_service.h"
#include "device_config.h"
#include "event_bus.h"
#include "kernel.h"
#include "link_svc.h"
#include "net_broker.h"
#include "state_store.h"
#include "system_state.h"

#include <esp_log.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "FOCUS";

static focus_env_t s_env;
static sit_reminder_t s_sit;
static focus_ble_t s_ble;
static focus_snapshot_t s_snapshot;

static struct {
    bool ble_ready;
    uint32_t last_resolved_count;
    bool was_present;
    bool was_enrolled;
    bool enroll_in_progress;
    bool enroll_ack_pending;
    bool pairing_clear_ack_pending;
    bool unbound_cleared;
    char enroll_nonce[40];
    char enroll_result[16];
    int64_t report_at;
    int64_t config_retry_at;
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

static void publish(void)
{
    s_snapshot.enabled = s_sit.config.enabled;
    s_snapshot.initialized = s_ble.initialized;
    s_snapshot.enrolled = s_ble.enrolled;
    s_snapshot.scanning = s_ble.scanning;
    s_snapshot.advertising = s_ble.advertising;
    s_snapshot.present = s_sit.present;
    s_snapshot.reminding = s_sit.reminding;
    s_snapshot.rssi = s_ble.rssi;
    s_snapshot.resolved_count = s_ble.resolved_count;
    s_snapshot.enroll_remaining_ms = s_ble.enroll_remaining_ms;
    snprintf(s_snapshot.fingerprint, sizeof(s_snapshot.fingerprint), "%s", s_ble.fingerprint);
    snprintf(s_snapshot.device_name, sizeof(s_snapshot.device_name), "%s", s_ble.device_name);
    state_publish(FOCUS_STATE_DOMAIN, &s_snapshot, sizeof(s_snapshot));
}

/* ---------- 本地清除（解绑/重置时） ---------- */

/* 前置声明：clear_local 先于定义使用（复位后立即重应用设备配置） */
static void apply_device_config(uint64_t now);

static void clear_local(void)
{
    /* 设备被解绑或令牌失效时，上一用户的手机 IRK 与策略不留给下一个租户 */
    if (s.unbound_cleared) return;
    s.unbound_cleared = true;
    s_env.ble_clear();
    s_env.store_reset();

    /* 状态机回到存储默认；启停/阈值回到设备配置——同一事件里
     * config_sync 先复位整包（订阅顺序=初始化顺序，由组合根保证）。 */
    sit_config_t config;
    s_env.store_get_config(&config);
    sit_reminder_init(&s_sit, &config, (int64_t)kernel_now());
    apply_device_config(kernel_now());
    s.was_enrolled = false;
    s.was_present = false;
    s.enroll_in_progress = false;
    s.enroll_ack_pending = false;
    s.pairing_clear_ack_pending = false;
    s.enroll_nonce[0] = '\0';
    s.enroll_result[0] = '\0';
    s.last_resolved_count = 0;
    s.config_retry_at = 0;
    s.report_at = (int64_t)kernel_now() + FOCUS_HEARTBEAT_BOOT_DELAY_MS;
    s_snapshot.badge[0] = '\0';
    s_snapshot.badge_active = false;
    publish();
}

static bool ensure_ble_ready(void)
{
    if (s.ble_ready) return true;
    if (!s_env.ble_ready()) return false;
    s.ble_ready = true;
    return true;
}

/* ---------- 配置应用 ---------- */

/* 服务端设备配置整包 → 久坐状态机：启停与阈值取 focus 组；
 * 离场判定/RSSI 阈值保留 sit_reminder_store 的本地值。 */
static void apply_device_config(uint64_t now)
{
    device_cfg_t cfg;
    device_config_get(&cfg);
    sit_config_t config;
    s_env.store_get_config(&config);
    config.enabled = cfg.focus.enabled;
    config.sit_minutes = cfg.focus.sit_minutes;
    s_env.store_set_config(&config);
    sit_reminder_set_config(&s_sit, &config, (int64_t)now);
    ESP_LOGI(TAG, "久坐策略生效：阈值 %u 分钟（enabled=%d），离场判定 %u 秒，RSSI %d dBm",
             (unsigned)config.sit_minutes, config.enabled,
             (unsigned)config.away_timeout_sec, (int)config.rssi_threshold);
    if (config.enabled) {
        if (ensure_ble_ready()) s_env.ble_scan(true);
    } else if (s.ble_ready) {
        s_env.ble_scan(false);
    }
}

static void on_config_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;   /* 链接域善后 */
    if (status.err != ESP_OK || !resp) {
        ESP_LOGW(TAG, "在场配置获取失败: err=%d HTTP=%d", (int)status.err, status.http_status);
        s.config_retry_at = now + 30000;
        return;
    }
    const focus_config_resp_t *config = resp;
    /* 策略参数已移至设备配置整包（config_sync/EVT_DEVICE_CONFIG）：
     * 本端点只承载配对命令（enroll/clear）。 */

    if (config->clear_pairing) {
        s_env.ble_clear();
        s.pairing_clear_ack_pending = true;
        s.report_at = (int64_t)now;
    }

    if (config->enroll_requested && config->enroll_nonce[0]) {
        if (strcmp(s.enroll_nonce, config->enroll_nonce) != 0) {
            snprintf(s.enroll_nonce, sizeof(s.enroll_nonce), "%s", config->enroll_nonce);
            s.enroll_in_progress = true;
            s.enroll_ack_pending = false;
            s.enroll_result[0] = '\0';
            /* BLE 与 EVT_CMD_BLE_ENROLL 路径同规则：惰性初始化后再开窗。
             * 功能关闭时 BLE 尚未就绪，不初始化直接下发必然 failed。 */
            if (!ensure_ble_ready() || !s_env.ble_enroll(FOCUS_ENROLL_WINDOW_MS)) {
                snprintf(s.enroll_result, sizeof(s.enroll_result), "failed");
                s.enroll_ack_pending = true;
                s.enroll_in_progress = false;
                s.report_at = (int64_t)now;
            }
        }
    } else if (s.enroll_in_progress) {
        /* 网页端取消或命令过期，停止等待 */
        s.enroll_in_progress = false;
    }

    s.config_retry_at = now + 60000;
}

static void on_report_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep; (void)resp;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;
    if (status.err == ESP_OK) {
        /* 配对回执已送达：清空待确认状态。 */
        s.enroll_ack_pending = false;
        s.pairing_clear_ack_pending = false;
        s.enroll_nonce[0] = '\0';
        s.enroll_result[0] = '\0';
        s.report_at = (int64_t)now + FOCUS_HEARTBEAT_MS;
    } else {
        ESP_LOGW(TAG, "在场心跳上报失败: err=%d HTTP=%d", (int)status.err, status.http_status);
        s.report_at = (int64_t)now + 30000;
    }
}

static void request_config(uint64_t now)
{
    if (!link_bound()) return;
    if (!config_service_https_ready() || !online_now()) { s.config_retry_at = now + 2000; return; }
    app_config_t config;
    config_service_get(&config);
    if (!config.device_token[0] || broker_busy(NET_EP_PRESENCE_CONFIG)) return;
    if ((int64_t)now < s.config_retry_at) return;
    if (broker_request(NET_EP_PRESENCE_CONFIG, NULL, 0)) {
    } else {
        s.config_retry_at = now + 1000;
    }
}

/* ---------- 心跳 ---------- */

static void request_report(uint64_t now)
{
    if (!link_bound()) return;
    if (!s_sit.config.enabled) return;
    if (!config_service_https_ready() || !online_now()) { s.report_at = (int64_t)now + 2000; return; }
    app_config_t config;
    config_service_get(&config);
    if (!config.device_token[0] || broker_busy(NET_EP_PRESENCE_REPORT)) return;
    if ((int64_t)now < s.report_at) return;

    focus_report_req_t req = {0};
    snprintf(req.status, sizeof(req.status), "%s", s_sit.present ? "present" : "absent");
    if (s.enroll_ack_pending || s.pairing_clear_ack_pending) {
        req.enrolled = s_ble.enrolled;
        snprintf(req.fingerprint, sizeof(req.fingerprint), "%s", s_ble.fingerprint);
        snprintf(req.enroll_nonce, sizeof(req.enroll_nonce), "%s", s.enroll_nonce);
        snprintf(req.enroll_result, sizeof(req.enroll_result), "%s", s.enroll_result);
        req.pairing_cleared = s.pairing_clear_ack_pending;
    }

    if (!broker_request(NET_EP_PRESENCE_REPORT, &req, sizeof(req))) {
        s.report_at = (int64_t)now + 1000;
    }
}

/* ---------- 在场状态与角标 ---------- */

static void handle_enrollment_state(uint64_t now)
{
    if (s_ble.enrolled && !s.was_enrolled) {
        if (s.enroll_in_progress) {
            snprintf(s.enroll_result, sizeof(s.enroll_result), "enrolled");
            s.enroll_ack_pending = true;
            s.enroll_in_progress = false;
        }
        s.report_at = (int64_t)now;
    }

    if (!s_ble.enrolled) {
        if (s.enroll_in_progress && !s_ble.advertising && !s.enroll_ack_pending) {
            snprintf(s.enroll_result, sizeof(s.enroll_result), "expired");
            s.enroll_ack_pending = true;
            s.enroll_in_progress = false;
            s.report_at = (int64_t)now;
        }
    }
    s.was_enrolled = s_ble.enrolled;
}

static void update_badge(void)
{
    char badge[24] = "";
    bool active = false;

    if (s_sit.config.enabled && s_ble.enrolled && link_bound()) {
        sit_snapshot_t snapshot;
        sit_reminder_snapshot(&s_sit, (int64_t)kernel_now(), &snapshot);
        if (snapshot.present) {
            /* 人走开前累计持续递增；提醒期间角标照常走，横幅另行提示。 */
            int minutes = (int)(snapshot.elapsed_ms / 60000);
            int seconds = (int)((snapshot.elapsed_ms / 1000) % 60);
            if (minutes > 999) minutes = 999;
            snprintf(badge, sizeof(badge), "%s %02d:%02d", "专注", minutes, seconds);
            active = true;
        } else {
            snprintf(badge, sizeof(badge), "%s", "离开");
        }
    }

    if (strcmp(badge, s_snapshot.badge) != 0 || active != s_snapshot.badge_active) {
        snprintf(s_snapshot.badge, sizeof(s_snapshot.badge), "%s", badge);
        s_snapshot.badge_active = active;
        publish();
    }
}

/* ---------- 事件与节奏 ---------- */

static void on_event(const event_t *event, void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();
    switch (event->type) {
    case EVT_CMD_BLE_ENROLL:
        if (ensure_ble_ready()) s_env.ble_enroll(FOCUS_ENROLL_WINDOW_MS);
        break;
    case EVT_DEVICE_CONFIG:
        /* 服务端整包应用完成：启停/阈值即时生效 */
        apply_device_config(now);
        break;
    case EVT_LINK_BOUND:
        /* 绑定即恢复“未清除”语义；策略开启时恢复扫描，心跳等一个判定期再发 */
        s.unbound_cleared = false;
        s.config_retry_at = now;
        s.report_at = (int64_t)now + FOCUS_HEARTBEAT_BOOT_DELAY_MS;
        if (s_sit.config.enabled && ensure_ble_ready()) s_env.ble_scan(true);
        break;
    case EVT_LINK_RESET:
    case EVT_FORBIDDEN:
        clear_local();
        break;
    default:
        break;
    }
}

static void tick(void *ctx)
{
    (void)ctx;
    uint64_t now = kernel_now();

    /* BLE 快照 → 状态机 → 在场判定 → 角标/横幅 */
    s_env.ble_snapshot(&s_ble);
    bool seen = s_ble.resolved_count != s.last_resolved_count;
    s.last_resolved_count = s_ble.resolved_count;

    sit_reminder_update(&s_sit, seen, s_ble.rssi, (int64_t)now);
    if (s_sit.present != s.was_present) {
        /* 状态翻转立即心跳：服务端段边界与页面当前状态都即时生效。 */
        s.was_present = s_sit.present;
        s.report_at = (int64_t)now;
    }
    handle_enrollment_state(now);
    update_badge();

    /* 门户状态页依赖 BLE 门面字段（配对按钮可用性、倒计时、设备名、指纹）；
     * badge 只在角标文案变化时发布，这里检测其余字段漂移后补发状态域快照。 */
    if (s_snapshot.initialized != s_ble.initialized
        || s_snapshot.enrolled != s_ble.enrolled
        || s_snapshot.advertising != s_ble.advertising
        || s_snapshot.scanning != s_ble.scanning
        || s_snapshot.present != s_ble.present
        || s_snapshot.reminding != s_sit.reminding
        || s_snapshot.enroll_remaining_ms != s_ble.enroll_remaining_ms
        || strcmp(s_snapshot.device_name, s_ble.device_name) != 0
        || strcmp(s_snapshot.fingerprint, s_ble.fingerprint) != 0) {
        publish();
    }

    request_config(now);
    request_report(now);
}

void focus_svc_bind(const focus_env_t *env)
{
    if (env) s_env = *env;
}

void focus_svc_init(void)
{
    memset(&s, 0, sizeof(s));
    s_env.store_init();

    sit_config_t config;
    s_env.store_get_config(&config);
    sit_reminder_init(&s_sit, &config, (int64_t)kernel_now());
    /* 服务端整包（或内置默认）立即生效：启停/阈值不依赖首拉成功 */
    apply_device_config(kernel_now());

    s.unbound_cleared = !link_bound();
    s.config_retry_at = 0;
    /* 首条心跳兜底延迟：present 翻转可提前触发；absent 首跳等判定期。 */
    s.report_at = (int64_t)kernel_now() + FOCUS_HEARTBEAT_BOOT_DELAY_MS;
    publish();

    broker_set_handler(NET_EP_PRESENCE_CONFIG, on_config_result, NULL);
    broker_set_handler(NET_EP_PRESENCE_REPORT, on_report_result, NULL);
    event_subscribe((1u << EVT_CMD_BLE_ENROLL) | (1u << EVT_LINK_BOUND)
                    | (1u << EVT_LINK_RESET) | (1u << EVT_FORBIDDEN)
                    | (1u << EVT_DEVICE_CONFIG), on_event, NULL);
    kernel_timer_every(500, tick, NULL);
}
