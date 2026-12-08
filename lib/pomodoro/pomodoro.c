#include "pomodoro.h"

#include <stdio.h>
#include <string.h>

static const pomodoro_config_t DEFAULT_CONFIG = {
    .enabled = true,
    .focus_minutes = 25,
    .break_minutes = 5,
    .away_timeout_sec = 60,
    .rssi_threshold = -85,
    .min_focus_minutes = 25,
    .report_sessions = true,
};

static uint16_t clamp_u16(uint16_t value, uint16_t min, uint16_t max)
{
    if (value < min) return min;
    if (value > max) return max;
    return value;
}

void pomodoro_config_defaults(pomodoro_config_t *config)
{
    if (config) *config = DEFAULT_CONFIG;
}

static void normalize_config(pomodoro_config_t *config)
{
    config->focus_minutes = clamp_u16(config->focus_minutes, 5, 180);
    config->break_minutes = clamp_u16(config->break_minutes, 1, 60);
    config->away_timeout_sec = clamp_u16(config->away_timeout_sec, 10, 600);
    config->min_focus_minutes = clamp_u16(config->min_focus_minutes, 1, config->focus_minutes);
    if (config->rssi_threshold < -100) config->rssi_threshold = -100;
    if (config->rssi_threshold > -30) config->rssi_threshold = -30;
}

static void reset_signal(pomodoro_t *p)
{
    p->signal_active = false;
    p->signal_start_mono_ms = 0;
    p->signal_start_epoch_ms = 0;
    p->last_signal_mono_ms = 0;
    p->last_signal_epoch_ms = 0;
}

static void enqueue(pomodoro_t *p, uint8_t kind, int64_t start_mono_ms,
                    int64_t end_mono_ms, int64_t end_epoch_ms)
{
    if (!p->time_valid) return;
    const int64_t duration_ms = end_mono_ms - start_mono_ms;
    if (duration_ms < 1000) return;
    if (end_epoch_ms < POMODORO_EPOCH_MIN_MS) return;

    pomodoro_session_t session = {0};
    session.kind = kind;
    session.ended_ms = end_epoch_ms;
    session.started_ms = end_epoch_ms - duration_ms;
    if (session.started_ms < POMODORO_EPOCH_MIN_MS) return;
    session.duration_sec = (uint32_t)(duration_ms / 1000);

    if (kind == POMODORO_KIND_WORK) {
        session.completed = session.duration_sec >= (uint32_t)p->config.min_focus_minutes * 60U;
        if (p->config.focus_minutes > 0) {
            session.pomodoros = (uint16_t)(session.duration_sec / ((uint32_t)p->config.focus_minutes * 60U));
        }
    } else {
        session.completed = session.duration_sec >= (uint32_t)p->config.break_minutes * 60U;
    }
    snprintf(session.session_id, sizeof(session.session_id), "%016llx-%08lx",
             (unsigned long long)p->boot_id, (unsigned long)p->sequence++);

    if (p->queue_count >= POMODORO_SESSION_QUEUE) {
        p->queue_head = (uint8_t)((p->queue_head + 1) % POMODORO_SESSION_QUEUE);
        p->queue_count--;
    }
    uint8_t index = (uint8_t)((p->queue_head + p->queue_count) % POMODORO_SESSION_QUEUE);
    p->queue[index] = session;
    p->queue_count++;
}

static void start_work(pomodoro_t *p, int64_t mono_ms, int64_t epoch_ms)
{
    p->state = POMODORO_STATE_WORK;
    p->work_start_mono_ms = mono_ms;
    p->work_start_epoch_ms = epoch_ms;
    p->state_since_epoch_ms = epoch_ms;
}

static void start_rest(pomodoro_t *p, int64_t mono_ms, int64_t epoch_ms)
{
    p->state = POMODORO_STATE_REST;
    p->rest_start_mono_ms = mono_ms;
    p->rest_start_epoch_ms = epoch_ms;
    p->state_since_epoch_ms = epoch_ms;
}

static void close_active(pomodoro_t *p, int64_t end_mono_ms, int64_t end_epoch_ms)
{
    if (p->state == POMODORO_STATE_WORK) {
        enqueue(p, POMODORO_KIND_WORK, p->work_start_mono_ms, end_mono_ms, end_epoch_ms);
    } else if (p->state == POMODORO_STATE_REST) {
        enqueue(p, POMODORO_KIND_REST, p->rest_start_mono_ms, end_mono_ms, end_epoch_ms);
    }
    p->state = POMODORO_STATE_ABSENT;
    p->state_since_epoch_ms = end_epoch_ms;
}

void pomodoro_init(pomodoro_t *p, const pomodoro_config_t *config, uint64_t boot_id,
                   int64_t mono_ms, int64_t epoch_ms)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    if (config) p->config = *config;
    else p->config = DEFAULT_CONFIG;
    normalize_config(&p->config);
    p->boot_id = boot_id;
    p->state = POMODORO_STATE_ABSENT;
    p->time_valid = epoch_ms >= POMODORO_EPOCH_MIN_MS;
    p->state_since_epoch_ms = p->time_valid ? epoch_ms : 0;
    (void)mono_ms;
}

