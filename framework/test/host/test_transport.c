/* 传输与按域 API 主机测试：esp_http_client 全桩，验证 URL 构造、
 * Bearer 头、JSON 打包/解析与错误分类——契约与旧 backend_client 一致。 */
#include "http_transport.h"
#include "net_api.h"

#include <esp_http_client.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct host_client { int unused; };
static struct host_client client;
static const char *response_body;
static size_t response_size, response_pos;
static int64_t response_length;
static int response_status;
static bool response_complete;
static char request_body[2048];
static char authorization[256];
static char last_url[512];
static bool has_authorization;
static int init_count;

static void response(const char *body, int status)
{
    response_body = body;
    response_size = body ? strlen(body) : 0;
    response_length = (int64_t)response_size;
    response_pos = 0;
    response_status = status;
    response_complete = true;
    request_body[0] = '\0';
    authorization[0] = '\0';
    has_authorization = false;
}

esp_err_t esp_crt_bundle_attach(void *p) { (void)p; return ESP_OK; }

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config->disable_auto_redirect && config->crt_bundle_attach && config->timeout_ms > 0);
    assert(config->keep_alive_enable);
    init_count++;
    snprintf(last_url, sizeof(last_url), "%s", config->url);
    return &client;
}
esp_err_t esp_http_client_set_url(esp_http_client_handle_t c, const char *url)
{
    assert(c == &client && url);
    snprintf(last_url, sizeof(last_url), "%s", url);
    return ESP_OK;
}
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t c, int timeout_ms)
{
    (void)c;
    assert(timeout_ms > 0);
    return ESP_OK;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    assert(c == &client && value);
    if (!strcmp(key, "Authorization")) {
        snprintf(authorization, sizeof(authorization), "%s", value);
        has_authorization = true;
    }
    return ESP_OK;
}
esp_err_t esp_http_client_delete_header(esp_http_client_handle_t c, const char *key)
{
    assert(c == &client && key);
    if (!strcmp(key, "Authorization")) has_authorization = false;
    return ESP_OK;
}
esp_err_t esp_http_client_open(esp_http_client_handle_t c, int length)
{
    (void)c; (void)length;
    return ESP_OK;
}
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c) { (void)c; return response_length; }
int esp_http_client_get_status_code(esp_http_client_handle_t c) { (void)c; return response_status; }
int esp_http_client_read(esp_http_client_handle_t c, char *out, int size)
{
    (void)c;
    size_t remaining = response_size - response_pos;
    if (!remaining) return 0;
    if (remaining > (size_t)size) remaining = size;
    memcpy(out, response_body + response_pos, remaining);
    response_pos += remaining;
    return (int)remaining;
}
int esp_http_client_write(esp_http_client_handle_t c, const char *data, int size)
{
    (void)c;
    assert(size > 0 && (size_t)size < sizeof(request_body));
    memcpy(request_body, data, size);
    request_body[size] = '\0';
    return size;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    (void)c;
    return response_complete && response_pos == response_size;
}
esp_err_t esp_http_client_close(esp_http_client_handle_t c) { (void)c; return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c) { (void)c; return ESP_OK; }
esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, int method) { (void)c; assert(method == HTTP_METHOD_POST || method == HTTP_METHOD_GET); return ESP_OK; }
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *data, int size)
{
    (void)c;
    memcpy(request_body, data, (size_t)size);
    request_body[size] = '\0';
    return ESP_OK;
}
esp_err_t esp_http_client_perform(esp_http_client_handle_t c) { (void)c; return ESP_OK; }

static app_config_t config(void)
{
    app_config_t cfg = {0};
    cfg.schema_version = APP_CONFIG_SCHEMA;
    snprintf(cfg.api_base_url, sizeof(cfg.api_base_url), "http://backend:8088");
    snprintf(cfg.device_id, sizeof(cfg.device_id), "db-test");
    snprintf(cfg.device_token, sizeof(cfg.device_token), "dbt-token");
    return cfg;
}

static void test_get_and_auth(void)
{
    app_config_t cfg = config();
    response("{\"item_id\":3,\"title\":\"Hello\"}", 200);
    content_item_t item = {0};
    net_result_t result = content_api_next(&cfg, &item);
    assert(result.error == ESP_OK && item.id == 3 && !strcmp(item.title, "Hello"));
    assert(has_authorization && !strcmp(authorization, "Bearer dbt-token"));
    assert(strstr(last_url, "/v1/device/next") != NULL);

    response("", 204);
    item = (content_item_t){0};
    result = content_api_next(&cfg, &item);
    assert(result.error == ESP_OK && result.http_status == 204 && item.id == 0);
    assert(content_api_classify(&result) == CONTENT_NEXT_NO_CONTENT);
}

