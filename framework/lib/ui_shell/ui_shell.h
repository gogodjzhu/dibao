#ifndef UI_SHELL_H
#define UI_SHELL_H
/* 页面路由：订阅状态域事件自动切页；驱动 LVGL 的自适应刷新节拍。
 * 展示层只读快照、只订阅事件，不调用任何领域函数。 */
#ifdef __cplusplus
extern "C" {
#endif

void ui_shell_init(void);

#ifdef __cplusplus
}
#endif
#endif
