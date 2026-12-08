#include "app_controller.h"
#include "app_config.h"
#include "ble_presence.h"
#include "board_led.h"
#include "button_input.h"
#include "content_view.h"
#include "display_driver.h"
#include "http_server.h"
#include "network_worker.h"
#include "pomodoro.h"
#include "pomodoro_store.h"
#include "stock_snapshot.h"
#include "ui_animation.h"
#include "ui_limits.h"
#include "wifi_manager.h"
#include "sdkconfig.h"

#include <esp_log.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <esp_sntp.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "APP";
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static app_snapshot_t s_snapshot;
static app_pairing_snapshot_t s_pairing;
static int64_t s_restart_at;
/* 配网页/网络任务请求应用任务初始化 BLE；NimBLE 只在设备绑定后按需启动。 */
static volatile bool s_ble_init_requested;
static volatile bool s_ble_enroll_requested;

static struct {
    app_state_t state;
    network_result_t candidate;
    bool has_candidate, has_content, next_pending, online;
    uint32_t sequence, next_id, rating_id;
    int64_t retry_at, shown_at;

    /* 行情缓存独立于内容轮播：绑定后按服务端建议间隔刷新，
     * 新数据在下一张内容渲染时交给 banner。 */
    stock_snapshot_t stocks;
    bool stocks_pending;
    uint32_t stocks_id;
    int64_t stocks_retry_at;

    /* 番茄专注：BLE 只提供在场信号，状态机负责工作/休息会话。 */
    pomodoro_t pomodoro;
    ble_presence_snapshot_t ble;
    bool ble_initialized;
    uint32_t last_resolved_count;
    bool pomodoro_was_enrolled;
    bool pomodoro_config_pending, pomodoro_state_pending, pomodoro_sessions_pending;
    uint32_t pomodoro_config_id, pomodoro_state_id, pomodoro_sessions_id;
    int64_t pomodoro_config_retry_at, pomodoro_state_retry_at, pomodoro_sessions_retry_at;
    int64_t pomodoro_last_state_report_at;
    int64_t pomodoro_enrolled_at_ms;
    bool enroll_in_progress;
    bool enroll_ack_pending;
    bool pairing_clear_ack_pending;
    bool focus_unbound_cleared;
    char enroll_nonce[BACKEND_ENROLL_NONCE_MAX];
    char enroll_result[16];
    uint8_t last_pomodoro_state;

    wifi_status_t last_wifi;
    wifi_work_mode_t last_mode;

    app_pairing_snapshot_t pairing;
    bool register_pending, me_pending, pairing_pending, refresh_pending;
    uint32_t register_id, me_id, pairing_id, refresh_id;
    int64_t pairing_retry_at;
    uint32_t config_generation;
    char hardware[CONFIG_DEVICE_MAX];
    app_link_state_t rendered_state;
    char rendered_code[8];
    char rendered_message[96];
} s_app;

void app_controller_get_snapshot(app_snapshot_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = s_snapshot;
    portEXIT_CRITICAL(&s_lock);
}

void app_controller_get_pairing(app_pairing_snapshot_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = s_pairing;
    portEXIT_CRITICAL(&s_lock);
}

void app_controller_request_restart(unsigned delay_ms)
{
    int64_t deadline = esp_timer_get_time() / 1000 + delay_ms;
    portENTER_CRITICAL(&s_lock);
    if (!s_restart_at || deadline < s_restart_at) s_restart_at = deadline;
    portEXIT_CRITICAL(&s_lock);
}

void app_controller_request_ble_enroll(void)
{
    portENTER_CRITICAL(&s_lock);
    s_ble_init_requested = true;
    s_ble_enroll_requested = true;
    portEXIT_CRITICAL(&s_lock);
}

#define MAX_CONSECUTIVE_FAILURES 30
#define FAILURE_RETRY_MS 5000
#define LINK_RETRY_MS 5000
/* 行情是装饰数据：失败只退避重试，不计入内容连续失败计数。 */
#define STOCK_FAILURE_RETRY_MS 30000

static void publish_pairing(void)
{
    portENTER_CRITICAL(&s_lock);
    s_pairing = s_app.pairing;
    portEXIT_CRITICAL(&s_lock);
}

static void set_link(app_link_state_t state, const char *message)
{
    s_app.pairing.state = state;
    snprintf(s_app.pairing.message, sizeof(s_app.pairing.message), "%s", message ? message : "");
    publish_pairing();
}

