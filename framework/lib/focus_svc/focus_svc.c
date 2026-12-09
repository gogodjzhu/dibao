/* 番茄专注服务实现：控制器番茄段（~300 行）的移植。
 * BLE 与存储全部经 env 注入；跨域只在绑定/解绑事件上联动。 */
#include "focus_svc.h"
#include "config_service.h"
#include "event_bus.h"
#include "kernel.h"
#include "link_svc.h"
#include "net_broker.h"
#include "state_store.h"
#include "system_state.h"
#include "time_service.h"

#include <esp_log.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "FOCUS";

static focus_env_t s_env;
static pomodoro_t s_pomodoro;
static focus_ble_t s_ble;
static focus_snapshot_t s_snapshot;

static struct {
    bool ble_ready;
    uint32_t last_resolved_count;
    bool was_enrolled;
    int64_t enrolled_at_ms;
    bool enroll_in_progress;
    bool enroll_ack_pending;
    bool pairing_clear_ack_pending;
    bool unbound_cleared;
    char enroll_nonce[40];
    char enroll_result[16];
    uint8_t last_state;
    int64_t last_state_report_at;
    int64_t config_retry_at;
    int64_t state_retry_at;
    int64_t sessions_retry_at;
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
    s_snapshot.enabled = s_pomodoro.config.enabled;
    s_snapshot.initialized = s_ble.initialized;
    s_snapshot.enrolled = s_ble.enrolled;
    s_snapshot.scanning = s_ble.scanning;
    s_snapshot.advertising = s_ble.advertising;
    s_snapshot.present = s_ble.present;
    s_snapshot.rssi = s_ble.rssi;
    s_snapshot.resolved_count = s_ble.resolved_count;
    s_snapshot.enroll_remaining_ms = s_ble.enroll_remaining_ms;
    snprintf(s_snapshot.fingerprint, sizeof(s_snapshot.fingerprint), "%s", s_ble.fingerprint);
    snprintf(s_snapshot.device_name, sizeof(s_snapshot.device_name), "%s", s_ble.device_name);
    state_publish(FOCUS_STATE_DOMAIN, &s_snapshot, sizeof(s_snapshot));
}

/* ---------- 本地清除（解绑/重置时） ---------- */

static void clear_local(void)
{
    /* 设备被解绑或令牌失效时，上一用户的手机 IRK 与待上传会话不留给下一个租户 */
    if (s.unbound_cleared) return;
    s.unbound_cleared = true;
    s_env.ble_clear();
    s_env.store_reset();

    pomodoro_config_t config;
    s_env.store_get_config(&config);
    int64_t epoch_ms = 0;
    bool time_valid = s_env.epoch_ms(&epoch_ms);
    pomodoro_init(&s_pomodoro, &config, s_env.boot_id(), (int64_t)kernel_now(),
                  time_valid ? epoch_ms : 0);
    s.was_enrolled = false;
    s.enrolled_at_ms = 0;
    s.enroll_in_progress = false;
    s.enroll_ack_pending = false;
    s.pairing_clear_ack_pending = false;
    s.enroll_nonce[0] = '\0';
    s.enroll_result[0] = '\0';
    s.last_resolved_count = 0;
    s.config_retry_at = 0;
    s.state_retry_at = 0;
    s.sessions_retry_at = 0;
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

/* ---------- 配置应用与上报 ---------- */

static void apply_config(const focus_settings_t *settings, uint64_t now)
{
    pomodoro_config_t config = {
        .enabled = settings->enabled,
        .focus_minutes = settings->focus_minutes,
        .break_minutes = settings->break_minutes,
        .away_timeout_sec = settings->away_timeout_seconds,
        .rssi_threshold = settings->rssi_threshold,
        .min_focus_minutes = settings->min_focus_minutes,
        .report_sessions = settings->report_sessions,
    };
    int64_t epoch_ms = 0;
    bool time_valid = s_env.epoch_ms(&epoch_ms);
    s_env.store_set_config(&config);
    pomodoro_set_config(&s_pomodoro, &config, (int64_t)now, time_valid ? epoch_ms : 0);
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
        ESP_LOGW(TAG, "番茄配置获取失败: err=%d HTTP=%d", (int)status.err, status.http_status);
        s.config_retry_at = now + 30000;
        return;
    }
    const focus_config_resp_t *config = resp;
    int64_t epoch_ms = 0;
    bool time_valid = s_env.epoch_ms(&epoch_ms);
    apply_config(&config->settings, now);

    if (config->clear_pairing) {
        s_env.ble_clear();
        s.pairing_clear_ack_pending = true;
        s.state_retry_at = now;
    }

    if (config->enroll_requested && config->enroll_nonce[0]) {
        if (strcmp(s.enroll_nonce, config->enroll_nonce) != 0) {
            snprintf(s.enroll_nonce, sizeof(s.enroll_nonce), "%s", config->enroll_nonce);
            s.enroll_in_progress = true;
            s.enroll_ack_pending = false;
            s.enroll_result[0] = '\0';
            /* BLE 与 EVT_CMD_BLE_ENROLL 路径同规则：惰性初始化后再开窗。
             * 番茄功能关闭时 BLE 尚未就绪，不初始化直接下发必然 failed。 */
            if (!ensure_ble_ready() || !s_env.ble_enroll(FOCUS_ENROLL_WINDOW_MS)) {
                snprintf(s.enroll_result, sizeof(s.enroll_result), "failed");
                s.enroll_ack_pending = true;
                s.enroll_in_progress = false;
                s.state_retry_at = now;
            }
        }
    } else if (s.enroll_in_progress) {
        /* 管理页取消或命令过期，停止等待 */
        s.enroll_in_progress = false;
    }

    s.config_retry_at = now + 60000;
}

