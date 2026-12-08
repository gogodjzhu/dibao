#ifndef UI_ANIMATION_H
#define UI_ANIMATION_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 所有接口只允许应用/UI 所有者任务调用 */
void ui_animation_init(void);
void ui_animation_task(void);
void ui_animation_show_loading(void);
void ui_animation_show_error(void);
/* 后端返回 204 且当前无画面时的等待提示；已有画面时不要调用 */
void ui_animation_show_no_content(void);
void ui_animation_show_no_network(const char *ap_ssid);
typedef struct {
    const char *firmware;
    const char *ssid;
    const char *ip;
    const char *backend_url;
} ui_connecting_info_t;
void ui_animation_show_connecting(const ui_connecting_info_t *info);

/* 配对/绑定向导。state 与 app_link_state_t 数值一致：
 * 0 offline, 1 setup, 2 registering, 3 pairing, 4 bound, 5 error。 */
typedef struct {
    int state;
    const char *server_url;
    const char *code;
    const char *user_name;
    const char *device_name;
    const char *message;
} ui_pairing_info_t;
void ui_animation_show_pairing(const ui_pairing_info_t *info);
/* 配对完成后释放 30px 配对码字体；调用前必须已切换到其他界面。 */
void ui_animation_release_pairing_fonts(void);

void ui_animation_prepare_image_mode(void);
/* 底部 2px 被评分/提交条覆盖后必须失效，下一次进度更新才会恢复 */
void ui_animation_invalidate_bottom_bar(void);
/* 更新 banner 中间进度竖线，并清理底部评分/提交条 */
void ui_animation_update_progress(int percent);
void ui_animation_show_rating_bar(int rating);
void ui_animation_show_submit_bar(bool success);
/* 内容页右上角番茄角标；text 为空时隐藏。active 为 true 时绿色。 */
void ui_animation_show_focus_badge(const char *text, bool active);
#ifdef __cplusplus
}
#endif
#endif
