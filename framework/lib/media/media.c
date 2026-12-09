/* 媒体服务实现：解码任务 + PSRAM 帧槽。
 * 帧字节序与旧管线一致（RGB565 大端/SWAPPED），LVGL 图像源声明同格式。 */
#include "media.h"
#include "board_config.h"
#include "event_bus.h"
#include "jpeg_decoder.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "MEDIA";

#define FRAME_BYTES (DISPLAY_WIDTH * DISPLAY_HEIGHT * 2)
/* 解码任务栈：TinyJPEG 工作池走 PSRAM，栈内只留回调与调度 */
#define MEDIA_STACK_WORDS 4096

typedef struct {
    uint8_t *blob;
    uint32_t size;
    uint32_t item_id;
    uint8_t slot;
} decode_job_t;

static uint8_t *s_frames[MEDIA_SLOTS];
static volatile bool s_slot_busy[MEDIA_SLOTS];
static QueueHandle_t s_jobs;
static TaskHandle_t s_task;

/* TinyJPEG 行回调：按 MCU 块输出，rect 可能是部分行——逐段拷入帧缓冲
 * （字节序由解码器统一交换，与显示驱动约定一致） */
static esp_err_t frame_row(void *context, int x, int y, uint16_t *pixels, int width)
{
    uint8_t *frame = (uint8_t *)context;
    if (x < 0 || y < 0 || width <= 0
        || x + width > DISPLAY_WIDTH || y >= DISPLAY_HEIGHT) return ESP_ERR_NOT_SUPPORTED;
    memcpy(frame + ((size_t)y * DISPLAY_WIDTH + (size_t)x) * 2, pixels, (size_t)width * 2);
    return ESP_OK;
}

static void worker(void *arg)
{
    (void)arg;
    decode_job_t job;
    for (;;) {
        if (xQueueReceive(s_jobs, &job, portMAX_DELAY) != pdTRUE) continue;
        uint64_t started = esp_timer_get_time();
        esp_err_t err = job.blob
            ? jpeg_decoder_render(job.blob, job.size, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                  frame_row, s_frames[job.slot])
            : ESP_ERR_INVALID_ARG;
        free(job.blob);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "解码完成 item=%u slot=%u 用时 %ums", (unsigned)job.item_id,
                     (unsigned)job.slot, (unsigned)((esp_timer_get_time() - started) / 1000));
        } else {
            ESP_LOGW(TAG, "解码失败 item=%u slot=%u err=%d", (unsigned)job.item_id,
                     (unsigned)job.slot, (int)err);
            /* 失败的槽直接归还，供下一次解码使用 */
            s_slot_busy[job.slot] = false;
        }
        evt_media_frame_t evt = {.slot = job.slot, .item_id = job.item_id, .err = err};
        event_publish_payload(EVT_MEDIA_FRAME, &evt, sizeof(evt));
    }
}

esp_err_t media_start(void)
{
    if (s_task) return ESP_OK;
    for (int i = 0; i < MEDIA_SLOTS; i++) {
        if (!s_frames[i]) {
            s_frames[i] = heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
            if (!s_frames[i]) {
                ESP_LOGE(TAG, "帧槽 %d 分配失败（PSRAM %u）", i,
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
                return ESP_ERR_NO_MEM;
            }
        }
    }
    s_jobs = xQueueCreate(2, sizeof(decode_job_t));
    if (!s_jobs) return ESP_ERR_NO_MEM;
    if (xTaskCreate(worker, "media", MEDIA_STACK_WORDS, NULL, 4, &s_task) != pdPASS) {
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "解码任务就绪：%u 字节 × %d 帧（PSRAM）", (unsigned)FRAME_BYTES, MEDIA_SLOTS);
    return ESP_OK;
}

bool media_decode_submit(uint8_t *blob, uint32_t size, uint32_t item_id)
{
    if (!s_task || !blob || !size) return false;
    int slot = -1;
    for (int i = 0; i < MEDIA_SLOTS; i++) {
        if (!s_slot_busy[i]) { slot = i; break; }
    }
    if (slot < 0) return false;
    s_slot_busy[slot] = true;

    decode_job_t job = {.blob = blob, .size = size, .item_id = item_id, .slot = (uint8_t)slot};
    if (xQueueSend(s_jobs, &job, 0) != pdTRUE) {
        s_slot_busy[slot] = false;
        return false;
    }
    return true;
}

uint8_t *media_frame_ptr(uint8_t slot)
{
    return slot < MEDIA_SLOTS ? s_frames[slot] : NULL;
}

void media_slot_release(uint8_t slot)
{
    if (slot < MEDIA_SLOTS) {
        s_slot_busy[slot] = false;
    }
}
