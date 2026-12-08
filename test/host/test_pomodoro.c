#include "pomodoro.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define BASE_EPOCH_MS 1700000000000LL

static void run_defaults(void)
{
    pomodoro_config_t cfg;
    pomodoro_config_defaults(&cfg);
    assert(cfg.enabled && cfg.focus_minutes == 25 && cfg.break_minutes == 5);
    assert(cfg.away_timeout_sec == 60 && cfg.rssi_threshold == -85);
}

static void run_work_rest_cycle(void)
{
    pomodoro_config_t cfg;
    pomodoro_config_defaults(&cfg);
    pomodoro_t p;
    pomodoro_init(&p, &cfg, 0xabc, 0, BASE_EPOCH_MS);

    int64_t mono_ms = 0;
    int64_t epoch_ms = BASE_EPOCH_MS;

    /* 前 30 分钟每 2 秒收到一次广播。 */
    for (int s = 0; s <= 1800; s += 2) {
        pomodoro_update(&p, true, -60, mono_ms, epoch_ms);
        mono_ms += 2000;
        epoch_ms += 2000;
    }
    assert(p.state == POMODORO_STATE_WORK);

    /* 停止广播，超过 60 秒离场判定。 */
    for (int s = 0; s < 61; s++) {
        pomodoro_update(&p, false, 0, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_REST);

    pomodoro_session_t session;
    assert(pomodoro_take_session(&p, &session));
    if (session.kind != POMODORO_KIND_WORK || session.duration_sec < 1798 || session.duration_sec > 1802) {
        fprintf(stderr, "unexpected work session: kind=%u duration=%u pomodoros=%u completed=%d\n",
                session.kind, session.duration_sec, session.pomodoros, session.completed);
    }
    assert(session.kind == POMODORO_KIND_WORK);
    assert(session.duration_sec >= 1798 && session.duration_sec <= 1802);
    assert(session.pomodoros == 1);
    assert(session.completed);
    assert(strlen(session.session_id) > 0);

    /* 休息 6 分钟后手机回来，连续 3 秒后切回工作。 */
    while (mono_ms < 2160000) {
        pomodoro_update(&p, false, 0, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    for (int s = 0; s < 4; s++) {
        pomodoro_update(&p, true, -55, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_WORK);
    assert(pomodoro_take_session(&p, &session));
    assert(session.kind == POMODORO_KIND_REST);
    assert(session.duration_sec >= 360 && session.duration_sec <= 364);
    assert(session.completed);
}

static void run_rssi_threshold(void)
{
    pomodoro_config_t cfg;
    pomodoro_config_defaults(&cfg);
    pomodoro_t p;
    pomodoro_init(&p, &cfg, 1, 0, BASE_EPOCH_MS);

    int64_t mono_ms = 0;
    int64_t epoch_ms = BASE_EPOCH_MS;
    for (int s = 0; s < 20; s++) {
        pomodoro_update(&p, true, -95, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_ABSENT);
    pomodoro_session_t session;
    assert(!pomodoro_take_session(&p, &session));
}

static void run_away_timeout(void)
{
    pomodoro_config_t cfg;
    pomodoro_config_defaults(&cfg);
    cfg.away_timeout_sec = 30;
    pomodoro_t p;
    pomodoro_init(&p, &cfg, 2, 0, BASE_EPOCH_MS);

    int64_t mono_ms = 0;
    int64_t epoch_ms = BASE_EPOCH_MS;
    for (int s = 0; s < 10; s++) {
        pomodoro_update(&p, true, -70, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_WORK);

    for (int s = 0; s < 31; s++) {
        pomodoro_update(&p, false, 0, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_REST);
    pomodoro_session_t session;
    assert(pomodoro_take_session(&p, &session));
    assert(session.kind == POMODORO_KIND_WORK);
}

static void run_disabled(void)
{
    pomodoro_config_t cfg;
    pomodoro_config_defaults(&cfg);
    cfg.enabled = false;
    pomodoro_t p;
    pomodoro_init(&p, &cfg, 3, 0, BASE_EPOCH_MS);

    int64_t mono_ms = 0;
    int64_t epoch_ms = BASE_EPOCH_MS;
    for (int s = 0; s < 20; s++) {
        pomodoro_update(&p, true, -60, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_ABSENT);
    pomodoro_session_t session;
    assert(!pomodoro_take_session(&p, &session));
}

static void run_disable_mid_work(void)
{
    pomodoro_config_t cfg;
    pomodoro_config_defaults(&cfg);
    pomodoro_t p;
    pomodoro_init(&p, &cfg, 4, 0, BASE_EPOCH_MS);

    int64_t mono_ms = 0;
    int64_t epoch_ms = BASE_EPOCH_MS;
    for (int s = 0; s < 10; s++) {
        pomodoro_update(&p, true, -60, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_WORK);

    cfg.enabled = false;
    pomodoro_set_config(&p, &cfg, mono_ms, epoch_ms);
    assert(p.state == POMODORO_STATE_ABSENT);
    pomodoro_session_t session;
    assert(pomodoro_take_session(&p, &session));
    assert(session.kind == POMODORO_KIND_WORK);
    assert(session.duration_sec >= 8);
}

static void run_invalid_time(void)
{
    pomodoro_config_t cfg;
    pomodoro_config_defaults(&cfg);
    pomodoro_t p;
    pomodoro_init(&p, &cfg, 5, 0, 0);

    int64_t mono_ms = 0;
    for (int s = 0; s < 20; s++) {
        pomodoro_update(&p, true, -60, mono_ms, 0);
        mono_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_ABSENT);
    pomodoro_session_t session;
    assert(!pomodoro_take_session(&p, &session));

    /* 校时后重新开始。 */
    int64_t epoch_ms = BASE_EPOCH_MS;
    for (int s = 0; s < 5; s++) {
        pomodoro_update(&p, true, -60, mono_ms, epoch_ms);
        mono_ms += 1000;
        epoch_ms += 1000;
    }
    assert(p.state == POMODORO_STATE_WORK);
}

int main(void)
{
    run_defaults();
    run_work_rest_cycle();
    run_rssi_threshold();
    run_away_timeout();
    run_disabled();
    run_disable_mid_work();
    run_invalid_time();
    printf("PASS: pomodoro state machine\n");
    return 0;
}
