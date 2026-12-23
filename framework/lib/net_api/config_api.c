/* 配置域 API：整包拉取与回报。
 * 响应原文透传给 device_config 解析，本层不做字段解释；
 * GET 成功即整包（服务端 ensure 后必然有 version>=1）。 */
#include "net_api.h"
#include "api_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

net_result_t config_api_get(const app_config_t *config, config_resp_t *out)
{
    *out = (config_resp_t){0};
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!config_model_config_url(config, url, sizeof(url))) return result;

    http_blob_t body = {0};
    result = http_transport_get(url, config, CONFIG_BODY_MAX, 10000, &body);
    if (result.error != ESP_OK) {
        free(body.data);
        return result;
    }
    if (!body.data || body.size == 0 || body.size >= CONFIG_BODY_MAX
        || memchr(body.data, 0, body.size)) {
        free(body.data);
        return (net_result_t){.error = ESP_ERR_INVALID_RESPONSE, .http_status = result.http_status};
    }
    memcpy(out->body, body.data, body.size);
    out->body[body.size] = '\0';
    free(body.data);
    return result;
}

net_result_t config_api_ack(const app_config_t *config, uint32_t version)
{
    char url[CONFIG_URL_MAX];
    net_result_t result = {.error = ESP_ERR_INVALID_ARG};
    if (!version || !config_model_config_ack_url(config, url, sizeof(url))) return result;
    cJSON *root = cJSON_CreateObject();
    if (!root || !cJSON_AddNumberToObject(root, "version", version)) {
        cJSON_Delete(root);
        return (net_result_t){.error = ESP_ERR_NO_MEM};
    }
    return api_post_json(url, config, root, 256, 10000, NULL);
}
