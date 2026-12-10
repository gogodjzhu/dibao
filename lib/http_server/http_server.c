#include "http_server.h"
#include "app_config.h"
#include "app_controller.h"
#include "backend_client.h"
#include "ble_presence.h"
#include "button_input.h"
#include "http_transport.h"
#include "network_worker.h"
#include "pomodoro.h"
#include "pomodoro_store.h"
#include "wifi_manager.h"

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_spiffs.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <sdkconfig.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static httpd_handle_t s_server;
static bool s_mounted;
static const char *TAG = "HTTP";

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *json = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (!json) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return err;
}

static esp_err_t receive_body(httpd_req_t *req, char *out, size_t size)
{
    if (!req->content_len || req->content_len >= size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid body size");
        return ESP_ERR_INVALID_SIZE;
    }
    size_t total = 0;
    while (total < req->content_len) {
        int count = httpd_req_recv(req, out + total, req->content_len - total);
        if (count <= 0) {
            httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "incomplete body");
            return ESP_FAIL;
        }
        total += count;
    }
    if (memchr(out, 0, total)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid body");
        return ESP_ERR_INVALID_ARG;
    }
    out[total] = '\0';
    return ESP_OK;
}

static esp_err_t serve_file(httpd_req_t *req, const char *name)
{
    if (strchr(name, '/') || strstr(name, "..")) return httpd_resp_send_404(req);
    char path[96];
    if (snprintf(path, sizeof(path), "/www/%s", name) >= sizeof(path)) return httpd_resp_send_404(req);
    FILE *file = fopen(path, "rb");
    if (!file) return httpd_resp_send_404(req);
    const char *ext = strrchr(name, '.');
    httpd_resp_set_type(req, ext && strcmp(ext, ".js") == 0 ? "application/javascript"
        : ext && strcmp(ext, ".css") == 0 ? "text/css" : "text/html; charset=UTF-8");
    /* 固件升级后避免浏览器继续使用旧门户页面。 */
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    char buffer[768];
    size_t size;
    esp_err_t err = ESP_OK;
    while ((size = fread(buffer, 1, sizeof(buffer), file)) != 0) {
        err = httpd_resp_send_chunk(req, buffer, size);
        if (err != ESP_OK) break;
    }
    if (ferror(file)) err = ESP_FAIL;
    fclose(file);
    return err == ESP_OK ? httpd_resp_send_chunk(req, NULL, 0) : err;
}

static const char *pairing_state_name(app_link_state_t state)
{
    switch (state) {
    case APP_LINK_OFFLINE: return "offline";
    case APP_LINK_SETUP: return "setup";
    case APP_LINK_REGISTERING: return "registering";
    case APP_LINK_PAIRING: return "pairing";
    case APP_LINK_BOUND: return "bound";
    case APP_LINK_ERROR: return "error";
    default: return "unknown";
    }
}

static cJSON *pairing_json(const app_pairing_snapshot_t *pairing)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "state", pairing_state_name(pairing->state));
    cJSON_AddNumberToObject(root, "state_code", pairing->state);
    cJSON_AddStringToObject(root, "device_id", pairing->device_id);
    cJSON_AddStringToObject(root, "hardware_id", pairing->hardware_id);
    cJSON_AddStringToObject(root, "pairing_code", pairing->pairing_code);
    cJSON_AddStringToObject(root, "pairing_expires_at", pairing->pairing_expires);
    cJSON_AddStringToObject(root, "user_name", pairing->user_name);
    cJSON_AddStringToObject(root, "device_name", pairing->device_name);
    cJSON_AddStringToObject(root, "server_url", pairing->server_url);
    cJSON_AddStringToObject(root, "message", pairing->message);
    return root;
}

