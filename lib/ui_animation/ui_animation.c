/**
 * @file ui_animation.c
 * @brief LVGL 页面与底栏；屏幕传输由 display_driver 负责
 */

#include <esp_log.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <stdio.h>
#include <string.h>

#include "lv_conf.h"
#include "lvgl.h"
#include "ui_animation.h"
#include "cjk_font.h"
#include "display_driver.h"
#include "board_config.h"
#include "banner.h"

static const char *TAG = "UI";
#define TFT_WIDTH DISPLAY_WIDTH
#define TFT_HEIGHT DISPLAY_HEIGHT
#define CHUNK_HEIGHT 10
#define BUF_SIZE (TFT_WIDTH * CHUNK_HEIGHT * 2)
static lv_display_t *s_disp;
/* 双缓冲优先放 PSRAM：BLE 控制器只能使用内部 RAM，把静态内部缓冲让出来。
 * PSRAM 分配失败时退回单个内部缓冲。 */
static uint8_t *s_buf1;
static uint8_t *s_buf2;
static uint8_t s_buf_fallback[BUF_SIZE];
static lv_obj_t *s_spinner;
static lv_obj_t *s_focus_badge;
static lv_obj_t *s_focus_label;
static char s_focus_text[24];

static void lvgl_flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    ESP_ERROR_CHECK(display_driver_write(area->x1, area->y1,
        area->x2 - area->x1 + 1, area->y2 - area->y1 + 1, (const uint16_t *)pixels));
    lv_display_flush_ready(display);
}

/* ---------- LVGL 初始化 ---------- */

static uint32_t ui_clock_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void lvgl_init(void)
{
    lv_init();
    lv_tick_set_cb(ui_clock_ms);

    s_disp = lv_display_create(TFT_WIDTH, TFT_HEIGHT);
    lv_display_set_flush_cb(s_disp, lvgl_flush_cb);
    /* SPI DMA 不能直接读 PSRAM；PSRAM 缓冲会触发运行时 bounce buffer 分配，
     * BLE 初始化后内部 RAM 不足。这里使用 6.4KB 内部单缓冲，保证显示稳定。 */
    s_buf1 = s_buf_fallback;
    s_buf2 = NULL;
    lv_display_set_buffers(s_disp, s_buf1, s_buf2, BUF_SIZE,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    ESP_LOGI(TAG, "LVGL 缓冲: 内部单缓冲");

    /* RGB565_SWAPPED 解决 SPI MSB/LSB 字节序 */
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565_SWAPPED);

    ESP_LOGI(TAG, "LVGL v%d.%d.%d 初始化完成，显示 %dx%d",
             LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH,
             TFT_WIDTH, TFT_HEIGHT);
}

/* ---------- 内部辅助：清空屏幕并重置组件引用 ---------- */

static void ui_reset_screen(void)
{
    banner_release();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    s_spinner = NULL;
    s_focus_badge = NULL;
    s_focus_label = NULL;
    s_focus_text[0] = '\0';
    /* 深色背景 */
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1a1a2e), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
}

/* ---------- 公开 API 实现 ---------- */

void ui_animation_init(void)
{
    ESP_ERROR_CHECK(display_driver_init());
    lvgl_init();

    /* 加载中文子集字体（从 font flash 分区 mmap），失败不致命，回退默认字体 */
    cjk_font_init();

    /* 初始显示空白深色背景 */
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1a1a2e), LV_PART_MAIN);

    ESP_LOGI(TAG, "UI 初始化完成，空闲堆：%ld bytes", esp_get_free_heap_size());
}

void ui_animation_show_loading(void)
{
    ui_reset_screen();

    /* Spinner 居中 */
    s_spinner = lv_spinner_create(lv_screen_active());
    lv_obj_set_size(s_spinner, 60, 60);
    lv_obj_align(s_spinner, LV_ALIGN_CENTER, 0, 0);
}

void ui_animation_show_error(void)
{
    ui_reset_screen();

    lv_obj_t *scr = lv_screen_active();

    /* 红色背景提示错误 */
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x2d0a0a), LV_PART_MAIN);
}