static void record_error(net_result_t result)
{
    portENTER_CRITICAL(&s_lock);
    s_snapshot.last_error = result.error;
    s_snapshot.last_http_status = result.http_status;
    if (result.error != ESP_OK) {
        s_snapshot.failures++;
        if (s_snapshot.failures >= MAX_CONSECUTIVE_FAILURES) {
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGE(TAG, "连续 %u 次失败，重启恢复", s_snapshot.failures);
            app_controller_request_restart(100);
            return;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (result.error != ESP_OK) {
        ESP_LOGW(TAG, "请求失败: %s，HTTP=%d，内部堆 %u", esp_err_to_name(result.error),
                 result.http_status, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
}

static void clear_content(void)
{
    if (s_app.has_candidate) {
        free(s_app.candidate.jpeg.data);
        s_app.has_candidate = false;
    }
    s_app.has_content = false;
    s_app.next_pending = false;
}

static void clear_stocks(void)
{
    stock_snapshot_clear(&s_app.stocks);
    s_app.stocks_pending = false;
    s_app.stocks_id = 0;
    s_app.stocks_retry_at = 0;
}

static void show_link_screen(void)
{
    if (s_app.pairing.state == APP_LINK_BOUND) return;
    if (s_app.rendered_state == s_app.pairing.state
        && strcmp(s_app.rendered_code, s_app.pairing.pairing_code) == 0
        && strcmp(s_app.rendered_message, s_app.pairing.message) == 0) return;
    s_app.rendered_state = s_app.pairing.state;
    snprintf(s_app.rendered_code, sizeof(s_app.rendered_code), "%s", s_app.pairing.pairing_code);
    snprintf(s_app.rendered_message, sizeof(s_app.rendered_message), "%s", s_app.pairing.message);
    ui_pairing_info_t info = {
        .state = s_app.pairing.state,
        .server_url = s_app.pairing.server_url,
        .code = s_app.pairing.pairing_code,
        .user_name = s_app.pairing.user_name,
        .device_name = s_app.pairing.device_name,
        .message = s_app.pairing.message,
    };
    ui_animation_show_pairing(&info);
}

/* HTTPS 证书校验需要可信时间；设备无 RTC，联网后通过 SNTP 校时。 */
#define TIME_VALID_THRESHOLD 1700000000

static void start_sntp(void)
{
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.cloudflare.com");
    esp_sntp_init();
}

static bool https_time_ready(const app_config_t *config)
{
    if (strncmp(config->api_base_url, "https://", 8) != 0) return true;
    return time(NULL) >= TIME_VALID_THRESHOLD;
}

/* ---------- 番茄专注：BLE 在场信号 → 工作/休息会话 ---------- */

static bool epoch_ms_now(int64_t *out)
{
    time_t seconds = time(NULL);
    if (seconds < TIME_VALID_THRESHOLD) return false;
    if (out) *out = (int64_t)seconds * 1000;
    return true;
}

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

static bool ensure_ble_ready(void)
{
    if (s_app.ble_initialized) return true;
    esp_err_t err = ble_presence_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BLE 初始化失败: %s", esp_err_to_name(err));
        return false;
    }
    s_app.ble_initialized = true;
    ESP_LOGI(TAG, "BLE 初始化后内部堆 %u（最大块 %u），总 %d",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (int)esp_get_free_heap_size());
    return true;
}

static void clear_local_focus(void)
{
    /* 设备被解绑或令牌失效时，上一用户的手机 IRK 与待上传会话不应留给下一个租户。 */
    ble_presence_clear_irk();
    pomodoro_store_reset();

    pomodoro_config_t config;
    pomodoro_store_get_config(&config);
    int64_t epoch_ms = 0;
    bool time_valid = epoch_ms_now(&epoch_ms);
    uint64_t boot_id = ((uint64_t)esp_random() << 32) | (uint64_t)esp_random();
    pomodoro_init(&s_app.pomodoro, &config, boot_id, esp_timer_get_time() / 1000,
                  time_valid ? epoch_ms : 0);
    s_app.pomodoro_was_enrolled = false;
    s_app.pomodoro_enrolled_at_ms = 0;
    s_app.enroll_in_progress = false;
    s_app.enroll_ack_pending = false;
    s_app.pairing_clear_ack_pending = false;
    s_app.enroll_nonce[0] = '\0';
    s_app.enroll_result[0] = '\0';
    s_app.last_resolved_count = 0;
    s_app.pomodoro_config_pending = s_app.pomodoro_state_pending = s_app.pomodoro_sessions_pending = false;
    s_app.pomodoro_config_id = s_app.pomodoro_state_id = s_app.pomodoro_sessions_id = 0;
    s_app.pomodoro_config_retry_at = 0;
    s_app.pomodoro_state_retry_at = 0;
    s_app.pomodoro_sessions_retry_at = 0;
    s_app.focus_unbound_cleared = true;
}

static void apply_pomodoro_config(const backend_pomodoro_settings_t *settings,
                                  int64_t now, int64_t epoch_ms)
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
    pomodoro_store_set_config(&config);
    pomodoro_set_config(&s_app.pomodoro, &config, now, epoch_ms);
    if (config.enabled) {
        if (ensure_ble_ready()) ble_presence_set_scanning(true);
    } else if (s_app.ble_initialized) {
        ble_presence_set_scanning(false);
    }
}

static void handle_pomodoro_config(const network_result_t *result, int64_t now)
{
    int64_t epoch_ms = 0;
    bool time_valid = epoch_ms_now(&epoch_ms);
    apply_pomodoro_config(&result->pomodoro.settings, now, time_valid ? epoch_ms : 0);

    if (result->pomodoro.clear_pairing) {
        ble_presence_clear_irk();
        s_app.pairing_clear_ack_pending = true;
        s_app.pomodoro_state_retry_at = now;
    }

    if (result->pomodoro.enroll_requested && result->pomodoro.enroll_nonce[0]) {
        if (strcmp(s_app.enroll_nonce, result->pomodoro.enroll_nonce) != 0) {
            snprintf(s_app.enroll_nonce, sizeof(s_app.enroll_nonce), "%s",
                     result->pomodoro.enroll_nonce);
            s_app.enroll_in_progress = true;
            s_app.enroll_ack_pending = false;
            s_app.enroll_result[0] = '\0';
            if (ble_presence_start_enroll(120000) != ESP_OK) {
                snprintf(s_app.enroll_result, sizeof(s_app.enroll_result), "failed");
                s_app.enroll_ack_pending = true;
                s_app.enroll_in_progress = false;
                s_app.pomodoro_state_retry_at = now;
            }
        }
    } else if (s_app.enroll_in_progress) {
        /* 管理页取消或命令过期，停止等待。 */
        s_app.enroll_in_progress = false;
    }

    s_app.pomodoro_config_retry_at = now + 60000;
}

static void handle_enrollment_state(int64_t now, bool time_valid, int64_t epoch_ms)
{
    if (s_app.ble.enrolled && !s_app.pomodoro_was_enrolled) {
        s_app.pomodoro_enrolled_at_ms = (time_valid && epoch_ms > 0) ? epoch_ms : 0;
        if (s_app.enroll_in_progress) {
            snprintf(s_app.enroll_result, sizeof(s_app.enroll_result), "enrolled");
            s_app.enroll_ack_pending = true;
            s_app.enroll_in_progress = false;
        }
        s_app.pomodoro_state_retry_at = now;
    }

    if (!s_app.ble.enrolled) {
        s_app.pomodoro_enrolled_at_ms = 0;
        if (s_app.enroll_in_progress && !s_app.ble.advertising && !s_app.enroll_ack_pending) {
            snprintf(s_app.enroll_result, sizeof(s_app.enroll_result), "expired");
            s_app.enroll_ack_pending = true;
            s_app.enroll_in_progress = false;
            s_app.pomodoro_state_retry_at = now;
        }
    }
    s_app.pomodoro_was_enrolled = s_app.ble.enrolled;
}

static void drain_pomodoro_sessions(void)
{
    pomodoro_session_t session;
    while (pomodoro_take_session(&s_app.pomodoro, &session)) {
        pomodoro_store_add_session(&session);
    }
}

static void update_focus_badge(int64_t now)
{
    if (!s_app.has_content || s_app.pairing.state != APP_LINK_BOUND) {
        ui_animation_show_focus_badge(NULL, false);
        return;
    }
    pomodoro_config_t config;
    pomodoro_store_get_config(&config);
    if (!config.enabled || !s_app.ble.enrolled) {
        ui_animation_show_focus_badge(NULL, false);
        return;
    }

    pomodoro_snapshot_t snapshot;
    pomodoro_snapshot(&s_app.pomodoro, now, &snapshot);
    char text[32];
    if (snapshot.state == POMODORO_STATE_WORK || snapshot.state == POMODORO_STATE_REST) {
        int minutes = (int)(snapshot.elapsed_ms / 60000);
        int seconds = (int)((snapshot.elapsed_ms / 1000) % 60);
        if (minutes > 999) minutes = 999;
        snprintf(text, sizeof(text), "%s %02d:%02d",
                 snapshot.state == POMODORO_STATE_WORK ? "专注" : "休息", minutes, seconds);
    } else {
        snprintf(text, sizeof(text), "%s", "离开");
    }
    ui_animation_show_focus_badge(text, snapshot.state == POMODORO_STATE_WORK);
}

static void request_pomodoro_config(int64_t now)
{
    if (s_app.pairing.state != APP_LINK_BOUND) return;
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.pomodoro_config_retry_at = now + 2000; return; }
    if (!s_app.online || !config.device_token[0] || s_app.pomodoro_config_pending
        || now < s_app.pomodoro_config_retry_at) return;

    network_job_t job = {.kind = NETWORK_POMODORO_CONFIG, .request_id = ++s_app.sequence};
    if (network_worker_submit(&job)) {
        s_app.pomodoro_config_id = job.request_id;
        s_app.pomodoro_config_pending = true;
    } else {
        s_app.pomodoro_config_retry_at = now + 1000;
    }
}

static void request_pomodoro_state(int64_t now)
{
    if (s_app.pairing.state != APP_LINK_BOUND) return;
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.pomodoro_state_retry_at = now + 2000; return; }
    if (!s_app.online || !config.device_token[0] || s_app.pomodoro_state_pending
        || now < s_app.pomodoro_state_retry_at) return;

    int64_t epoch_ms = 0;
    bool time_valid = epoch_ms_now(&epoch_ms);
    pomodoro_snapshot_t snapshot;
    pomodoro_snapshot(&s_app.pomodoro, now, &snapshot);

    network_job_t job = {.kind = NETWORK_POMODORO_STATE, .request_id = ++s_app.sequence};
    job.enrolled = s_app.ble.enrolled;
    snprintf(job.fingerprint, sizeof(job.fingerprint), "%s", s_app.ble.fingerprint);
    job.present = snapshot.present;
    job.rssi = s_app.ble.rssi;
    if (snapshot.state == POMODORO_STATE_WORK) snprintf(job.state, sizeof(job.state), "work");
    else if (snapshot.state == POMODORO_STATE_REST) snprintf(job.state, sizeof(job.state), "rest");
    if (time_valid) {
        if (s_app.pomodoro_enrolled_at_ms > 0) {
            format_epoch_ms(s_app.pomodoro_enrolled_at_ms, job.enrolled_at, sizeof(job.enrolled_at));
        }
        if (snapshot.since_ms > 0) {
            format_epoch_ms(snapshot.since_ms, job.since, sizeof(job.since));
        }
        if (s_app.ble.last_seen_ms > 0) {
            int64_t last_epoch = epoch_ms - (now - s_app.ble.last_seen_ms);
            if (last_epoch > 0) format_epoch_ms(last_epoch, job.last_seen_at, sizeof(job.last_seen_at));
        }
    }
    if (s_app.enroll_ack_pending) {
        snprintf(job.enroll_nonce, sizeof(job.enroll_nonce), "%s", s_app.enroll_nonce);
        snprintf(job.enroll_result, sizeof(job.enroll_result), "%s", s_app.enroll_result);
    }
    job.pairing_cleared = s_app.pairing_clear_ack_pending;

    if (network_worker_submit(&job)) {
        s_app.pomodoro_state_id = job.request_id;
        s_app.pomodoro_state_pending = true;
    } else {
        s_app.pomodoro_state_retry_at = now + 1000;
    }
}

