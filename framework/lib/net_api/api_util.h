#ifndef API_UTIL_H
#define API_UTIL_H
/* 设备 API 共享的 JSON 小工具（仅 net_api 内部使用）。 */
#include "config_model.h"
#include "http_transport.h"
#include "cJSON.h"

#include <stddef.h>
#include <stdint.h>

void api_copy_string(char *dst, size_t size, const cJSON *root, const char *key);
int  api_json_int(const cJSON *object, const char *key, int fallback);
bool api_json_true(const cJSON *object, const char *key, bool fallback);
/* 打包 JSON 并 POST，成功时 body 归调用方所有 */
net_result_t api_post_json(const char *url, const app_config_t *config, cJSON *root,
                           size_t limit, int timeout_ms, char **body);
void api_format_epoch_ms(int64_t ms, char *out, size_t size);
#endif
