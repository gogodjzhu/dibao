/**
 * @file sit_reminder_store.c
 * @brief 久坐提醒配置的 NVS 缓存
 *
 * 只持久化策略参数（启用/阈值/离场判定/RSSI 门槛）。
 * 与旧番茄配置分属不同命名空间，刷机升级后旧键残留无害。
 */
#include "sit_reminder_store.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nvs.h>

#include <string.h>

static const char *TAG = "SIT_STORE";

#define NVS_NAMESPACE "sitcfg"
#define KEY_SETTINGS  "settings"
#define SETTINGS_MAGIC 0x53495443U /* "SITC" */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t sit_minutes;
    uint16_t away_timeout_sec;
    int8_t   rssi_threshold;
    uint8_t  enabled;
} settings_blob_t;

static SemaphoreHandle_t s_lock;
static sit_config_t s_config;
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
    sit_reminder_config_defaults(&s_config);
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return;
    settings_blob_t blob;
    size_t length = sizeof(blob);
    esp_err_t err = nvs_get_blob(handle, KEY_SETTINGS, &blob, &length);
    nvs_close(handle);
    if (err != ESP_OK || length != sizeof(blob) || blob.magic != SETTINGS_MAGIC) return;

    s_config.enabled = blob.enabled != 0;
    s_config.sit_minutes = blob.sit_minutes;
    s_config.away_timeout_sec = blob.away_timeout_sec;
    s_config.rssi_threshold = blob.rssi_threshold;
    /* 复用状态机的归一化规则，避免 NVS 里残留越界值。 */
    sit_reminder_t scratch;
    sit_reminder_init(&scratch, &s_config, 0);
    s_config = scratch.config;
}

static void save_settings(void)
{
    settings_blob_t blob = {
        .magic = SETTINGS_MAGIC,
        .sit_minutes = s_config.sit_minutes,
        .away_timeout_sec = s_config.away_timeout_sec,
        .rssi_threshold = s_config.rssi_threshold,
        .enabled = s_config.enabled ? 1 : 0,
    };
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(handle, KEY_SETTINGS, &blob, sizeof(blob));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) ESP_LOGW(TAG, "保存久坐配置失败: %s", esp_err_to_name(err));
}

void sit_reminder_store_init(void)
{
    if (s_ready) return;
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        ESP_LOGE(TAG, "创建配置缓存锁失败");
        return;
    }
    lock();
    load_settings();
    s_ready = true;
    unlock();
    ESP_LOGI(TAG, "久坐配置缓存就绪：阈值 %u 分钟，离场判定 %u 秒",
             s_config.sit_minutes, s_config.away_timeout_sec);
}

void sit_reminder_store_get_config(sit_config_t *out)
{
    if (!out) return;
    lock();
    *out = s_config;
    unlock();
}

void sit_reminder_store_set_config(const sit_config_t *config)
{
    if (!config) return;
    lock();
    bool changed = s_config.enabled != config->enabled
        || s_config.sit_minutes != config->sit_minutes
        || s_config.away_timeout_sec != config->away_timeout_sec
        || s_config.rssi_threshold != config->rssi_threshold;
    s_config = *config;
    if (changed) save_settings();
    unlock();
}

void sit_reminder_store_reset(void)
{
    lock();
    sit_reminder_config_defaults(&s_config);
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_erase_key(handle, KEY_SETTINGS);
        nvs_commit(handle);
        nvs_close(handle);
    }
    unlock();
}