static void request_pomodoro_sessions(int64_t now)
{
    if (s_app.pairing.state != APP_LINK_BOUND) return;
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.pomodoro_sessions_retry_at = now + 2000; return; }
    if (!s_app.online || !config.device_token[0] || s_app.pomodoro_sessions_pending
        || now < s_app.pomodoro_sessions_retry_at) return;

    pomodoro_config_t pomodoro_config;
    pomodoro_store_get_config(&pomodoro_config);
    if (!pomodoro_config.report_sessions || pomodoro_store_pending() == 0) return;

    network_job_t job = {.kind = NETWORK_POMODORO_SESSIONS, .request_id = ++s_app.sequence};
    job.session_count = pomodoro_store_peek(job.sessions, NETWORK_POMODORO_BATCH);
    if (!job.session_count) return;
    if (network_worker_submit(&job)) {
        s_app.pomodoro_sessions_id = job.request_id;
        s_app.pomodoro_sessions_pending = true;
    } else {
        s_app.pomodoro_sessions_retry_at = now + 1000;
    }
}

static void request_register(int64_t now)
{
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.pairing_retry_at = now + 2000; return; }
    if (!s_app.online || !config.api_base_url[0] || s_app.register_pending) return;
    network_job_t job = {.kind = NETWORK_REGISTER, .request_id = ++s_app.sequence};
    snprintf(job.hardware_id, sizeof(job.hardware_id), "%s", s_app.hardware);
    snprintf(job.model, sizeof(job.model), "%s", CONFIG_DEVICE_MODEL);
    snprintf(job.firmware, sizeof(job.firmware), "v%d", CONFIG_FIRMWARE_VERSION);
    if (network_worker_submit(&job)) {
        s_app.register_id = job.request_id;
        s_app.register_pending = true;
        s_app.pairing_retry_at = now + 10000;
        set_link(APP_LINK_REGISTERING, "正在向服务器注册设备…");
        show_link_screen();
    } else {
        s_app.pairing_retry_at = now + 1000;
    }
}

