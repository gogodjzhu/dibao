#ifndef SIT_REMINDER_H
#define SIT_REMINDER_H
/*
 * 久坐提醒状态机：BLE 在场信号 → 在场判定 → 连续在场累计 → 久坐提醒。
 * 只维护本地功能所需的最小状态（在场判定 + 累计起点 + 提醒标志），
 * 不生成会话、不记录历史段——服务端由心跳时刻自行切段统计。
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 两次广播解析间隔超过该值视为“信号断开”（iOS 实测最大间隔约 1.65 秒）。 */
#define SIT_PRESENCE_GAP_MS 5000
/* 首次进入在场需要连续有信号 3 秒，避免路过时误触发。 */
#define SIT_PRESENCE_DEBOUNCE_MS 3000

typedef struct {
    bool     enabled;
    uint16_t sit_minutes;       /* 久坐提醒阈值：连续在场超过该分钟数提醒 */
    uint16_t away_timeout_sec;   /* 离开判定：信号断开后超过该秒数判不在场 */
    int8_t   rssi_threshold;
} sit_config_t;

typedef struct {
    /* 配置（归一化后） */
    sit_config_t config;
    /* 在场判定：信号串累计与离开超时驱动 */
    bool     present;
    bool     reminding;          /* 久坐提醒中；持续到人走开 */
    int8_t   rssi;
    int64_t  signal_start_ms;    /* 当前信号串起点（单调毫秒） */
    int64_t  last_signal_ms;     /* 最近一次解析到广播的时刻 */
    int64_t  present_since_ms;   /* 本轮在场起点（信号串起点，含防抖期） */
} sit_reminder_t;

typedef struct {
    bool     present;
    bool     reminding;
    int8_t   rssi;
    int64_t  elapsed_ms;         /* 本轮连续在场时长 */
    int64_t  present_since_ms;
} sit_snapshot_t;

void sit_reminder_config_defaults(sit_config_t *config);

void sit_reminder_init(sit_reminder_t *p, const sit_config_t *config, int64_t mono_ms);

/* 配置更新：enabled 关闭时清空本地判定；参数调整不打断进行中的在场段。 */
void sit_reminder_set_config(sit_reminder_t *p, const sit_config_t *config, int64_t mono_ms);

/* seen 表示本次 tick 是否解析到新的手机广播；rssi 为该次广播强度。
 * 时间只用单调毫秒——本组件与服务端零时钟耦合。
 * 约定 mono_ms 从非零起：内部以 0 作“尚无信号”哨兵。 */
void sit_reminder_update(sit_reminder_t *p, bool seen, int8_t rssi, int64_t mono_ms);

void sit_reminder_snapshot(const sit_reminder_t *p, int64_t mono_ms, sit_snapshot_t *out);

#ifdef __cplusplus
}
#endif
#endif