static void on_state_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep; (void)resp;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;
    if (status.err == ESP_OK) {
        s.last_state_report_at = now;
        s.state_retry_at = now + 60000;
        s.enroll_ack_pending = false;
        s.pairing_clear_ack_pending = false;
        s.enroll_nonce[0] = '\0';
        s.enroll_result[0] = '\0';
    } else {
        ESP_LOGW(TAG, "番茄状态上报失败: err=%d HTTP=%d", (int)status.err, status.http_status);
        s.last_state_report_at = now;
        s.state_retry_at = now + 30000;
    }
}

static void on_sessions_result(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx; (void)ep; (void)resp;
    uint64_t now = kernel_now();
    if (status.http_status == 401 || status.http_status == 403) return;
    if (status.err == ESP_OK) {
        s_env.store_ack((uint8_t)status.tag);
        s.sessions_retry_at = now;
    } else {
        ESP_LOGW(TAG, "番茄会话上报失败: err=%d HTTP=%d", (int)status.err, status.http_status);
        s.sessions_retry_at = now + 30000;
    }
}

static void request_config(uint64_t now)
{
    if (!link_bound()) return;
    if (!config_service_https_ready() || !online_now()) { s.config_retry_at = now + 2000; return; }
    app_config_t config;
    config_service_get(&config);
    if (!config.device_token[0] || broker_busy(NET_EP_POMODORO_CONFIG)) return;
    if ((int64_t)now < s.config_retry_at) return;
    if (broker_request(NET_EP_POMODORO_CONFIG, NULL, 0)) {
    } else {
        s.config_retry_at = now + 1000;
    }
}

