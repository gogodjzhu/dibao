/* 内容域 API：next、图片下载、评分。 */
#include "net_api.h"
#include "api_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

net_result_t content_api_next(const app_config_t *config, content_item_t *out)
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

net_result_t content_api_image(const app_config_t *config, const char *url, content_image_resp_t *out)
{
    (void)config;
    *out = (content_image_resp_t){0};
    http_blob_t blob = {0};
    /* 图片不携带设备令牌，避免把凭证发给图片主机；
     * PSRAM 已启用，放宽上限避免 320x240 JPEG 被 32KB 截断。 */
    net_result_t result = http_transport_get(url, NULL, 65536, 15000, &blob);
    if (result.error == ESP_OK) {
        out->data = blob.data;
        out->size = (uint32_t)blob.size;
    } else {
        free(blob.data);
    }
    return result;
}

net_result_t content_api_rate(const app_config_t *config, uint32_t item_id, int rating)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (rating < 1 || rating > 5 || !item_id
        || !config_model_rating_url(config, item_id, url, sizeof(url))) return result;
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

content_next_kind_t content_api_classify(const net_result_t *result)
{
    if (result->http_status == 204) return CONTENT_NEXT_NO_CONTENT;
    return result->error == ESP_OK ? CONTENT_NEXT_CONTENT : CONTENT_NEXT_FAILURE;
}
