/* 内容页实现。
 * 帧槽由 media 提供（RGB565 SWAPPED 整帧），LVGL 同格式 blit 后经
 * display_port 写屏——UI 任务零解码零排版，只做指针交换与部件刷新。 */
#include "page_content.h"
#include "banner_view.h"
#include "board_config.h"
#include "cjk_font.h"
#include "content_fsm.h"
#include "kernel.h"
#include "media.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <lvgl.h>
#include <stdio.h>
#include <string.h>

/* 三元评价条 3 段颜色：0=底色（未选），1=赞（绿），2=中立（黄），3=踩（红） */
static const uint32_t REACTION_COLORS[4] = {
    0x333333, 0x2ECC71, 0xF1C40F, 0xE74C3C,
};

static lv_obj_t *s_image;
static lv_image_dsc_t s_frame_dsc[MEDIA_SLOTS];
static lv_obj_t *s_bar_row;
static lv_obj_t *s_bar_segments[3];
static lv_obj_t *s_badge;
static lv_obj_t *s_badge_label;
static char s_badge_text[24];
static lv_obj_t *s_reminder;
static uint32_t s_shown_item;
static int8_t s_shown_slot;
static bool s_built;

/* ---------- 久坐提醒全屏红纱 ---------- */

/* 提醒屏参数：单一警报红、不透明（半透明实测每帧 253ms——RGB565_SWAPPED
 * 下全屏混合无优化路径，弃用）；炸弹式硬闪——红屏亮 2 秒、灭 2 秒
 * （灭相露出内容图/banner），整周期 4 秒；持续到离开判定成立。 */
#define REMINDER_VEIL_OPA LV_OPA_COVER
#define REMINDER_RED 0xE53935
#define REMINDER_BLINK_ON_MS 2000
#define REMINDER_BLINK_OFF_MS 2000

static lv_obj_t *s_reminder_title;
static lv_obj_t *s_reminder_clock;
static lv_obj_t *s_reminder_action;
static char s_reminder_clock_text[16];
static lv_timer_t *s_reminder_blink_timer;

static void build_frame_dscs(void)
{
    for (int i = 0; i < MEDIA_SLOTS; i++) {
        s_frame_dsc[i].header.w = DISPLAY_WIDTH;
        s_frame_dsc[i].header.h = DISPLAY_HEIGHT;
        s_frame_dsc[i].header.cf = LV_COLOR_FORMAT_RGB565_SWAPPED;
        s_frame_dsc[i].data = media_frame_ptr((uint8_t)i);
        s_frame_dsc[i].data_size = (uint32_t)DISPLAY_WIDTH * DISPLAY_HEIGHT * 2;
    }
}

