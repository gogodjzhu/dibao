#ifndef HTTP_TRANSPORT_H
#define HTTP_TRANSPORT_H
#include "config_model.h"
#include <esp_err.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint8_t *data; size_t size; } http_blob_t;
typedef struct { esp_err_t error; int http_status; } net_result_t;

/* 成功时数据归调用方所有，使用 free 释放；失败时返回空 buffer。
 * config 非空且含设备令牌时自动附加 Authorization: Bearer。
 * 三个请求入口共用网络任务的复用句柄（同域连接级 keep-alive）。 */
net_result_t http_transport_get(const char *url, const app_config_t *config, size_t limit,
                                int timeout_ms, http_blob_t *out);
net_result_t http_transport_post(const char *url, const app_config_t *config, const char *json);
/* 发送 JSON 并读取响应体，用于设备注册、配对查询等需要返回内容的 POST。 */
net_result_t http_transport_post_blob(const char *url, const app_config_t *config, const char *json,
                                      size_t limit, int timeout_ms, http_blob_t *out);
/* 一次性状态探测：独立短命连接，只取 HTTP 状态码不读 body。
 * 供配网页/控制台诊断任意 URL，不与网络任务的复用句柄竞争。 */
net_result_t http_transport_probe(const char *url, int timeout_ms);
#ifdef __cplusplus
}
#endif
#endif
