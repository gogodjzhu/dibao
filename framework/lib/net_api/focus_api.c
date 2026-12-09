/* 在场域 API：策略拉取 + 心跳上报。
 * 心跳体只有一个 status 字段；配对回执字段仅在等待确认时附带。 */
#include "net_api.h"
#include "api_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool parse_config(const char *json, focus_config_resp_t *out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;

    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    const cJSON *source = cJSON_IsObject(settings) ? settings : root;
    out->settings.enabled = api_json_true(source, "enabled", false);
    out->settings.sit_minutes = (uint16_t)api_json_int(source, "sit_minutes", 45);
    out->settings.away_timeout_seconds = (uint16_t)api_json_int(source, "away_timeout_seconds", 60);
    out->settings.rssi_threshold = (int8_t)api_json_int(source, "rssi_threshold", -85);

    out->enroll_requested = api_json_true(root, "enroll_requested", false);
    api_copy_string(out->enroll_nonce, sizeof(out->enroll_nonce), root, "enroll_nonce");
    api_copy_string(out->enroll_expires_at, sizeof(out->enroll_expires_at), root, "enroll_expires_at");
    out->clear_pairing = api_json_true(root, "clear_pairing", false);
    api_copy_string(out->server_time, sizeof(out->server_time), root, "server_time");
    cJSON_Delete(root);
    return true;
}

net_result_t focus_api_config(const app_config_t *config, focus_config_resp_t *out)
{
    *out = (focus_config_resp_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_presence_url(config, url, sizeof(url))) return result;

    http_blob_t body = {0};
    result = http_transport_get(url, config, 4096, 10000, &body);
    if (result.error == ESP_OK && (!body.data || !parse_config((const char *)body.data, out))) {
        result.error = ESP_ERR_INVALID_RESPONSE;
    }
    free(body.data);
    return result;
}

net_result_t focus_api_report(const app_config_t *config, const focus_report_req_t *req)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!req->status[0] || !config_model_presence_url(config, url, sizeof(url))) return result;

    cJSON *root = cJSON_CreateObject();
    if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
    cJSON_AddStringToObject(root, "status", req->status);
    /* 配对回执：仅等待确认时携带，平时心跳只有一个字段。 */
    if (req->enroll_nonce[0] || req->pairing_cleared) {
        cJSON_AddBoolToObject(root, "enrolled", req->enrolled);
        cJSON_AddStringToObject(root, "irk_fingerprint", req->fingerprint);
        cJSON_AddStringToObject(root, "enroll_nonce", req->enroll_nonce);
        if (req->enroll_result[0]) cJSON_AddStringToObject(root, "enroll_result", req->enroll_result);
        if (req->pairing_cleared) cJSON_AddBoolToObject(root, "pairing_cleared", true);
    }
    return api_post_json(url, config, root, 512, 10000, NULL);
}
