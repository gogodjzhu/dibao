#ifndef BACKEND_CLIENT_H
#define BACKEND_CLIENT_H
#include "content_item.h"
#include "http_transport.h"
#include "stock_snapshot.h"
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BACKEND_NEXT_CONTENT,
    BACKEND_NEXT_NO_CONTENT,
    BACKEND_NEXT_FAILURE,
} backend_next_result_t;

#define BACKEND_NO_CONTENT_RETRY_MS 30000
#define BACKEND_PAIRING_POLL_MS 3000

typedef struct {
    char device_id[CONFIG_DEVICE_MAX];
    char device_token[CONFIG_TOKEN_MAX];
    char pairing_code[8];
    char pairing_expires[32];
} backend_register_t;

typedef struct {
    char status[16];
    char pairing_code[8];
    char device_name[64];
    char user_name[64];
    char expires[32];
} backend_pairing_t;

typedef struct {
    bool bound;
    char device_name[64];
    char user_name[64];
    char nfc_url[CONFIG_URL_MAX];
} backend_me_t;

net_result_t backend_client_register(const app_config_t *config, const char *hardware_id,
                                     const char *model, const char *firmware,
                                     backend_register_t *out);
net_result_t backend_client_me(const app_config_t *config, backend_me_t *out);
net_result_t backend_client_pairing(const app_config_t *config, backend_pairing_t *out);
net_result_t backend_client_pairing_refresh(const app_config_t *config, backend_pairing_t *out);
net_result_t backend_client_next(const app_config_t *config, content_item_t *out);
/* 独立拉取用户关注列表的行情，与 next 内容轮播解耦。 */
net_result_t backend_client_stocks(const app_config_t *config, stock_snapshot_t *out);
net_result_t backend_client_rate(const app_config_t *config, uint32_t item_id, int rating);

backend_next_result_t backend_client_classify_next(const net_result_t *result);
/* 测试后端连通性：只请求 /v1/health，不携带设备令牌。 */
net_result_t backend_client_health(const app_config_t *config);

#ifdef __cplusplus
}
#endif
#endif