static void request_me(int64_t now)
{
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.pairing_retry_at = now + 2000; return; }
    if (!s_app.online || !config.device_token[0] || s_app.me_pending) return;
    network_job_t job = {.kind = NETWORK_ME, .request_id = ++s_app.sequence};
    if (network_worker_submit(&job)) {
        s_app.me_id = job.request_id;
        s_app.me_pending = true;
        s_app.pairing_retry_at = now + 10000;
        if (s_app.pairing.state != APP_LINK_PAIRING) set_link(APP_LINK_REGISTERING, "正在校验设备绑定状态…");
    } else {
        s_app.pairing_retry_at = now + 1000;
    }
}

static void request_pairing(int64_t now)
{
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.pairing_retry_at = now + 2000; return; }
    if (!s_app.online || !config.device_token[0] || s_app.pairing_pending) return;
    if (now < s_app.pairing_retry_at) return;
    network_job_t job = {.kind = NETWORK_POLL_PAIRING, .request_id = ++s_app.sequence};
    if (network_worker_submit(&job)) {
        s_app.pairing_id = job.request_id;
        s_app.pairing_pending = true;
        s_app.pairing_retry_at = now + BACKEND_PAIRING_POLL_MS;
    } else {
        s_app.pairing_retry_at = now + 1000;
    }
}

static void request_pairing_refresh(int64_t now)
{
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.pairing_retry_at = now + 2000; return; }
    if (!s_app.online || !config.device_token[0] || s_app.refresh_pending) return;
    network_job_t job = {.kind = NETWORK_REFRESH_PAIRING, .request_id = ++s_app.sequence};
    if (network_worker_submit(&job)) {
        s_app.refresh_id = job.request_id;
        s_app.refresh_pending = true;
        s_app.pairing_retry_at = now + BACKEND_PAIRING_POLL_MS;
        set_link(APP_LINK_PAIRING, "正在刷新配对码…");
    }
}

bool app_controller_refresh_pairing(void)
{
    app_config_t config;
    app_config_get_active(&config);
    if (!config.device_token[0]) return false;
    network_job_t job = {.kind = NETWORK_REFRESH_PAIRING, .request_id = 0};
    return network_worker_submit(&job);
}

static void reset_registration(void)
{
    app_config_clear_registration();
    clear_content();
    clear_stocks();
    if (!s_app.focus_unbound_cleared) clear_local_focus();
    s_app.rendered_state = (app_link_state_t)-1;
    s_app.rendered_code[0] = '\0';
    s_app.rendered_message[0] = '\0';
    s_app.pairing.device_id[0] = '\0';
    s_app.pairing.pairing_code[0] = '\0';
    s_app.pairing.pairing_expires[0] = '\0';
    set_link(APP_LINK_REGISTERING, "设备令牌已失效，正在重新注册…");
    publish_pairing();
    show_link_screen();
}

static void request_next(int64_t now)
{
    if (s_app.pairing.state != APP_LINK_BOUND) return;
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.retry_at = now + 2000; return; }
    s_app.state.next_requested = true;
    if (!s_app.online || s_app.next_pending || now < s_app.retry_at) return;
    network_job_t job = {.kind = NETWORK_NEXT, .request_id = ++s_app.sequence};
    if (network_worker_submit(&job)) {
        s_app.next_id = job.request_id;
        s_app.next_pending = true;
    } else s_app.retry_at = now + 1000;
}

static void request_stocks(int64_t now)
{
    if (s_app.pairing.state != APP_LINK_BOUND) return;
    app_config_t config;
    app_config_get_active(&config);
    if (!https_time_ready(&config)) { s_app.stocks_retry_at = now + 2000; return; }
    if (!s_app.online || !config.device_token[0] || s_app.stocks_pending || now < s_app.stocks_retry_at) return;

    network_job_t job = {.kind = NETWORK_STOCKS, .request_id = ++s_app.sequence};
    if (network_worker_submit(&job)) {
        s_app.stocks_id = job.request_id;
        s_app.stocks_pending = true;
    } else {
        s_app.stocks_retry_at = now + 1000;
    }
}

static void action(app_action_t value, int64_t now)
{
    if (value == APP_ACTION_NEXT) request_next(now);
    else if (value == APP_ACTION_RATING) ui_animation_show_rating_bar(s_app.state.rating);
    else if (value == APP_ACTION_RESTORE) ui_animation_update_progress(app_state_progress(&s_app.state, now));
    else if (value == APP_ACTION_SUBMIT) {
        network_job_t job = {.kind = NETWORK_RATE, .request_id = ++s_app.sequence,
            .item_id = s_app.state.item_id, .rating = s_app.state.rating};
        if (s_app.online && s_app.state.item_id && network_worker_submit(&job)) s_app.rating_id = job.request_id;
        else {
            record_error((net_result_t){.error = ESP_ERR_INVALID_STATE});
            app_state_rating_done(&s_app.state, now);
            ui_animation_show_submit_bar(false);
        }
    }
}

static void handle_register(network_result_t *result, int64_t now)
{
    s_app.register_pending = false;
    if (result->api.error == ESP_OK) {
        app_config_t config;
        app_config_get_active(&config);
        snprintf(s_app.pairing.device_id, sizeof(s_app.pairing.device_id), "%s", result->reg.device_id);
        snprintf(s_app.pairing.pairing_code, sizeof(s_app.pairing.pairing_code), "%s", result->reg.pairing_code);
        snprintf(s_app.pairing.pairing_expires, sizeof(s_app.pairing.pairing_expires), "%s", result->reg.pairing_expires);
        snprintf(s_app.pairing.server_url, sizeof(s_app.pairing.server_url), "%s", config.api_base_url);
        s_app.pairing.user_name[0] = '\0';
        s_app.pairing.device_name[0] = '\0';
        ESP_LOGI(TAG, "设备已注册 %s，等待网页绑定", result->reg.device_id);
        set_link(APP_LINK_PAIRING, "等待用户在网页绑定");
        publish_pairing();
        show_link_screen();
        s_app.pairing_retry_at = now;
    } else if (result->api.http_status == 409) {
        set_link(APP_LINK_ERROR, "设备已绑定，请先在用户平台解绑后重启设备");
        show_link_screen();
        s_app.pairing_retry_at = now + 60000;
    } else {
        record_error(result->api);
        set_link(APP_LINK_ERROR, "注册失败，正在重试…");
        show_link_screen();
        s_app.pairing_retry_at = now + LINK_RETRY_MS;
    }
}

