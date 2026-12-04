#include "app_config.h"
#include "nvs_manager.h"
#include "sdkconfig.h"

#include <esp_log.h>
#include <esp_mac.h>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "CONFIG";
#define CONFIG_STORE_KEY "config_v2"
#define CONFIG_STORE_MAX 4096

static SemaphoreHandle_t s_mutex;
static app_config_t s_active;
static app_config_t s_saved;
static app_config_status_t s_status;
static uint32_t s_generation;
static bool s_ready;

static const char *const s_state_names[APP_CONFIG_STATE_COUNT] = {
    "loaded", "created", "saved", "invalid_retained", "read_failed", "storage_unavailable",
};

const char *app_config_state_name(app_config_state_t state)
{
    return (unsigned)state < APP_CONFIG_STATE_COUNT ? s_state_names[state] : "unknown";
}

bool app_config_is_degraded(void)
{
    if (!s_mutex) return s_status.state >= APP_CONFIG_INVALID_RETAINED;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool degraded = s_status.state >= APP_CONFIG_INVALID_RETAINED;
    xSemaphoreGive(s_mutex);
    return degraded;
}

void app_config_get_status(app_config_status_t *out)
{
    if (!out) return;
    if (!s_mutex) { *out = s_status; return; }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_mutex);
}

static void defaults(app_config_t *config)
{
    memset(config, 0, sizeof(*config));
    config->schema_version = APP_CONFIG_SCHEMA;
#ifdef CONFIG_DEFAULT_SERVER_URL
    snprintf(config->api_base_url, sizeof(config->api_base_url), "%s", CONFIG_DEFAULT_SERVER_URL);
#endif
    config->next_interval_ms = 0;
    config->display_flip = 0;
#ifdef CONFIG_DEFAULT_WIFI_SSID
    snprintf(config->wifi_ssid, sizeof(config->wifi_ssid), "%s", CONFIG_DEFAULT_WIFI_SSID);
#endif
#ifdef CONFIG_DEFAULT_WIFI_PASSWORD
    snprintf(config->wifi_password, sizeof(config->wifi_password), "%s", CONFIG_DEFAULT_WIFI_PASSWORD);
#endif
}

static esp_err_t persist(const app_config_t *config)
{
    if (!config_model_validate(config)) return ESP_ERR_INVALID_ARG;
    char *json = config_model_json(config, true);
    if (!json) return ESP_ERR_NO_MEM;
    esp_err_t err = nvs_manager_set_str(CONFIG_STORE_KEY, json);
    free(json);
    return err;
}

static void touch(void)
{
    s_generation++;
}

esp_err_t app_config_init(void)
{
    if (s_ready) return ESP_OK;
    if (!s_mutex) s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;
    app_config_t config;
    defaults(&config);
    app_config_status_t status = {.state = APP_CONFIG_LOADED};
    esp_err_t err = nvs_manager_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "存储初始化失败: %s", esp_err_to_name(err));
        status.state = APP_CONFIG_STORAGE_UNAVAILABLE;
    } else {
        size_t length = 0;
        err = nvs_manager_get_str(CONFIG_STORE_KEY, NULL, &length);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            status.state = APP_CONFIG_CREATED;
            if ((err = persist(&config)) != ESP_OK) status.state = APP_CONFIG_STORAGE_UNAVAILABLE;
        } else if (err != ESP_OK) {
            status.state = APP_CONFIG_READ_FAILED;
        } else if (!length || length > CONFIG_STORE_MAX) {
            status.state = APP_CONFIG_INVALID_RETAINED;
        } else {
            char *json = malloc(length);
            if (!json) return ESP_ERR_NO_MEM;
            err = nvs_manager_get_str(CONFIG_STORE_KEY, json, &length);
            app_config_t loaded = config;
            bool valid = err == ESP_OK && config_model_parse(json, &loaded);
            free(json);
            if (err != ESP_OK) status.state = APP_CONFIG_READ_FAILED;
            else if (!valid) status.state = APP_CONFIG_INVALID_RETAINED;
            else {
                config = loaded;
                status.state = APP_CONFIG_LOADED;
            }
        }
    }
    if (!config_model_validate(&config)) defaults(&config);
    s_active = s_saved = config;
    s_status = status;
    s_ready = true;
    ESP_LOGI(TAG, "配置状态 %s，设备标识 %s，后端 %s",
             app_config_state_name(status.state),
             config.device_id[0] ? config.device_id : "未绑定",
             config.api_base_url[0] ? config.api_base_url : "未配置");
    return ESP_OK;
}

