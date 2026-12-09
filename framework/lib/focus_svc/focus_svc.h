#ifndef FOCUS_SVC_H
#define FOCUS_SVC_H
/*
 * 番茄专注服务：BLE 在场信号 → 工作/休息状态机 → 幂等上报。
 * BLE 驱动与会话存储全部经注入接口提供，核心逻辑可主机测试。
 */
#include "pomodoro.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FOCUS_STATE_DOMAIN 4
#define FOCUS_ENROLL_WINDOW_MS 120000

/* BLE 驱动中性快照：与 ble_presence_snapshot_t 字段一致但不含驱动头文件 */
typedef struct {
    bool initialized;
    bool enrolled;
    bool advertising;
    bool scanning;
    bool present;
    int8_t rssi;
    int64_t last_seen_ms;      /* 单调毫秒 */
    uint32_t resolved_count;
    uint32_t enroll_remaining_ms;
    char fingerprint[16];
    char device_name[24];
} focus_ble_t;

/* 注入接口：目标侧由组合根绑定 ble_presence + pomodoro_store，测试侧给假实现 */
typedef struct {
    bool (*ble_ready)(void);                          /* 初始化并返回可用性 */
    void (*ble_scan)(bool enabled);
    bool (*ble_enroll)(uint32_t timeout_ms);
    void (*ble_clear)(void);
    void (*ble_snapshot)(focus_ble_t *out);
    void (*store_init)(void);
    void (*store_get_config)(pomodoro_config_t *out);
    void (*store_set_config)(const pomodoro_config_t *config);
    void (*store_add_session)(const pomodoro_session_t *session);
    uint8_t (*store_peek)(pomodoro_session_t *out, uint8_t max);
    void (*store_ack)(uint8_t count);
    uint8_t (*store_pending)(void);
    void (*store_reset)(void);
    bool (*epoch_ms)(int64_t *out);                   /* epoch 毫秒，未校时返回 false */
    uint64_t (*boot_id)(void);
} focus_env_t;

/* STATE_FOCUS 域快照：UI 角标与门户状态页共用 */
typedef struct {
    bool enabled;
    bool initialized;          /* BLE 驱动是否已就绪；未就绪时门户置灰配对按钮 */
    bool enrolled;
    bool scanning;
    bool advertising;
    bool present;
    int state;                 /* pomodoro_state_t 数值 */
    int8_t rssi;
    uint32_t resolved_count;
    uint32_t enroll_remaining_ms;
    uint8_t pending_sessions;
    char fingerprint[16];
    char device_name[24];
    char badge[24];            /* 角标文案；空串隐藏 */
    bool badge_active;         /* 工作态为绿色 */
} focus_snapshot_t;

void focus_svc_bind(const focus_env_t *env);
void focus_svc_init(void);

#ifdef __cplusplus
}
#endif
#endif