void ui_animation_show_no_content(void)
{
    ui_reset_screen();

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1a1a2e), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    lv_obj_t *label = lv_label_create(scr);
    const lv_font_t *font = cjk_font_get(18);
    if (font) {
        lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
        lv_label_set_text(label, "暂无符合兴趣的内容");
    } else {
        /* 字体分区不可用时回退英文，避免默认字体显示乱码 */
        lv_label_set_text(label, "No content available");
    }
    lv_obj_set_style_text_color(label, lv_color_hex(0xcccccc), LV_PART_MAIN);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, 280);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(label, LV_ALIGN_CENTER, 0, 0);
}

void ui_animation_task(void)
{
    lv_timer_handler();
}

/* ---------- 新增接口实现 ---------- */

void ui_animation_show_no_network(const char *ap_ssid)
{
    ui_reset_screen();

    lv_obj_t *scr = lv_screen_active();

    /* 黄色背景 */
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1a1400), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    /* 黄色圆形 */
    lv_obj_t *circle = lv_obj_create(scr);
    lv_obj_set_size(circle, 100, 100);
    lv_obj_align(circle, LV_ALIGN_CENTER, 0, -10);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(circle, lv_color_hex(0xf39c12), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(circle, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(circle, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(circle, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(circle, false);

    /* 感叹号竖线：从 (50,20) → (50,58) */
    static lv_point_precise_t pts_line[2] = {{50, 20}, {50, 58}};
    lv_obj_t *line = lv_line_create(circle);
    lv_line_set_points(line, pts_line, 2);
    lv_obj_set_style_line_color(line, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_obj_set_style_line_width(line, 8, LV_PART_MAIN);
    lv_obj_set_style_line_rounded(line, true, LV_PART_MAIN);
    lv_obj_set_pos(line, 0, 0);

    /* 感叹号圆点：小圆圈在底部 */
    lv_obj_t *dot = lv_obj_create(circle);
    lv_obj_set_size(dot, 10, 10);
    lv_obj_set_pos(dot, 45, 68);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(dot, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dot, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(dot, false);

    /* 文字说明：热点名称和配网地址 */
    lv_obj_t *label1 = lv_label_create(scr);
    lv_label_set_text(label1, "Connect to WiFi hotspot:");
    lv_obj_set_style_text_color(label1, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_obj_align(label1, LV_ALIGN_CENTER, 0, 55);

    lv_obj_t *label2 = lv_label_create(scr);
    lv_label_set_text_fmt(label2, "SSID: %s", ap_ssid);
    lv_obj_set_style_text_color(label2, lv_color_hex(0xf39c12), LV_PART_MAIN);
    lv_obj_align(label2, LV_ALIGN_CENTER, 0, 80);

    lv_obj_t *label3 = lv_label_create(scr);
    lv_label_set_text(label3, "Open: 192.168.4.1");
    lv_obj_set_style_text_color(label3, lv_color_hex(0x888888), LV_PART_MAIN);
    lv_obj_align(label3, LV_ALIGN_CENTER, 0, 105);
}

/* 在连接过渡画面上添加一行「标签 + 数值」信息（左灰标签、右白数值） */
static void connecting_add_row(lv_obj_t *scr, int y, const char *label, const char *value)
{
    lv_obj_t *lb = lv_label_create(scr);
    lv_label_set_text(lb, label);
    lv_obj_set_style_text_color(lb, lv_color_hex(0x8a8a9a), LV_PART_MAIN);
    lv_obj_set_pos(lb, 14, y);

    lv_obj_t *val = lv_label_create(scr);
    lv_label_set_text(val, (value && value[0]) ? value : "-");
    lv_obj_set_style_text_color(val, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_label_set_long_mode(val, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(val, 234);
    lv_obj_set_pos(val, 72, y);
}

void ui_animation_show_connecting(const ui_connecting_info_t *info)
{
    ui_reset_screen();

    lv_obj_t *scr = lv_screen_active();

    /* 黑色背景 */
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    /* 顶部：spinner 与提示文字水平并排，节省纵向空间给信息列表 */
    lv_obj_t *spinner = lv_spinner_create(scr);
    lv_obj_set_size(spinner, 40, 40);
    lv_obj_set_pos(spinner, 14, 12);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Connecting to server...");
    lv_obj_set_style_text_color(title, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_obj_set_pos(title, 66, 25);

    /* 分隔线 */
    lv_obj_t *line = lv_obj_create(scr);
    lv_obj_set_size(line, 292, 1);
    lv_obj_set_pos(line, 14, 64);
    lv_obj_set_style_bg_color(line, lv_color_hex(0x333344), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(line, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(line, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(line, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(line, false);

    /* 信息列表：固件版本 / 当前 SSID / 设备 IP / 后端地址 */
    connecting_add_row(scr, 74,  "FW",   (info ? info->firmware    : NULL));
    connecting_add_row(scr, 104, "SSID", (info ? info->ssid        : NULL));
    connecting_add_row(scr, 134, "IP",   (info ? info->ip          : NULL));
    connecting_add_row(scr, 164, "URL",  (info ? info->backend_url : NULL));

    /* 驱动 LVGL 渲染一帧，确保画面更新 */
    ui_animation_task();
}

/* 底部 2px 仅用于评分条/提交结果条；进度改由 banner 中间竖线表示 */
static int s_progress_percent = -1;

static void write_row(int x, int y, const uint16_t *pixels, int width)
{
    ESP_ERROR_CHECK(display_driver_write(x, y, width, 1, pixels));
}

static void draw_bottom_bar(const uint16_t *row)
{
    write_row(0, TFT_HEIGHT - 2, row, TFT_WIDTH);
    write_row(0, TFT_HEIGHT - 1, row, TFT_WIDTH);
}

static void draw_bottom_idle(void)
{
    uint16_t row[TFT_WIDTH];
    for (int x = 0; x < TFT_WIDTH; x++) row[x] = 0x0000;
    draw_bottom_bar(row);
}

void ui_animation_invalidate_bottom_bar(void)
{
    s_progress_percent = -1;
}

void ui_animation_update_progress(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    /* 画面上别无变化时跳过 SPI 写入，只有内容变化或被覆盖后才重绘 */
    if (percent == s_progress_percent) return;
    banner_set_progress(percent);
    draw_bottom_idle();   /* 评分/提交条结束后恢复黑色底边 */
    s_progress_percent = percent;
}

static lv_obj_t *pair_label(lv_obj_t *parent, const char *text, int size, uint32_t color,
                            int x, int y, int width, lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);
    const lv_font_t *font = cjk_font_get(size);
    if (font) lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
    lv_label_set_text(label, text ? text : "");
    lv_obj_set_style_text_color(label, lv_color_hex(color), LV_PART_MAIN);
    if (width > 0) {
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(label, width);
        lv_obj_set_style_text_align(label, align, LV_PART_MAIN);
    }
    lv_obj_set_pos(label, x, y);
    return label;
}

void ui_animation_show_pairing(const ui_pairing_info_t *info)
{
    ui_reset_screen();
    lv_obj_t *scr = lv_screen_active();
    int state = info ? info->state : 0;
    lv_obj_set_style_bg_color(scr, lv_color_hex(state == 5 ? 0x2d0a0a : 0x101828), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    pair_label(scr, state == 2 ? "正在连接" : state == 5 ? "需要处理" : "绑定设备",
               18, 0xffffff, 0, 10, TFT_WIDTH, LV_TEXT_ALIGN_CENTER);

    const char *code = info ? info->code : NULL;
    const char *server = info ? info->server_url : NULL;
    if (code && code[0] && server && server[0]) {
        char url[384];
        snprintf(url, sizeof(url), "%s/pair?code=%s", server, code);
        lv_obj_t *qr = lv_qrcode_create(scr);
        lv_qrcode_set_size(qr, 96);
        lv_qrcode_set_dark_color(qr, lv_color_black());
        lv_qrcode_set_light_color(qr, lv_color_white());
        if (lv_qrcode_update(qr, url, strlen(url)) != LV_RESULT_OK) {
            lv_obj_delete(qr);
        } else {
            lv_obj_set_pos(qr, 14, 48);
        }

        pair_label(scr, "配对码", 14, 0x9aa4b2, 146, 50, 160, LV_TEXT_ALIGN_LEFT);
        lv_obj_t *code_label = pair_label(scr, code, 30, 0xffffff, 146, 66, 160, LV_TEXT_ALIGN_LEFT);
        lv_obj_set_style_text_letter_space(code_label, 3, LV_PART_MAIN);
        pair_label(scr, info->message && info->message[0] ? info->message : "登录用户平台后输入配对码",
                   14, 0xd0d5dd, 146, 112, 160, LV_TEXT_ALIGN_LEFT);
        pair_label(scr, server, 14, 0x667085, 146, 158, 160, LV_TEXT_ALIGN_LEFT);
        pair_label(scr, "手机扫码，或访问服务器 /pair", 14, 0x667085,
                   0, 210, TFT_WIDTH, LV_TEXT_ALIGN_CENTER);
    } else {
        s_spinner = lv_spinner_create(scr);
        lv_obj_set_size(s_spinner, 52, 52);
        lv_obj_align(s_spinner, LV_ALIGN_CENTER, 0, -22);
        pair_label(scr, info && info->message && info->message[0] ? info->message : "等待网络…",
                   14, 0xd0d5dd, 20, 154, TFT_WIDTH - 40, LV_TEXT_ALIGN_CENTER);
        if (server && server[0]) pair_label(scr, server, 14, 0x667085,
                   20, 198, TFT_WIDTH - 40, LV_TEXT_ALIGN_CENTER);
    }
}

void ui_animation_release_pairing_fonts(void)
{
    /* 配对成功后 30px 配对码和 14px 提示字体不再使用；14px 在需要行情时
     * 会由 banner 重新按需创建。释放它们给 BLE 与 TLS 让出堆。 */
    cjk_font_release(30);
    cjk_font_release(14);
}

void ui_animation_prepare_image_mode(void)
{
    ui_reset_screen();
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(0x000000), LV_PART_MAIN);
    /* 先完成 LVGL 的整屏刷新，此后图片、标题和底栏由同一任务直接绘制 */
    lv_refr_now(s_disp);
    ui_animation_invalidate_bottom_bar();
}

/* ---------- 评价指示条（直接写 TFT，复用底部 2px 区域） ---------- */

/**
 * @brief 显示评分指示条
 *
 * sel = 0：无评价，全暗（5段均为暗灰）
 * sel = 1-5：对应评分，前 sel 段点亮，颜色从红渐变到绿
 *   1分=红(0xE74C3C)  2分=橙(0xE67E22)  3分=黄(0xF1C40F)
 *   4分=浅绿(0x2ECC71) 5分=绿(0x27AE60)
 * 每段宽 64px（320 / 5），底部 2px 行（y:238, y:239）
 */
void ui_animation_show_rating_bar(int sel)
{
    /* 将 24bit RGB 转为 RGB565 大端序（字节交换） */
    #define RGB24_TO_565_SWAPPED(c) ({ \
        uint8_t _r = ((c) >> 16) & 0xFF; \
        uint8_t _g = ((c) >>  8) & 0xFF; \
        uint8_t _b = ((c)      ) & 0xFF; \
        uint16_t _v = ((_r & 0xF8) << 8) | ((_g & 0xFC) << 3) | (_b >> 3); \
        (uint16_t)((_v >> 8) | (_v << 8)); \
    })

    /* 6 个状态的颜色（0=暗，1-5 从红到绿） */
    static const uint32_t SCORE_COLORS[6] = {
        0x333333,   /* 0: 暗灰（无评价） */
        0xE74C3C,   /* 1: 红 */
        0xE67E22,   /* 2: 橙 */
        0xF1C40F,   /* 3: 黄 */
        0x2ECC71,   /* 4: 浅绿 */
        0x27AE60,   /* 5: 绿 */
    };

    /* 每段宽度（5段均分 320px） */
    static const int SEG_W = TFT_WIDTH / 5;  /* 64px */

    uint16_t dim_color = RGB24_TO_565_SWAPPED(0x333333);

    /* 构建 320px 宽的行缓冲区 */
    uint16_t row[TFT_WIDTH];
    for (int seg = 0; seg < 5; seg++) {
        /* sel > 0 且当前段在评分范围内（seg < sel），则点亮；否则暗灰 */
        uint16_t color;
        if (sel > 0 && seg < sel) {
            color = RGB24_TO_565_SWAPPED(SCORE_COLORS[seg + 1]);
        } else {
            color = dim_color;
        }
        int x_start = seg * SEG_W;
        int x_end   = (seg == 4) ? TFT_WIDTH : x_start + SEG_W;  /* 最后一段补齐余数 */
        for (int x = x_start; x < x_end; x++) row[x] = color;
    }

    /* 直接写 TFT 底部两行（y:238, y:239），进度条状态随之失效 */
    draw_bottom_bar(row);
    ui_animation_invalidate_bottom_bar();

    #undef RGB24_TO_565_SWAPPED
}

/* ---------- 评分提交结果状态栏（直接写 TFT，复用底部 2px 区域） ---------- */

/**
 * @brief 显示评分提交结果状态栏
 *
 * 全行填充单一颜色覆盖底部 2px：
 *   success=true  → 全绿 0x2ECC71
 *   success=false → 全红 0xE74C3C
 */
void ui_animation_show_submit_bar(bool success)
{
    /* 将 24bit RGB 转为 RGB565 大端序（字节交换） */
    #define RGB24_TO_565_SWAPPED(c) ({ \
        uint8_t _r = ((c) >> 16) & 0xFF; \
        uint8_t _g = ((c) >>  8) & 0xFF; \
        uint8_t _b = ((c)      ) & 0xFF; \
        uint16_t _v = ((_r & 0xF8) << 8) | ((_g & 0xFC) << 3) | (_b >> 3); \
        (uint16_t)((_v >> 8) | (_v << 8)); \
    })

    uint16_t color = success
        ? RGB24_TO_565_SWAPPED(0x2ECC71)   /* 绿：成功 */
        : RGB24_TO_565_SWAPPED(0xE74C3C);  /* 红：失败 */

    uint16_t row[TFT_WIDTH];
    for (int x = 0; x < TFT_WIDTH; x++) row[x] = color;

    draw_bottom_bar(row);
    ui_animation_invalidate_bottom_bar();

    #undef RGB24_TO_565_SWAPPED
}

/* ---------- 内容页番茄角标（LVGL 对象覆盖在直接绘制的图片上） ---------- */

void ui_animation_show_focus_badge(const char *text, bool active)
{
    if (!text || !text[0]) {
        if (s_focus_badge) {
            lv_obj_delete(s_focus_badge);
            s_focus_badge = NULL;
            s_focus_label = NULL;
        }
        s_focus_text[0] = '\0';
        return;
    }

    if (!s_focus_badge) {
        lv_obj_t *badge = lv_obj_create(lv_screen_active());
        if (!badge) return;
        lv_obj_set_size(badge, 112, 24);
        lv_obj_align(badge, LV_ALIGN_TOP_RIGHT, -6, 6);
        lv_obj_set_style_bg_color(badge, lv_color_hex(0x0b1220), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(badge, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(badge, 8, LV_PART_MAIN);
        lv_obj_set_style_pad_all(badge, 0, LV_PART_MAIN);
        lv_obj_set_scrollable(badge, false);

        lv_obj_t *label = lv_label_create(badge);
        if (!label) {
            lv_obj_delete(badge);
            return;
        }
        const lv_font_t *font = cjk_font_get(18);
        if (font) lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
        lv_obj_set_style_text_color(label, lv_color_hex(active ? 0x2ecc71 : 0x9aa4b2), LV_PART_MAIN);
        lv_obj_center(label);
        s_focus_badge = badge;
        s_focus_label = label;
        s_focus_text[0] = '\0';
    }

    if (strcmp(s_focus_text, text) != 0) {
        snprintf(s_focus_text, sizeof(s_focus_text), "%s", text);
        if (s_focus_label) {
            lv_label_set_text(s_focus_label, s_focus_text);
            lv_obj_set_style_text_color(s_focus_label,
                lv_color_hex(active ? 0x2ecc71 : 0x9aa4b2), LV_PART_MAIN);
        }
    }
}
