#ifndef RESTART_GUARD_H
#define RESTART_GUARD_H
/* 重启守卫：延迟重启调度 + 内容连续失败阈值重启，从业务编排中独立。 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RESTART_MAX_CONSECUTIVE_FAILURES 30

void restart_guard_init(void);
/* 单元测试注入；NULL 恢复为 esp_restart */
void restart_guard_bind_test(void (*restart_fn)(void));
/* 任意任务可调用：多个请求取最早的截止时刻 */
void restart_guard_request(unsigned delay_ms);
void restart_guard_record_failure(void);
void restart_guard_record_success(void);
unsigned restart_guard_failures(void);
/* 250ms 周期：检查截止时刻 */
void restart_guard_tick(void);

#ifdef __cplusplus
}
#endif
#endif
