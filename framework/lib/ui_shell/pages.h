#ifndef PAGES_H
#define PAGES_H
/* 各非内容页的构建：全部经 LVGL 合成，由 display_port 唯一写屏。 */
#include "link_svc.h"

#ifdef __cplusplus
extern "C" {
#endif

void pages_build_boot(void);
void pages_build_no_network(const char *ap_ssid);
void pages_build_connecting(const char *firmware, const char *ssid,
                            const char *ip, const char *backend_url);
void pages_build_pairing(const link_snapshot_t *link);
void pages_build_no_content(void);
void pages_build_error(void);
/* 每次构建前清屏并停掉 banner 节奏 */
void pages_reset_screen(void);

#ifdef __cplusplus
}
#endif
#endif
