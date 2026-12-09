/* 重启守卫实现：跨任务的延迟重启与失败计数。 */
#include "restart_guard.h"
#include "event_bus.h"
#include "kernel.h"

#include <esp_log.h>
#include <esp_system.h>

static volatile int64_t s_restart_at;
static volatile unsigned s_failures;
static void (*s_restart_fn)(void);

void restart_guard_init(void)
{
    s_restart_at = 0;
    s_failures = 0;
}

void restart_guard_bind_test(void (*restart_fn)(void))
{
    s_restart_fn = restart_fn;
}

void restart_guard_request(unsigned delay_ms)
{
    int64_t deadline = (int64_t)kernel_now() + delay_ms;
    kernel_lock();
    if (!s_restart_at || deadline < s_restart_at) s_restart_at = deadline;
    kernel_unlock();
}

void restart_guard_record_failure(void)
{
    kernel_lock();
    s_failures++;
    bool over = s_failures >= RESTART_MAX_CONSECUTIVE_FAILURES;
    unsigned failures = s_failures;
    kernel_unlock();
    if (over) {
        ESP_LOGE("GUARD", "连续 %u 次失败，重启恢复", failures);
        restart_guard_request(100);
    }
}

void restart_guard_record_success(void)
{
    kernel_lock();
    s_failures = 0;
    kernel_unlock();
}

unsigned restart_guard_failures(void)
{
    return s_failures;
}

void restart_guard_tick(void)
{
    if (!s_restart_at) return;
    if ((int64_t)kernel_now() < s_restart_at) return;
    s_restart_at = 0;
    ESP_LOGW("GUARD", "执行计划重启");
    if (s_restart_fn) s_restart_fn();
    else esp_restart();
}
