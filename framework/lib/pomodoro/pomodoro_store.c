/**
 * @file pomodoro_store.c
 * @brief 番茄配置与待上传会话的 NVS 缓存
 *
 * 会话先落盘再上报，设备离线或重启后仍能补传。会话 ID 由状态机生成，
 * 服务端按 (device_id, session_id) 幂等落库。
 */

#include "pomodoro_store.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nvs.h>

#include <stdio.h>
#include <string.h>

static const char *TAG = "POMODORO_ST";

#define NVS_NAMESPACE "pomodoro"
#define KEY_SETTINGS  "settings"
#define KEY_SESSIONS  "sessions"
#define SETTINGS_MAGIC 0x504D4453U /* "PMDS" */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t focus_minutes;
    uint16_t break_minutes;
    uint16_t away_timeout_sec;
    uint16_t min_focus_minutes;
    int8_t   rssi_threshold;
    uint8_t  enabled;
    uint8_t  report_sessions;
} settings_blob_t;

typedef struct __attribute__((packed)) {
    char     session_id[32];
    uint8_t  kind;
    uint8_t  completed;
    uint16_t pomodoros;
    uint32_t duration_sec;
    int64_t  started_ms;
    int64_t  ended_ms;
} session_blob_t;

typedef struct __attribute__((packed)) {
    uint16_t count;
    session_blob_t sessions[POMODORO_STORE_MAX];
} sessions_blob_t;

static SemaphoreHandle_t s_lock;
static pomodoro_config_t s_config;
static sessions_blob_t s_sessions;
static bool s_ready;

static void lock(void)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    if (s_lock) xSemaphoreGive(s_lock);
}

static void load_settings(void)
{
    pomodoro_config_defaults(&s_config);
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return;
    settings_blob_t blob;
    size_t length = sizeof(blob);
    esp_err_t err = nvs_get_blob(handle, KEY_SETTINGS, &blob, &length);
    nvs_close(handle);
    if (err != ESP_OK || length != sizeof(blob) || blob.magic != SETTINGS_MAGIC) return;

    s_config.enabled = blob.enabled != 0;
    s_config.focus_minutes = blob.focus_minutes;
    s_config.break_minutes = blob.break_minutes;
    s_config.away_timeout_sec = blob.away_timeout_sec;
    s_config.min_focus_minutes = blob.min_focus_minutes;
    s_config.rssi_threshold = blob.rssi_threshold;
    s_config.report_sessions = blob.report_sessions != 0;
    /* 复用状态机的归一化规则，避免 NVS 里写入越界值。 */
    pomodoro_t scratch;
    pomodoro_init(&scratch, &s_config, 0, 0, 0);
    s_config = scratch.config;
}

static void save_settings(void)
{
    settings_blob_t blob = {
        .magic = SETTINGS_MAGIC,
        .focus_minutes = s_config.focus_minutes,
        .break_minutes = s_config.break_minutes,
        .away_timeout_sec = s_config.away_timeout_sec,
        .min_focus_minutes = s_config.min_focus_minutes,
        .rssi_threshold = s_config.rssi_threshold,
        .enabled = s_config.enabled ? 1 : 0,
        .report_sessions = s_config.report_sessions ? 1 : 0,
    };
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(handle, KEY_SETTINGS, &blob, sizeof(blob));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) ESP_LOGW(TAG, "保存番茄配置失败: %s", esp_err_to_name(err));
}

static void load_sessions(void)
{
    memset(&s_sessions, 0, sizeof(s_sessions));
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return;
    size_t length = sizeof(s_sessions);
    esp_err_t err = nvs_get_blob(handle, KEY_SESSIONS, &s_sessions, &length);
    nvs_close(handle);
    if (err != ESP_OK) return;
    if (length < sizeof(uint16_t) || length > sizeof(s_sessions)) {
        memset(&s_sessions, 0, sizeof(s_sessions));
        return;
    }
    if (s_sessions.count > POMODORO_STORE_MAX) s_sessions.count = POMODORO_STORE_MAX;
    if (length < sizeof(uint16_t) + (size_t)s_sessions.count * sizeof(session_blob_t)) {
        memset(&s_sessions, 0, sizeof(s_sessions));
    }
}