static void build_bottom_bar(void)
{
    /* 底部 2px：三元评价条（赞/中立/踩）/ 提交结果条共用 */
    s_bar_row = lv_obj_create(lv_screen_active());
    lv_obj_set_size(s_bar_row, DISPLAY_WIDTH, DISPLAY_BAR_HEIGHT);
    lv_obj_set_pos(s_bar_row, 0, DISPLAY_HEIGHT - DISPLAY_BAR_HEIGHT);
    lv_obj_set_style_bg_opa(s_bar_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_bar_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_bar_row, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar_row, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(s_bar_row, false);
    lv_obj_set_hidden(s_bar_row, true);

    int seg_w = DISPLAY_WIDTH / 3;
    for (int i = 0; i < 3; i++) {
        s_bar_segments[i] = lv_obj_create(s_bar_row);
        lv_obj_set_size(s_bar_segments[i], i == 2 ? DISPLAY_WIDTH - seg_w * 2 : seg_w,
                        DISPLAY_BAR_HEIGHT);
        lv_obj_set_pos(s_bar_segments[i], seg_w * i, 0);
        lv_obj_set_style_bg_color(s_bar_segments[i], lv_color_hex(0x333333), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_bar_segments[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_bar_segments[i], 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_bar_segments[i], 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(s_bar_segments[i], 0, LV_PART_MAIN);
        lv_obj_set_scrollable(s_bar_segments[i], false);
    }
}

static void build_badge(void)
{
    s_badge = lv_obj_create(lv_screen_active());
    lv_obj_set_size(s_badge, 112, 24);
    lv_obj_align(s_badge, LV_ALIGN_TOP_RIGHT, -6, 6);
    lv_obj_set_style_bg_color(s_badge, lv_color_hex(0x0b1220), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_badge, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_badge, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_badge, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_badge, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(s_badge, false);
    lv_obj_set_hidden(s_badge, true);

    s_badge_label = lv_label_create(s_badge);
    const lv_font_t *font = cjk_font_get(18);
    if (font) lv_obj_set_style_text_font(s_badge_label, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_badge_label, lv_color_hex(0x9aa4b2), LV_PART_MAIN);
    lv_obj_center(s_badge_label);
    s_badge_text[0] = '\0';
}

static void apply_bar(const content_snapshot_t *content)
{
    if (!s_bar_row) return;
    /* 提交期间保持评价条定格：选定档的高亮原样保留到请求完成，
     * 成功/失败后切反馈条，消除"色条消失到绿条出现"的网络往返空档。 */
    if (content->view == APP_RATING || content->view == APP_SUBMITTING) {
        lv_obj_set_hidden(s_bar_row, false);
        int sel = content->rating;   /* 1=赞，2=中立，3=踩；0=未选 */
        if (sel < 0) sel = 0;
        if (sel > 3) sel = 3;
        for (int i = 0; i < 3; i++) {
            uint32_t color = (sel > 0 && i == sel - 1) ? REACTION_COLORS[sel] : REACTION_COLORS[0];
            lv_obj_set_style_bg_color(s_bar_segments[i], lv_color_hex(color), LV_PART_MAIN);
        }
    } else if (content->view == APP_FEEDBACK) {
        lv_obj_set_hidden(s_bar_row, false);
        uint32_t color = content->submit_ok ? 0x2ECC71 : 0xE74C3C;
        for (int i = 0; i < 3; i++) {
            lv_obj_set_style_bg_color(s_bar_segments[i], lv_color_hex(color), LV_PART_MAIN);
        }
    } else {
        lv_obj_set_hidden(s_bar_row, true);
    }
}

static void apply_badge(const focus_snapshot_t *focus)
{
    if (!s_badge) return;
    if (!focus || !focus->badge[0]) {
        if (!lv_obj_is_hidden(s_badge)) {
            lv_obj_set_hidden(s_badge, true);
            s_badge_text[0] = '\0';
        }
        return;
    }
    lv_obj_set_hidden(s_badge, false);
    if (strcmp(s_badge_text, focus->badge) != 0) {
        snprintf(s_badge_text, sizeof(s_badge_text), "%s", focus->badge);
        lv_label_set_text(s_badge_label, s_badge_text);
        lv_obj_set_style_text_color(s_badge_label,
            lv_color_hex(focus->badge_active ? 0x2ecc71 : 0x9aa4b2), LV_PART_MAIN);
        lv_obj_center(s_badge_label);
    }
}

/* 炸弹式硬闪：红屏亮灭交替、单色无渐变，灭相露出内容图/banner。
 * 可见性完全由本 timer 拥有——apply 每秒也会跑，但闪起来之后不再碰 hidden。 */
static void reminder_blink_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_reminder) return;
    if (lv_obj_is_hidden(s_reminder)) {
        /* 灭相结束：盖回红屏，进入亮相。 */
        lv_obj_set_hidden(s_reminder, false);
        lv_timer_set_period(s_reminder_blink_timer, REMINDER_BLINK_ON_MS);
    } else {
        /* 亮相期满：露出内容。 */
        lv_obj_set_hidden(s_reminder, true);
        lv_timer_set_period(s_reminder_blink_timer, REMINDER_BLINK_OFF_MS);
    }
}

static void reminder_blink_start(void)
{
    if (s_reminder_blink_timer) return;
    s_reminder_blink_timer = lv_timer_create(reminder_blink_cb, REMINDER_BLINK_ON_MS, NULL);
}

static void reminder_blink_stop(void)
{
    if (!s_reminder_blink_timer) return;
    lv_timer_delete(s_reminder_blink_timer);
    s_reminder_blink_timer = NULL;
}

static void build_reminder(void)
{
    /* 久坐提醒全屏警报：单一红色硬闪（亮/灭交替），灭相露出内容；
     * 中央秒表每秒跳动制造倒计时紧迫感；人走开（离开判定成立）即整体消失。 */
    s_reminder = lv_obj_create(lv_screen_active());
    lv_obj_set_size(s_reminder, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_obj_align(s_reminder, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_color(s_reminder, lv_color_hex(REMINDER_RED), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_reminder, REMINDER_VEIL_OPA, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_reminder, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_reminder, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_reminder, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(s_reminder, false);
    lv_obj_set_hidden(s_reminder, true);

    s_reminder_title = lv_label_create(s_reminder);
    const lv_font_t *title_font = cjk_font_get(20);
    if (title_font) lv_obj_set_style_text_font(s_reminder_title, title_font, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_reminder_title, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_label_set_text(s_reminder_title, "已连续在场");
    lv_obj_align(s_reminder_title, LV_ALIGN_TOP_MID, 0, 46);

    s_reminder_clock = lv_label_create(s_reminder);
    const lv_font_t *clock_font = cjk_font_get(48);
    if (clock_font) lv_obj_set_style_text_font(s_reminder_clock, clock_font, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_reminder_clock, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_label_set_text(s_reminder_clock, "00:00");
    lv_obj_align(s_reminder_clock, LV_ALIGN_CENTER, 0, -6);

    s_reminder_action = lv_label_create(s_reminder);
    const lv_font_t *action_font = cjk_font_get(24);
    if (action_font) lv_obj_set_style_text_font(s_reminder_action, action_font, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_reminder_action, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_label_set_text(s_reminder_action, "该起身活动了");
    lv_obj_align(s_reminder_action, LV_ALIGN_CENTER, 0, 42);

    s_reminder_clock_text[0] = '\0';
}

static void apply_reminder(const focus_snapshot_t *focus)
{
    if (!s_reminder) return;
    /* 正式语义：久坐阈值触发后全屏红色硬闪，人走开（离开判定成立）即消失。 */
    bool show = focus && focus->reminding;
    if (show) {
        if (!s_reminder_blink_timer) {
            /* 首次显示：亮相即刻开始，之后的亮灭节奏完全交给 blink timer
             * （apply 每秒都会跑，不得在灭相窗口里把屏盖回来）。 */
            lv_obj_set_hidden(s_reminder, false);
            reminder_blink_start();
        }
        /* 中央秒表从角标文案（“专注 mm:ss”）截取，随每秒的角标刷新跳动。 */
        if (s_reminder_clock && focus) {
            const char *clock = strstr(focus->badge, "专注 ");
            if (clock) clock += sizeof("专注 ") - 1;
            else clock = "00:00";
            if (strcmp(clock, s_reminder_clock_text) != 0) {
                snprintf(s_reminder_clock_text, sizeof(s_reminder_clock_text), "%s", clock);
                lv_label_set_text(s_reminder_clock, s_reminder_clock_text);
            }
        }
    } else {
        reminder_blink_stop();
        if (!lv_obj_is_hidden(s_reminder)) {
            lv_obj_set_hidden(s_reminder, true);
        }
    }
}

void page_content_build(void)
{
    banner_view_reset();
    lv_anim_delete(NULL, NULL);
    /* 硬闪 timer 引用即将被 clean 的对象，必须先停掉再清屏。 */
    reminder_blink_stop();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x203040), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    s_image = NULL;
    s_shown_item = 0;
    s_shown_slot = -1;
    s_built = true;
    build_frame_dscs();
    build_bottom_bar();
    build_badge();
    build_reminder();
}

void page_content_apply(const content_snapshot_t *content,
                        const stock_snapshot_t *market,
                        const focus_snapshot_t *focus)
{
    if (!s_built || !content) return;

    /* 诊断开关：LEAK_BISECT 定义时跳过全部页面重建/部件更新，
     * 用于区分 PSRAM 斜率来自 LVGL 翻动还是协议/解码路径。 */
#ifdef LEAK_BISECT
    (void)market; (void)focus;
    static int64_t last_log;
    int64_t now = (int64_t)kernel_now();
    if (content->item_id && now - last_log > 30000) {
        last_log = now;
        ESP_LOGW("BISECT", "跳过页面重建 item=%u PSRAM %u", content->item_id,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
    return;
#endif

    /* 条目或帧变化：重建图像与 banner（每次切图只发生一次整屏重绘） */
    if (content->item_id != s_shown_item || content->frame_slot != s_shown_slot) {
        s_shown_item = content->item_id;
        s_shown_slot = content->frame_slot;

        if (s_image) {
            lv_obj_delete(s_image);
            s_image = NULL;
        }
        lv_obj_t *scr = lv_screen_active();
        if (content->frame_slot >= 0 && content->frame_slot < MEDIA_SLOTS
            && s_frame_dsc[content->frame_slot].data) {
            lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), LV_PART_MAIN);
            s_image = lv_image_create(scr);
            lv_image_set_src(s_image, &s_frame_dsc[content->frame_slot]);
            lv_obj_set_pos(s_image, 0, 0);
        } else {
            lv_obj_set_style_bg_color(scr, lv_color_hex(0x203040), LV_PART_MAIN);
        }

        banner_content_t banner = {
            .time = content->published_at,
            .title = content->title,
            .has_freshness = content->freshness_known,
            .age_sec = content->age_sec,
            .open_count = content->open_count,
        };
        /* 背景底图取自当前内容帧（RGB565_SWAPPED 整帧）；无帧回退纯色 */
        const uint16_t *frame = NULL;
        if (content->frame_slot >= 0 && content->frame_slot < MEDIA_SLOTS) {
            frame = (const uint16_t *)media_frame_ptr((uint8_t)content->frame_slot);
        }
        banner_view_prepare(scr, &banner, market, frame);
        /* 翻页重建整屏图像会追加为顶层，把 build 时创建的评价条与角标
         * 全部盖住（后创建者在上）；这里提回最顶层，保证翻页后仍可见。
         * 久坐提醒横幅最后提层，保持最高优先级的视觉提示。 */
        if (s_bar_row) lv_obj_move_to_index(s_bar_row, -1);
        if (s_badge) lv_obj_move_to_index(s_badge, -1);
        if (s_reminder) lv_obj_move_to_index(s_reminder, -1);
    } else if (market && s_shown_item) {
        /* 行情更新：仅重建左栏 */
        banner_view_set_stocks(market);
    }

    banner_view_set_progress(content->progress);
    apply_bar(content);
    apply_badge(focus);
    apply_reminder(focus);
}