/* epoch 毫秒 → ISO8601（上报字段格式） */
static void format_epoch_ms(int64_t ms, char *out, size_t size)
{
    if (!out || size == 0) return;
    out[0] = '\0';
    if (ms <= 0) return;
    time_t seconds = (time_t)(ms / 1000);
    struct tm tm;
    if (!gmtime_r(&seconds, &tm)) return;
    strftime(out, size, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static void request_state(uint64_t now)
{
    if (!link_bound()) return;
    if (!config_service_https_ready() || !online_now()) { s.state_retry_at = now + 2000; return; }
    app_config_t config;
    config_service_get(&config);
    if (!config.device_token[0] || broker_busy(NET_EP_POMODORO_STATE)) return;
    if ((int64_t)now < s.state_retry_at) return;

    pomodoro_snapshot_t snapshot;
    pomodoro_snapshot(&s_pomodoro, (int64_t)now, &snapshot);

    focus_state_req_t req = {
        .enrolled = s_ble.enrolled,
        .present = snapshot.present,
        .rssi = s_ble.rssi,
        .pairing_cleared = s.pairing_clear_ack_pending,
    };
    snprintf(req.fingerprint, sizeof(req.fingerprint), "%s", s_ble.fingerprint);
    if (snapshot.state == POMODORO_STATE_WORK) snprintf(req.state, sizeof(req.state), "work");
    else if (snapshot.state == POMODORO_STATE_REST) snprintf(req.state, sizeof(req.state), "rest");

    int64_t epoch_ms = 0;
    bool time_valid = s_env.epoch_ms(&epoch_ms);
    if (time_valid) {
        if (s.enrolled_at_ms > 0) {
            format_epoch_ms(s.enrolled_at_ms, req.enrolled_at, sizeof(req.enrolled_at));
        }
        if (snapshot.since_ms > 0) {
            format_epoch_ms(snapshot.since_ms, req.since, sizeof(req.since));
        }
        if (s_ble.last_seen_ms > 0) {
            int64_t last_epoch = epoch_ms - ((int64_t)now - s_ble.last_seen_ms);
            if (last_epoch > 0) format_epoch_ms(last_epoch, req.last_seen_at, sizeof(req.last_seen_at));
        }
    }
    if (s.enroll_ack_pending) {
        snprintf(req.enroll_nonce, sizeof(req.enroll_nonce), "%s", s.enroll_nonce);
        snprintf(req.enroll_result, sizeof(req.enroll_result), "%s", s.enroll_result);
    }

    if (broker_request(NET_EP_POMODORO_STATE, &req, sizeof(req))) {
    } else {
        s.state_retry_at = now + 1000;
    }
}

static void request_sessions(uint64_t now)
{
    if (!link_bound()) return;
    if (!config_service_https_ready() || !online_now()) { s.sessions_retry_at = now + 2000; return; }
    app_config_t config;
    config_service_get(&config);
    if (!config.device_token[0] || broker_busy(NET_EP_POMODORO_SESSIONS)) return;
    if ((int64_t)now < s.sessions_retry_at) return;

    if (!s_pomodoro.config.report_sessions || s_env.store_pending() == 0) return;

    focus_sessions_req_t req;
    req.count = s_env.store_peek(req.sessions, 4);
    if (!req.count) return;
    req.tag = req.count;   /* 回执标签 = 上报条数，成功后确认前 N 条 */
    if (broker_request(NET_EP_POMODORO_SESSIONS, &req, sizeof(req))) {
        /* 上报条数随请求回执标签返回，成功后确认前 N 条 */
    } else {
        s.sessions_retry_at = now + 1000;
    }
}

/* ---------- 在场状态与角标 ---------- */

static void handle_enrollment_state(uint64_t now, bool time_valid, int64_t epoch_ms)
{
    if (s_ble.enrolled && !s.was_enrolled) {
        s.enrolled_at_ms = (time_valid && epoch_ms > 0) ? epoch_ms : 0;
        if (s.enroll_in_progress) {
            snprintf(s.enroll_result, sizeof(s.enroll_result), "enrolled");
            s.enroll_ack_pending = true;
            s.enroll_in_progress = false;
        }
        s.state_retry_at = now;
    }

    if (!s_ble.enrolled) {
        s.enrolled_at_ms = 0;
        if (s.enroll_in_progress && !s_ble.advertising && !s.enroll_ack_pending) {
            snprintf(s.enroll_result, sizeof(s.enroll_result), "expired");
            s.enroll_ack_pending = true;
            s.enroll_in_progress = false;
            s.state_retry_at = now;
        }
    }
    s.was_enrolled = s_ble.enrolled;
}

static void update_badge(void)
{
    char badge[24] = "";
    bool active = false;

    if (s_pomodoro.config.enabled && s_ble.enrolled && link_bound()) {
        pomodoro_snapshot_t snapshot;
        pomodoro_snapshot(&s_pomodoro, (int64_t)kernel_now(), &snapshot);
        if (snapshot.state == POMODORO_STATE_WORK || snapshot.state == POMODORO_STATE_REST) {
            int minutes = (int)(snapshot.elapsed_ms / 60000);
            int seconds = (int)((snapshot.elapsed_ms / 1000) % 60);
            if (minutes > 999) minutes = 999;
            snprintf(badge, sizeof(badge), "%s %02d:%02d",
                     snapshot.state == POMODORO_STATE_WORK ? "专注" : "休息", minutes, seconds);
            active = snapshot.state == POMODORO_STATE_WORK;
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
    case EVT_LINK_BOUND:
        /* 绑定即恢复“未清除”语义；缓存策略开启时恢复扫描 */
        s.unbound_cleared = false;
        s.config_retry_at = now;
        s.state_retry_at = now + 5000;
        s.sessions_retry_at = now + 5000;
        if (s_pomodoro.config.enabled && ensure_ble_ready()) s_env.ble_scan(true);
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

    /* BLE 快照 → 状态机 → 本地缓存 → 角标 */
    s_env.ble_snapshot(&s_ble);
    bool seen = s_ble.resolved_count != s.last_resolved_count;
    s.last_resolved_count = s_ble.resolved_count;

    int64_t epoch_ms = 0;
    bool time_valid = s_env.epoch_ms(&epoch_ms);
    pomodoro_update(&s_pomodoro, seen, s_ble.rssi, (int64_t)now,
                    time_valid ? epoch_ms : 0);
    handle_enrollment_state(now, time_valid, epoch_ms);

    pomodoro_session_t session;
    while (pomodoro_take_session(&s_pomodoro, &session)) {
        s_env.store_add_session(&session);
    }

    if (link_bound()) {
        pomodoro_snapshot_t snapshot;
        pomodoro_snapshot(&s_pomodoro, (int64_t)now, &snapshot);
        if (snapshot.state != s.last_state) {
            s.last_state = (uint8_t)snapshot.state;
            s.state_retry_at = now;
        }
        if (s.last_state_report_at > 0
            && (int64_t)now - s.last_state_report_at >= 60000) {
            s.state_retry_at = now;
        }
    }
    update_badge();

    /* 门户状态页依赖 BLE 门面字段（配对按钮可用性、倒计时、设备名、指纹）；
     * badge 只在角标文案变化时发布，这里检测其余字段漂移后补发状态域快照。 */
    if (s_snapshot.initialized != s_ble.initialized
        || s_snapshot.enrolled != s_ble.enrolled
        || s_snapshot.advertising != s_ble.advertising
        || s_snapshot.scanning != s_ble.scanning
        || s_snapshot.present != s_ble.present
        || s_snapshot.enroll_remaining_ms != s_ble.enroll_remaining_ms
        || strcmp(s_snapshot.device_name, s_ble.device_name) != 0
        || strcmp(s_snapshot.fingerprint, s_ble.fingerprint) != 0) {
        publish();
    }

    request_config(now);
    request_state(now);
    request_sessions(now);
}

void focus_svc_bind(const focus_env_t *env)
{
    if (env) s_env = *env;
}

void focus_svc_init(void)
{
    memset(&s, 0, sizeof(s));
    s_env.store_init();

    pomodoro_config_t config;
    s_env.store_get_config(&config);
    int64_t epoch_ms = 0;
    bool time_valid = s_env.epoch_ms(&epoch_ms);
    pomodoro_init(&s_pomodoro, &config, s_env.boot_id(), (int64_t)kernel_now(),
                  time_valid ? epoch_ms : 0);

    s.unbound_cleared = !link_bound();
    s.config_retry_at = 0;
    s.state_retry_at = 5000;
    s.sessions_retry_at = 5000;
    publish();

    broker_set_handler(NET_EP_POMODORO_CONFIG, on_config_result, NULL);
    broker_set_handler(NET_EP_POMODORO_STATE, on_state_result, NULL);
    broker_set_handler(NET_EP_POMODORO_SESSIONS, on_sessions_result, NULL);
    event_subscribe((1u << EVT_CMD_BLE_ENROLL) | (1u << EVT_LINK_BOUND)
                    | (1u << EVT_LINK_RESET) | (1u << EVT_FORBIDDEN), on_event, NULL);
    kernel_timer_every(500, tick, NULL);
}
