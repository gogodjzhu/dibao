#ifndef SIT_REMINDER_STORE_H
#define SIT_REMINDER_STORE_H
/*
 * 久坐提醒配置的 NVS 持久化。
 * 旧番茄会话队列随状态机一并废弃——本组件只存策略参数。
 */
#include "sit_reminder.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化 NVS 缓存；损坏时回退默认配置。 */
void sit_reminder_store_init(void);

void sit_reminder_store_get_config(sit_config_t *out);
void sit_reminder_store_set_config(const sit_config_t *config);
/* 恢复出厂设置 / 解绑清租户时清空配置。 */
void sit_reminder_store_reset(void);

#ifdef __cplusplus
}
#endif
#endif
