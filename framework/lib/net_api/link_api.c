/* 链接域 API：注册、me、配对轮询/刷新、健康检查。 */
#include "net_api.h"
#include "api_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool parse_register(const char *json, link_register_resp_t *out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    api_copy_string(out->device_id, sizeof(out->device_id), root, "device_id");
    api_copy_string(out->device_token, sizeof(out->device_token), root, "device_token");
    api_copy_string(out->pairing_code, sizeof(out->pairing_code), root, "pairing_code");
    api_copy_string(out->pairing_expires, sizeof(out->pairing_expires), root, "pairing_expires_at");
    cJSON_Delete(root);
    return out->device_id[0] && out->device_token[0];
}

static bool parse_pairing(const char *json, link_pairing_resp_t *out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    api_copy_string(out->status, sizeof(out->status), root, "status");
    api_copy_string(out->pairing_code, sizeof(out->pairing_code), root, "pairing_code");
    api_copy_string(out->device_name, sizeof(out->device_name), root, "device_name");
    api_copy_string(out->user_name, sizeof(out->user_name), root, "user_display_name");
    api_copy_string(out->expires, sizeof(out->expires), root, "pairing_expires_at");
    cJSON_Delete(root);
    return out->status[0] != '\0';
}

static bool parse_me(const char *json, link_me_resp_t *out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    const cJSON *bound = cJSON_GetObjectItemCaseSensitive(root, "bound");
    out->bound = cJSON_IsTrue(bound);
    api_copy_string(out->device_name, sizeof(out->device_name), root, "name");
    api_copy_string(out->user_name, sizeof(out->user_name), root, "user_display_name");
    api_copy_string(out->nfc_url, sizeof(out->nfc_url), root, "nfc_url");
    cJSON_Delete(root);
    return true;
}

net_result_t link_api_register(const app_config_t *config, const char *hardware_id,
                               const char *model, const char *firmware, link_register_resp_t *out)
{
    *out = (link_register_resp_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_register_url(config, url, sizeof(url))) return result;
    cJSON *root = cJSON_CreateObject();
    if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
    cJSON_AddStringToObject(root, "hardware_id", hardware_id);
    cJSON_AddStringToObject(root, "model", model);
    cJSON_AddStringToObject(root, "firmware_version", firmware);
    char *body = NULL;
    result = api_post_json(url, config, root, 4096, 10000, &body);
    if (result.error == ESP_OK && (!body || !parse_register(body, out))) result.error = ESP_ERR_INVALID_RESPONSE;
    free(body);
    return result;
}

net_result_t link_api_me(const app_config_t *config, link_me_resp_t *out)
{
    *out = (link_me_resp_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_me_url(config, url, sizeof(url))) return result;
    http_blob_t blob = {0};
    result = http_transport_get(url, config, 4096, 10000, &blob);
    if (result.error == ESP_OK && (!blob.data || !parse_me((const char *)blob.data, out))) result.error = ESP_ERR_INVALID_RESPONSE;
    free(blob.data);
    return result;
}

static net_result_t pairing_call(const app_config_t *config, bool refresh, link_pairing_resp_t *out)
{
    *out = (link_pairing_resp_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    bool built = refresh ? config_model_pairing_refresh_url(config, url, sizeof(url))
                         : config_model_pairing_url(config, url, sizeof(url));
    if (!built) return result;
    if (refresh) {
        cJSON *root = cJSON_CreateObject();
        if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
        char *body = NULL;
        result = api_post_json(url, config, root, 4096, 10000, &body);
        if (result.error == ESP_OK && (!body || !parse_pairing(body, out))) result.error = ESP_ERR_INVALID_RESPONSE;
        free(body);
        return result;
    }
    http_blob_t blob = {0};
    result = http_transport_get(url, config, 4096, 10000, &blob);
    if (result.error == ESP_OK && (!blob.data || !parse_pairing((const char *)blob.data, out))) result.error = ESP_ERR_INVALID_RESPONSE;
    free(blob.data);
    return result;
}

net_result_t link_api_pairing(const app_config_t *config, link_pairing_resp_t *out)
{
    return pairing_call(config, false, out);
}

net_result_t link_api_pairing_refresh(const app_config_t *config, link_pairing_resp_t *out)
{
    return pairing_call(config, true, out);
}

net_result_t link_api_health(const app_config_t *config)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_health_url(config, url, sizeof(url))) return result;
    http_blob_t blob = {0};
    result = http_transport_get(url, NULL, 1024, 8000, &blob);
    free(blob.data);
    return result;
}