static cJSON *pomodoro_status_json(void)
{
    ble_presence_snapshot_t ble;
    ble_presence_get_snapshot(&ble);
    pomodoro_config_t config;
    pomodoro_store_get_config(&config);

    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddBoolToObject(root, "initialized", ble.initialized);
    cJSON_AddBoolToObject(root, "enrolled", ble.enrolled);
    cJSON_AddStringToObject(root, "fingerprint", ble.fingerprint);
    cJSON_AddStringToObject(root, "device_name", ble.device_name);
    cJSON_AddBoolToObject(root, "advertising", ble.advertising);
    cJSON_AddNumberToObject(root, "enroll_remaining_ms", ble.enroll_remaining_ms);
    cJSON_AddBoolToObject(root, "scanning", ble.scanning);
    cJSON_AddBoolToObject(root, "present", ble.present);
    cJSON_AddNumberToObject(root, "rssi", ble.rssi);
    cJSON_AddNumberToObject(root, "resolved_count", ble.resolved_count);
    cJSON_AddBoolToObject(root, "enabled", config.enabled);
    cJSON_AddNumberToObject(root, "pending_sessions", pomodoro_store_pending());
    return root;
}

static esp_err_t root_handler(httpd_req_t *req)
{
    return serve_file(req, "index.html");
}

static esp_err_t page_handler(httpd_req_t *req)
{
    return serve_file(req, req->user_ctx);
}

static esp_err_t static_handler(httpd_req_t *req)
{
    char name[64];
    size_t size = strcspn(req->uri + 1, "?");
    if (!size || size >= sizeof(name)) return httpd_resp_send_404(req);
    memcpy(name, req->uri + 1, size);
    name[size] = '\0';
    return serve_file(req, name);
}

static esp_err_t wifi_scan_handler(httpd_req_t *req)
{
    wifi_scan_item_t items[24];
    size_t count = 0;
    esp_err_t err = wifi_manager_scan(items, sizeof(items) / sizeof(items[0]), &count);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "error", esp_err_to_name(err));
        return send_json(req, root);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *array = cJSON_AddArrayToObject(root, "networks");
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "ssid", items[i].ssid);
        cJSON_AddNumberToObject(item, "rssi", items[i].rssi);
        cJSON_AddBoolToObject(item, "secure", items[i].authmode != WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(array, item);
    }
    return send_json(req, root);
}

static esp_err_t wifi_save_handler(httpd_req_t *req)
{
    char body[768];
    if (receive_body(req, body, sizeof(body)) != ESP_OK) return ESP_FAIL;
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(root, "password");
    bool valid = cJSON_IsString(ssid) && ssid->valuestring[0] &&
                 (!password || cJSON_IsString(password));
    char ssid_value[33] = "", password_value[65] = "";
    if (valid) {
        snprintf(ssid_value, sizeof(ssid_value), "%s", ssid->valuestring);
        if (password && cJSON_IsString(password)) snprintf(password_value, sizeof(password_value), "%s", password->valuestring);
    }
    cJSON_Delete(root);
    if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid wifi");
    esp_err_t err = wifi_manager_apply_credentials(ssid_value, password_value);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "wifi not saved");
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", true);
    return send_json(req, reply);
}

static esp_err_t server_save_handler(httpd_req_t *req)
{
    char body[1024];
    if (receive_body(req, body, sizeof(body)) != ESP_OK) return ESP_FAIL;
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(root, "api_base_url");
    const cJSON *flip = cJSON_GetObjectItemCaseSensitive(root, "display_flip");
    const cJSON *interval = cJSON_GetObjectItemCaseSensitive(root, "next_interval_sec");
    bool valid = cJSON_IsString(url) && config_model_http_url(url->valuestring);
    char url_value[CONFIG_URL_MAX] = "";
    uint8_t flip_value = 0;
    uint32_t interval_ms = 0;
    if (valid) {
        snprintf(url_value, sizeof(url_value), "%s", url->valuestring);
        if (cJSON_IsNumber(flip)) flip_value = flip->valueint ? 1 : 0;
        if (cJSON_IsNumber(interval)) {
            int seconds = interval->valueint;
            if (seconds != 0 && (seconds < 10 || seconds > 600)) valid = false;
            else interval_ms = (uint32_t)seconds * 1000U;
        }
    }
    app_config_t before;
    app_config_get_active(&before);
    cJSON_Delete(root);
    if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid server settings");
    esp_err_t err = app_config_save_server(url_value, flip_value, interval_ms);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "not saved");
    bool flip_changed = before.display_flip != flip_value;
    if (flip_changed) app_controller_request_restart(1800);
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", true);
    cJSON_AddBoolToObject(reply, "restart", flip_changed);
    return send_json(req, reply);
}