static void handle_me(network_result_t *result, int64_t now)
{
    s_app.me_pending = false;
    if (result->api.error == ESP_OK && result->me.bound) {
        set_link(APP_LINK_BOUND, "");
        s_app.focus_unbound_cleared = false;
        s_app.rendered_state = APP_LINK_BOUND;
        snprintf(s_app.pairing.user_name, sizeof(s_app.pairing.user_name), "%s", result->me.user_name);
        snprintf(s_app.pairing.device_name, sizeof(s_app.pairing.device_name), "%s", result->me.device_name);
        publish_pairing();
        ui_animation_show_loading();
        ui_animation_release_pairing_fonts();
        pomodoro_config_t cached_config;
        pomodoro_store_get_config(&cached_config);
        if (cached_config.enabled && ensure_ble_ready()) ble_presence_set_scanning(true);
        s_app.retry_at = now;
        s_app.stocks_retry_at = now;
        s_app.pomodoro_config_retry_at = now;
        s_app.pomodoro_state_retry_at = now + 5000;
    } else if (result->api.error == ESP_OK) {
        set_link(APP_LINK_PAIRING, "设备尚未绑定，请在用户平台输入配对码");
        publish_pairing();
        show_link_screen();
        s_app.pairing_retry_at = now;
    } else if (result->api.http_status == 401) {
        reset_registration();
        s_app.pairing_retry_at = now;
    } else if (result->api.http_status == 403) {
        set_link(APP_LINK_PAIRING, "设备尚未绑定，请在用户平台输入配对码");
        if (!s_app.focus_unbound_cleared) clear_local_focus();
        publish_pairing();
        show_link_screen();
        s_app.pairing_retry_at = now;
    } else {
        record_error(result->api);
        set_link(APP_LINK_ERROR, "服务器连接失败，正在重试…");
        show_link_screen();
        s_app.pairing_retry_at = now + LINK_RETRY_MS;
    }
}

static void handle_pairing(network_result_t *result, int64_t now, bool refresh)
{
    if (refresh) s_app.refresh_pending = false;
    else s_app.pairing_pending = false;
    if (result->api.error == ESP_OK) {
        snprintf(s_app.pairing.pairing_code, sizeof(s_app.pairing.pairing_code), "%s", result->pairing.pairing_code);
        snprintf(s_app.pairing.pairing_expires, sizeof(s_app.pairing.pairing_expires), "%s", result->pairing.expires);
        snprintf(s_app.pairing.user_name, sizeof(s_app.pairing.user_name), "%s", result->pairing.user_name);
        snprintf(s_app.pairing.device_name, sizeof(s_app.pairing.device_name), "%s", result->pairing.device_name);
        app_config_t config;
        app_config_get_active(&config);
        snprintf(s_app.pairing.server_url, sizeof(s_app.pairing.server_url), "%s", config.api_base_url);
        if (strcmp(result->pairing.status, "bound") == 0) {
            set_link(APP_LINK_BOUND, "");
            s_app.focus_unbound_cleared = false;
            s_app.rendered_state = APP_LINK_BOUND;
            publish_pairing();
            ui_animation_show_loading();
            ui_animation_release_pairing_fonts();
            pomodoro_config_t cached_config;
            pomodoro_store_get_config(&cached_config);
            if (cached_config.enabled && ensure_ble_ready()) ble_presence_set_scanning(true);
            s_app.retry_at = now;
            s_app.pomodoro_config_retry_at = now;
            s_app.pomodoro_state_retry_at = now + 5000;
        } else if (strcmp(result->pairing.status, "expired") == 0) {
            set_link(APP_LINK_PAIRING, "配对码已过期，正在刷新…");
            publish_pairing();
            show_link_screen();
            s_app.pairing_retry_at = now;
            request_pairing_refresh(now);
        } else {
            set_link(APP_LINK_PAIRING, "等待用户在网页输入配对码");
            publish_pairing();
            show_link_screen();
            s_app.pairing_retry_at = now + BACKEND_PAIRING_POLL_MS;
        }
    } else if (result->api.http_status == 401) {
        reset_registration();
        s_app.pairing_retry_at = now;
    } else {
        record_error(result->api);
        set_link(APP_LINK_PAIRING, "查询绑定状态失败，正在重试…");
        show_link_screen();
        s_app.pairing_retry_at = now + LINK_RETRY_MS;
    }
}

