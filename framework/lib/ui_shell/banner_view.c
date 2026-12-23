/* banner 视图实现：主工程自绘 banner 的 canvas 移植版。
 *
 * 视觉与滚动节奏与旧 lib/banner/banner.c 完全一致（同一套排版与像素
 * 混合代码）：右侧时间/标题逐行滚动，左侧行情逐块滚动，中间竖线兼作
 * 进度条；静止时窗口内只有当前行（字形按 base_cur 定位），滚动时下一
 * 行从窗口底部滑入，过渡贴边、结束戛然而止。
 *
 * 与旧实现的差异仅在输出目标：旧版直写 display_driver，本版写入
 * lv_canvas 的像素缓冲（PSRAM，RGB565_SWAPPED 与显示一致），canvas
 * 作为 LVGL 部件走 LVGL 渲染管线——display_port 仍是唯一写屏路径，
 * 不引入部件树布局、裁剪窗与动画补偿链。
 *
 * 背景底图：旧版在解码管线逐行捕获，本版由调用方传入当前内容帧
 * （RGB565_SWAPPED 整帧，PSRAM 指针）在 prepare 时一次性生成；
 * 无帧（解码失败/纯色页）时回退纯色，对应旧 paint_solid 语义。
 *
 * 性能模型与旧版相同：排版期把全部字形预光栅化进 PSRAM 字形表，
 * 滚动重绘只做背景恢复 + 字形 alpha 混合，无逐帧光栅化开销。 */
#include "banner_view.h"
#include "board_config.h"
#include "cjk_font.h"
#include "ui_limits.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <stdio.h>
#include <string.h>

#include "text_utf8.h"

#include <lvgl.h>

/* ---------- 几何与节奏常量（与旧实现一致） ---------- */

#define TFT_WIDTH  DISPLAY_WIDTH
#define TFT_HEIGHT DISPLAY_HEIGHT

#define BANNER_FONT_PX     18
#define BANNER_PAD_X       6
#define BANNER_PAD_Y       13        /* 行上下内边距：越大 banner 越高 */
#define BANNER_MAX_LINES   12
#define BANNER_MAX_GLYPHS  UI_BANNER_MAX_GLYPHS
#define BANNER_MAX_H       72        /* 缓冲最大高度，需 >= 行高 + 2*BANNER_PAD_Y */
#define BANNER_BG_ALPHA    150       /* 0-255，banner 底色不透明度 */
#define BANNER_HOLD_MS     UI_STOCK_HOLD_MS
#define BANNER_SCROLL_MS   UI_STOCK_SCROLL_MS

#define BANNER_STOCK_X0     BANNER_PAD_X
#define BANNER_STOCK_W      58
#define BANNER_COL_GAP      6        /* 竖线与左右两栏文字之间的间距 */
#define BANNER_DIVIDER_X    (BANNER_STOCK_X0 + BANNER_STOCK_W + BANNER_COL_GAP)
#define BANNER_DIVIDER_W    2
#define BANNER_TEXT_X0      (BANNER_DIVIDER_X + BANNER_DIVIDER_W + BANNER_COL_GAP)
#define BANNER_TEXT_W       (TFT_WIDTH - BANNER_PAD_X - BANNER_TEXT_X0)
#define BANNER_PROGRESS_COLOR 0x3476 /* 真实 RGB565 */

#define BANNER_STOCK_FONT_PX 14
#define BANNER_STOCK_NAME_MAX 64
#define BANNER_TEXT_MAX      512
#define BANNER_STOCK_GREEN   0x07E0   /* 涨/跌可互换的两种原色 */
#define BANNER_STOCK_RED     0xF800
#define BANNER_STOCK_FLAT    0xFFFF

#define BANNER_PSRAM_RESERVE  (64 * 1024)

/* 首行新鲜度圆点 */
#define BANNER_FRESH_DOT_D      7
#define BANNER_FRESH_DOT_GAP    6
#define BANNER_FRESH_TEXT_MAX   24
#define BANNER_FRESH_GREEN      0x07E0
#define BANNER_FRESH_YELLOW     0xFEA0
#define BANNER_FRESH_RED        0xF800

/* ---------- 状态 ---------- */

static const char *TAG = "BANNER";

typedef struct {
    int16_t             x;       /* 窗口内 x（含左内边距） */
    int16_t             y_off;   /* 相对所在行顶部的 y 偏移 */
    uint16_t            w, h;    /* 字形位图尺寸 */
    uint16_t            stride;  /* A8 位图行跨距 */
    const uint8_t      *bmp;     /* A8 位图 */
    uint8_t             line;    /* 右侧标题行索引；行情字形忽略 */
    int8_t              stock_index; /* >=0 行情索引，-1 表示时间/标题 */
    uint16_t            color;   /* RGB565 前景色（未交换字节序） */
    lv_font_glyph_dsc_t dsc;     /* 用于释放字形缓存 */
    lv_draw_buf_t      *owned;   /* 默认字体转换为 A8 后的自有缓冲 */
} banner_glyph_t;

static lv_obj_t   *s_canvas;          /* banner 唯一 LVGL 部件 */
static uint16_t   *s_canvas_buf;      /* canvas 像素缓冲（PSRAM） */
static uint16_t   *s_bg_buf;          /* 窗口背景底图（PSRAM），供滚动重绘复用 */
static lv_timer_t *s_timer;