static void test_register(void)
{
    app_config_t cfg = config();
    cfg.device_token[0] = '\0';
    cfg.device_id[0] = '\0';
    response("{\"device_id\":\"db-new\",\"device_token\":\"dbt-new\",\"pairing_code\":\"123456\",\"pairing_expires_at\":\"2026-12-08T12:00:00Z\"}", 200);
    link_register_resp_t reg;
    net_result_t result = link_api_register(&cfg, "esp32s3-001122334455", "dibao-esp32s3", "v1", &reg);
    assert(result.error == ESP_OK && !strcmp(reg.device_id, "db-new") && !strcmp(reg.device_token, "dbt-new"));
    assert(!strcmp(reg.pairing_code, "123456"));
    assert(strstr(last_url, "/v1/device/register") != NULL);
    assert(strstr(request_body, "hardware_id") != NULL);
    assert(!has_authorization);
}

static void test_pairing_and_me(void)
{
    app_config_t cfg = config();
    response("{\"status\":\"pending\",\"pairing_code\":\"654321\"}", 200);
    link_pairing_resp_t pairing;
    assert(link_api_pairing(&cfg, &pairing).error == ESP_OK);
    assert(!strcmp(pairing.status, "pending") && !strcmp(pairing.pairing_code, "654321"));

    response("{\"bound\":true,\"name\":\"书桌屏\",\"user_display_name\":\"张三\",\"nfc_url\":\"http://x/n/abc\"}", 200);
    link_me_resp_t me;
    assert(link_api_me(&cfg, &me).error == ESP_OK);
    assert(me.bound && !strcmp(me.device_name, "书桌屏") && !strcmp(me.user_name, "张三"));
}

static void test_stocks(void)
{
    app_config_t cfg = config();
    response("{\"refresh_seconds\":45,\"watch_count\":1,"
             "\"stocks\":[{\"code\":\"sh000001\",\"name\":\"上证指数\",\"alias\":\"大盘\",\"change_pct\":-0.82}]}", 200);
    stock_snapshot_t snapshot = {0};
    net_result_t result = market_api_stocks(&cfg, &snapshot);
    assert(result.error == ESP_OK);
    assert(strstr(last_url, "/v1/device/stocks") != NULL);
    assert(has_authorization && !strcmp(authorization, "Bearer dbt-token"));
    assert(snapshot.count == 1 && snapshot.watch_count == 1 && snapshot.refresh_seconds == 45);
    assert(snapshot.quotes[0].change_bp == -82);
    assert(!strcmp(snapshot.quotes[0].code, "sh000001"));
    assert(!strcmp(snapshot.quotes[0].alias, "大盘"));
}

static void test_reaction(void)
{
    app_config_t cfg = config();
    response("{}", 200);
    assert(content_api_reaction(&cfg, 9, "dislike").error == ESP_OK);
    assert(strstr(last_url, "/v1/device/reaction") != NULL);
    assert(strstr(request_body, "\"item_id\":9") != NULL);
    assert(strstr(request_body, "\"value\":\"dislike\"") != NULL);
    assert(has_authorization);
}

static void test_device_config(void)
{
    app_config_t cfg = config();
    /* 整包拉取：响应原文透传给 device_config 解析，API 层不解释字段 */
    const char *body = "{\"version\":2,\"display\":{\"flip\":true,\"next_interval_sec\":45,"
        "\"night_off\":{\"enabled\":true,\"start\":\"23:00\",\"end\":\"07:00\"}},"
        "\"focus\":{\"enabled\":true,\"sit_minutes\":40,\"rest_minutes\":10,\"daily_goal\":8},"
        "\"market\":{\"enabled\":true,\"red_up\":true}}";
    response(body, 200);
    config_resp_t resp;
    net_result_t result = config_api_get(&cfg, &resp);
    assert(result.error == ESP_OK);
    assert(strstr(last_url, "/v1/device/config") != NULL);
    assert(has_authorization && !strcmp(authorization, "Bearer dbt-token"));
    assert(!strcmp(resp.body, body));

    /* 确认：回传已应用的版本号 */
    response("{}", 200);
    assert(config_api_ack(&cfg, 2).error == ESP_OK);
    assert(strstr(last_url, "/v1/device/config/ack") != NULL);
    assert(strstr(request_body, "\"version\":2") != NULL);
    assert(has_authorization);

    /* 版本 0（从未同步）不发确认 */
    assert(config_api_ack(&cfg, 0).error == ESP_ERR_INVALID_ARG);
}

