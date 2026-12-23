#ifndef DISPLAY_DRIVER_H
#define DISPLAY_DRIVER_H
#include <esp_err.h>
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t display_driver_init(void);
/* 设置整屏 180° 翻转（设备倒装安装时使用）；必须在 display_driver_init() 之前调用 */
void display_driver_set_flip(bool flip_180);
/* 夜间熄屏：进入睡眠（SLPIN 0x10）/ 唤醒（SLPOUT 0x11，含 120ms 稳定等待）。
 * 睡眠期间寄存器保持（非复位），唤醒后只需重写像素，无需重发初始化序列。 */
esp_err_t display_driver_sleep(void);
esp_err_t display_driver_wake(void);
/* RGB565 已交换字节序；调用结束后可以复用像素数据；睡眠期间拒绝写入 */
esp_err_t display_driver_write(int x, int y, int width, int height, const uint16_t *pixels);
#ifdef __cplusplus
}
#endif
#endif