/* 行情变化检测与应用缓冲（PSRAM）：applied 为当前生效快照（比对基准），
 * pending 为待应用快照。set_stocks 高频事件（BLE 在场/状态域翻动）
 * 先比对，无变化直接返回；有变化存 pending，由 tick 在两栏都静止的
 * 窗口应用——重排耗时与块位置重置发生在屏幕无动画的时刻。 */
static stock_snapshot_t *s_stocks_applied;
static stock_snapshot_t *s_stocks_pending;
static bool s_stocks_pending_valid = false;

static banner_glyph_t *s_glyphs;      /* PSRAM：字形表 */
static int             s_glyph_count = 0;
static int             s_stock_glyph_count = 0;   /* 表头行情字形数量，其后是标题字形 */
static bool            s_active = false;

/* 运行时几何（buffer 内坐标：窗口 [0, s_banner_h)） */
static int s_line_h = 0;
static int s_banner_h = 0;
static int s_progress = 0;

/* 右侧标题滚动状态 */
static int      s_cur_line = 0;
static int      s_line_count = 0;
static int      s_scroll = 0;          /* 0..line_h */
static bool     s_scrolling = false;
static int64_t  s_scroll_start_us = 0;
static int64_t  s_hold_start_us = 0;

/* 左侧行情滚动状态：一次只显示一个，名称+涨跌幅上下两行成块滚动 */
static int      s_stock_count = 0;
static int      s_stock_line_h = 0;
static int      s_stock_block_h = 0;
static int      s_stock_block_top = 0;
static int      s_stock_cur = 0;
static int      s_stock_scroll = 0;
static bool     s_stock_scrolling = false;
static int64_t  s_stock_scroll_start_us = 0;
static int64_t  s_stock_hold_start_us = 0;

/* 首行新鲜度圆点 */
static bool     s_dot_active = false;
static int      s_dot_x0 = 0;
static int      s_dot_y_off = 0;
static uint16_t s_dot_color = 0;

/* 内容副本：行情增量刷新走全量重排，需要重建时的首行与标题文本。
 * 首行保存排版时的最终选择（相对时间文案不随行情刷新重新计算，
 * 与旧实现的文案稳定性一致），不依赖调用方字符串生命周期。 */
static char s_saved_first[BANNER_TEXT_MAX];
static char s_saved_title[BANNER_TEXT_MAX];

/* 7x7 实心圆 A8 位图：dx²+dy² <= r²（r=3） */
static const uint8_t s_dot_bmp[BANNER_FRESH_DOT_D * BANNER_FRESH_DOT_D] = {
    0, 0, 255, 255, 255, 0, 0,
    0, 255, 255, 255, 255, 255, 0,
    255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255,
    0, 255, 255, 255, 255, 255, 0,
    0, 0, 255, 255, 255, 0, 0,
};

/* ---------- 基础像素工具（与旧实现一致） ---------- */

static inline uint16_t swap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint16_t blend565(uint16_t bg, uint8_t fr, uint8_t fg, uint8_t fb, uint8_t a)
{
    int br = (bg >> 11) & 0x1F;
    int bgc = (bg >> 5) & 0x3F;
    int bb = bg & 0x1F;
    int fr5 = fr >> 3, fg6 = fg >> 2, fb5 = fb >> 3;

    int nr = br  + (((fr5 - br)  * a + 127) / 255);
    int ng = bgc + (((fg6 - bgc) * a + 127) / 255);
    int nb = bb  + (((fb5 - bb)  * a + 127) / 255);

    if (nr < 0) nr = 0; else if (nr > 31) nr = 31;
    if (ng < 0) ng = 0; else if (ng > 63) ng = 63;
    if (nb < 0) nb = 0; else if (nb > 31) nb = 31;

    return (uint16_t)((nr << 11) | (ng << 5) | nb);
}

#define BANNER_BG_PIXELS (TFT_WIDTH * BANNER_MAX_H)

static bool banner_heap_ok(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= BANNER_PSRAM_RESERVE;
}

