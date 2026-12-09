#ifndef SYS_WIFI_H
#define SYS_WIFI_H
/* WiFi 适配器桥：轮询 wifi_manager 快照，变化时发布事件并更新 STATE_SYSTEM。 */
#ifdef __cplusplus
extern "C" {
#endif

void sys_wifi_init(void);
/* 250ms 周期：比对快照，变化才发布 */
void sys_wifi_tick(void);

#ifdef __cplusplus
}
#endif
#endif
