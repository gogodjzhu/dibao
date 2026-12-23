/* 配网门户实现：httpd 任务内只做三件事——读状态快照、发命令事件、
 * 调用配网类适配器（WiFi 扫描/应用凭证、NVS 配置、BLE 清除）。
 * 与旧 http_server 的端点与 JSON 字段完全一致。 */
#include "portal.h"
#include "app_config.h"
#include "ble_presence.h"
#include "config_service.h"
#include "config_sync.h"
#include "content_svc.h"
#include "device_config.h"
#include "display_port.h"
#include "event_bus.h"
#include "focus_svc.h"
#include "link_svc.h"
#include "metrics.h"
#include "net_api.h"
#include "sit_reminder_store.h"
#include "restart_guard.h"
#include "state_store.h"
#include "system_state.h"
#include "wifi_manager.h"

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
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
static const char *TAG = "PORTAL";

/* ---------- 小工具（与旧实现一致） ---------- */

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

/* ---------- 状态 JSON ---------- */

static const char *pairing_state_name(link_state_t state)
{
    switch (state) {
    case LINK_OFFLINE: return "offline";
    case LINK_SETUP: return "setup";
    case LINK_REGISTERING: return "registering";
    case LINK_PAIRING: return "pairing";
    case LINK_BOUND: return "bound";
    case LINK_ERROR: return "error";
    default: return "unknown";
    }
}

static cJSON *pairing_json(const link_snapshot_t *link)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "state", pairing_state_name(link->state));
    cJSON_AddNumberToObject(root, "state_code", link->state);
    cJSON_AddStringToObject(root, "device_id", link->device_id);
    cJSON_AddStringToObject(root, "hardware_id", link->hardware_id);
    cJSON_AddStringToObject(root, "pairing_code", link->pairing_code);
    cJSON_AddStringToObject(root, "pairing_expires_at", link->pairing_expires);
    cJSON_AddStringToObject(root, "user_name", link->user_name);
    cJSON_AddStringToObject(root, "device_name", link->device_name);
    cJSON_AddStringToObject(root, "server_url", link->server_url);
    cJSON_AddStringToObject(root, "message", link->message);
    return root;
}

static cJSON *pomodoro_status_json(void)
{
    focus_snapshot_t focus;
    bool has_focus = state_read(FOCUS_STATE_DOMAIN, &focus, sizeof(focus));
    /* 启停与久坐阈值来自服务端设备配置整包（device_config 唯一权威） */
    device_cfg_t cfg;
    device_config_get(&cfg);

    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddBoolToObject(root, "initialized", has_focus && focus.initialized);
    cJSON_AddBoolToObject(root, "enrolled", has_focus && focus.enrolled);
    cJSON_AddStringToObject(root, "fingerprint", has_focus ? focus.fingerprint : "");
    cJSON_AddStringToObject(root, "device_name", has_focus ? focus.device_name : "");
    cJSON_AddBoolToObject(root, "advertising", has_focus && focus.advertising);
    cJSON_AddNumberToObject(root, "enroll_remaining_ms", has_focus ? focus.enroll_remaining_ms : 0);
    cJSON_AddBoolToObject(root, "scanning", has_focus && focus.scanning);
    cJSON_AddBoolToObject(root, "present", has_focus && focus.present);
    cJSON_AddBoolToObject(root, "reminding", has_focus && focus.reminding);
    cJSON_AddNumberToObject(root, "rssi", has_focus ? focus.rssi : 0);
    cJSON_AddNumberToObject(root, "resolved_count", has_focus ? focus.resolved_count : 0);
    cJSON_AddBoolToObject(root, "enabled", cfg.focus.enabled);
    cJSON_AddNumberToObject(root, "sit_minutes", cfg.focus.sit_minutes);
    return root;
}

/* ---------- iOS/Android 配网探测抑制 ----------
 * 手机连上配网热点后会探测互联网可达性，收不到期望响应会被系统
 * 强制跳转到自带配网页；这里按各平台期望应答，让探测安静通过，
 * 配网门户 SPA 由用户主动打开（见 docs/app-redesign-spec.md §5）。 */
static esp_err_t probe_204_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_set_type(req, HTTPD_TYPE_TEXT);
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t probe_success_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, HTTPD_TYPE_TEXT);
    return httpd_resp_send(req, "Success", 7);
}

/* ---------- 处理器 ---------- */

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
    bool valid = cJSON_IsString(ssid) && ssid->valuestring[0]
                 && (!password || cJSON_IsString(password));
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
    char body[512];
    if (receive_body(req, body, sizeof(body)) != ESP_OK) return ESP_FAIL;
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(root, "api_base_url");
    bool valid = cJSON_IsString(url) && config_model_http_url(url->valuestring);
    char url_value[CONFIG_URL_MAX] = "";
    if (valid) snprintf(url_value, sizeof(url_value), "%s", url->valuestring);
    cJSON_Delete(root);
    if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid server url");
    /* 门户只保存服务器地址：展示/专注/行情等设备配置由服务端整包
     * 下发（config_sync），不再经门户；地址变化即清空令牌重新注册。 */
    esp_err_t err = app_config_save_server(url_value);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "not saved");
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", true);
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
    /* 诊断端点允许在 httpd 任务内直接同步探测 /v1/health（旧行为保留） */
    net_result_t result = link_api_health(&config);
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddBoolToObject(reply, "ok", result.error == ESP_OK && result.http_status == 200);
    cJSON_AddNumberToObject(reply, "http_status", result.http_status);
    cJSON_AddStringToObject(reply, "error", esp_err_to_name(result.error));
    return send_json(req, reply);
}