/* 字形表/背景/canvas 缓冲/行情快照一次性分配，常驻 PSRAM（约 150KB），只由 UI 任务读写 */
static bool buffers_ready(void)
{
    if (s_canvas_buf && s_bg_buf && s_glyphs && s_stocks_applied && s_stocks_pending) return true;

    if (!s_canvas_buf) s_canvas_buf = heap_caps_malloc(BANNER_BG_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!s_bg_buf)     s_bg_buf     = heap_caps_malloc(BANNER_BG_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!s_glyphs)    s_glyphs     = heap_caps_malloc(BANNER_MAX_GLYPHS * sizeof(banner_glyph_t), MALLOC_CAP_SPIRAM);
    if (!s_stocks_applied) s_stocks_applied = heap_caps_malloc(sizeof(stock_snapshot_t), MALLOC_CAP_SPIRAM);
    if (!s_stocks_pending) s_stocks_pending = heap_caps_malloc(sizeof(stock_snapshot_t), MALLOC_CAP_SPIRAM);
    if (!s_canvas_buf || !s_bg_buf || !s_glyphs || !s_stocks_applied || !s_stocks_pending) {
        ESP_LOGE(TAG, "banner 缓冲分配失败（PSRAM %u）",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return false;
    }
    memset(s_stocks_applied, 0, sizeof(stock_snapshot_t));
    memset(s_stocks_pending, 0, sizeof(stock_snapshot_t));
    return true;
}

/* ---------- 字形表 ---------- */

static void glyphs_release_range(int from, int to)
{
    for (int i = from; i < to && i < s_glyph_count; i++) {
        lv_font_glyph_release_draw_data(&s_glyphs[i].dsc);
        if (s_glyphs[i].owned) lv_draw_buf_destroy(s_glyphs[i].owned);
    }
}

static void glyphs_reset_state(void)
{
    s_glyph_count = 0;
    s_stock_glyph_count = 0;
    s_line_count = 0;
    s_active = false;
    s_progress = 0;
    s_stock_count = 0;
    s_stock_line_h = 0;
    s_stock_block_h = 0;
    s_stock_block_top = 0;
    s_stock_cur = 0;
    s_stock_scroll = 0;
    s_stock_scrolling = false;
    s_scrolling = false;
    s_dot_active = false;
}

/* 取一个字形位图并记录到字形表；颜色为未交换字节序的 RGB565。
 * y 基准为窗口内行顶（buffer 坐标）。 */
static bool glyph_add(const lv_font_t *font, uint32_t cp, uint32_t next,
                      int x, int line, int8_t stock_index, uint16_t color, int y_shift)
{
    if (s_glyph_count >= BANNER_MAX_GLYPHS) return false;
    if (!banner_heap_ok()) return false;

    lv_font_glyph_dsc_t dsc;
    if (!lv_font_get_glyph_dsc(font, &dsc, cp, next)) return false;
    if (dsc.box_w == 0 || dsc.box_h == 0) {
        lv_font_glyph_release_draw_data(&dsc);
        return false;   /* 空格等无位图字形 */
    }

    lv_draw_buf_t *owned = NULL;
    if (dsc.resolved_font->get_glyph_bitmap == lv_font_get_bitmap_fmt_txt) {
        owned = lv_draw_buf_create(dsc.box_w, dsc.box_h, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
        if (!owned) { lv_font_glyph_release_draw_data(&dsc); return false; }
    }
    const void *bmp = lv_font_get_glyph_bitmap(&dsc, owned);
    if (bmp == NULL) {
        lv_font_glyph_release_draw_data(&dsc);
        if (owned) lv_draw_buf_destroy(owned);
        return false;
    }
    const lv_draw_buf_t *db = (const lv_draw_buf_t *)bmp;

    banner_glyph_t *g = &s_glyphs[s_glyph_count++];
    g->x      = (int16_t)(x + dsc.ofs_x);
    g->y_off  = (int16_t)((font->line_height - font->base_line) - dsc.box_h - dsc.ofs_y + y_shift);
    g->w      = dsc.box_w;
    g->h      = dsc.box_h;
    g->stride = (uint16_t)db->header.stride;
    g->bmp    = db->data;
    g->line   = (uint8_t)line;
    g->stock_index = stock_index;
    g->color  = color;
    g->dsc    = dsc;
    g->owned  = owned;
    return true;
}

static int text_width(const lv_font_t *font, const char *text)
{
    int width = 0;
    while (*text) {
        uint32_t cp = text_utf8_next(&text);
        width += lv_font_get_glyph_width(font, cp, 0);
    }
    return width;
}

/* ---------- 文案格式化（与旧实现一致） ---------- */

static void format_age(int64_t age_sec, char *out, size_t size)
{
    if (age_sec < 60) snprintf(out, size, "刚刚");
    else if (age_sec < 3600) snprintf(out, size, "%d分钟前", (int)(age_sec / 60));
    else if (age_sec < 86400) snprintf(out, size, "%d小时前", (int)(age_sec / 3600));
    else {
        int64_t days = age_sec / 86400;
        if (days > 9999) days = 9999;
        snprintf(out, size, "%d天前", (int)days);
    }
}

static void format_change(int32_t bp, char *out, size_t size)
{
    const char *sign = bp > 0 ? "+" : (bp < 0 ? "-" : "");
    uint32_t value = bp < 0 ? (uint32_t)(-(int64_t)bp) : (uint32_t)bp;
    snprintf(out, size, "%s%u.%02u%%", sign, (unsigned)(value / 100), (unsigned)(value % 100));
}

/* 涨跌配色开关：默认绿涨红跌；red_up 时红涨绿跌（A 股习惯） */
static bool s_red_up = false;

static uint16_t stock_color(int32_t bp)
{
    if (bp > 0) return s_red_up ? BANNER_STOCK_RED : BANNER_STOCK_GREEN;
    if (bp < 0) return s_red_up ? BANNER_STOCK_GREEN : BANNER_STOCK_RED;
    return BANNER_STOCK_FLAT;
}

/* 新鲜度分档：年龄 <6h→0、6–48h→1、>48h→2；打开 0→0、1→1、>=2→2；
 * 取较旧一档——被 NFC 打开过的新闻新鲜度下降。 */
static int freshness_tier(int64_t age_sec, uint8_t open_count)
{
    int age_tier  = (age_sec >= 48 * 3600) ? 2 : (age_sec >= 6 * 3600) ? 1 : 0;
    int open_tier = open_count >= 2 ? 2 : (open_count == 1 ? 1 : 0);
    return age_tier > open_tier ? age_tier : open_tier;
}

static uint16_t freshness_color(int tier)
{
    switch (tier) {
    case 1:  return BANNER_FRESH_YELLOW;
    case 2:  return BANNER_FRESH_RED;
    default: return BANNER_FRESH_GREEN;
    }
}

/* ---------- 排版（两遍：断行布局 + 字形光栅化） ---------- */

/* 取在 max_w 像素内能完整显示的最长前缀；按完整码点裁剪 */
static void fit_text(const lv_font_t *font, const char *text, int max_w,
                     char *out, size_t size)
{
    if (!out || size == 0) return;
    out[0] = '\0';
    if (!text || max_w <= 0) return;

    int width = 0;
    size_t used = 0;
    for (const char *p = text; *p; ) {
        const char *q = p;
        uint32_t cp = text_utf8_next(&q);
        int adv = lv_font_get_glyph_width(font, cp, 0);
        if (width + adv > max_w) break;

        size_t n = (size_t)(q - p);
        if (used + n + 1 > size) break;
        memcpy(out + used, p, n);
        used += n;
        width += adv;
        p = q;
    }
    out[used] = '\0';
}

/* 从 x 开始放置一段文字，超出 limit 时按整字裁剪 */
static int place_text(const lv_font_t *font, const char *text, int x, int limit,
                      int line, int8_t stock_index, uint16_t color, int y_shift,
                      int max_glyphs)
{
    int placed = 0;
    int pen = x;
    for (const char *p = text; *p && placed < max_glyphs; ) {
        const char *q = p;
        uint32_t cp = text_utf8_next(&q);
        int adv = lv_font_get_glyph_width(font, cp, 0);
        if (pen + adv > limit) break;

        uint32_t next = 0;
        if (*q) { const char *q2 = q; next = text_utf8_next(&q2); }
        /* 缺字形时跳过该字但继续后面的内容；表满时后续添加自然失败 */
        if (glyph_add(font, cp, next, pen, line, stock_index, color, y_shift)) placed++;
        pen += adv;
        p = q;
    }
    return placed;
}

/* 左侧股票窄栏：名称一行、涨跌幅一行，行情字形先入表（保证预算） */
static void place_stock_line(const lv_font_t *font,
                             const stock_quote_t *quotes, int count,
                             int x0, int width, int stock_line_h)
{
    if (count <= 0) return;
    const int cell_x = x0;
    const int cell_end = x0 + width;

    for (int i = 0; i < count; i++) {
        const char *name = quotes[i].alias[0] ? quotes[i].alias : quotes[i].name;
        if (name[0] == '\0') continue;

        char pct[16];
        format_change(quotes[i].change_bp, pct, sizeof(pct));

        char fitted[BANNER_STOCK_NAME_MAX];
        fit_text(font, name, width, fitted, sizeof(fitted));
        if (fitted[0] == '\0') continue;

        int name_w = text_width(font, fitted);
        int name_x = cell_x + (width - name_w) / 2;
        if (name_x < cell_x) name_x = cell_x;
        int used = place_text(font, fitted, name_x, cell_end,
                              0, (int8_t)i, 0xFFFF, 0, UI_STOCK_NAME_GLYPHS);

        int pct_w = text_width(font, pct);
        int pct_x = cell_x + (width - pct_w) / 2;
        if (pct_x < cell_x) pct_x = cell_x;
        place_text(font, pct, pct_x, cell_end,
                   0, (int8_t)i, stock_color(quotes[i].change_bp), stock_line_h,
                   UI_STOCK_GLYPHS - used);
    }
}

/* 全量排版（与旧 banner_prepare 同一条路径）：释放全部旧字形 →
 * 折行布局 → 行情先入表、标题后入表。调用方负责 dot 状态、滚动
 * 状态与重绘；dot_active 只影响标题首行笔位（给圆点让位）。
 * 字体行高检查在构建（prepare）时完成一次，本函数直接使用几何。 */
static bool layout_banner(const char *first_line, const char *title,
                          bool dot_active, const stock_snapshot_t *stocks,
                          int stock_count)
{
    const lv_font_t *font = cjk_font_get(BANNER_FONT_PX);
    if (!font) font = LV_FONT_DEFAULT;

    const int x_left = BANNER_TEXT_X0;
    const int max_w = BANNER_TEXT_W;

    glyphs_release_range(0, s_glyph_count);
    s_glyph_count = 0;
    s_stock_glyph_count = 0;
    s_stock_count = 0;
    s_line_count = 0;
    if (stock_count > 0 && !stocks) stock_count = 0;

    /* 时间与标题拼成待折行文本（时间独立一行，标题内部仍自动折行） */
    char text[BANNER_TEXT_MAX];
    size_t text_len = 0;
    text[0] = '\0';
    if (first_line[0]) {
        int n = snprintf(text, sizeof(text), "%s", first_line);
        if (n > 0 && (size_t)n < sizeof(text)) text_len = (size_t)n;
        else text[0] = '\0';
    }
    if (title[0]) {
        if (text_len > 0 && text_len + 1 < sizeof(text)) {
            text[text_len++] = '\n';
        }
        int n = snprintf(text + text_len, sizeof(text) - text_len, "%s", title);
        if (n < 0 || (size_t)n >= sizeof(text) - text_len) text_len = sizeof(text) - 1;
        else text_len += (size_t)n;
        text[text_len] = '\0';
    }

    /* 第一遍：按常规文本规则折行（拉丁词整体不拆、CJK 可逐字断行），
     * 记录每个字的笔位与所属行 */
    typedef struct { int16_t px; uint8_t line; const char *cp; } placed_t;
    static placed_t placed[UI_TITLE_GLYPHS];
    int placed_cnt = 0;
    int pending_space_w = 0;
    int line = 0;
    int pen_x = x_left;
    if (dot_active) pen_x = x_left + BANNER_FRESH_DOT_D + BANNER_FRESH_DOT_GAP;

    const char *p = text;
    while (*p && placed_cnt < UI_TITLE_GLYPHS) {
        /* 显式换行 */
        {
            const char *q0 = p;
            uint32_t c0 = text_utf8_next(&q0);
            if (c0 == '\n' || c0 == '\r') {
                p = q0;
                line++;
                pen_x = x_left;
                pending_space_w = 0;
                if (line >= BANNER_MAX_LINES) break;
                continue;
            }
            if (text_utf8_is_space(c0)) {
                pending_space_w += lv_font_get_glyph_width(font, c0, 0);
                p = q0;
                continue;
            }
        }

        /* 断行单元：CJK 单字，或一段连续非空白非 CJK 词 */
        const char *unit_start = p;
        const char *unit_end;
        {
            const char *q = p;
            uint32_t c = text_utf8_next(&q);
            if (text_utf8_is_cjk(c)) {
                unit_end = q;
            } else {
                const char *s = p;
                while (*s) {
                    const char *t = s;
                    uint32_t cc = text_utf8_next(&t);
                    if (text_utf8_is_space(cc) || text_utf8_is_cjk(cc) ||
                        cc == '\n' || cc == '\r') {
                        break;
                    }
                    s = t;
                }
                unit_end = s;
            }
        }

        /* 单元宽度 */
        int unit_w = 0;
        for (const char *s = unit_start; s < unit_end; ) {
            uint32_t c = text_utf8_next(&s);
            unit_w += lv_font_get_glyph_width(font, c, 0);
        }

        /* 放不下则整词换行（行首丢弃空白） */
        int sep = (pen_x > x_left) ? pending_space_w : 0;
        if (pen_x > x_left && pen_x + sep + unit_w > x_left + max_w) {
            line++;
            pen_x = x_left;
            sep = 0;
            if (line >= BANNER_MAX_LINES) break;
        }
        if (sep > 0) pen_x += sep;
        pending_space_w = 0;

        /* 放置单元内每个字；超长单词退化为逐字断行 */
        for (const char *s = unit_start; s < unit_end && placed_cnt < UI_TITLE_GLYPHS; ) {
            const char *t = s;
            uint32_t c = text_utf8_next(&t);
            int adv = lv_font_get_glyph_width(font, c, 0);

            if (pen_x > x_left && pen_x + adv > x_left + max_w) {
                line++;
                pen_x = x_left;
                if (line >= BANNER_MAX_LINES) break;
            }
            placed[placed_cnt].px = (int16_t)pen_x;
            placed[placed_cnt].line = (uint8_t)line;
            placed[placed_cnt].cp = s;
            placed_cnt++;

            pen_x += adv;
            s = t;
        }

        p = unit_end;
    }

    int used_lines = (placed_cnt > 0) ? (placed[placed_cnt - 1].line + 1) : 0;
    if (used_lines > BANNER_MAX_LINES) used_lines = BANNER_MAX_LINES;
    if (used_lines <= 0 && stock_count == 0) return false;

    /* 行情字形先入表：避免超长标题占满字形表后把行情挤掉 */
    if (stock_count > 0) {
        const lv_font_t *stock_font = cjk_font_get(BANNER_STOCK_FONT_PX);
        if (!stock_font) stock_font = font;

        s_stock_count = stock_count;
        s_stock_line_h = stock_font->line_height;
        s_stock_block_h = s_stock_line_h * 2;
        s_stock_block_top = (s_banner_h - s_stock_block_h) / 2;
        if (s_stock_block_top < 0) s_stock_block_top = 0;

        place_stock_line(stock_font, stocks->quotes, stock_count,
                         BANNER_STOCK_X0, BANNER_STOCK_W, s_stock_line_h);
    }
    s_stock_glyph_count = s_glyph_count;

    /* 第二遍：标题字形入表 */
    for (int i = 0; i < placed_cnt; i++) {
        const char *q = placed[i].cp;
        uint32_t cp = text_utf8_next(&q);
        uint32_t next = 0;
        if (*q) { const char *q2 = q; next = text_utf8_next(&q2); }
        glyph_add(font, cp, next, placed[i].px, placed[i].line, -1, 0xFFFF, 0);
    }

    if (s_glyph_count == 0) return false;

    s_line_count = used_lines > 0 ? used_lines : 1;
    return true;
}

/* ---------- 绘制（窗口内 buffer 坐标，直写 canvas 行） ---------- */

/* 分栏进度竖线的可见范围：0% 占满高度，100% 缩到中间消失 */
static bool progress_range(int *top, int *bottom)
{
    if (s_progress >= 100 || s_banner_h <= 0) return false;

    int height = (s_banner_h * (100 - s_progress) + 99) / 100;
    if (height <= 0) return false;

    const int center = s_banner_h / 2;
    *top = center - height / 2;
    *bottom = *top + height - 1;
    return true;
}

static void draw_progress_row(uint16_t *row, int y)
{
    int top, bottom;
    if (!progress_range(&top, &bottom)) return;
    if (y < top || y > bottom) return;

    const uint16_t color = swap16(BANNER_PROGRESS_COLOR);
    for (int x = BANNER_DIVIDER_X; x < BANNER_DIVIDER_X + BANNER_DIVIDER_W; x++) {
        row[x] = color;
    }
}

/* 将右侧当前行（滚动时叠加下一行）与左侧行情混合到一行 canvas 像素 */
static void draw_glyphs_row(uint16_t *row, int y)
{
    if (!s_active || s_line_h <= 0) return;

    const int base_cur = BANNER_PAD_Y - s_scroll;
    const int base_nxt = base_cur + s_line_h;
    const int cur = s_cur_line;
    const int nxt = s_scrolling ? ((s_cur_line + 1) % s_line_count) : -1;

    const int stock_nxt = (s_stock_scrolling && s_stock_count > 0)
        ? ((s_stock_cur + 1) % s_stock_count) : -1;
    const int stock_base_cur = s_stock_block_top - s_stock_scroll;
    const int stock_base_nxt = stock_base_cur + s_stock_block_h;

    for (int gi = 0; gi < s_glyph_count; gi++) {
        const banner_glyph_t *g = &s_glyphs[gi];
        int base;
        if (g->stock_index >= 0) {
            if (g->stock_index == s_stock_cur) base = stock_base_cur;
            else if (stock_nxt >= 0 && g->stock_index == stock_nxt) base = stock_base_nxt;
            else continue;
        } else if ((int)g->line == cur) {
            base = base_cur;
        } else if (nxt >= 0 && (int)g->line == nxt) {
            base = base_nxt;
        } else {
            continue;
        }

        int ly = y - (base + g->y_off);
        if (ly < 0 || ly >= g->h) continue;

        uint8_t cr = (g->color >> 11) & 0x1F;
        uint8_t cg = (g->color >> 5) & 0x3F;
        uint8_t cb = g->color & 0x1F;
        cr = (uint8_t)((cr << 3) | (cr >> 2));
        cg = (uint8_t)((cg << 2) | (cg >> 4));
        cb = (uint8_t)((cb << 3) | (cb >> 2));

        const uint8_t *line = g->bmp + (size_t)ly * g->stride;
        for (int col = 0; col < g->w; col++) {
            int x = g->x + col;
            if (x < 0 || x >= TFT_WIDTH) continue;
            uint8_t a = line[col];
            if (a == 0) continue;
            uint16_t real = swap16(row[x]);
            real = blend565(real, cr, cg, cb, a);
            row[x] = swap16(real);
        }
    }

    /* 新鲜度圆点：只属于 line 0，滚动时随首行一起位移 */
    if (s_dot_active && s_line_h > 0) {
        int dot_base;
        if (cur == 0) dot_base = base_cur;
        else if (nxt == 0) dot_base = base_nxt;
        else return;

        const int d = BANNER_FRESH_DOT_D;
        int ly = y - (dot_base + s_dot_y_off);
        if (ly < 0 || ly >= d) return;

        uint8_t cr = (uint8_t)(((s_dot_color >> 11) & 0x1F) << 3);
        uint8_t cg = (uint8_t)(((s_dot_color >> 5) & 0x3F) << 2);
        uint8_t cb = (uint8_t)((s_dot_color & 0x1F) << 3);

        for (int col = 0; col < d; col++) {
            int x = s_dot_x0 + col;
            if (x < 0 || x >= TFT_WIDTH) continue;
            uint8_t a = s_dot_bmp[ly * d + col];
            if (a == 0) continue;
            uint16_t bg = swap16(row[x]);
            row[x] = swap16(blend565(bg, cr, cg, cb, a));
        }
    }
}

/* 用缓存的背景底图 + 当前滚动偏移重绘整个 banner 窗口到 canvas */
static void redraw(void)
{
    if (!s_active || !s_canvas_buf) return;

    for (int y = 0; y < s_banner_h; y++) {
        uint16_t *row = &s_canvas_buf[y * TFT_WIDTH];
        memcpy(row, &s_bg_buf[y * TFT_WIDTH], sizeof(uint16_t) * TFT_WIDTH);
        draw_glyphs_row(row, y);
        draw_progress_row(row, y);
    }
    if (s_canvas) lv_obj_invalidate(s_canvas);
}

/* 进度竖线变化时只重绘窄列，避免整窗刷新 */
static void redraw_progress_column(void)
{
    if (!s_active || !s_canvas_buf) return;

    for (int y = 0; y < s_banner_h; y++) {
        uint16_t *row = &s_canvas_buf[y * TFT_WIDTH];
        memcpy(&row[BANNER_DIVIDER_X], &s_bg_buf[y * TFT_WIDTH + BANNER_DIVIDER_X],
               sizeof(uint16_t) * BANNER_DIVIDER_W);
        draw_progress_row(row, y);
    }
    if (s_canvas) lv_obj_invalidate(s_canvas);
}

/* ---------- 滚动节奏（与旧实现一致，由 lv_timer 驱动） ---------- */

/* 行情内容比对：count 与每条名称/别名/涨跌幅完全一致才算无变化。
 * BLE 在场等高频状态事件会让 set_stocks 被反复调用，无变化时必须
 * 在这里挡掉，避免滚动过程被无关重排打断。 */
static bool stocks_equal(const stock_snapshot_t *a, const stock_snapshot_t *b,
                         int b_count)
{
    if ((int)a->count != b_count) return false;
    if (b_count == 0) return true;
    for (int i = 0; i < b_count; i++) {
        if (strcmp(a->quotes[i].name, b->quotes[i].name) != 0) return false;
        if (strcmp(a->quotes[i].alias, b->quotes[i].alias) != 0) return false;
        if (a->quotes[i].change_bp != b->quotes[i].change_bp) return false;
    }
    return true;
}

/* 应用待生效行情：与构建同一条全量排版路径；此时两栏都处于停留期，
 * 屏幕无动画，重排耗时与块位置重置对用户不可见。 */
static void apply_pending_stocks(void)
{
    s_stocks_pending_valid = false;
    int count = s_stocks_pending->count;
    if (!layout_banner(s_saved_first, s_saved_title, s_dot_active,
                       s_stocks_pending, count)) {
        /* 副本与行情全空：保持 banner 空表纯背景 */
        redraw();
        return;
    }
    memcpy(s_stocks_applied, s_stocks_pending, sizeof(stock_snapshot_t));
    s_stock_cur = 0;
    s_stock_scroll = 0;
    s_stock_scrolling = false;
    redraw();
    ESP_LOGI(TAG, "行情重排（静止期）：%d 个行情，共 %d 字形",
             s_stock_count, s_glyph_count);
}

static void tick(lv_timer_t *timer)
{
    (void)timer;
    if (!s_active) return;

    /* 行情变化只在两栏都停留的窗口应用（错开半周期后每轮约 1.25s） */
    if (s_stocks_pending_valid && !s_scrolling && !s_stock_scrolling) {
        apply_pending_stocks();
        return;
    }

    const int64_t now = esp_timer_get_time();
    bool dirty = false;

    /* 右侧时间/标题逐行滚动 */
    if (s_line_count > 1) {
        if (s_scrolling) {
            int64_t el = now - s_scroll_start_us;
            if (el >= (int64_t)BANNER_SCROLL_MS * 1000) {
                s_cur_line = (s_cur_line + 1) % s_line_count;
                s_scroll = 0;
                s_scrolling = false;
                s_hold_start_us = now;
            } else {
                s_scroll = (int)((int64_t)s_line_h * el / ((int64_t)BANNER_SCROLL_MS * 1000));
            }
            dirty = true;
        } else if (now - s_hold_start_us >= (int64_t)BANNER_HOLD_MS * 1000) {
            s_scrolling = true;
            s_scroll_start_us = now;
            s_scroll = 0;
        }
    }

    /* 左侧行情按块滚动 */
    if (s_stock_count > 1) {
        if (s_stock_scrolling) {
            int64_t el = now - s_stock_scroll_start_us;
            if (el >= (int64_t)BANNER_SCROLL_MS * 1000) {
                s_stock_cur = (s_stock_cur + 1) % s_stock_count;
                s_stock_scroll = 0;
                s_stock_scrolling = false;
                s_stock_hold_start_us = now;
            } else {
                s_stock_scroll = (int)((int64_t)s_stock_block_h * el /
                                       ((int64_t)BANNER_SCROLL_MS * 1000));
            }
            dirty = true;
        } else if (now - s_stock_hold_start_us >= (int64_t)BANNER_HOLD_MS * 1000) {
            s_stock_scrolling = true;
            s_stock_scroll_start_us = now;
            s_stock_scroll = 0;
        }
    }

    if (dirty) redraw();
}

/* ---------- 构建与释放 ---------- */

void banner_view_reset(void)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_canvas) {
        lv_obj_delete(s_canvas);
        s_canvas = NULL;
    }
    glyphs_release_range(0, s_glyph_count);
    glyphs_reset_state();
    s_stocks_pending_valid = false;
}

