#ifndef SYSTEM_STATE_H
#define SYSTEM_STATE_H
/* STATE_SYSTEM 域快照：WiFi/时钟等系统级状态，由 sys 服务单写。 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SYSTEM_STATE_DOMAIN 0

typedef struct {
    bool online;
    uint8_t wifi_status;    /* wifi_status_t 数值 */
    uint8_t wifi_mode;      /* wifi_work_mode_t 数值 */
    char ssid[33];
    char ip[16];
    char ap_ssid[33];
} system_state_t;

#ifdef __cplusplus
}
#endif
#endif