static void test_presence_report_payload(void)
{
    app_config_t cfg = config();
    response("{}", 200);
    /* 常规心跳：只有一个 status 字段。 */
    focus_report_req_t req = {0};
    snprintf(req.status, sizeof(req.status), "present");
    net_result_t result = focus_api_report(&cfg, &req);
    assert(result.error == ESP_OK);
    assert(strstr(last_url, "/v1/device/presence") != NULL);
    assert(strstr(request_body, "\"status\":\"present\"") != NULL);
    assert(strstr(request_body, "enrolled") == NULL);
    assert(strstr(request_body, "enroll_nonce") == NULL);

    /* 配对回执心跳：附带回执字段。 */
    response("{}", 200);
    focus_report_req_t ack = {0};
    snprintf(ack.status, sizeof(ack.status), "absent");
    ack.enrolled = true;
    ack.pairing_cleared = true;
    snprintf(ack.fingerprint, sizeof(ack.fingerprint), "abcd1234");
    snprintf(ack.enroll_nonce, sizeof(ack.enroll_nonce), "nonce-1");
    snprintf(ack.enroll_result, sizeof(ack.enroll_result), "enrolled");
    result = focus_api_report(&cfg, &ack);
    assert(result.error == ESP_OK);
    assert(strstr(request_body, "\"irk_fingerprint\":\"abcd1234\"") != NULL);
    assert(strstr(request_body, "\"enroll_result\":\"enrolled\"") != NULL);
    assert(strstr(request_body, "\"pairing_cleared\":true") != NULL);
}

static void test_presence_config_payload(void)
{
    app_config_t cfg = config();
    /* 配置端点只承载配对命令：策略参数由设备配置整包（device_config）下发 */
    response("{\"enroll_requested\":true,\"enroll_nonce\":\"nonce-2\","
             "\"enroll_expires_at\":\"2026-12-24T10:00:00Z\",\"clear_pairing\":false,"
             "\"server_time\":\"2026-12-24T09:00:00Z\"}", 200);
    focus_config_resp_t out;
    assert(focus_api_config(&cfg, &out).error == ESP_OK);
    assert(strstr(last_url, "/v1/device/presence") != NULL);
    assert(out.enroll_requested && !strcmp(out.enroll_nonce, "nonce-2"));
    assert(!out.clear_pairing);
    assert(!strcmp(out.server_time, "2026-12-24T09:00:00Z"));
}

static void test_errors(void)
{
    app_config_t cfg = config();
    response("{\"error\":\"device_unbound\"}", 403);
    net_result_t result = http_transport_get("http://backend:8088/v1/device/next", &cfg, 1024, 100, &(http_blob_t){0});
    assert(result.error == ESP_ERR_INVALID_RESPONSE && result.http_status == 403);
}

static void test_connection_reuse(void)
{
    /* 连接复用：同域连续请求共享一个客户端句柄，esp_http_client 只 init 一次 */
    app_config_t cfg = config();
    int before = init_count;
    response("{}", 200);
    assert(content_api_reaction(&cfg, 11, "neutral").error == ESP_OK);
    response("{\"status\":\"pending\",\"pairing_code\":\"112233\"}", 200);
    link_pairing_resp_t pairing;
    assert(link_api_pairing(&cfg, &pairing).error == ESP_OK);
    assert(init_count == before && init_count == 1);
}

static void test_token_cleared_without_config(void)
{
    /* 图片下载不带 config：复用句柄时必须清掉上一请求残留的 Authorization */
    app_config_t cfg = config();
    response("{}", 200);
    assert(content_api_reaction(&cfg, 12, "like").error == ESP_OK);
    assert(has_authorization);

    /* 尾部 NUL 仅为桩的 strlen 服务，不计入响应体长度 */
    static const uint8_t fake_jpeg[7] = {0xff, 0xd8, 'f', 'a', 'k', 'e', 0};
    response((const char *)fake_jpeg, 200);
    http_blob_t blob = {0};
    net_result_t result = http_transport_get("http://backend:8088/image/abc123.jpg", NULL, 65536, 100, &blob);
    assert(result.error == ESP_OK && blob.size == 6 && blob.data);
    assert(!has_authorization);
    free(blob.data);
}

int main(void)
{
    test_get_and_auth();
    test_register();
    test_pairing_and_me();
    test_stocks();
    test_reaction();
    test_device_config();
    test_presence_config_payload();
    test_presence_report_payload();
    test_errors();
    test_connection_reuse();
    test_token_cleared_without_config();
    puts("transport: PASS");
    return 0;
}
