#ifndef CONFIG_SERVICE_H
#define CONFIG_SERVICE_H
/* 配置服务：统一读配置 + 代际变化事件，替代各处每圈比对 generation。 */
#include "config_model.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void config_service_init(void);
/* 500ms 轮询：代际变化时广播 EVT_CONFIG_CHANGED */
void config_service_tick(void);
/* 全量配置拷贝（内部经 app_config 的锁） */
void config_service_get(app_config_t *out);
/* HTTPS 证书校验需要可信时间：未校时前不发起 HTTPS 请求 */
bool config_service_https_ready(void);

#ifdef __cplusplus
}
#endif
#endif
