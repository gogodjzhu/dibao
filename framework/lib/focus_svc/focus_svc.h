#ifndef FOCUS_SVC_H
#define FOCUS_SVC_H
/*
 * 在场专注服务：BLE 在场信号 → 久坐状态机 → 心跳上报 + 久坐提醒横幅。
 * 心跳只有一个 status 字段，服务端按心跳时刻切段统计；设备端
 * 不记录任何“为上报而存”的状态。BLE 驱动与存储经注入接口提供，
 * 核心逻辑可主机测试。
 */
#include "sit_reminder.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FOCUS_STATE_DOMAIN 4
#define FOCUS_ENROLL_WINDOW_MS 120000
/* 常规心跳周期：服务端状态段的推进粒度。 */
#define FOCUS_HEARTBEAT_MS 60000
/* 启动后首条心跳的兜底延迟：等待扫描与在场判定稳定，
 * 防止“还没扫到手机”被误报成 absent 碎段。 */
#define FOCUS_HEARTBEAT_BOOT_DELAY_MS 60000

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

/* 注入接口：目标侧由组合根绑定 ble_presence + sit_reminder_store，测试侧给假实现 */
typedef struct {
    bool (*ble_ready)(void);                          /* 初始化并返回可用性 */
    void (*ble_scan)(bool enabled);
    bool (*ble_enroll)(uint32_t timeout_ms);
    void (*ble_clear)(void);
    void (*ble_snapshot)(focus_ble_t *out);
    void (*store_init)(void);
    void (*store_get_config)(sit_config_t *out);
    void (*store_set_config)(const sit_config_t *config);
    void (*store_reset)(void);
    bool (*epoch_ms)(int64_t *out);                   /* epoch 毫秒，未校时返回 false */
    uint64_t (*boot_id)(void);
} focus_env_t;

/* STATE_FOCUS 域快照：UI 角标/提醒横幅与门户状态页共用 */
typedef struct {
    bool enabled;
    bool initialized;          /* BLE 驱动是否已就绪；未就绪时门户置灰配对按钮 */
    bool enrolled;
    bool scanning;
    bool advertising;
    bool present;              /* 在场判定（含 3 秒防抖） */
    bool reminding;            /* 久坐提醒中：横幅持续显示直到人走开 */
    int8_t rssi;
    uint32_t resolved_count;
    uint32_t enroll_remaining_ms;
    char fingerprint[16];
    char device_name[24];
    char badge[24];            /* 角标文案；空串隐藏 */
    bool badge_active;         /* 在场态为绿色 */
} focus_snapshot_t;

void focus_svc_bind(const focus_env_t *env);
void focus_svc_init(void);

#ifdef __cplusplus
}
#endif
#endif
