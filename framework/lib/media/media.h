#ifndef MEDIA_H
#define MEDIA_H
/*
 * 媒体服务：独立解码任务。下载完成的 JPEG blob 移交到这里，
 * 解码为 PSRAM RGB565 整帧后以“帧就绪”事件通知；UI 只换指针。
 */
#include <esp_err.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 双缓冲：一张在屏、一张在解码，支持提前解码下一张 */
#define MEDIA_SLOTS 2

esp_err_t media_start(void);
/* blob 所有权随调用移交：入队成功返回 true（由解码任务释放），
 * 无空闲帧槽/队列满返回 false（调用方必须自行 free） */
bool media_decode_submit(uint8_t *blob, uint32_t size, uint32_t item_id);
/* 帧缓冲指针（RGB565 SWAPPED 字节序，与显示/LVGL 一致）；slot 越界返回 NULL */
uint8_t *media_frame_ptr(uint8_t slot);
/* UI 渲染完成后归还帧槽；归还正在解码的槽为未定义行为 */
void media_slot_release(uint8_t slot);

#ifdef __cplusplus
}
#endif
#endif
