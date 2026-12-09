#ifndef LINK_SVC_H
#define LINK_SVC_H
/*
 * 链接服务：注册 → 配对 → 绑定 → 401/403 善后的唯一状态机。
 * 只经事件与快照和外界交互，不 include 其他领域服务与平台适配器。
 */
#include "config_model.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_STATE_DOMAIN 1
/* 配对轮询节奏（毫秒）：与后端配对码有效期匹配 */
#define LINK_PAIRING_POLL_MS 3000

typedef enum {
    LINK_OFFLINE = 0,
    LINK_SETUP,
    LINK_REGISTERING,
    LINK_PAIRING,
    LINK_BOUND,
    LINK_ERROR,
} link_state_t;

/* 字段与旧 app_pairing_snapshot_t 完全一致：配网页面 JSON 契约不变 */
typedef struct {
    link_state_t state;
    char device_id[CONFIG_DEVICE_MAX];
    char hardware_id[CONFIG_DEVICE_MAX];
    char pairing_code[8];
    char pairing_expires[32];
    char user_name[64];
    char device_name[64];
    char server_url[CONFIG_URL_MAX];
    char message[96];
} link_snapshot_t;

void link_svc_init(const char *hardware_id);

#ifdef __cplusplus
}
#endif
#endif