void pomodoro_set_config(pomodoro_t *p, const pomodoro_config_t *config,
                         int64_t mono_ms, int64_t epoch_ms)
{
    if (!p || !config) return;
    bool was_enabled = p->config.enabled;
    p->config = *config;
    normalize_config(&p->config);
    if (was_enabled && !p->config.enabled) {
        /* 关闭功能时把进行中的会话按当前时间收尾，避免统计悬空。 */
        if (epoch_ms >= POMODORO_EPOCH_MIN_MS) {
            p->time_valid = true;
            close_active(p, mono_ms, epoch_ms);
        } else {
            p->state = POMODORO_STATE_ABSENT;
        }
        reset_signal(p);
    }
}

void pomodoro_update(pomodoro_t *p, bool seen, int8_t rssi,
                     int64_t mono_ms, int64_t epoch_ms)
{
    if (!p) return;

    if (epoch_ms < POMODORO_EPOCH_MIN_MS) {
        /* 未校时：状态可见，但不生成任何会话。 */
        p->time_valid = false;
        p->state = POMODORO_STATE_ABSENT;
        p->state_since_epoch_ms = 0;
        reset_signal(p);
        return;
    }
    p->time_valid = true;

    if (!p->config.enabled) {
        close_active(p, mono_ms, epoch_ms);
        reset_signal(p);
        return;
    }

    if (seen && rssi >= p->config.rssi_threshold) {
        if (p->last_signal_mono_ms == 0
            || mono_ms - p->last_signal_mono_ms > POMODORO_PRESENCE_GAP_MS) {
            p->signal_start_mono_ms = mono_ms;
            p->signal_start_epoch_ms = epoch_ms;
        }
        p->signal_active = true;
        p->last_signal_mono_ms = mono_ms;
        p->last_signal_epoch_ms = epoch_ms;
        p->rssi = rssi;
    } else {
        p->signal_active = false;
    }

    const bool has_signal = p->last_signal_mono_ms > 0;
    const int64_t gap_ms = has_signal ? mono_ms - p->last_signal_mono_ms : 0;
    const bool continuous = has_signal && gap_ms <= POMODORO_PRESENCE_GAP_MS;
    const bool away = has_signal
        && gap_ms > (int64_t)p->config.away_timeout_sec * 1000;
    const bool debounced = continuous
        && mono_ms - p->signal_start_mono_ms >= POMODORO_PRESENCE_DEBOUNCE_MS;

    switch (p->state) {
    case POMODORO_STATE_WORK:
        if (away) {
            /* 工作结束在最后一次信号，离场等待期计入休息。 */
            enqueue(p, POMODORO_KIND_WORK, p->work_start_mono_ms,
                    p->last_signal_mono_ms, p->last_signal_epoch_ms);
            start_rest(p, p->last_signal_mono_ms, p->last_signal_epoch_ms);
        }
        break;

    case POMODORO_STATE_REST:
        if (debounced) {
            /* 休息结束在手机重新出现的第一刻，随后进入工作。 */
            enqueue(p, POMODORO_KIND_REST, p->rest_start_mono_ms,
                    p->signal_start_mono_ms, p->signal_start_epoch_ms);
            start_work(p, p->signal_start_mono_ms, p->signal_start_epoch_ms);
        }
        break;

    case POMODORO_STATE_ABSENT:
    default:
        if (debounced) {
            start_work(p, p->signal_start_mono_ms, p->signal_start_epoch_ms);
        }
        break;
    }
}

void pomodoro_snapshot(const pomodoro_t *p, int64_t mono_ms, pomodoro_snapshot_t *out)
{
    if (!p || !out) return;
    memset(out, 0, sizeof(*out));
    out->state = p->state;
    out->present = p->last_signal_mono_ms > 0
                   && mono_ms - p->last_signal_mono_ms <= POMODORO_PRESENCE_GAP_MS;
    out->since_ms = p->state_since_epoch_ms;
    out->rssi = p->rssi;
    out->pending_sessions = p->queue_count;
    if (p->state == POMODORO_STATE_WORK) {
        out->elapsed_ms = mono_ms - p->work_start_mono_ms;
    } else if (p->state == POMODORO_STATE_REST) {
        out->elapsed_ms = mono_ms - p->rest_start_mono_ms;
    }
    if (out->elapsed_ms < 0) out->elapsed_ms = 0;
}

bool pomodoro_take_session(pomodoro_t *p, pomodoro_session_t *out)
{
    if (!p || !out || p->queue_count == 0) return false;
    *out = p->queue[p->queue_head];
    p->queue_head = (uint8_t)((p->queue_head + 1) % POMODORO_SESSION_QUEUE);
    p->queue_count--;
    return true;
}
