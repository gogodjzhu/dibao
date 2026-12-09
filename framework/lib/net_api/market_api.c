/* 行情域 API：独立于 next 的关注列表行情。 */
#include "net_api.h"

#include <stdlib.h>
#include <string.h>

net_result_t market_api_stocks(const app_config_t *config, stock_snapshot_t *out)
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