void banner_view_prepare(lv_obj_t *parent, const banner_content_t *content,
                         const stock_snapshot_t *stocks, const uint16_t *frame)
{
    uint64_t started = esp_timer_get_time();
    banner_view_reset();
    if (!parent) return;
    if (!buffers_ready()) return;

    const char *time = content && content->time ? content->time : "";
    const char *title = content && content->title ? content->title : "";
    int stock_count = stocks ? stocks->count : 0;
    if (stock_count < 0) stock_count = 0;
    if (stock_count > UI_STOCK_MAX) stock_count = UI_STOCK_MAX;

    const lv_font_t *font = cjk_font_get(BANNER_FONT_PX);
    if (!font) font = LV_FONT_DEFAULT;
    int line_h = font->line_height;
    if (line_h <= 0 || line_h + 2 * BANNER_PAD_Y > BANNER_MAX_H) {
        ESP_LOGW(TAG, "字体行高 %d 异常，banner 不可用", line_h);
        return;
    }

    s_line_h = line_h;
    s_banner_h = line_h + 2 * BANNER_PAD_Y;
    if (s_banner_h > BANNER_MAX_H) s_banner_h = BANNER_MAX_H;

    const int x_left = BANNER_TEXT_X0;

    /* 首行文本：绝对时间；有新鲜度时换成相对文案 + 圆点。
     * dot 状态在排版前设置（layout 只用它决定首行笔位让出圆点） */
    char fresh_text[BANNER_FRESH_TEXT_MAX];
    const char *first_line = time;
    if (content && content->has_freshness) {
        format_age(content->age_sec, fresh_text, sizeof(fresh_text));
        first_line = fresh_text;
        s_dot_active = true;
        s_dot_color = freshness_color(freshness_tier(content->age_sec, content->open_count));
        s_dot_x0 = x_left;
        s_dot_y_off = (line_h - BANNER_FRESH_DOT_D) / 2;
    }

    /* 内容副本：行情增量刷新时重排标题与行情使用，文案保持稳定 */
    snprintf(s_saved_first, sizeof(s_saved_first), "%s", first_line);
    snprintf(s_saved_title, sizeof(s_saved_title), "%s", title);

    if (!layout_banner(s_saved_first, s_saved_title, s_dot_active, stocks, stock_count)) {
        s_saved_first[0] = '\0';
        s_saved_title[0] = '\0';
        return;
    }

    s_active = true;
    s_cur_line = 0;
    s_scroll = 0;

    /* 记录生效行情快照：set_stocks 的变化检测基准；构建即最新，清 pending */
    s_stocks_applied->count = (uint8_t)stock_count;
    if (stock_count > 0 && stocks) {
        memcpy(s_stocks_applied->quotes, stocks->quotes,
               sizeof(stock_quote_t) * (size_t)stock_count);
    }
    s_stocks_pending_valid = false;

    /* 背景底图：从当前内容帧一次性捕获（叠加深色半透明）；
     * 无帧时回退纯色，对应旧 paint_solid 语义（0x203040 → RGB565） */
    if (frame) {
        /* banner 贴屏幕底边对齐；评价条出现时以 z 序直接盖在 banner 上 */
        const int frame_y0 = TFT_HEIGHT - s_banner_h;
        for (int y = 0; y < s_banner_h; y++) {
            const uint16_t *src = &frame[(frame_y0 + y) * TFT_WIDTH];
            uint16_t *dst = &s_bg_buf[y * TFT_WIDTH];
            for (int x = 0; x < TFT_WIDTH; x++) {
                uint16_t real = swap16(src[x]);
                real = blend565(real, 0, 0, 0, BANNER_BG_ALPHA);
                dst[x] = swap16(real);
            }
        }
    } else {
        const uint16_t color565 = (uint16_t)(((0x20 >> 3) << 11)
                                             | ((0x30 >> 2) << 5)
                                             | (0x40 >> 3));
        for (int i = 0; i < BANNER_BG_PIXELS; i++) s_bg_buf[i] = swap16(color565);
    }

    /* canvas：banner 唯一 LVGL 部件，像素由本模块直写、经 LVGL 管线上屏 */
    s_canvas = lv_canvas_create(parent);
    lv_canvas_set_buffer(s_canvas, s_canvas_buf, TFT_WIDTH, s_banner_h,
                         LV_COLOR_FORMAT_RGB565_SWAPPED);
    lv_obj_set_pos(s_canvas, 0, TFT_HEIGHT - s_banner_h);

    redraw();

    const int64_t now_us = esp_timer_get_time();
    s_hold_start_us = now_us;
    s_scroll_start_us = now_us;
    /* 行情滚动与标题错开半个停留周期，避免两栏同时滚动 */
    s_stock_hold_start_us = now_us - (int64_t)BANNER_HOLD_MS * 1000 / 2;
    s_stock_scroll_start_us = s_stock_hold_start_us;
    s_timer = lv_timer_create(tick, 20, NULL);

    ESP_LOGI(TAG, "banner 构建：%d 行标题，%d 个行情，高 %d，%d 字形，耗时 %ums",
             s_line_count, s_stock_count, s_banner_h, s_glyph_count,
             (unsigned)((now_us - started) / 1000));
}

