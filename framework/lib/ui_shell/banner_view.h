#ifndef BANNER_VIEW_H
#define BANNER_VIEW_H
/*
 * banner 视图：主工程自绘 banner 的 canvas 移植版。
 *
 * 一个 lv_canvas 部件承载整个 banner 窗口，像素由本模块按旧实现
 * 的排版/滚动/混合规则直写（字形预光栅化进 PSRAM，滚动零光栅化）；
 * display_port 仍是唯一写屏路径。滚动节奏与视觉与旧实现一致：
 * 标题逐行、行情逐块、中间竖线兼作进度条。
 */
#include "stock_snapshot.h"

#include <lvgl.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *time;          /* 绝对时间（无新鲜度时的首行） */
    const char *title;
    bool has_freshness;
    int64_t age_sec;
    uint8_t open_count;
} banner_content_t;

/* 在 parent 上构建 banner。frame 为当前内容帧（RGB565_SWAPPED 整帧，
 * 用于生成半透明背景底图），可为 NULL（回退纯色）。
 * content 全空且无行情时不构建。 */
void banner_view_prepare(lv_obj_t *parent, const banner_content_t *content,
                         const stock_snapshot_t *stocks, const uint16_t *frame);
/* 页面销毁前调用：停滚动定时器、删 canvas、释放字形表 */
void banner_view_reset(void);
/* 0..100：中间竖线长度随展示进度收缩 */
void banner_view_set_progress(int percent);
/* 行情快照更新：增量重排左栏字形（标题字形保留不动） */
void banner_view_set_stocks(const stock_snapshot_t *stocks);
/* 涨跌配色：true=红涨绿跌（A 股习惯），false=绿涨红跌（默认）。
 * 变化后已生效行情重新入队，在下一次两栏静止的窗口重排生效。 */
void banner_view_set_red_up(bool red_up);

#ifdef __cplusplus
}
#endif
#endif
