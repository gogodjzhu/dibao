#include "backend_client.h"

#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_string(char *dst, size_t size, const cJSON *root, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(item) && item->valuestring) snprintf(dst, size, "%s", item->valuestring);
}

static bool parse_register(const char *json, backend_register_t *out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    copy_string(out->device_id, sizeof(out->device_id), root, "device_id");
    copy_string(out->device_token, sizeof(out->device_token), root, "device_token");
    copy_string(out->pairing_code, sizeof(out->pairing_code), root, "pairing_code");
    copy_string(out->pairing_expires, sizeof(out->pairing_expires), root, "pairing_expires_at");
    cJSON_Delete(root);
    return out->device_id[0] && out->device_token[0];
}

static bool parse_pairing(const char *json, backend_pairing_t *out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    copy_string(out->status, sizeof(out->status), root, "status");
    copy_string(out->pairing_code, sizeof(out->pairing_code), root, "pairing_code");
    copy_string(out->device_name, sizeof(out->device_name), root, "device_name");
    copy_string(out->user_name, sizeof(out->user_name), root, "user_display_name");
    copy_string(out->expires, sizeof(out->expires), root, "pairing_expires_at");
    cJSON_Delete(root);
    return out->status[0] != '\0';
}

static bool parse_me(const char *json, backend_me_t *out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    const cJSON *bound = cJSON_GetObjectItemCaseSensitive(root, "bound");
    out->bound = cJSON_IsTrue(bound);
    copy_string(out->device_name, sizeof(out->device_name), root, "name");
    copy_string(out->user_name, sizeof(out->user_name), root, "user_display_name");
    copy_string(out->nfc_url, sizeof(out->nfc_url), root, "nfc_url");
    cJSON_Delete(root);
    return true;
}

static net_result_t post_json(const char *url, const app_config_t *config, cJSON *root, size_t limit,
                              int timeout_ms, char **body)
{
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return (net_result_t){.error = ESP_ERR_NO_MEM};
    http_blob_t blob = {0};
    net_result_t result = http_transport_post_blob(url, config, json, limit, timeout_ms, &blob);
    free(json);
    if (result.error == ESP_OK && body) *body = (char *)blob.data;
    else free(blob.data);
    return result;
}

net_result_t backend_client_register(const app_config_t *config, const char *hardware_id,
                                     const char *model, const char *firmware,
                                     backend_register_t *out)
{
    *out = (backend_register_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_register_url(config, url, sizeof(url))) return result;
    cJSON *root = cJSON_CreateObject();
    if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
    cJSON_AddStringToObject(root, "hardware_id", hardware_id);
    cJSON_AddStringToObject(root, "model", model);
    cJSON_AddStringToObject(root, "firmware_version", firmware);
    char *body = NULL;
    result = post_json(url, config, root, 4096, 10000, &body);
    if (result.error == ESP_OK && (!body || !parse_register(body, out))) result.error = ESP_ERR_INVALID_RESPONSE;
    free(body);
    return result;
}

net_result_t backend_client_me(const app_config_t *config, backend_me_t *out)
{
    *out = (backend_me_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_me_url(config, url, sizeof(url))) return result;
    http_blob_t blob = {0};
    result = http_transport_get(url, config, 4096, 10000, &blob);
    if (result.error == ESP_OK && (!blob.data || !parse_me((const char *)blob.data, out))) result.error = ESP_ERR_INVALID_RESPONSE;
    free(blob.data);
    return result;
}

net_result_t backend_client_pairing(const app_config_t *config, backend_pairing_t *out)
{
    *out = (backend_pairing_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_pairing_url(config, url, sizeof(url))) return result;
    http_blob_t blob = {0};
    result = http_transport_get(url, config, 4096, 10000, &blob);
    if (result.error == ESP_OK && (!blob.data || !parse_pairing((const char *)blob.data, out))) result.error = ESP_ERR_INVALID_RESPONSE;
    free(blob.data);
    return result;
}

net_result_t backend_client_pairing_refresh(const app_config_t *config, backend_pairing_t *out)
{
    *out = (backend_pairing_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_pairing_refresh_url(config, url, sizeof(url))) return result;
    cJSON *root = cJSON_CreateObject();
    if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
    char *body = NULL;
    result = post_json(url, config, root, 4096, 10000, &body);
    if (result.error == ESP_OK && (!body || !parse_pairing(body, out))) result.error = ESP_ERR_INVALID_RESPONSE;
    free(body);
    return result;
}

net_result_t backend_client_next(const app_config_t *config, content_item_t *out)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_next_url(config, url, sizeof(url))) return result;
    http_blob_t body = {0};
    result = http_transport_get(url, config, 4096, 10000, &body);
    if (result.http_status == 204) {
        *out = (content_item_t){0};
        result.error = ESP_OK;
        return result;
    }
    if (result.error != ESP_OK) return result;
    if (!body.data || memchr(body.data, 0, body.size) || !content_item_parse((const char *)body.data, out))
        result.error = ESP_ERR_INVALID_RESPONSE;
    free(body.data);
    return result;
}

net_result_t backend_client_stocks(const app_config_t *config, stock_snapshot_t *out)
{
    *out = (stock_snapshot_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_stocks_url(config, url, sizeof(url))) return result;

    http_blob_t body = {0};
    result = http_transport_get(url, config, 8192, 10000, &body);
    if (result.error != ESP_OK) {
        free(body.data);
        return result;
    }
    if (!body.data || memchr(body.data, 0, body.size) || !stock_snapshot_parse((const char *)body.data, out))
        result.error = ESP_ERR_INVALID_RESPONSE;
    free(body.data);
    return result;
}

backend_next_result_t backend_client_classify_next(const net_result_t *result)
{
    if (result->http_status == 204) return BACKEND_NEXT_NO_CONTENT;
    return result->error == ESP_OK ? BACKEND_NEXT_CONTENT : BACKEND_NEXT_FAILURE;
}

net_result_t backend_client_rate(const app_config_t *config, uint32_t item_id, int rating)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (rating < 1 || rating > 5 || !item_id || !config_model_rating_url(config, item_id, url, sizeof(url))) return result;
    cJSON *root = cJSON_CreateObject();
    if (!root || !cJSON_AddNumberToObject(root, "item_id", item_id)
        || !cJSON_AddNumberToObject(root, "rating", rating)) {
        cJSON_Delete(root);
        return (net_result_t){.error = ESP_ERR_NO_MEM};
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return (net_result_t){.error = ESP_ERR_NO_MEM};
    result = http_transport_post(url, config, json);
    free(json);
    return result;
}

net_result_t backend_client_health(const app_config_t *config)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_health_url(config, url, sizeof(url))) return result;
    http_blob_t blob = {0};
    result = http_transport_get(url, NULL, 1024, 8000, &blob);
    free(blob.data);
    return result;
}
