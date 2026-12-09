#ifndef PORTAL_H
#define PORTAL_H
/* 配网门户适配器：SPA 路由与 JSON 契约不变；命令进事件总线、状态读快照。 */
#include <esp_http_server.h>

#ifdef __cplusplus
extern "C" {
#endif

httpd_handle_t portal_start(void);
void portal_stop(httpd_handle_t server);

#ifdef __cplusplus
}
#endif
#endif