static esp_err_t server_test_handler(httpd_req_t *req)
{
    char body[768];
    if (receive_body(req, body, sizeof(body)) != ESP_OK) return ESP_FAIL;
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(root, "api_base_url");
    char url_value[CONFIG_URL_MAX] = "";
    if (cJSON_IsString(url)) snprintf(url_value, sizeof(url_value), "%s", url->valuestring);
    cJSON_Delete(root);
    app_config_t config;
    app_config_get_active(&config);
    if (url_value[0]) snprintf(config.api_base_url, sizeof(config.api_base_url), "%s", url_value);
    /* 诊断探测走一次性句柄，不与网络任务的复用句柄竞争 */
    char health[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (config_model_health_url(&config, health, sizeof(health))) {
        result = http_transport_probe(health, 8000);
    }
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", result.error == ESP_OK && result.http_status == 200);
    cJSON_AddNumberToObject(reply, "http_status", result.http_status);
    cJSON_AddStringToObject(reply, "error", esp_err_to_name(result.error));
    return send_json(req, reply);
}

static esp_err_t pairing_handler(httpd_req_t *req)
{
    app_pairing_snapshot_t pairing;
    app_controller_get_pairing(&pairing);
    return send_json(req, pairing_json(&pairing));
}

static esp_err_t pairing_refresh_handler(httpd_req_t *req)
{
    bool ok = app_controller_refresh_pairing();
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", ok);
    return send_json(req, reply);
}

static esp_err_t pomodoro_status_handler(httpd_req_t *req)
{
    return send_json(req, pomodoro_status_json());
}

static esp_err_t pomodoro_enroll_handler(httpd_req_t *req)
{
    app_pairing_snapshot_t pairing;
    app_controller_get_pairing(&pairing);
    cJSON *reply = cJSON_CreateObject();
    if (pairing.state != APP_LINK_BOUND) {
        cJSON_AddBoolToObject(reply, "ok", false);
        cJSON_AddStringToObject(reply, "error", "请先完成设备绑定");
        return send_json(req, reply);
    }
    app_controller_request_ble_enroll();
    cJSON_AddBoolToObject(reply, "ok", true);
    return send_json(req, reply);
}

static esp_err_t pomodoro_clear_handler(httpd_req_t *req)
{
    esp_err_t err = ble_presence_clear_irk();
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", err == ESP_OK);
    if (err != ESP_OK) cJSON_AddStringToObject(reply, "error", esp_err_to_name(err));
    return send_json(req, reply);
}

static esp_err_t reconnect_handler(httpd_req_t *req)
{
    esp_err_t err = serve_file(req, "reconnect.html");
    if (err == ESP_OK) {
        /* 先让响应完整发出，再拆 WiFi 链路；同步断开会让提示页永远看不到。 */
        vTaskDelay(pdMS_TO_TICKS(400));
        esp_err_t posted = wifi_manager_reconnect();
        if (posted != ESP_OK) ESP_LOGW(TAG, "重连请求失败: %s", esp_err_to_name(posted));
    }
    return err;
}

static esp_err_t reset_handler(httpd_req_t *req)
{
    esp_err_t err = app_config_reset_all();
    if (err != ESP_OK) ESP_LOGW(TAG, "清除配置失败: %s", esp_err_to_name(err));
    /* 出厂设置同时清除手机 IRK、番茄策略与待上传会话。 */
    ble_presence_clear_irk();
    pomodoro_store_reset();
    esp_err_t served = serve_file(req, "success.html");
    if (served == ESP_OK) app_controller_request_restart(1800);
    return served;
}

static esp_err_t status_handler(httpd_req_t *req)
{
    wifi_info_t wifi;
    app_snapshot_t app;
    app_pairing_snapshot_t pairing;
    app_config_t config;
    app_config_status_t config_status;
    wifi_manager_get_snapshot(&wifi);
    app_controller_get_snapshot(&app);
    app_controller_get_pairing(&pairing);
    app_config_get_active(&config);
    app_config_get_status(&config_status);

    cJSON *root = cJSON_CreateObject();
    if (!root) return httpd_resp_send_500(req);
    cJSON_AddStringToObject(root, "hardware_id", pairing.hardware_id);
    cJSON_AddStringToObject(root, "device_id", config.device_id);
    cJSON_AddStringToObject(root, "api_base_url", config.api_base_url);
    char firmware[16];
    snprintf(firmware, sizeof(firmware), "v%d", CONFIG_FIRMWARE_VERSION);
    cJSON_AddStringToObject(root, "firmware", firmware);
    cJSON_AddStringToObject(root, "model", CONFIG_DEVICE_MODEL);
    cJSON_AddNumberToObject(root, "display_flip", config.display_flip);
    cJSON_AddNumberToObject(root, "next_interval_ms", config.next_interval_ms);
    cJSON_AddStringToObject(root, "config_state", app_config_state_name(config_status.state));
    cJSON_AddBoolToObject(root, "config_degraded", app_config_is_degraded());
    cJSON_AddNumberToObject(root, "wifi_status", wifi.status);
    cJSON_AddNumberToObject(root, "wifi_mode", wifi.mode);
    cJSON_AddStringToObject(root, "ip", wifi.ip);
    cJSON_AddStringToObject(root, "ssid", wifi.ssid);
    cJSON_AddStringToObject(root, "ap_ssid", wifi.ap_ssid);
    cJSON_AddNumberToObject(root, "disconnect_reason", wifi.disconnect_reason);
    cJSON_AddNumberToObject(root, "retry_count", wifi.retry_count);
    cJSON_AddNumberToObject(root, "heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "min_heap", esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(root, "largest_free_block", heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    /* 总堆包含 PSRAM，排障时必须单独看内部 RAM */
    cJSON_AddNumberToObject(root, "heap_internal", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(root, "heap_internal_largest",
                            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(root, "heap_psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(root, "uptime", esp_timer_get_time() / 1000000);
    cJSON_AddNumberToObject(root, "view", app.view);
    cJSON_AddBoolToObject(root, "network_busy", app.network_busy);
    cJSON_AddNumberToObject(root, "item_id", app.item.id);
    cJSON_AddStringToObject(root, "title", app.item.title);
    cJSON_AddStringToObject(root, "published_at", app.item.published_at);
    cJSON_AddNumberToObject(root, "content_outcome", app.outcome);
    cJSON_AddStringToObject(root, "last_error", esp_err_to_name(app.last_error));
    cJSON_AddNumberToObject(root, "last_http_status", app.last_http_status);
    cJSON_AddNumberToObject(root, "failures", app.failures);
    cJSON_AddNumberToObject(root, "last_success_ms", app.last_success_ms);
    cJSON_AddNumberToObject(root, "ui_stack_free", app.ui_stack_free);
    cJSON_AddNumberToObject(root, "network_stack_free", network_worker_stack_free());
    cJSON_AddItemToObject(root, "pairing", pairing_json(&pairing));
    cJSON *pomodoro = pomodoro_status_json();
    if (pomodoro) cJSON_AddItemToObject(root, "pomodoro", pomodoro);
    return send_json(req, root);
}

static httpd_uri_t s_routes[] = {
    {.uri = "/", .method = HTTP_GET, .handler = root_handler},
    /* 单页门户：所有入口都返回同一个 index.html，由前端根据路径切换 Tab。 */
    {.uri = "/wifi", .method = HTTP_GET, .handler = page_handler, .user_ctx = "index.html"},
    {.uri = "/server", .method = HTTP_GET, .handler = page_handler, .user_ctx = "index.html"},
    {.uri = "/settings", .method = HTTP_GET, .handler = page_handler, .user_ctx = "index.html"},
    {.uri = "/pair", .method = HTTP_GET, .handler = page_handler, .user_ctx = "index.html"},
    {.uri = "/status", .method = HTTP_GET, .handler = page_handler, .user_ctx = "index.html"},
    {.uri = "/reset", .method = HTTP_GET, .handler = page_handler, .user_ctx = "index.html"},
    {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = wifi_scan_handler},
    {.uri = "/api/wifi", .method = HTTP_POST, .handler = wifi_save_handler},
    {.uri = "/api/server", .method = HTTP_POST, .handler = server_save_handler},
    {.uri = "/api/server/test", .method = HTTP_POST, .handler = server_test_handler},
    {.uri = "/api/pairing", .method = HTTP_GET, .handler = pairing_handler},
    {.uri = "/api/pairing/refresh", .method = HTTP_POST, .handler = pairing_refresh_handler},
    {.uri = "/api/pomodoro/status", .method = HTTP_GET, .handler = pomodoro_status_handler},
    {.uri = "/api/pomodoro/enroll", .method = HTTP_POST, .handler = pomodoro_enroll_handler},
    {.uri = "/api/pomodoro/clear", .method = HTTP_POST, .handler = pomodoro_clear_handler},
    {.uri = "/api/reconnect", .method = HTTP_POST, .handler = reconnect_handler},
    {.uri = "/reconnect", .method = HTTP_GET, .handler = reconnect_handler},
    {.uri = "/api/reset", .method = HTTP_POST, .handler = reset_handler},
    {.uri = "/api/status", .method = HTTP_GET, .handler = status_handler},
    {.uri = "/*", .method = HTTP_GET, .handler = static_handler},
};

httpd_handle_t http_server_start(void)
{
    if (s_server) return s_server;
    if (!s_mounted) {
        esp_vfs_spiffs_conf_t conf = {
            .base_path = "/www", .partition_label = "storage",
            .max_files = 8, .format_if_mount_failed = false,
        };
        esp_err_t mount_err = esp_vfs_spiffs_register(&conf);
        if (mount_err != ESP_OK) {
            ESP_LOGE(TAG, "SPIFFS 挂载失败: %s", esp_err_to_name(mount_err));
            return NULL;
        }
        s_mounted = true;
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.stack_size = 10240;
    /* 浏览器会为页面/静态资源/轮询开多条 keep-alive，和网络任务的 TLS 共用
     * lwIP socket 池；限制连接数并启用 LRU 回收，避免把全局 socket 用光。 */
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.max_uri_handlers = sizeof(s_routes) / sizeof(s_routes[0]) + 2;
    esp_err_t httpd_err = httpd_start(&s_server, &config);
    if (httpd_err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start 失败: %s（handlers=%d）",
                 esp_err_to_name(httpd_err), config.max_uri_handlers);
        s_server = NULL;
        return NULL;
    }
    for (size_t i = 0; i < sizeof(s_routes) / sizeof(s_routes[0]); i++) {
        esp_err_t reg_err = httpd_register_uri_handler(s_server, &s_routes[i]);
        if (reg_err != ESP_OK) {
            ESP_LOGE(TAG, "注册路由失败 %s: %s", s_routes[i].uri, esp_err_to_name(reg_err));
            httpd_stop(s_server);
            s_server = NULL;
            return NULL;
        }
    }
    return s_server;
}

void http_server_stop(httpd_handle_t server)
{
    if (server && server == s_server) {
        httpd_stop(server);
        s_server = NULL;
    }
}
