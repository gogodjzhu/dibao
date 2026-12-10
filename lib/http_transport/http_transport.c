/* HTTP 传输实现：esp_http_client 句柄跨请求复用（连接级 keep-alive）。
 *
 * 设备 API 与图片 capability URL 同域（后端 absoluteURL 基于同一 host），
 * 单句柄即可覆盖全部端点。复用规则：
 *   - host/port 变化时 esp_http_client_set_url 自行断开旧连接重连；
 *   - 响应完整收下（2xx 且 body 读尽）才保留连接，其余主动断开，
 *     避免半读状态污染下一次请求；
 *   - 每次请求显式重设 method 与超时，并按本次配置增删 Authorization
 *     头——图片下载不带令牌，必须清掉上一请求残留的头。
 * 复用句柄归网络任务（net_pool / network_worker）独占，无并发、无锁；
 * 配网页与控制台的 testurl 探测走 http_transport_probe 的一次性句柄。 */
#include "http_transport.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static esp_http_client_handle_t s_client;

/* 探测任务体：一次性句柄只取 HTTP 状态码，不读 body。
 * 在独立大栈任务里执行（见 http_transport_probe 的栈深说明）。 */
static void probe_task(void *arg)
{
    typedef struct {
        const char *url;
        int timeout_ms;
        net_result_t result;
        SemaphoreHandle_t done;
    } probe_ctx_t;
    probe_ctx_t *ctx = arg;
    net_result_t result = {.error = ESP_FAIL};
    esp_http_client_config_t config = {
        .url = ctx->url,
        .timeout_ms = ctx->timeout_ms,
        .buffer_size = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        result.error = ESP_ERR_NO_MEM;
    } else {
        esp_err_t err = esp_http_client_open(client, 0);
        if (err == ESP_OK) {
            int64_t length = esp_http_client_fetch_headers(client);
            result.error = length < 0 ? ESP_FAIL : ESP_OK;
        } else {
            result.error = err;
        }
        result.http_status = esp_http_client_get_status_code(client);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
    }
    ctx->result = result;
    xSemaphoreGive(ctx->done);
    vTaskDelete(NULL);
}

/* 取得指向 url 的客户端：已有句柄时只更新地址与超时，否则新建。
 * esp_http_client_set_url 在 host/port 变化时内部自会断开旧连接，
 * 同域切换路径对连接无影响。 */
static esp_http_client_handle_t acquire(const char *url, int timeout_ms)
{
    if (s_client) {
        if (esp_http_client_set_url(s_client, url) != ESP_OK) return NULL;
        esp_http_client_set_timeout_ms(s_client, timeout_ms);
        return s_client;
    }
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = timeout_ms,
        .buffer_size = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
        /* 设备令牌不会经重定向发送给另一主机 */
        .disable_auto_redirect = true,
        /* TCP 保活探测：尽早暴露被对端/中间设备静默掐断的死连接 */
        .keep_alive_enable = true,
    };
    s_client = esp_http_client_init(&config);
    return s_client;
}

/* 删除头并容忍“不存在”：句柄首用时头列表为空属正常路径。 */
static esp_err_t drop_header(esp_http_client_handle_t client, const char *key)
{
    esp_err_t err = esp_http_client_delete_header(client, key);
    return err == ESP_ERR_NOT_FOUND ? ESP_OK : err;
}

static esp_err_t apply_headers(esp_http_client_handle_t client, const app_config_t *config, bool post)
{
    esp_err_t err;
    if (config && config->device_token[0]) {
        char auth[CONFIG_TOKEN_MAX + 16];
        int n = snprintf(auth, sizeof(auth), "Bearer %s", config->device_token);
        if (n < 0 || (size_t)n >= sizeof(auth)) return ESP_ERR_INVALID_ARG;
        err = esp_http_client_set_header(client, "Authorization", auth);
    } else {
        /* 无令牌请求（图片下载、健康探测、首次注册）不得携带残留头 */
        err = drop_header(client, "Authorization");
    }
    if (err != ESP_OK) return err;
    return post ? esp_http_client_set_header(client, "Content-Type", "application/json")
                : drop_header(client, "Content-Type");
}

/* 连接收尾：干净响应保留连接供下次复用（每次省 1~1.5s 的 TCP+TLS
 * 握手），其余断开重置。esp_http_client_close 只断连接不销毁句柄，
 * 下次请求会自动重建连接。 */
static void finish(esp_http_client_handle_t client, bool reusable)
{
    if (client && !reusable) esp_http_client_close(client);
}

