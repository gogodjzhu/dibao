#ifndef POMODORO_STORE_H
#define POMODORO_STORE_H

#include "pomodoro.h"

#ifdef __cplusplus
extern "C" {
#endif

#define POMODORO_STORE_MAX 32

/* 初始化 NVS 缓存；损坏时回退默认配置并清空待上传会话。 */
void pomodoro_store_init(void);

void pomodoro_store_get_config(pomodoro_config_t *out);
void pomodoro_store_set_config(const pomodoro_config_t *config);

/* 追加一条已结束会话；队列满时丢弃最旧的一条。 */
void pomodoro_store_add_session(const pomodoro_session_t *session);
/* 读取待上传会话但不删除，返回实际条数。 */
uint8_t pomodoro_store_peek(pomodoro_session_t *out, uint8_t max);
/* 网络上报成功后确认前 count 条。 */
void pomodoro_store_ack(uint8_t count);
uint8_t pomodoro_store_pending(void);
/* 恢复出厂设置时清空配置与会话。 */
void pomodoro_store_reset(void);

#ifdef __cplusplus
}
#endif
#endif
