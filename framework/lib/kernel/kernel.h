#ifndef KERNEL_H
#define KERNEL_H
/*
 * 内核端口与循环：纯 C、零 esp_* 依赖，可在主机测试中注入假实现。
 * 目标侧实现由 kernel_port / app_core 提供；主机测试自行绑定。
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 时钟与互斥由平台注入；notify 唤醒泵任务，wait 为泵任务的阻塞等待 */
typedef struct {
    uint64_t (*now_ms)(void);
    void (*lock)(void);
    void (*unlock)(void);
    void (*notify)(void);
    void (*wait)(uint32_t max_ms);
} kernel_port_t;

/* 组合根在启动时绑定端口；重复绑定返回 false */
bool kernel_bind(const kernel_port_t *port);
/* 单调毫秒时钟；未绑定时返回 0 */
uint64_t kernel_now(void);
/* 短临界区互斥：事件环入队等极小段使用；未绑定时为空操作 */
void kernel_lock(void);
void kernel_unlock(void);
/* 供发布方在任意任务上下文唤醒泵任务（绑定前为空操作） */
void kernel_wakeup(void);

/* ---------- 定时器：泵任务内回调 ---------- */
typedef void (*kernel_timer_cb)(void *ctx);
/* 周期定时器；period 为 0 或表满时返回 -1 */
int kernel_timer_every(uint32_t period_ms, kernel_timer_cb cb, void *ctx);
/* 一次性定时器；一次性触发后自动失效 */
int kernel_timer_at(uint64_t at_ms, kernel_timer_cb cb, void *ctx);
void kernel_timer_cancel(int timer_id);
/* 推进所有到期定时器；仅泵任务调用 */
void kernel_timers_run(uint64_t now);
/* 最近一个到期定时器的等待毫秒数；无定时器时返回 fallback */
uint32_t kernel_timers_next(uint64_t now, uint32_t fallback_ms);

/* ---------- 主循环：事件阻塞 + 最近 deadline ---------- */
/* 永不返回；组合根在初始化完成后调用 */
void kernel_loop(void);
/* 泵任务句柄注册由端口实现负责；此处仅提供循环开关 */
void kernel_loop_stop(void);

#ifdef __cplusplus
}
#endif
#endif