static net_result_t read_response(esp_http_client_handle_t client, size_t limit, http_blob_t *out)
{
    net_result_t result = {.error = ESP_FAIL};
    int64_t length = esp_http_client_fetch_headers(client);
    result.http_status = esp_http_client_get_status_code(client);
    if (length < 0) { result.error = ESP_FAIL; return result; }
    if (result.http_status != 200) { result.error = ESP_ERR_INVALID_RESPONSE; return result; }
    if (length > (int64_t)limit) { result.error = ESP_ERR_INVALID_SIZE; return result; }
    size_t capacity = length > 0 ? (size_t)length : limit;
    uint8_t *buffer = malloc(capacity + 1);
    if (!buffer) { result.error = ESP_ERR_NO_MEM; return result; }
    size_t total = 0;
    while (total < capacity) {
        int n = esp_http_client_read(client, (char *)buffer + total, capacity - total);
        if (n < 0) { result.error = ESP_FAIL; free(buffer); return result; }
        if (!n) break;
        total += n;
    }
    if (!esp_http_client_is_complete_data_received(client)) {
        char extra;
        int n = esp_http_client_read(client, &extra, 1);
        if (n != 0 || !esp_http_client_is_complete_data_received(client)) {
            result.error = n > 0 ? ESP_ERR_INVALID_SIZE : ESP_ERR_INVALID_RESPONSE;
            free(buffer);
            return result;
        }
    }
    if (!total || (length > 0 && total != (size_t)length)) {
        result.error = ESP_ERR_INVALID_RESPONSE;
        free(buffer);
        return result;
    }
    buffer[total] = '\0';
    out->data = buffer;
    out->size = total;
    result.error = ESP_OK;
    return result;
}

net_result_t http_transport_get(const char *url, const app_config_t *config, size_t limit,
                                int timeout_ms, http_blob_t *out)
{
    *out = (http_blob_t){0};
    net_result_t result = {.error = ESP_FAIL};
    if (!config_model_http_url(url) || !limit) { result.error = ESP_ERR_INVALID_ARG; return result; }
    esp_http_client_handle_t client = acquire(url, timeout_ms);
    if (!client) { result.error = ESP_ERR_NO_MEM; return result; }
    result.error = apply_headers(client, config, false);
    if (result.error == ESP_OK) {
        /* 复用句柄会残留上一请求的 method，GET 也必须显式声明 */
        esp_http_client_set_method(client, HTTP_METHOD_GET);
        result.error = esp_http_client_open(client, 0);
    }
    if (result.error == ESP_OK) result = read_response(client, limit, out);
    else result.http_status = esp_http_client_get_status_code(client);
    /* 200 且 body 读尽（read_response 成功的充要条件）才保留连接 */
    finish(client, result.error == ESP_OK);
    return result;
}

net_result_t http_transport_post_blob(const char *url, const app_config_t *config, const char *json,
                                      size_t limit, int timeout_ms, http_blob_t *out)
{
    *out = (http_blob_t){0};
    net_result_t result = {.error = ESP_ERR_NO_MEM};
    if (!config_model_http_url(url) || !json || !limit) { result.error = ESP_ERR_INVALID_ARG; return result; }
    esp_http_client_handle_t client = acquire(url, timeout_ms);
    if (!client) return result;
    result.error = apply_headers(client, config, true);
    if (result.error == ESP_OK) {
        esp_http_client_set_method(client, HTTP_METHOD_POST);
        result.error = esp_http_client_open(client, strlen(json));
    }
    if (result.error == ESP_OK) {
        if (esp_http_client_write(client, json, strlen(json)) != (int)strlen(json)) result.error = ESP_FAIL;
    }
    if (result.error == ESP_OK) result = read_response(client, limit, out);
    else result.http_status = esp_http_client_get_status_code(client);
    finish(client, result.error == ESP_OK);
    return result;
}

net_result_t http_transport_post(const char *url, const app_config_t *config, const char *json)
{
    net_result_t result = {.error = ESP_ERR_NO_MEM};
    if (!config_model_http_url(url) || !json) { result.error = ESP_ERR_INVALID_ARG; return result; }
    esp_http_client_handle_t client = acquire(url, 8000);
    if (!client) return result;
    result.error = apply_headers(client, config, true);
    if (result.error == ESP_OK) {
        esp_http_client_set_method(client, HTTP_METHOD_POST);
        result.error = esp_http_client_set_post_field(client, json, strlen(json));
    }
    if (result.error == ESP_OK) result.error = esp_http_client_perform(client);
    result.http_status = esp_http_client_get_status_code(client);
    if (result.error == ESP_OK && (result.http_status < 200 || result.http_status >= 300)) {
        result.error = ESP_ERR_INVALID_RESPONSE;
    }
    finish(client, result.error == ESP_OK);
    return result;
}

net_result_t http_transport_probe(const char *url, int timeout_ms)
{
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_http_url(url)) return result;
    /* TLS 握手实测需要 ~64KB 栈（同 net_pool），而调用方（dev_console、
     * 配网 httpd）的任务栈远小于此，原地在调用方任务里握手会崩栈。
     * 探测期临时创建大栈任务，完成后即销毁，栈内存随任务归还。 */
    typedef struct {
        const char *url;
        int timeout_ms;
        net_result_t result;
        SemaphoreHandle_t done;
    } probe_ctx_t;
    probe_ctx_t ctx = {.url = url, .timeout_ms = timeout_ms, .done = xSemaphoreCreateBinary()};
    if (!ctx.done) { result.error = ESP_ERR_NO_MEM; return result; }
    TaskHandle_t task;
    if (xTaskCreate(probe_task, "http_probe", 16384, &ctx, 3, &task) != pdPASS) {
        vSemaphoreDelete(ctx.done);
        result.error = ESP_ERR_NO_MEM;
        return result;
    }
    xSemaphoreTake(ctx.done, portMAX_DELAY);
    vSemaphoreDelete(ctx.done);
    return ctx.result;
}
