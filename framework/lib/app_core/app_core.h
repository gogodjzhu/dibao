#ifndef APP_CORE_H
#define APP_CORE_H
/* 组合根：装配端口/服务/页面，只做启动顺序与异常兜底，不含业务判断。 */
#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化全部组件；失败返回错误码 */
esp_err_t app_core_start(void);
/* 事件泵 + LVGL 主循环，永不返回 */
void app_core_run(void);

#ifdef __cplusplus
}
#endif
#endif
