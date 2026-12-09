#ifndef DEV_CONSOLE_H
#define DEV_CONSOLE_H
/*
 * 开发控制台：USB-Serial/JTAG 上的极简行命令，供自动化联调驱动完整流程
 * （配置 WiFi/后端、注入按键、触发配对）。绝不回显或打印任何凭证。
 */
#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t dev_console_start(void);

#ifdef __cplusplus
}
#endif
#endif
