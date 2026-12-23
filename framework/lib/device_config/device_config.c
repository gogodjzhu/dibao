/* 设备配置整包的本地仓库实现：模式与 app_config 一致——互斥锁保护的
 * 单份生效值 + NVS 字符串缓存，读路径任意任务，写路径只在泵任务。 */
#include "device_config.h"
#include "nvs_manager.h"

#include <esp_err.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nvs.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "DEVCFG";
#define DEVICE_CONFIG_KEY  "devcfg"
#define DEVICE_CONFIG_MAX  512

static SemaphoreHandle_t s_lock;
static device_cfg_t s_active;
static bool s_ready;

static void lock(void)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    if (s_lock) xSemaphoreGive(s_lock);
}

void device_config_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    device_cfg_t config;
    device_model_defaults(&config);

    bool loaded = false;
    char json[DEVICE_CONFIG_MAX];
    size_t length = sizeof(json);
    esp_err_t err = nvs_manager_get_str(DEVICE_CONFIG_KEY, json, &length);
    if (err == ESP_OK) {
        if (device_model_parse_stored(json, &config)) loaded = true;
        else ESP_LOGW(TAG, "设备配置缓存损坏，回退内置默认值");
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "设备配置读取失败（%s），回退内置默认值", esp_err_to_name(err));
    }

    lock();
    s_active = config;
    s_ready = true;
    unlock();

    ESP_LOGI(TAG, "设备配置%s：version=%u 轮播=%us 翻转=%d 夜间=%s(%02u:%02u~%02u:%02u) 行情=%s 红涨=%d",
             loaded ? "（已加载）" : "（默认值）",
             (unsigned)config.version, (unsigned)config.display.next_interval_sec,
             config.display.flip, config.display.night_off.enabled ? "开" : "关",
             (unsigned)(config.display.night_off.start_min / 60),
             (unsigned)(config.display.night_off.start_min % 60),
             (unsigned)(config.display.night_off.end_min / 60),
             (unsigned)(config.display.night_off.end_min % 60),
             config.market.enabled ? "开" : "关", config.market.red_up);
}

void device_config_get(device_cfg_t *out)
{
    if (!out) return;
    lock();
    *out = s_active;
    unlock();
}

uint32_t device_config_version(void)
{
    lock();
    uint32_t version = s_active.version;
    unlock();
    return version;
}

bool device_config_apply(const char *json)
{
    if (!json || !s_ready) return false;
    device_cfg_t candidate;
    if (!device_model_parse(json, &candidate)) {
        ESP_LOGW(TAG, "服务端配置整包解析失败，保留旧配置");
        return false;
    }
    char *stored = device_model_json(&candidate);
    if (!stored) return false;
    esp_err_t err = nvs_manager_set_str(DEVICE_CONFIG_KEY, stored);
    free(stored);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设备配置写入 NVS 失败（%s），保留旧配置", esp_err_to_name(err));
        return false;
    }
    lock();
    s_active = candidate;
    unlock();
    ESP_LOGI(TAG, "设备配置生效：version=%u", (unsigned)candidate.version);
    return true;
}

void device_config_reset(void)
{
    nvs_manager_erase(DEVICE_CONFIG_KEY);
    device_cfg_t config;
    device_model_defaults(&config);
    lock();
    s_active = config;
    unlock();
    ESP_LOGI(TAG, "设备配置已重置为未同步状态");
}