void banner_view_set_progress(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    if (percent == s_progress) return;
    s_progress = percent;
    redraw_progress_column();
}

void banner_view_set_stocks(const stock_snapshot_t *stocks)
{
    if (!s_active || !s_glyphs || !s_stocks_applied || !s_stocks_pending) return;
    int count = stocks ? stocks->count : 0;
    if (count < 0) count = 0;
    if (count > UI_STOCK_MAX) count = UI_STOCK_MAX;

    /* 无变化：高频状态事件（BLE 在场等）的重复调用在此挡掉 */
    if (stocks_equal(s_stocks_applied, stocks, count)) return;

    /* 有变化：存 pending，等两栏都停留的窗口再应用；滚动过程
     * 中不会有任何数据重排插入（旧实现行情只在重建时应用） */
    s_stocks_pending->count = (uint8_t)count;
    if (count > 0) {
        memcpy(s_stocks_pending->quotes, stocks->quotes,
               sizeof(stock_quote_t) * (size_t)count);
    }
    s_stocks_pending_valid = true;
}

void banner_view_set_red_up(bool red_up)
{
    if (s_red_up == red_up) return;
    s_red_up = red_up;
    if (!s_active || !s_stocks_applied || !s_stocks_pending) return;
    /* 配色变化需要重排左栏：把已生效快照重新入队，
     * 在两栏静止的窗口走全量排版（颜色差异足以触发重排）。 */
    memcpy(s_stocks_pending, s_stocks_applied, sizeof(stock_snapshot_t));
    s_stocks_pending_valid = true;
}
