#ifndef METRICS_H
#define METRICS_H
/* 观测：堆水位、任务栈、事件丢弃计数；门户状态页与周期日志共用。 */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 记录当前任务为应用任务（用于栈水位观测） */
void metrics_app_task_register(void);
unsigned metrics_app_stack_free(void);
unsigned metrics_net_stack_free(void);
/* 60s 周期：INFO 日志一行汇总 */
void metrics_periodic_log(void);

#ifdef __cplusplus
}
#endif
#endif
