/* 久坐提醒状态机实现：在场二态判定 + 连续在场累计 + 久坐提醒标志。
 * 取代旧番茄状态机——休息不再是计时状态，而是“人不在场”本身；
 * 提醒只在人还在屏幕前（在场）时才有意义。 */
#include "sit_reminder.h"

#include <string.h>

static const sit_config_t DEFAULT_CONFIG = {
    .enabled = true,
    .sit_minutes = 45,
    .away_timeout_sec = 60,
    .rssi_threshold = -85,
};

static uint16_t clamp_u16(uint16_t value, uint16_t min, uint16_t max)
{
    if (value < min) return min;
    if (value > max) return max;
    return value;
}

void sit_reminder_config_defaults(sit_config_t *config)
{
    if (config) *config = DEFAULT_CONFIG;
}

static void normalize_config(sit_config_t *config)
{
    config->sit_minutes = clamp_u16(config->sit_minutes, 5, 180);
    config->away_timeout_sec = clamp_u16(config->away_timeout_sec, 10, 600);
    if (config->rssi_threshold < -100) config->rssi_threshold = -100;
    if (config->rssi_threshold > -30) config->rssi_threshold = -30;
}

static void reset_state(sit_reminder_t *p)
{
    p->present = false;
    p->reminding = false;
    p->rssi = 0;
    p->signal_start_ms = 0;
    p->last_signal_ms = 0;
    p->present_since_ms = 0;
}

void sit_reminder_init(sit_reminder_t *p, const sit_config_t *config, int64_t mono_ms)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    if (config) p->config = *config;
    else p->config = DEFAULT_CONFIG;
    normalize_config(&p->config);
    (void)mono_ms;
}

void sit_reminder_set_config(sit_reminder_t *p, const sit_config_t *config, int64_t mono_ms)
{
    if (!p || !config) return;
    bool was_enabled = p->config.enabled;
    p->config = *config;
    normalize_config(&p->config);
    if (was_enabled && !p->config.enabled) {
        /* 关闭功能：清空判定与提醒，累计作废（无会话需要收尾）。 */
        reset_state(p);
    }
    (void)mono_ms;
}

void sit_reminder_update(sit_reminder_t *p, bool seen, int8_t rssi, int64_t mono_ms)
{
    if (!p) return;

    if (!p->config.enabled) {
        reset_state(p);
        return;
    }

    if (seen && rssi >= p->config.rssi_threshold) {
        if (p->last_signal_ms == 0
            || mono_ms - p->last_signal_ms > SIT_PRESENCE_GAP_MS) {
            /* 新信号串：串起点决定在场判定与累计起点。 */
            p->signal_start_ms = mono_ms;
        }
        p->last_signal_ms = mono_ms;
        p->rssi = rssi;
    }

    const bool has_signal = p->last_signal_ms > 0;
    const int64_t gap_ms = has_signal ? mono_ms - p->last_signal_ms : 0;
    const bool continuous = has_signal && gap_ms <= SIT_PRESENCE_GAP_MS;
    const bool debounced = continuous
        && mono_ms - p->signal_start_ms >= SIT_PRESENCE_DEBOUNCE_MS;

    if (!p->present && debounced) {
        p->present = true;
        /* 在场起点取信号串起点：3 秒防抖期计入在场，与旧实现口径一致。 */
        p->present_since_ms = p->signal_start_ms;
    } else if (p->present && (!has_signal || gap_ms > (int64_t)p->config.away_timeout_sec * 1000)) {
        /* 离开判定成立：撤提醒、结束本轮累计。 */
        p->present = false;
        p->reminding = false;
        p->present_since_ms = 0;
    }

    if (p->present && !p->reminding
        && p->present_since_ms > 0
        && mono_ms - p->present_since_ms >= (int64_t)p->config.sit_minutes * 60000) {
        /* 久坐提醒：横幅持续显示，直到人走开（离开判定）才撤销。 */
        p->reminding = true;
    }
}

void sit_reminder_snapshot(const sit_reminder_t *p, int64_t mono_ms, sit_snapshot_t *out)
{
    if (!p || !out) return;
    memset(out, 0, sizeof(*out));
    out->present = p->present;
    out->reminding = p->reminding;
    out->rssi = p->rssi;
    out->present_since_ms = p->present_since_ms;
    if (p->present && p->present_since_ms > 0) {
        out->elapsed_ms = mono_ms - p->present_since_ms;
        if (out->elapsed_ms < 0) out->elapsed_ms = 0;
    }
}
