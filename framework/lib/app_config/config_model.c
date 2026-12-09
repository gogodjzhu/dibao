#include "config_model.h"
#include "ui_limits.h"

#include <cJSON.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_BASE_LEN 0

static size_t base_length(const app_config_t *config)
{
    size_t length = strlen(config->api_base_url);
    while (length > 0 && config->api_base_url[length - 1] == '/') length--;
    return length;
}

static bool safe_text(const char *text, size_t limit)
{
    size_t length = strlen(text);
    if (length >= limit) return false;
    for (size_t i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)text[i];
        if (ch < 0x20 || ch == 0x7f) return false;
    }
    return true;
}

bool config_model_http_url(const char *url)
{
    if (!url || !url[0]) return false;
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) return false;
    const char *host = strstr(url, "://");
    if (!host) return false;
    host += 3;
    return host[0] && host[0] != '/' && strlen(url) < CONFIG_URL_MAX;
}

bool config_model_validate(const app_config_t *config)
{
    if (!config || config->schema_version != APP_CONFIG_SCHEMA) return false;
    if (config->api_base_url[0] && !config_model_http_url(config->api_base_url)) return false;
    if (strlen(config->api_base_url) >= CONFIG_URL_MAX) return false;
    if (!safe_text(config->device_id, CONFIG_DEVICE_MAX)) return false;
    if (!safe_text(config->device_token, CONFIG_TOKEN_MAX)) return false;
    if (config->device_token[0] && !config->device_id[0]) return false;
    if (strlen(config->wifi_ssid) > 32 || strlen(config->wifi_password) > 64) return false;
    if (strchr(config->wifi_ssid, '\n') || strchr(config->wifi_password, '\n')) return false;
    if (config->display_flip > 1) return false;
    if (config->next_interval_ms && (config->next_interval_ms < 10000 || config->next_interval_ms > 600000)) return false;
    return true;
}

static void copy_string(char *dst, size_t size, const cJSON *item)
{
    if (!cJSON_IsString(item)) return;
    snprintf(dst, size, "%s", item->valuestring);
}

bool config_model_parse(const char *json, app_config_t *out)
{
    if (!json || !out) return false;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    app_config_t candidate = {0};
    candidate.schema_version = APP_CONFIG_SCHEMA;
    const cJSON *schema = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    if (!cJSON_IsNumber(schema) || (uint32_t)schema->valuedouble != APP_CONFIG_SCHEMA) {
        cJSON_Delete(root);
        return false;
    }
    copy_string(candidate.api_base_url, sizeof(candidate.api_base_url), cJSON_GetObjectItemCaseSensitive(root, "api_base_url"));
    copy_string(candidate.device_id, sizeof(candidate.device_id), cJSON_GetObjectItemCaseSensitive(root, "device_id"));
    copy_string(candidate.device_token, sizeof(candidate.device_token), cJSON_GetObjectItemCaseSensitive(root, "device_token"));
    copy_string(candidate.wifi_ssid, sizeof(candidate.wifi_ssid), cJSON_GetObjectItemCaseSensitive(root, "wifi_ssid"));
    copy_string(candidate.wifi_password, sizeof(candidate.wifi_password), cJSON_GetObjectItemCaseSensitive(root, "wifi_password"));
    const cJSON *flip = cJSON_GetObjectItemCaseSensitive(root, "display_flip");
    if (cJSON_IsNumber(flip)) candidate.display_flip = (uint8_t)flip->valueint;
    const cJSON *interval = cJSON_GetObjectItemCaseSensitive(root, "next_interval_ms");
    if (cJSON_IsNumber(interval) && interval->valuedouble >= 0) candidate.next_interval_ms = (uint32_t)interval->valuedouble;
    cJSON_Delete(root);
    if (!config_model_validate(&candidate)) return false;
    *out = candidate;
    return true;
}

char *config_model_json(const app_config_t *config, bool include_wifi)
{
    if (!config || !config_model_validate(config)) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddNumberToObject(root, "schema_version", APP_CONFIG_SCHEMA);
    cJSON_AddStringToObject(root, "api_base_url", config->api_base_url);
    cJSON_AddStringToObject(root, "device_id", config->device_id);
    cJSON_AddStringToObject(root, "device_token", config->device_token);
    cJSON_AddStringToObject(root, "wifi_ssid", config->wifi_ssid);
    if (include_wifi) cJSON_AddStringToObject(root, "wifi_password", config->wifi_password);
    cJSON_AddNumberToObject(root, "display_flip", config->display_flip);
    cJSON_AddNumberToObject(root, "next_interval_ms", config->next_interval_ms);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

static bool build_url(const app_config_t *config, const char *suffix, bool require_token, char *out, size_t size)
{
    if (!size || !config_model_validate(config) || !config->api_base_url[0]) return false;
    if (require_token && (!config->device_token[0] || !config->device_id[0])) return false;
    int n = snprintf(out, size, "%.*s%s", (int)base_length(config), config->api_base_url, suffix);
    return n >= 0 && (size_t)n < size;
}

bool config_model_next_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/next", true, out, size);
}

bool config_model_stocks_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/stocks", true, out, size);
}

bool config_model_rating_url(const app_config_t *config, uint32_t item_id, char *out, size_t size)
{
    char suffix[64];
    int n = snprintf(suffix, sizeof(suffix), "/v1/device/rating");
    (void)n;
    (void)item_id;
    return build_url(config, suffix, true, out, size);
}

bool config_model_register_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/register", false, out, size);
}

bool config_model_me_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/me", true, out, size);
}

bool config_model_pairing_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/pairing", true, out, size);
}

bool config_model_pairing_refresh_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/pairing/refresh", true, out, size);
}

bool config_model_health_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/health", false, out, size);
}

bool config_model_pomodoro_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/pomodoro", true, out, size);
}

bool config_model_pomodoro_state_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/pomodoro/state", true, out, size);
}

bool config_model_pomodoro_sessions_url(const app_config_t *config, char *out, size_t size)
{
    return build_url(config, "/v1/device/pomodoro/sessions", true, out, size);
}

bool config_model_hardware_id(const uint8_t mac[6], char *out, size_t size)
{
    if (!mac || !out || size < 22) return false;
    int n = snprintf(out, size, "esp32s3-%02x%02x%02x%02x%02x%02x",
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return n > 0 && (size_t)n < size;
}
