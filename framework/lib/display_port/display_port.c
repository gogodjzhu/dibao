/* 显示端口实现：内部单缓冲分块渲染（旧 ui_animation 的显示初始化移植）。
 * SPI DMA 不能直读 PSRAM：缓冲固定放内部 RAM，PSRAM 帧只被 CPU 逐块拷出。 */
#include "display_port.h"
#include "board_config.h"
#include "display_driver.h"

#include <esp_log.h>
#include <esp_timer.h>

#include "lv_conf.h"
#include "lvgl.h"

static const char *TAG = "DISP";
#define CHUNK_HEIGHT 10
#define BUF_SIZE (DISPLAY_WIDTH * CHUNK_HEIGHT * sizeof(uint16_t))

static uint8_t s_buf_fallback[BUF_SIZE];
static display_port_stats_t s_stats;
/* 夜间熄屏：熄屏期间 flush 直接丢弃，屏上保持最后内容 */
static bool s_screen_off;

static void flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    /* 熄屏期间丢弃渲染（同任务写开关，无竞态）；唤醒后 UI 全量重建 */
    if (s_screen_off) {
        lv_display_flush_ready(display);
        return;
    }
    int64_t started = esp_timer_get_time();
    esp_err_t err = display_driver_write(area->x1, area->y1,
        area->x2 - area->x1 + 1, area->y2 - area->y1 + 1, (const uint16_t *)pixels);
    int64_t elapsed = esp_timer_get_time() - started;
    s_stats.chunks++;
    s_stats.flush_us += (uint32_t)elapsed;
    if ((uint32_t)elapsed > s_stats.max_chunk_us) s_stats.max_chunk_us = (uint32_t)elapsed;
    if (err != ESP_OK) ESP_LOGW(TAG, "写屏失败: %s", esp_err_to_name(err));
    lv_display_flush_ready(display);
}

static uint32_t clock_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

esp_err_t display_port_init(bool flip_180)
{
    display_driver_set_flip(flip_180);
    esp_err_t err = display_driver_init();
    if (err != ESP_OK) return err;

    lv_init();
    lv_tick_set_cb(clock_ms);

    lv_display_t *display = lv_display_create(DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_display_set_flush_cb(display, flush_cb);
    /* 内部单缓冲：保证 SPI DMA 稳定，BLE 初始化后不依赖运行时分配 */
    lv_display_set_buffers(display, s_buf_fallback, NULL, BUF_SIZE,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    /* RGB565_SWAPPED 解决 SPI MSB/LSB 字节序 */
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565_SWAPPED);

    ESP_LOGI(TAG, "LVGL v%d.%d.%d 显示端口就绪 %dx%d",
             LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH,
             DISPLAY_WIDTH, DISPLAY_HEIGHT);
    return ESP_OK;
}

void display_port_stats(display_port_stats_t *out)
{
    if (out) *out = s_stats;
}

void display_port_set_screen_off(bool off)
{
    if (off == s_screen_off) return;
    s_screen_off = off;
    if (off) {
        if (display_driver_sleep() == ESP_OK) ESP_LOGI(TAG, "夜间熄屏：屏幕进入睡眠");
        else ESP_LOGW(TAG, "夜间熄屏失败");
    } else {
        if (display_driver_wake() == ESP_OK) ESP_LOGI(TAG, "夜间结束：屏幕唤醒");
        else ESP_LOGW(TAG, "屏幕唤醒失败");
    }
}

bool display_port_screen_off(void)
{
    return s_screen_off;
}

void display_port_stats_reset(void)
{
    s_stats = (display_port_stats_t){0};
}