static esp_err_t pairing_handler(httpd_req_t *req)
{
    link_snapshot_t link;
    if (!state_read(LINK_STATE_DOMAIN, &link, sizeof(link))) {
        memset(&link, 0, sizeof(link));
    }
    return send_json(req, pairing_json(&link));
}

static esp_err_t pairing_refresh_handler(httpd_req_t *req)
{
    app_config_t config;
    app_config_get_active(&config);
    bool ok = config.device_token[0] != '\0';
    if (ok) event_publish_payload(EVT_CMD_PAIRING_REFRESH, NULL, 0);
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
    link_snapshot_t link;
    bool bound = state_read(LINK_STATE_DOMAIN, &link, sizeof(link)) && link.state == LINK_BOUND;
    cJSON *reply = cJSON_CreateObject();
    if (!bound) {
        cJSON_AddBoolToObject(reply, "ok", false);
        cJSON_AddStringToObject(reply, "error", "请先完成设备绑定");
        return send_json(req, reply);
    }
    event_publish_payload(EVT_CMD_BLE_ENROLL, NULL, 0);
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
    /* 出厂设置同时清除手机 IRK、久坐本地阈值与服务端配置缓存。 */
    ble_presence_clear_irk();
    sit_reminder_store_reset();
    device_config_reset();
    esp_err_t served = serve_file(req, "success.html");
    if (served == ESP_OK) restart_guard_request(1800);
    return served;
}

static esp_err_t status_handler(httpd_req_t *req)
{
    wifi_info_t wifi;
    link_snapshot_t link;
    content_snapshot_t content;
    config_snapshot_t device_cfg;
    app_config_t config;
    app_config_status_t config_status;
    wifi_manager_get_snapshot(&wifi);
    if (!state_read(LINK_STATE_DOMAIN, &link, sizeof(link))) memset(&link, 0, sizeof(link));
    if (!state_read(CONTENT_STATE_DOMAIN, &content, sizeof(content))) memset(&content, 0, sizeof(content));
    if (!state_read(CONFIG_STATE_DOMAIN, &device_cfg, sizeof(device_cfg))) memset(&device_cfg, 0, sizeof(device_cfg));
    app_config_get_active(&config);
    app_config_get_status(&config_status);

    cJSON *root = cJSON_CreateObject();
    if (!root) return httpd_resp_send_500(req);
    cJSON_AddStringToObject(root, "hardware_id", link.hardware_id);
    cJSON_AddStringToObject(root, "device_id", config.device_id);
    cJSON_AddStringToObject(root, "api_base_url", config.api_base_url);
    char firmware[16];
    snprintf(firmware, sizeof(firmware), "v%d", CONFIG_FIRMWARE_VERSION);
    cJSON_AddStringToObject(root, "firmware", firmware);
    cJSON_AddStringToObject(root, "model", CONFIG_DEVICE_MODEL);
    /* 设备配置整包摘要：服务端唯一权威，门户只读展示 */
    cJSON_AddNumberToObject(root, "config_version", device_cfg.version);
    cJSON_AddBoolToObject(root, "display_flip", device_cfg.flip);
    cJSON_AddNumberToObject(root, "next_interval_sec", device_cfg.next_interval_sec);
    cJSON_AddBoolToObject(root, "night_enabled", device_cfg.night_enabled);
    char night[24];
    snprintf(night, sizeof(night), "%02u:%02u-%02u:%02u",
             (unsigned)(device_cfg.night_start_min / 60), (unsigned)(device_cfg.night_start_min % 60),
             (unsigned)(device_cfg.night_end_min / 60), (unsigned)(device_cfg.night_end_min % 60));
    cJSON_AddStringToObject(root, "night_window", night);
    cJSON_AddBoolToObject(root, "market_enabled", device_cfg.market_enabled);
    cJSON_AddBoolToObject(root, "red_up", device_cfg.red_up);
    cJSON_AddBoolToObject(root, "screen_off", display_port_screen_off());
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
    cJSON_AddNumberToObject(root, "view", content.view);
    cJSON_AddBoolToObject(root, "network_busy", content.network_busy);
    cJSON_AddNumberToObject(root, "item_id", content.item_id);
    cJSON_AddStringToObject(root, "title", content.title);
    cJSON_AddStringToObject(root, "published_at", content.published_at);
    cJSON_AddNumberToObject(root, "content_outcome", content.outcome);
    cJSON_AddStringToObject(root, "last_error", esp_err_to_name((esp_err_t)content.last_error));
    cJSON_AddNumberToObject(root, "last_http_status", content.last_http_status);
    cJSON_AddNumberToObject(root, "failures", restart_guard_failures());
    cJSON_AddNumberToObject(root, "last_success_ms", content.last_success_ms);
    cJSON_AddNumberToObject(root, "ui_stack_free", metrics_app_stack_free());
    cJSON_AddNumberToObject(root, "network_stack_free", metrics_net_stack_free());
    cJSON_AddItemToObject(root, "pairing", pairing_json(&link));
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
    /* 配网探测抑制：Android（generate_204）与 iOS（hotspot-detect）各自
     * 的期望应答，避免系统强制弹出 captive portal 配网页。 */
    {.uri = "/generate_204", .method = HTTP_GET, .handler = probe_204_handler},
    {.uri = "/gen_204", .method = HTTP_GET, .handler = probe_204_handler},
    {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = probe_success_handler},
    {.uri = "/library/test/success", .method = HTTP_GET, .handler = probe_success_handler},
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

httpd_handle_t portal_start(void)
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

void portal_stop(httpd_handle_t server)
{
    if (server && server == s_server) {
        httpd_stop(server);
        s_server = NULL;
    }
}
