#ifndef DISPLAY_PORT_H
#define DISPLAY_PORT_H
/* 唯一写屏者：LVGL 显示端口（分块渲染 + SPI 直写）。
 * banner/内容图全部经 LVGL 合成后从这里 flush，不再有第二条直写栈。 */
#include <esp_err.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化显示驱动并创建 LVGL display；flip 为屏幕 180° 翻转配置 */
esp_err_t display_port_init(bool flip_180);

/* 夜间熄屏开关：true 进入睡眠并丢弃渲染；false 唤醒后由调用方全量重绘。
 * 只应在 LVGL 所属任务（泵任务）调用：flush 与本开关同任务，无需加锁。 */
void display_port_set_screen_off(bool off);
/* 当前是否处于熄屏睡眠 */
bool display_port_screen_off(void);

/* 渲染观测：自上次 reset 后的 flush 统计（µs），用于慢渲染诊断 */
typedef struct {
    uint32_t chunks;        /* flush 块数 */
    uint32_t flush_us;       /* SPI 写屏累计耗时 */
    uint32_t max_chunk_us;   /* 单块最大耗时 */
} display_port_stats_t;

void display_port_stats(display_port_stats_t *out);
void display_port_stats_reset(void);

#ifdef __cplusplus
}
#endif
#endif