static void receive_results(int64_t now)
{
    /* 结构体较大，放在静态区避免占用主任务栈；receive_results 只在 UI 任务调用。 */
    static network_result_t result;
    while (network_worker_receive(&result)) {
        if (result.job.kind == NETWORK_REGISTER && result.job.request_id == s_app.register_id) {
            handle_register(&result, now);
        } else if (result.job.kind == NETWORK_ME && result.job.request_id == s_app.me_id) {
            handle_me(&result, now);
        } else if (result.job.kind == NETWORK_POLL_PAIRING && result.job.request_id == s_app.pairing_id) {
            handle_pairing(&result, now, false);
        } else if (result.job.kind == NETWORK_REFRESH_PAIRING && result.job.request_id == s_app.refresh_id) {
            handle_pairing(&result, now, true);
        } else if (result.job.kind == NETWORK_REFRESH_PAIRING && result.job.request_id == 0) {
            /* 配网页面手动刷新：不占用控制器内部的 pending 标记。 */
            handle_pairing(&result, now, true);
        } else if (result.job.kind == NETWORK_NEXT && result.job.request_id == s_app.next_id) {
            if (result.api.http_status == 401) {
                free(result.jpeg.data);
                reset_registration();
                s_app.pairing_retry_at = now;
                continue;
            }
            if (result.api.http_status == 403) {
                free(result.jpeg.data);
                set_link(APP_LINK_PAIRING, "设备尚未绑定，请在用户平台输入配对码");
                if (!s_app.focus_unbound_cleared) clear_local_focus();
                show_link_screen();
                s_app.pairing_retry_at = now;
                continue;
            }
            backend_next_result_t kind = backend_client_classify_next(&result.api);
            if (kind == BACKEND_NEXT_CONTENT) {
                if (!result.item.image_url[0]) {
                    ESP_LOGW(TAG, "内容缺少图片 URL: item=%u", (unsigned)result.item.id);
                } else if (result.image.error != ESP_OK) {
                    ESP_LOGW(TAG, "图片下载失败: %s HTTP=%d 可用堆 %d",
                             esp_err_to_name(result.image.error), result.image.http_status,
                             (int)esp_get_free_heap_size());
                }
            }
            if (kind == BACKEND_NEXT_CONTENT && s_app.online && s_app.pairing.state == APP_LINK_BOUND) {
                if (s_app.has_candidate) free(s_app.candidate.jpeg.data);
                s_app.candidate = result;
                s_app.has_candidate = true;
            } else if (kind == BACKEND_NEXT_NO_CONTENT) {
                free(result.jpeg.data);
                if (s_app.has_candidate) {
                    free(s_app.candidate.jpeg.data);
                    s_app.has_candidate = false;
                }
                s_app.next_pending = false;
                s_app.retry_at = now + BACKEND_NO_CONTENT_RETRY_MS;
                if (!s_app.has_content) ui_animation_show_no_content();
            } else {
                free(result.jpeg.data);
                s_app.next_pending = false;
                s_app.retry_at = now + FAILURE_RETRY_MS;
                record_error(result.api);
                if (!s_app.has_content) ui_animation_show_error();
            }
        } else if (result.job.kind == NETWORK_STOCKS && result.job.request_id == s_app.stocks_id) {
            s_app.stocks_pending = false;
            if (result.api.http_status == 401) {
                reset_registration();
                s_app.pairing_retry_at = now;
                continue;
            }
            if (result.api.http_status == 403) {
                clear_stocks();
                set_link(APP_LINK_PAIRING, "设备尚未绑定，请在用户平台输入配对码");
                if (!s_app.focus_unbound_cleared) clear_local_focus();
                show_link_screen();
                s_app.stocks_retry_at = now;
                continue;
            }
            if (result.api.error == ESP_OK) {
                stock_snapshot_apply(&s_app.stocks, &result.stocks);
                /* 轮询间隔不短于内容展示周期：服务端按请求轮换窗口，
                 * 避免关注数超过单屏上限时跳过某些股票。 */
                int64_t interval = stock_snapshot_refresh_ms(&s_app.stocks);
                app_config_t cfg;
                app_config_get_active(&cfg);
                int64_t display = cfg.next_interval_ms ? (int64_t)cfg.next_interval_ms : UI_DISPLAY_MS;
                if (interval < display) interval = display;
                s_app.stocks_retry_at = now + interval;
            } else {
                /* 行情失败不参与内容失败计数，避免行情源异常拖垮设备。 */
                ESP_LOGW(TAG, "行情刷新失败: %s，HTTP=%d",
                         esp_err_to_name(result.api.error), result.api.http_status);
                s_app.stocks_retry_at = now + STOCK_FAILURE_RETRY_MS;
            }
        } else if (result.job.kind == NETWORK_RATE && result.job.request_id == s_app.rating_id
            && result.job.item_id == s_app.state.item_id && s_app.state.view == APP_SUBMITTING) {
            if (result.api.http_status == 401) reset_registration();
            record_error(result.api);
            app_state_rating_done(&s_app.state, now);
            ui_animation_show_submit_bar(result.api.error == ESP_OK);
        } else if (result.job.kind == NETWORK_POMODORO_CONFIG
                   && result.job.request_id == s_app.pomodoro_config_id) {
            s_app.pomodoro_config_pending = false;
            if (result.api.http_status == 401) {
                reset_registration();
                s_app.pairing_retry_at = now;
            } else if (result.api.http_status == 403) {
                if (!s_app.focus_unbound_cleared) clear_local_focus();
                s_app.pomodoro_config_retry_at = now + 30000;
            } else if (result.api.error == ESP_OK) {
                handle_pomodoro_config(&result, now);
            } else {
                ESP_LOGW(TAG, "番茄配置获取失败: %s HTTP=%d 可用堆 %d",
                         esp_err_to_name(result.api.error), result.api.http_status,
                         (int)esp_get_free_heap_size());
                s_app.pomodoro_config_retry_at = now + 30000;
            }
        } else if (result.job.kind == NETWORK_POMODORO_STATE
                   && result.job.request_id == s_app.pomodoro_state_id) {
            s_app.pomodoro_state_pending = false;
            if (result.api.http_status == 401) {
                reset_registration();
                s_app.pairing_retry_at = now;
            } else if (result.api.error == ESP_OK) {
                s_app.pomodoro_last_state_report_at = now;
                s_app.pomodoro_state_retry_at = now + 60000;
                s_app.enroll_ack_pending = false;
                s_app.pairing_clear_ack_pending = false;
                s_app.enroll_nonce[0] = '\0';
                s_app.enroll_result[0] = '\0';
            } else {
                ESP_LOGW(TAG, "番茄状态上报失败: %s HTTP=%d 内部堆 %u",
                         esp_err_to_name(result.api.error), result.api.http_status,
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
                s_app.pomodoro_last_state_report_at = now;
                s_app.pomodoro_state_retry_at = now + 30000;
            }
        } else if (result.job.kind == NETWORK_POMODORO_SESSIONS
                   && result.job.request_id == s_app.pomodoro_sessions_id) {
            s_app.pomodoro_sessions_pending = false;
            if (result.api.http_status == 401) {
                reset_registration();
                s_app.pairing_retry_at = now;
            } else if (result.api.error == ESP_OK) {
                pomodoro_store_ack(result.job.session_count);
                s_app.pomodoro_sessions_retry_at = now;
            } else {
                ESP_LOGW(TAG, "番茄会话上报失败: %s HTTP=%d",
                         esp_err_to_name(result.api.error), result.api.http_status);
                s_app.pomodoro_sessions_retry_at = now + 30000;
            }
        } else {
            free(result.jpeg.data);
        }
    }
    if (s_app.has_candidate && s_app.pairing.state == APP_LINK_BOUND
        && (s_app.state.view == APP_NORMAL || s_app.state.view == APP_EMPTY)
        && !s_app.state.click_pending) {
        network_result_t *candidate = &s_app.candidate;
        esp_err_t err = content_view_show(&candidate->item, &s_app.stocks, &candidate->jpeg);
        content_outcome_t outcome = !candidate->item.image_url[0] ? CONTENT_NO_IMAGE
            : candidate->image.error != ESP_OK ? CONTENT_DOWNLOAD_FALLBACK
            : err != ESP_OK ? CONTENT_DECODE_FALLBACK : CONTENT_IMAGE;
        net_result_t display_result = candidate->image;
        if (err != ESP_OK) display_result.error = err;
        record_error(display_result);
        int64_t shown_at = esp_timer_get_time() / 1000;
        s_app.shown_at = shown_at;
        s_app.has_content = true;
        app_config_t config;
        app_config_get_active(&config);
        app_state_shown(&s_app.state, candidate->item.id, shown_at, config.next_interval_ms);
        portENTER_CRITICAL(&s_lock);
        s_snapshot.item = candidate->item;
        s_snapshot.outcome = outcome;
        s_snapshot.last_success_ms = shown_at;
        if (display_result.error == ESP_OK) s_snapshot.failures = 0;
        portEXIT_CRITICAL(&s_lock);
        free(candidate->jpeg.data);
        candidate->jpeg = (http_blob_t){0};
        s_app.has_candidate = false;
        s_app.next_pending = false;
    }
}

static void connection_screen(const wifi_info_t *wifi)
{
    if (wifi->mode == MODE_AP) ui_animation_show_no_network(wifi->ap_ssid);
    else {
        app_config_t config;
        app_config_get_active(&config);
        char version[16];
        snprintf(version, sizeof(version), "v%d", CONFIG_FIRMWARE_VERSION);
        ui_connecting_info_t info = {.firmware = version, .ssid = wifi->ssid, .ip = wifi->ip,
            .backend_url = config.api_base_url};
        ui_animation_show_connecting(&info);
    }
}

static esp_err_t init_hardware_id(void)
{
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return ESP_FAIL;
    if (!config_model_hardware_id(mac, s_app.hardware, sizeof(s_app.hardware))) return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

esp_err_t app_controller_run(void)
{
    esp_err_t err = app_config_init();
    if (err != ESP_OK) return err;
    ESP_LOGI(TAG, "内存: 内部 %u（最大块 %u）, PSRAM %u, 总 %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)esp_get_free_heap_size());
    if ((err = init_hardware_id()) != ESP_OK) return err;
    app_config_t config;
    app_config_get_active(&config);
    display_driver_set_flip(config.display_flip != 0);
    ui_animation_init();
    ui_animation_show_loading();
    if ((err = wifi_manager_init()) != ESP_OK || (err = button_input_init()) != ESP_OK
        || (err = board_led_init()) != ESP_OK || (err = network_worker_start()) != ESP_OK) return err;
    if (!http_server_start()) ESP_LOGW(TAG, "管理服务器未启动");
    start_sntp();
    if ((err = wifi_manager_start()) != ESP_OK) return err;
    s_app.last_wifi = (wifi_status_t)-1;
    s_app.last_mode = (wifi_work_mode_t)-1;
    s_app.rendered_state = (app_link_state_t)-1;
    s_app.config_generation = app_config_generation();
    s_app.pairing.state = APP_LINK_OFFLINE;
    snprintf(s_app.pairing.hardware_id, sizeof(s_app.pairing.hardware_id), "%s", s_app.hardware);
    publish_pairing();

    int64_t start_ms = esp_timer_get_time() / 1000;
    pomodoro_store_init();
    pomodoro_config_t pomodoro_config;
    pomodoro_store_get_config(&pomodoro_config);
    int64_t epoch_start = 0;
    bool time_start = epoch_ms_now(&epoch_start);
    uint64_t boot_id = ((uint64_t)esp_random() << 32) | (uint64_t)esp_random();
    pomodoro_init(&s_app.pomodoro, &pomodoro_config, boot_id, start_ms,
                  time_start ? epoch_start : 0);
    ble_presence_get_snapshot(&s_app.ble);
    s_app.pomodoro_was_enrolled = s_app.ble.enrolled;
    s_app.last_resolved_count = s_app.ble.resolved_count;
    s_app.pomodoro_config_retry_at = start_ms;
    s_app.pomodoro_state_retry_at = start_ms + 5000;
    s_app.pomodoro_sessions_retry_at = start_ms + 5000;

    while (true) {
        int64_t now = esp_timer_get_time() / 1000;
        portENTER_CRITICAL(&s_lock);
        bool restart = s_restart_at && now >= s_restart_at;
        portEXIT_CRITICAL(&s_lock);
        if (restart) esp_restart();

        bool ble_init_req, ble_enroll_req;
        portENTER_CRITICAL(&s_lock);
        ble_init_req = s_ble_init_requested;
        ble_enroll_req = s_ble_enroll_requested;
        s_ble_init_requested = false;
        s_ble_enroll_requested = false;
        portEXIT_CRITICAL(&s_lock);
        if (ble_init_req || ble_enroll_req) {
            if (ensure_ble_ready() && ble_enroll_req) {
                ble_presence_start_enroll(120000);
            }
        }

        app_config_get_active(&config);
        uint32_t generation = app_config_generation();
        if (generation != s_app.config_generation) {
            s_app.config_generation = generation;
            s_app.register_pending = s_app.me_pending = s_app.pairing_pending = s_app.refresh_pending = false;
            s_app.pomodoro_config_pending = s_app.pomodoro_state_pending = s_app.pomodoro_sessions_pending = false;
            s_app.pomodoro_config_id = s_app.pomodoro_state_id = s_app.pomodoro_sessions_id = 0;
            s_app.pomodoro_config_retry_at = now;
            s_app.pomodoro_state_retry_at = now + 5000;
            s_app.pomodoro_sessions_retry_at = now + 5000;
            s_app.pairing_retry_at = now;
            clear_content();
            clear_stocks();
            s_app.stocks_retry_at = now;
            s_app.rendered_state = (app_link_state_t)-1;
            s_app.rendered_code[0] = '\0';
    s_app.rendered_message[0] = '\0';
            s_app.pairing.state = APP_LINK_REGISTERING;
            s_app.pairing.pairing_code[0] = '\0';
            snprintf(s_app.pairing.server_url, sizeof(s_app.pairing.server_url), "%s", config.api_base_url);
            publish_pairing();
            ui_animation_show_loading();
        }

        wifi_info_t wifi;
        wifi_manager_get_snapshot(&wifi);
        bool online = wifi.status == WIFI_STATUS_CONNECTED;
        if (s_app.online && !online) {
            s_app.next_id = 0;
            s_app.next_pending = false;
            s_app.stocks_id = 0;
            s_app.stocks_pending = false;
            s_app.stocks_retry_at = now;
            s_app.register_pending = s_app.me_pending = s_app.pairing_pending = s_app.refresh_pending = false;
            s_app.pomodoro_config_pending = s_app.pomodoro_state_pending = s_app.pomodoro_sessions_pending = false;
            s_app.pomodoro_config_id = s_app.pomodoro_state_id = s_app.pomodoro_sessions_id = 0;
            s_app.pomodoro_config_retry_at = now;
            s_app.pomodoro_state_retry_at = now + 5000;
            s_app.pomodoro_sessions_retry_at = now + 5000;
            s_app.retry_at = now;
            if (!s_app.has_content) {
                s_app.rendered_state = (app_link_state_t)-1;
                connection_screen(&wifi);
            }
        }
        s_app.online = online;
        if (!s_app.has_content && (wifi.status != s_app.last_wifi || wifi.mode != s_app.last_mode)) connection_screen(&wifi);
        s_app.last_wifi = wifi.status;
        s_app.last_mode = wifi.mode;

        if (!online) {
            set_link(APP_LINK_OFFLINE, wifi.mode == MODE_AP ? "请连接设备热点完成配网" : "等待 WiFi 连接");
            show_link_screen();
        } else if (!config.api_base_url[0]) {
            set_link(APP_LINK_SETUP, "请打开配网页面填写后端地址");
            show_link_screen();
        } else if (!https_time_ready(&config)) {
            set_link(APP_LINK_REGISTERING, "正在同步网络时间…");
            show_link_screen();
        } else if (!config.device_token[0]) {
            if (!s_app.register_pending && now >= s_app.pairing_retry_at) request_register(now);
            show_link_screen();
        } else if (s_app.pairing.state == APP_LINK_PAIRING) {
            if (!s_app.pairing_pending && now >= s_app.pairing_retry_at) request_pairing(now);
            show_link_screen();
        } else if (s_app.pairing.state != APP_LINK_BOUND) {
            if (!s_app.me_pending && now >= s_app.pairing_retry_at) request_me(now);
            show_link_screen();
        }

        int64_t timestamp;
        while (button_input_receive(&timestamp)) {
            if (s_app.has_content && timestamp >= s_app.shown_at) {
                action(app_state_tick(&s_app.state, timestamp), now);
                action(app_state_button(&s_app.state, timestamp), now);
            }
        }
        action(app_state_tick(&s_app.state, now), now);
        receive_results(now);

        /* 番茄：BLE 快照 → 状态机 → 本地缓存 → 上报。 */
        ble_presence_snapshot_t fresh_ble;
        ble_presence_get_snapshot(&fresh_ble);
        bool seen = fresh_ble.resolved_count != s_app.last_resolved_count;
        s_app.ble = fresh_ble;
        s_app.last_resolved_count = fresh_ble.resolved_count;
        int64_t epoch_ms = 0;
        bool time_valid = epoch_ms_now(&epoch_ms);
        pomodoro_update(&s_app.pomodoro, seen, s_app.ble.rssi, now,
                        time_valid ? epoch_ms : 0);
        handle_enrollment_state(now, time_valid, epoch_ms);
        drain_pomodoro_sessions();
        if (s_app.pairing.state == APP_LINK_BOUND) {
            pomodoro_snapshot_t pomodoro_state;
            pomodoro_snapshot(&s_app.pomodoro, now, &pomodoro_state);
            if (pomodoro_state.state != s_app.last_pomodoro_state) {
                s_app.last_pomodoro_state = pomodoro_state.state;
                s_app.pomodoro_state_retry_at = now;
            }
            if (s_app.pomodoro_last_state_report_at > 0
                && now - s_app.pomodoro_last_state_report_at >= 60000) {
                s_app.pomodoro_state_retry_at = now;
            }
        }
        update_focus_badge(now);
        request_pomodoro_config(now);
        request_pomodoro_state(now);
        request_pomodoro_sessions(now);

        if (s_app.pairing.state == APP_LINK_BOUND && !s_app.stocks_pending
            && now >= s_app.stocks_retry_at) request_stocks(now);
        if (s_app.pairing.state == APP_LINK_BOUND
            && (!s_app.has_content || s_app.state.next_requested) && s_app.state.view != APP_RATING
            && s_app.state.view != APP_SUBMITTING && s_app.state.view != APP_FEEDBACK) request_next(now);
        if (s_app.pairing.state == APP_LINK_BOUND && s_app.state.view == APP_NORMAL)
            ui_animation_update_progress(app_state_progress(&s_app.state, now));
        content_view_tick();
        unsigned stack = uxTaskGetStackHighWaterMark(NULL);
        portENTER_CRITICAL(&s_lock);
        s_snapshot.view = s_app.state.view;
        s_snapshot.network_busy = s_app.next_pending || s_app.state.view == APP_SUBMITTING;
        s_snapshot.ui_stack_free = stack;
        portEXIT_CRITICAL(&s_lock);
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}