void app_config_get_active(app_config_t *out)
{
    if (!out) return;
    if (!s_mutex) { *out = s_active; return; }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_active;
    xSemaphoreGive(s_mutex);
}

void app_config_get_saved(app_config_t *out)
{
    if (!out) return;
    if (!s_mutex) { *out = s_saved; return; }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_saved;
    xSemaphoreGive(s_mutex);
}

uint32_t app_config_generation(void)
{
    if (!s_mutex) return s_generation;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    uint32_t value = s_generation;
    xSemaphoreGive(s_mutex);
    return value;
}

static esp_err_t save_next(const app_config_t *next)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    if (!config_model_validate(next)) return ESP_ERR_INVALID_ARG;
    esp_err_t err = persist(next);
    if (err == ESP_OK) {
        s_saved = *next;
        s_active = *next;
        s_status.state = APP_CONFIG_SAVED;
        touch();
    }
    return err;
}

esp_err_t app_config_save(const app_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    app_config_t next = *config;
    memcpy(next.wifi_ssid, s_saved.wifi_ssid, sizeof(next.wifi_ssid));
    memcpy(next.wifi_password, s_saved.wifi_password, sizeof(next.wifi_password));
    esp_err_t err = save_next(&next);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t app_config_save_wifi(const char *ssid, const char *password)
{
    if (!ssid || !password || !*ssid || strlen(ssid) > 32 || strlen(password) > 64) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    app_config_t next = s_saved;
    snprintf(next.wifi_ssid, sizeof(next.wifi_ssid), "%s", ssid);
    snprintf(next.wifi_password, sizeof(next.wifi_password), "%s", password);
    esp_err_t err = save_next(&next);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t app_config_save_server(const char *api_base_url, uint8_t display_flip, uint32_t next_interval_ms)
{
    if (!api_base_url || !config_model_http_url(api_base_url)) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    app_config_t next = s_saved;
    snprintf(next.api_base_url, sizeof(next.api_base_url), "%s", api_base_url);
    size_t length = strlen(next.api_base_url);
    while (length > 0 && next.api_base_url[length - 1] == '/') next.api_base_url[--length] = '\0';
    next.display_flip = display_flip ? 1 : 0;
    next.next_interval_ms = next_interval_ms;
    /* 服务器地址变化后旧令牌失效，强制重新注册。 */
    if (strcmp(next.api_base_url, s_saved.api_base_url) != 0) {
        next.device_id[0] = '\0';
        next.device_token[0] = '\0';
    }
    esp_err_t err = save_next(&next);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t app_config_save_registration(const char *device_id, const char *device_token)
{
    if (!device_id || !device_token || !*device_id || !*device_token) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    app_config_t next = s_saved;
    snprintf(next.device_id, sizeof(next.device_id), "%s", device_id);
    snprintf(next.device_token, sizeof(next.device_token), "%s", device_token);
    esp_err_t err = save_next(&next);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t app_config_clear_registration(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    app_config_t next = s_saved;
    next.device_id[0] = '\0';
    next.device_token[0] = '\0';
    esp_err_t err = save_next(&next);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t app_config_clear_wifi(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    app_config_t next = s_saved;
    next.wifi_ssid[0] = next.wifi_password[0] = '\0';
    esp_err_t err = save_next(&next);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t app_config_reset_all(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    esp_err_t err = nvs_manager_erase(CONFIG_STORE_KEY);
    defaults(&s_active);
    s_saved = s_active;
    s_status.state = APP_CONFIG_CREATED;
    touch();
    xSemaphoreGive(s_mutex);
    return err;
}
