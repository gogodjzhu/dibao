#include "sit_reminder.h"

#include <assert.h>
#include <stdio.h>

/* 在场判定/久坐提醒状态机测试：无会话、无 epoch，纯单调钟。 */

static void run_defaults(void)
{
    sit_config_t cfg;
    sit_reminder_config_defaults(&cfg);
    assert(cfg.enabled && cfg.sit_minutes == 45 && cfg.away_timeout_sec == 60);
    assert(cfg.rssi_threshold == -85);
}

/* 连续在场 → 累计递增；信号断开超离场判定 → 离开。 */
static void run_present_cycle(void)
{
    sit_config_t cfg;
    sit_reminder_config_defaults(&cfg);
    sit_reminder_t p;
    sit_reminder_init(&p, &cfg, 0);

    int64_t mono_ms = 1000;   /* 0 是内部哨兵，单调钟从非零起 */
    /* 连续有信号 10 秒：3 秒防抖后进入在场。 */
    for (int s = 0; s < 10; s++) {
        sit_reminder_update(&p, true, -60, mono_ms);
        mono_ms += 1000;
    }
    assert(p.present);

    sit_snapshot_t snap;
    sit_reminder_snapshot(&p, mono_ms, &snap);
    assert(snap.present);
    assert(snap.elapsed_ms >= 9000 && snap.elapsed_ms <= 10000);

    /* 信号断开 59 秒：仍在场（离场判定内）。 */
    for (int s = 0; s < 59; s++) {
        sit_reminder_update(&p, false, 0, mono_ms);
        mono_ms += 1000;
    }
    assert(p.present);

    /* 超过 60 秒离场判定：离开。 */
    for (int s = 0; s < 3; s++) {
        sit_reminder_update(&p, false, 0, mono_ms);
        mono_ms += 1000;
    }
    assert(!p.present);
    sit_reminder_snapshot(&p, mono_ms, &snap);
    assert(!snap.present && snap.elapsed_ms == 0);
}

/* 久坐提醒：连续在场超过阈值触发，人走开（离开判定）撤销。 */
static void run_sit_reminder(void)
{
    sit_config_t cfg;
    sit_reminder_config_defaults(&cfg);
    cfg.sit_minutes = 5;   /* 归一化下限，便于测试：5 分钟。 */
    sit_reminder_t p;
    sit_reminder_init(&p, &cfg, 0);

    /* 单调钟约定从非零开始：0 在内部用作“尚无信号”哨兵。 */
    int64_t mono_ms = 1000;
    /* 连续在场 300 秒：达到阈值。 */
    for (int s = 0; s < 300; s++) {
        sit_reminder_update(&p, true, -60, mono_ms);
        mono_ms += 1000;
    }
    assert(p.present);
    assert(!p.reminding);

    sit_reminder_update(&p, true, -60, mono_ms);
    mono_ms += 1000;
    assert(p.reminding);

    /* 提醒持续显示：人还在场就一直提醒。 */
    for (int s = 0; s < 30; s++) {
        sit_reminder_update(&p, true, -60, mono_ms);
        mono_ms += 1000;
    }
    assert(p.reminding);

    /* 人走开超过离场判定：提醒撤销。 */
    for (int s = 0; s < 62; s++) {
        sit_reminder_update(&p, false, 0, mono_ms);
        mono_ms += 1000;
    }
    assert(!p.present);
    assert(!p.reminding);

    /* 回来重新累计：提醒不残留。 */
    for (int s = 0; s < 10; s++) {
        sit_reminder_update(&p, true, -55, mono_ms);
        mono_ms += 1000;
    }
    assert(p.present);
    assert(!p.reminding);
}

/* 信号弱于 RSSI 阈值不构成在场。 */
static void run_rssi_threshold(void)
{
    sit_config_t cfg;
    sit_reminder_config_defaults(&cfg);
    sit_reminder_t p;
    sit_reminder_init(&p, &cfg, 0);

    int64_t mono_ms = 1000;   /* 0 是内部哨兵，单调钟从非零起 */
    for (int s = 0; s < 20; s++) {
        sit_reminder_update(&p, true, -95, mono_ms);
        mono_ms += 1000;
    }
    assert(!p.present);
}

/* 路过场景：短于 3 秒的信号不进入在场。 */
static void run_debounce(void)
{
    sit_config_t cfg;
    sit_reminder_config_defaults(&cfg);
    sit_reminder_t p;
    sit_reminder_init(&p, &cfg, 0);

    int64_t mono_ms = 1000;   /* 0 是内部哨兵，单调钟从非零起 */
    for (int s = 0; s < 3; s++) {
        sit_reminder_update(&p, true, -60, mono_ms);
        mono_ms += 1000;
    }
    assert(!p.present);

    /* 第 3 秒整（含起点）防抖通过。 */
    sit_reminder_update(&p, true, -60, mono_ms);
    assert(p.present);
}

/* 功能关闭：清空判定与提醒，恢复后从头累计。 */
static void run_disabled(void)
{
    sit_config_t cfg;
    sit_reminder_config_defaults(&cfg);
    sit_reminder_t p;
    sit_reminder_init(&p, &cfg, 0);

    int64_t mono_ms = 1000;   /* 0 是内部哨兵，单调钟从非零起 */
    for (int s = 0; s < 10; s++) {
        sit_reminder_update(&p, true, -60, mono_ms);
        mono_ms += 1000;
    }
    assert(p.present);

    cfg.enabled = false;
    sit_reminder_set_config(&p, &cfg, mono_ms);
    assert(!p.present && !p.reminding);
    sit_reminder_update(&p, true, -60, mono_ms);
    assert(!p.present);

    cfg.enabled = true;
    sit_reminder_set_config(&p, &cfg, mono_ms);
    mono_ms += 1000;
    for (int s = 0; s < 5; s++) {
        sit_reminder_update(&p, true, -60, mono_ms);
        mono_ms += 1000;
    }
    assert(p.present);
    sit_snapshot_t snap;
    sit_reminder_snapshot(&p, mono_ms, &snap);
    /* 重新累计不含关闭前的时间。 */
    assert(snap.elapsed_ms <= 5000);
}

/* 参数调整不打断进行中的在场段。 */
static void run_config_adjust_keeps_presence(void)
{
    sit_config_t cfg;
    sit_reminder_config_defaults(&cfg);
    sit_reminder_t p;
    sit_reminder_init(&p, &cfg, 0);

    int64_t mono_ms = 1000;   /* 0 是内部哨兵，单调钟从非零起 */
    for (int s = 0; s < 10; s++) {
        sit_reminder_update(&p, true, -60, mono_ms);
        mono_ms += 1000;
    }
    assert(p.present);

    cfg.sit_minutes = 30;
    sit_reminder_set_config(&p, &cfg, mono_ms);
    assert(p.present);
}

int main(void)
{
    run_defaults();
    run_present_cycle();
    run_sit_reminder();
    run_rssi_threshold();
    run_debounce();
    run_disabled();
    run_config_adjust_keeps_presence();
    printf("PASS: sit reminder state machine\n");
    return 0;
}
