#ifndef HOST_TASK_H
#define HOST_TASK_H
#include "FreeRTOS.h"
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
/* 主机桩：探测路径不被主机测试触达，桩只保证编译链接 */
static inline int xTaskCreate(TaskFunction_t fn, const char *name, int stack,
                              void *arg, int prio, TaskHandle_t *out)
{ (void)fn; (void)name; (void)stack; (void)arg; (void)prio; (void)out; return 0; }
static inline void vTaskDelete(TaskHandle_t task) { (void)task; }
#endif
