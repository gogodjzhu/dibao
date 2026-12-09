/* 网络池实现：单任务 + 车道队列 + 计数信号量唤醒。
 * 每次取件都从最高优先级车道开始扫描，交互请求永远排在图片下载之前。 */
#include "net_pool.h"
#include "net_broker.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#define LANE_QUEUE_LEN NET_POOL_LANE_DEPTH
/* 与旧 network_worker 完全一致：TLS 握手 + HTTP 客户端需要的实测栈深 */
#define NET_STACK_WORDS 16384

typedef struct {
    unsigned ep;
    uint32_t id;
} net_job_t;

static QueueHandle_t s_lanes[NET_LANE_COUNT];
static SemaphoreHandle_t s_wake;
static TaskHandle_t s_task;

static void worker(void *arg)
{
    (void)arg;
    net_job_t job;
    for (;;) {
        xSemaphoreTake(s_wake, portMAX_DELAY);
        /* 从最高优先级车道开始取件：一次唤醒可能积压多件，逐件消化 */
        for (;;) {
            bool picked = false;
            for (int lane = 0; lane < NET_LANE_COUNT && !picked; lane++) {
                if (xQueueReceive(s_lanes[lane], &job, 0) == pdTRUE) {
                    broker_execute((net_ep_t)job.ep, job.id);
                    picked = true;
                }
            }
            if (!picked) break;
        }
    }
}

esp_err_t net_pool_start(void)
{
    if (s_task) return ESP_OK;
    for (int i = 0; i < NET_LANE_COUNT; i++) {
        s_lanes[i] = xQueueCreate(LANE_QUEUE_LEN, sizeof(net_job_t));
        if (!s_lanes[i]) return ESP_ERR_NO_MEM;
    }
    s_wake = xSemaphoreCreateCounting(NET_LANE_COUNT * LANE_QUEUE_LEN, 0);
    if (!s_wake) return ESP_ERR_NO_MEM;
    /* 网络任务钉在 CPU0：与 WiFi/lwip 同核，TLS 突发不与 CPU1 上的
     * 应用渲染任务争用。 */
    if (xTaskCreatePinnedToCore(worker, "net_pool", NET_STACK_WORDS, NULL, 4, &s_task, 0) != pdPASS) {
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool net_pool_submit(net_ep_t ep, uint32_t id)
{
    if (!s_task || ep >= NET_EP_COUNT) return false;
    net_job_t job = {.ep = (unsigned)ep, .id = id};
    if (xQueueSend(s_lanes[net_ep_lane(ep)], &job, 0) != pdTRUE) return false;
    xSemaphoreGive(s_wake);
    return true;
}

unsigned net_pool_stack_free(void)
{
    return s_task ? uxTaskGetStackHighWaterMark(s_task) : 0;
}
