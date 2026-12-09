#ifndef POMODORO_H
#define POMODORO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 2020-01-01 之前的时间视为未校时；会话不落库，避免写入 1970 年。 */
#define POMODORO_EPOCH_MIN_MS 1577836800000LL
/* 两次广播间隔超过 5 秒才认为“断了”，实验实测最大间隔约 1.65 秒。 */
#define POMODORO_PRESENCE_GAP_MS 5000
/* 首次进入工作状态需要连续在场 3 秒，避免路过时误触发。 */
#define POMODORO_PRESENCE_DEBOUNCE_MS 3000
#define POMODORO_SESSION_QUEUE 4

typedef struct {
    bool     enabled;
    uint16_t focus_minutes;
    uint16_t break_minutes;
    uint16_t away_timeout_sec;
    int8_t   rssi_threshold;
    uint16_t min_focus_minutes;
    bool     report_sessions;
} pomodoro_config_t;

typedef enum {
    POMODORO_STATE_ABSENT = 0,
    POMODORO_STATE_WORK = 1,
    POMODORO_STATE_REST = 2,
} pomodoro_state_t;

typedef enum {
    POMODORO_KIND_WORK = 0,
    POMODORO_KIND_REST = 1,
} pomodoro_kind_t;

typedef struct {
    char     session_id[32];
    uint8_t  kind;          /* pomodoro_kind_t */
    int64_t  started_ms;    /* epoch 毫秒 */
    int64_t  ended_ms;      /* epoch 毫秒 */
    uint32_t duration_sec;
    uint16_t pomodoros;
    bool     completed;
} pomodoro_session_t;

typedef struct {
    pomodoro_state_t state;
    bool     present;          /* 最近 5 秒内有过信号 */
    int64_t  since_ms;         /* 当前状态开始时间（epoch 毫秒） */
    int64_t  elapsed_ms;       /* 当前工作/休息已持续时长（单调时钟） */
    int8_t   rssi;
    uint8_t  pending_sessions;
} pomodoro_snapshot_t;

typedef struct {
    pomodoro_config_t config;
    pomodoro_state_t  state;
    bool     signal_active;
    bool     time_valid;
    int64_t  signal_start_mono_ms;
    int64_t  signal_start_epoch_ms;
    int64_t  last_signal_mono_ms;
    int64_t  last_signal_epoch_ms;
    int64_t  work_start_mono_ms;
    int64_t  work_start_epoch_ms;
    int64_t  rest_start_mono_ms;
    int64_t  rest_start_epoch_ms;
    int64_t  state_since_epoch_ms;
    int8_t   rssi;
    uint64_t boot_id;
    uint32_t sequence;
    pomodoro_session_t queue[POMODORO_SESSION_QUEUE];
    uint8_t  queue_head;
    uint8_t  queue_count;
} pomodoro_t;

void pomodoro_config_defaults(pomodoro_config_t *config);
void pomodoro_set_config(pomodoro_t *p, const pomodoro_config_t *config, int64_t mono_ms, int64_t epoch_ms);

/* boot_id 由应用在启动时生成，用于拼接幂等的 session_id。 */
void pomodoro_init(pomodoro_t *p, const pomodoro_config_t *config, uint64_t boot_id,
                   int64_t mono_ms, int64_t epoch_ms);

/* seen 表示本次 tick 是否收到新的手机广播；rssi 为该次广播强度。
 * 时间无效时会话不会生成，等校时完成后自动重新开始。 */
void pomodoro_update(pomodoro_t *p, bool seen, int8_t rssi, int64_t mono_ms, int64_t epoch_ms);

void pomodoro_snapshot(const pomodoro_t *p, int64_t mono_ms, pomodoro_snapshot_t *out);

/* 取出一条已结束会话；返回 false 表示队列为空。 */
bool pomodoro_take_session(pomodoro_t *p, pomodoro_session_t *out);

#ifdef __cplusplus
}
#endif
#endif
