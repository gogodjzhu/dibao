#include "backend_client.h"

#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static int json_int(const cJSON *object, const char *key, int fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsNumber(item) ? item->valueint : fallback;
}

static bool json_true(const cJSON *object, const char *key, bool fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsBool(item)) return cJSON_IsTrue(item);
    return fallback;
}

static bool parse_pomodoro_config(const char *json, backend_pomodoro_config_t *out)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;

    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    const cJSON *source = cJSON_IsObject(settings) ? settings : root;
    out->settings.enabled = json_true(source, "enabled", false);
    out->settings.focus_minutes = (uint16_t)json_int(source, "focus_minutes", 25);
    out->settings.break_minutes = (uint16_t)json_int(source, "break_minutes", 5);
    out->settings.away_timeout_seconds = (uint16_t)json_int(source, "away_timeout_seconds", 60);
    out->settings.rssi_threshold = (int8_t)json_int(source, "rssi_threshold", -85);
    out->settings.min_focus_minutes = (uint16_t)json_int(source, "min_focus_minutes", 25);
    out->settings.report_sessions = json_true(source, "report_sessions", true);

    out->enroll_requested = json_true(root, "enroll_requested", false);
    copy_string(out->enroll_nonce, sizeof(out->enroll_nonce), root, "enroll_nonce");
    copy_string(out->enroll_expires_at, sizeof(out->enroll_expires_at), root, "enroll_expires_at");
    out->clear_pairing = json_true(root, "clear_pairing", false);
    copy_string(out->server_time, sizeof(out->server_time), root, "server_time");
    cJSON_Delete(root);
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

net_result_t backend_client_pomodoro_config(const app_config_t *config, backend_pomodoro_config_t *out)
{
    *out = (backend_pomodoro_config_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_pomodoro_url(config, url, sizeof(url))) return result;

    http_blob_t body = {0};
    result = http_transport_get(url, config, 4096, 10000, &body);
    if (result.error == ESP_OK && (!body.data || !parse_pomodoro_config((const char *)body.data, out))) {
        result.error = ESP_ERR_INVALID_RESPONSE;
    }
    free(body.data);
    return result;
}

net_result_t backend_client_pomodoro_state(const app_config_t *config, bool enrolled,
                                           const char *fingerprint, const char *enrolled_at,
                                           bool present, const char *state, const char *since,
                                           const char *last_seen_at, int rssi,
                                           const char *enroll_nonce, const char *enroll_result,
                                           bool pairing_cleared)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_pomodoro_state_url(config, url, sizeof(url))) return result;

    cJSON *root = cJSON_CreateObject();
    if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
    cJSON_AddBoolToObject(root, "enrolled", enrolled);
    cJSON_AddStringToObject(root, "irk_fingerprint", fingerprint ? fingerprint : "");
    cJSON_AddStringToObject(root, "enrolled_at", enrolled_at ? enrolled_at : "");
    cJSON_AddBoolToObject(root, "present", present);
    cJSON_AddStringToObject(root, "state", state ? state : "");
    cJSON_AddStringToObject(root, "since", since ? since : "");
    cJSON_AddStringToObject(root, "last_seen_at", last_seen_at ? last_seen_at : "");
    cJSON_AddNumberToObject(root, "rssi", rssi);
    cJSON_AddStringToObject(root, "enroll_nonce", enroll_nonce ? enroll_nonce : "");
    cJSON_AddStringToObject(root, "enroll_result", enroll_result ? enroll_result : "");
    cJSON_AddBoolToObject(root, "pairing_cleared", pairing_cleared);
    return post_json(url, config, root, 1024, 10000, NULL);
}

net_result_t backend_client_pomodoro_sessions(const app_config_t *config,
                                              const pomodoro_session_t *sessions, uint8_t count)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!count || !sessions || !config_model_pomodoro_sessions_url(config, url, sizeof(url))) return result;

    cJSON *root = cJSON_CreateObject();
    if (!root) return (net_result_t){.error = ESP_ERR_NO_MEM};
    cJSON *array = cJSON_AddArrayToObject(root, "sessions");
    if (!array) {
        cJSON_Delete(root);
        return (net_result_t){.error = ESP_ERR_NO_MEM};
    }
    for (uint8_t i = 0; i < count; i++) {
        const pomodoro_session_t *session = &sessions[i];
        cJSON *item = cJSON_CreateObject();
        if (!item) break;
        char started[BACKEND_TIME_MAX];
        char ended[BACKEND_TIME_MAX];
        format_epoch_ms(session->started_ms, started, sizeof(started));
        format_epoch_ms(session->ended_ms, ended, sizeof(ended));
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
    return post_json(url, config, root, 8192, 15000, NULL);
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
