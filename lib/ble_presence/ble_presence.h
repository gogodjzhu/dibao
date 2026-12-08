#ifndef BLE_PRESENCE_H
#define BLE_PRESENCE_H

#include <esp_err.h>
#include <stdbool.h>
#include <stdint.h>

#include "irk.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     initialized;
    bool     enrolled;      /* 已保存 IRK，可以进行 RPA 解析 */
    bool     advertising;   /* 配对窗口正在广播 */
    bool     scanning;      /* 被动扫描已启动 */
    bool     present;       /* 最近 5 秒内解析到手机 */
    int8_t   rssi;          /* 最近一次命中的 RSSI */
    int64_t  last_seen_ms;  /* esp_timer 单调毫秒 */
    uint32_t resolved_count;
    uint32_t generation;    /* IRK 变化序号，供控制器刷新状态 */
    uint32_t enroll_remaining_ms;
    char     fingerprint[BLE_IRK_FINGERPRINT_LEN];
    char     device_name[24];
} ble_presence_snapshot_t;

/* 初始化 NimBLE。必须在 NVS 初始化之后调用。 */
esp_err_t ble_presence_init(void);

/* 打开配对窗口：伪装心率外设等待 iPhone 配对并下发 IRK。
 * 窗口结束后自动停止广播并恢复扫描。 */
esp_err_t ble_presence_start_enroll(uint32_t timeout_ms);
void ble_presence_stop_enroll(void);

/* 清除本地 IRK 与 NimBLE 绑定记录，回到未配对状态。 */
esp_err_t ble_presence_clear_irk(void);

/* 根据业务配置启停被动扫描；未配对时为空操作。 */
void ble_presence_set_scanning(bool enabled);

void ble_presence_get_snapshot(ble_presence_snapshot_t *out);
uint32_t ble_presence_generation(void);

#ifdef __cplusplus
}
#endif
#endif
