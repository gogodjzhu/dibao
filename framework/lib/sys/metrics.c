/* 观测实现：所有水位只读不控，用于联调日志与门户状态页。 */
#include "metrics.h"
#include "event_bus.h"
#include "net_pool.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

static TaskHandle_t s_app_task;

void metrics_app_task_register(void)
{
    s_app_task = xTaskGetCurrentTaskHandle();
}

unsigned metrics_app_stack_free(void)
{
    return s_app_task ? uxTaskGetStackHighWaterMark(s_app_task) : 0;
}

unsigned metrics_net_stack_free(void)
{
    return net_pool_stack_free();
}

void metrics_periodic_log(void)
{
    ESP_LOGI("METRIC", "内部堆 %u（最大块 %u）PSRAM %u | 事件丢弃 %u | 栈 应用 %u 网络 %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             event_dropped(),
             metrics_app_stack_free(), metrics_net_stack_free());
}
