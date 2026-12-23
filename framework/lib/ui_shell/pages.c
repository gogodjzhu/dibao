/* 非内容页实现：旧 ui_animation 对应页面的移植（视觉不变）。 */
#include "pages.h"
#include "banner_view.h"
#include "board_config.h"
#include "cjk_font.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <string.h>

#define TFT_WIDTH DISPLAY_WIDTH
#define TFT_HEIGHT DISPLAY_HEIGHT

void pages_reset_screen(void)
{
    banner_view_reset();
    /* 清屏前终止全部动画：LVGL 删除对象不清理其动画，
     * 旋转 spinner/滚动条携带的动画会对已释放内存继续执行。 */
    lv_anim_delete(NULL, NULL);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1a1a2e), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
}

static lv_obj_t *cjk_label(lv_obj_t *parent, const char *text, int size, uint32_t color,
                           int x, int y, int width, lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);
    const lv_font_t *font = size > 0 ? cjk_font_get(size) : NULL;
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

void pages_build_boot(void)
{
    pages_reset_screen();
    lv_obj_t *spinner = lv_spinner_create(lv_screen_active());
    lv_obj_set_size(spinner, 60, 60);
    lv_obj_align(spinner, LV_ALIGN_CENTER, 0, 0);
}

void pages_build_error(void)
{
    pages_reset_screen();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x2d0a0a), LV_PART_MAIN);
}

void pages_build_night(void)
{
    pages_reset_screen();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
}

void pages_build_no_content(void)
{
    pages_reset_screen();
    lv_obj_t *scr = lv_screen_active();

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

void pages_build_no_network(const char *ap_ssid)
{
    pages_reset_screen();
    lv_obj_t *scr = lv_screen_active();

    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1a1400), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    lv_obj_t *circle = lv_obj_create(scr);
    lv_obj_set_size(circle, 100, 100);
    lv_obj_align(circle, LV_ALIGN_CENTER, 0, -10);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(circle, lv_color_hex(0xf39c12), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(circle, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(circle, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(circle, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(circle, false);

    static lv_point_precise_t pts_line[2] = {{50, 20}, {50, 58}};
    lv_obj_t *line = lv_line_create(circle);
    lv_line_set_points(line, pts_line, 2);
    lv_obj_set_style_line_color(line, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_obj_set_style_line_width(line, 8, LV_PART_MAIN);
    lv_obj_set_style_line_rounded(line, true, LV_PART_MAIN);
    lv_obj_set_pos(line, 0, 0);

    lv_obj_t *dot = lv_obj_create(circle);
    lv_obj_set_size(dot, 10, 10);
    lv_obj_set_pos(dot, 45, 68);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(dot, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(dot, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(dot, false);

    lv_obj_t *label1 = lv_label_create(scr);
    lv_label_set_text(label1, "Connect to WiFi hotspot:");
    lv_obj_set_style_text_color(label1, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_obj_align(label1, LV_ALIGN_CENTER, 0, 55);

    lv_obj_t *label2 = lv_label_create(scr);
    lv_label_set_text_fmt(label2, "SSID: %s", ap_ssid ? ap_ssid : "");
    lv_obj_set_style_text_color(label2, lv_color_hex(0xf39c12), LV_PART_MAIN);
    lv_obj_align(label2, LV_ALIGN_CENTER, 0, 80);

    lv_obj_t *label3 = lv_label_create(scr);
    lv_label_set_text(label3, "Open: 192.168.4.1");
    lv_obj_set_style_text_color(label3, lv_color_hex(0x888888), LV_PART_MAIN);
    lv_obj_align(label3, LV_ALIGN_CENTER, 0, 105);
}

static void connecting_add_row(lv_obj_t *scr, int y, const char *label_text, const char *value)
{
    lv_obj_t *lb = lv_label_create(scr);
    lv_label_set_text(lb, label_text);
    lv_obj_set_style_text_color(lb, lv_color_hex(0x8a8a9a), LV_PART_MAIN);
    lv_obj_set_pos(lb, 14, y);

    lv_obj_t *val = lv_label_create(scr);
    lv_label_set_text(val, (value && value[0]) ? value : "-");
    lv_obj_set_style_text_color(val, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_label_set_long_mode(val, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(val, 234);
    lv_obj_set_pos(val, 72, y);
}

void pages_build_connecting(const char *firmware, const char *ssid,
                            const char *ip, const char *backend_url)
{
    pages_reset_screen();
    lv_obj_t *scr = lv_screen_active();

    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    lv_obj_t *spinner = lv_spinner_create(scr);
    lv_obj_set_size(spinner, 40, 40);
    lv_obj_set_pos(spinner, 14, 12);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Connecting to server...");
    lv_obj_set_style_text_color(title, lv_color_hex(0xffffff), LV_PART_MAIN);
    lv_obj_set_pos(title, 66, 25);

    lv_obj_t *line = lv_obj_create(scr);
    lv_obj_set_size(line, 292, 1);
    lv_obj_set_pos(line, 14, 64);
    lv_obj_set_style_bg_color(line, lv_color_hex(0x333344), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(line, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(line, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(line, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(line, false);

    connecting_add_row(scr, 74,  "FW",   firmware);
    connecting_add_row(scr, 104, "SSID", ssid);
    connecting_add_row(scr, 134, "IP",   ip);
    connecting_add_row(scr, 164, "URL",  backend_url);
}

void pages_build_pairing(const link_snapshot_t *link)
{
    pages_reset_screen();
    lv_obj_t *scr = lv_screen_active();
    int state = link ? link->state : 0;
    lv_obj_set_style_bg_color(scr, lv_color_hex(state == LINK_ERROR ? 0x2d0a0a : 0x101828), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    cjk_label(scr, state == LINK_REGISTERING ? "正在连接"
                  : state == LINK_ERROR ? "需要处理" : "绑定设备",
              18, 0xffffff, 0, 10, TFT_WIDTH, LV_TEXT_ALIGN_CENTER);

    const char *code = link ? link->pairing_code : NULL;
    const char *server = link ? link->server_url : NULL;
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

        cjk_label(scr, "配对码", 14, 0x9aa4b2, 146, 50, 160, LV_TEXT_ALIGN_LEFT);
        lv_obj_t *code_label = cjk_label(scr, code, 30, 0xffffff, 146, 66, 160, LV_TEXT_ALIGN_LEFT);
        lv_obj_set_style_text_letter_space(code_label, 3, LV_PART_MAIN);
        cjk_label(scr, link->message[0] ? link->message : "打开 dibao App 输入配对码",
                  14, 0xd0d5dd, 146, 112, 160, LV_TEXT_ALIGN_LEFT);
        cjk_label(scr, server, 14, 0x667085, 146, 158, 160, LV_TEXT_ALIGN_LEFT);
        cjk_label(scr, "手机扫码打开 App，或直接输入配对码", 14, 0x667085,
                  0, 210, TFT_WIDTH, LV_TEXT_ALIGN_CENTER);
    } else {
        lv_obj_t *spinner = lv_spinner_create(scr);
        lv_obj_set_size(spinner, 52, 52);
        lv_obj_align(spinner, LV_ALIGN_CENTER, 0, -22);
        cjk_label(scr, link && link->message[0] ? link->message : "等待网络…",
                  14, 0xd0d5dd, 20, 154, TFT_WIDTH - 40, LV_TEXT_ALIGN_CENTER);
        if (server && server[0]) {
            cjk_label(scr, server, 14, 0x667085, 20, 198, TFT_WIDTH - 40, LV_TEXT_ALIGN_CENTER);
        }
    }
}
