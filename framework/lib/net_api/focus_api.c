/* 番茄域 API：配置拉取、状态上报、会话批量上报。 */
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
    out->settings.focus_minutes = (uint16_t)api_json_int(source, "focus_minutes", 25);
    out->settings.break_minutes = (uint16_t)api_json_int(source, "break_minutes", 5);
    out->settings.away_timeout_seconds = (uint16_t)api_json_int(source, "away_timeout_seconds", 60);
    out->settings.rssi_threshold = (int8_t)api_json_int(source, "rssi_threshold", -85);
    out->settings.min_focus_minutes = (uint16_t)api_json_int(source, "min_focus_minutes", 25);
    out->settings.report_sessions = api_json_true(source, "report_sessions", true);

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
    if (!config_model_pomodoro_url(config, url, sizeof(url))) return result;

    http_blob_t body = {0};
    result = http_transport_get(url, config, 4096, 10000, &body);
    if (result.error == ESP_OK && (!body.data || !parse_config((const char *)body.data, out))) {
        result.error = ESP_ERR_INVALID_RESPONSE;
    }
    free(body.data);
    return result;
}

net_result_t focus_api_state(const app_config_t *config, const focus_state_req_t *req)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_pomodoro_state_url(config, url, sizeof(url))) return result;

    cJSON *root = cJSON_CreateObject();
    if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
    cJSON_AddBoolToObject(root, "enrolled", req->enrolled);
    cJSON_AddStringToObject(root, "irk_fingerprint", req->fingerprint);
    cJSON_AddStringToObject(root, "enrolled_at", req->enrolled_at);
    cJSON_AddBoolToObject(root, "present", req->present);
    cJSON_AddStringToObject(root, "state", req->state);
    cJSON_AddStringToObject(root, "since", req->since);
    cJSON_AddStringToObject(root, "last_seen_at", req->last_seen_at);
    cJSON_AddNumberToObject(root, "rssi", req->rssi);
    cJSON_AddStringToObject(root, "enroll_nonce", req->enroll_nonce);
    cJSON_AddStringToObject(root, "enroll_result", req->enroll_result);
    cJSON_AddBoolToObject(root, "pairing_cleared", req->pairing_cleared);
    return api_post_json(url, config, root, 1024, 10000, NULL);
}

net_result_t focus_api_sessions(const app_config_t *config, const focus_sessions_req_t *req)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!req->count || !config_model_pomodoro_sessions_url(config, url, sizeof(url))) return result;

    cJSON *root = cJSON_CreateObject();
    if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
    cJSON *array = cJSON_AddArrayToObject(root, "sessions");
    if (!array) {
        cJSON_Delete(root);
        return (net_result_t){.error = ESP_ERR_NO_MEM};
    }
    for (uint8_t i = 0; i < req->count; i++) {
        const pomodoro_session_t *session = &req->sessions[i];
        cJSON *item = cJSON_CreateObject();
        if (!item) break;
        char started[FOCUS_TIME_MAX];
        char ended[FOCUS_TIME_MAX];
        api_format_epoch_ms(session->started_ms, started, sizeof(started));
        api_format_epoch_ms(session->ended_ms, ended, sizeof(ended));
        cJSON_AddStringToObject(item, "session_id", session->session_id);
        cJSON_AddStringToObject(item, "kind", session->kind == POMODORO_KIND_WORK ? "work" : "rest");
        cJSON_AddStringToObject(item, "started_at", started);
        cJSON_AddStringToObject(item, "ended_at", ended);
        cJSON_AddNumberToObject(item, "duration_seconds", session->duration_sec);
        cJSON_AddNumberToObject(item, "pomodoros", session->pomodoros);
        cJSON_AddBoolToObject(item, "completed", session->completed);
        cJSON_AddStringToObject(item, "source", "ble");
        cJSON_AddItemToArray(array, item);
    }
    return api_post_json(url, config, root, 8192, 15000, NULL);
}