static void save_sessions_locked(void)
{
    size_t length = sizeof(uint16_t) + (size_t)s_sessions.count * sizeof(session_blob_t);
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(handle, KEY_SESSIONS, &s_sessions, length);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) ESP_LOGW(TAG, "保存待上传会话失败: %s", esp_err_to_name(err));
}

void pomodoro_store_init(void)
{
    if (s_ready) return;
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        ESP_LOGE(TAG, "创建会话缓存锁失败");
        return;
    }
    lock();
    load_settings();
    load_sessions();
    s_ready = true;
    unlock();
    ESP_LOGI(TAG, "番茄缓存就绪，待上传 %u 条", s_sessions.count);
}

void pomodoro_store_get_config(pomodoro_config_t *out)
{
    if (!out) return;
    lock();
    *out = s_config;
    unlock();
}

void pomodoro_store_set_config(const pomodoro_config_t *config)
{
    if (!config) return;
    lock();
    bool changed = s_config.enabled != config->enabled
        || s_config.focus_minutes != config->focus_minutes
        || s_config.break_minutes != config->break_minutes
        || s_config.away_timeout_sec != config->away_timeout_sec
        || s_config.rssi_threshold != config->rssi_threshold
        || s_config.min_focus_minutes != config->min_focus_minutes
        || s_config.report_sessions != config->report_sessions;
    s_config = *config;
    if (changed) save_settings();
    unlock();
}

void pomodoro_store_add_session(const pomodoro_session_t *session)
{
    if (!session) return;
    lock();
    if (s_sessions.count >= POMODORO_STORE_MAX) {
        memmove(&s_sessions.sessions[0], &s_sessions.sessions[1],
                sizeof(session_blob_t) * (POMODORO_STORE_MAX - 1));
        s_sessions.count = POMODORO_STORE_MAX - 1;
    }
    session_blob_t *slot = &s_sessions.sessions[s_sessions.count++];
    memset(slot, 0, sizeof(*slot));
    snprintf(slot->session_id, sizeof(slot->session_id), "%s", session->session_id);
    slot->kind = session->kind;
    slot->completed = session->completed ? 1 : 0;
    slot->pomodoros = session->pomodoros;
    slot->duration_sec = session->duration_sec;
    slot->started_ms = session->started_ms;
    slot->ended_ms = session->ended_ms;
    save_sessions_locked();
    unlock();
}

uint8_t pomodoro_store_peek(pomodoro_session_t *out, uint8_t max)
{
    if (!out || max == 0) return 0;
    lock();
    uint8_t count = s_sessions.count < max ? s_sessions.count : max;
    for (uint8_t i = 0; i < count; i++) {
        const session_blob_t *slot = &s_sessions.sessions[i];
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].session_id, sizeof(out[i].session_id), "%s", slot->session_id);
        out[i].kind = slot->kind;
        out[i].completed = slot->completed != 0;
        out[i].pomodoros = slot->pomodoros;
        out[i].duration_sec = slot->duration_sec;
        out[i].started_ms = slot->started_ms;
        out[i].ended_ms = slot->ended_ms;
    }
    unlock();
    return count;
}

void pomodoro_store_ack(uint8_t count)
{
    lock();
    if (count > s_sessions.count) count = s_sessions.count;
    if (count == 0) {
        unlock();
        return;
    }
    uint16_t remaining = (uint16_t)(s_sessions.count - count);
    if (remaining > 0) {
        memmove(&s_sessions.sessions[0], &s_sessions.sessions[count],
                sizeof(session_blob_t) * remaining);
    }
    s_sessions.count = remaining;
    memset(&s_sessions.sessions[remaining], 0,
           sizeof(session_blob_t) * (POMODORO_STORE_MAX - remaining));
    save_sessions_locked();
    unlock();
}

uint8_t pomodoro_store_pending(void)
{
    lock();
    uint8_t count = s_sessions.count;
    unlock();
    return count;
}

void pomodoro_store_reset(void)
{
    lock();
    pomodoro_config_defaults(&s_config);
    memset(&s_sessions, 0, sizeof(s_sessions));
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_erase_key(handle, KEY_SETTINGS);
        nvs_erase_key(handle, KEY_SESSIONS);
        nvs_commit(handle);
        nvs_close(handle);
    }
    unlock();
}
