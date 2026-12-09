/* JSON 与时间格式化小工具：由四个域 API 实现共享。 */
#include "api_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void api_copy_string(char *dst, size_t size, const cJSON *root, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(item) && item->valuestring) snprintf(dst, size, "%s", item->valuestring);
}

int api_json_int(const cJSON *object, const char *key, int fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsNumber(item) ? item->valueint : fallback;
}

bool api_json_true(const cJSON *object, const char *key, bool fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsBool(item)) return cJSON_IsTrue(item);
    return fallback;
}

net_result_t api_post_json(const char *url, const app_config_t *config, cJSON *root, size_t limit,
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

void api_format_epoch_ms(int64_t ms, char *out, size_t size)
{
    if (!out || size == 0) return;
    out[0] = '\0';
    if (ms <= 0) return;
    time_t seconds = (time_t)(ms / 1000);
    struct tm tm;
    if (!gmtime_r(&seconds, &tm)) return;
    strftime(out, size, "%Y-%m-%dT%H:%M:%SZ", &tm);
}
