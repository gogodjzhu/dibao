/* 内核实现：端口绑定、定时器表与主循环。 */
#include "kernel.h"
#include "event_bus.h"

#include <string.h>

static kernel_port_t s_port;
static bool s_bound;
static volatile bool s_running = true;

/* ---------- 端口 ---------- */

bool kernel_bind(const kernel_port_t *port)
{
    if (s_bound || !port || !port->now_ms) return false;
    s_port = *port;
    if (!s_port.lock) s_port.lock = kernel_lock;
    if (!s_port.unlock) s_port.unlock = kernel_unlock;
    if (!s_port.notify) s_port.notify = kernel_wakeup;
    s_bound = true;
    return true;
}

uint64_t kernel_now(void)
{
    return s_bound ? s_port.now_ms() : 0;
}

void kernel_lock(void)
{
    if (s_bound && s_port.lock != kernel_lock) s_port.lock();
}

void kernel_unlock(void)
{
    if (s_bound && s_port.unlock != kernel_unlock) s_port.unlock();
}

void kernel_wakeup(void)
{
    if (s_bound) s_port.notify();
}

/* ---------- 定时器 ---------- */

/* 当前注册：系统 6 + 链接 1 + 内容 2 + 行情 1 + 番茄 1 + UI 自续期 1 = 12；
 * 留 4 个余量给后续扩展。 */
#define KERNEL_TIMERS_MAX 16

typedef struct {
    bool active;
    bool periodic;
    uint32_t period_ms;
    uint64_t next_at;
    kernel_timer_cb cb;
    void *ctx;
} kernel_timer_t;

static kernel_timer_t s_timers[KERNEL_TIMERS_MAX];

static int timer_alloc(void)
{
    for (int i = 0; i < KERNEL_TIMERS_MAX; i++) {
        if (!s_timers[i].active) return i;
    }
    return -1;
}

int kernel_timer_every(uint32_t period_ms, kernel_timer_cb cb, void *ctx)
{
    if (!period_ms || !cb) return -1;
    int id = timer_alloc();
    if (id < 0) return -1;
    s_timers[id] = (kernel_timer_t){.active = true, .periodic = true,
        .period_ms = period_ms, .next_at = kernel_now() + period_ms, .cb = cb, .ctx = ctx};
    return id;
}

int kernel_timer_at(uint64_t at_ms, kernel_timer_cb cb, void *ctx)
{
    if (!cb) return -1;
    int id = timer_alloc();
    if (id < 0) return -1;
    s_timers[id] = (kernel_timer_t){.active = true, .periodic = false,
        .next_at = at_ms, .cb = cb, .ctx = ctx};
    return id;
}

void kernel_timer_cancel(int timer_id)
{
    if (timer_id >= 0 && timer_id < KERNEL_TIMERS_MAX) s_timers[timer_id].active = false;
}

void kernel_timers_run(uint64_t now)
{
    for (int i = 0; i < KERNEL_TIMERS_MAX; i++) {
        kernel_timer_t *timer = &s_timers[i];
        if (!timer->active || now < timer->next_at) continue;
        if (timer->periodic) {
            /* 周期定时器按节奏续期，避免一次长阻塞后连触发 */
            timer->next_at += timer->period_ms;
            if (timer->next_at <= now) timer->next_at = now + timer->period_ms;
        } else {
            timer->active = false;
        }
        timer->cb(timer->ctx);
    }
}

uint32_t kernel_timers_next(uint64_t now, uint32_t fallback_ms)
{
    uint64_t nearest = 0;
    bool found = false;
    for (int i = 0; i < KERNEL_TIMERS_MAX; i++) {
        const kernel_timer_t *timer = &s_timers[i];
        if (!timer->active) continue;
        if (!found || timer->next_at < nearest) {
            nearest = timer->next_at;
            found = true;
        }
    }
    if (!found) return fallback_ms;
    if (nearest <= now) return 0;
    uint64_t delta = nearest - now;
    return delta > fallback_ms ? fallback_ms : (uint32_t)delta;
}

/* ---------- 主循环 ---------- */

void kernel_loop_stop(void)
{
    s_running = false;
}

void kernel_loop(void)
{
    while (s_running) {
        uint64_t now = kernel_now();
        uint32_t wait = kernel_timers_next(now, 1000);
        if (wait > 0 && s_bound && s_port.wait) s_port.wait(wait);
        now = kernel_now();
        event_pump();
        kernel_timers_run(now);
    }
}
