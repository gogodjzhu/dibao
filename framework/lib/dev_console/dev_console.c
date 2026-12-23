/* 开发控制台实现：每行一条命令，命令翻译成事件或适配器调用。
 * 输出仅包含非敏感状态（服务器地址、设备号、SSID 名），凭证一律不回显。 */
#include "dev_console.h"
#include "app_config.h"
#include "config_service.h"
#include "device_config.h"
#include "event_bus.h"
#include "kernel.h"
#include "net_api.h"
#include "restart_guard.h"
#include "wifi_manager.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>
#include <string.h>

static void cmd_help(void)
{
    printf("命令: wifi <ssid> <pass> | server <url> | testurl <url> | press | enroll | refresh | restart | reset | status | help\n");
}

static void cmd_status(void)
{
    app_config_t config;
    app_config_get_active(&config);
    wifi_info_t wifi;
    wifi_manager_get_snapshot(&wifi);
    printf("wifi=%s status=%d ip=%s\n", config.wifi_ssid, wifi.status, wifi.ip);
    printf("server=%s device=%s token=%s\n", config.api_base_url,
           config.device_id, config.device_token[0] ? "set" : "none");
    /* 设备配置整包摘要（服务端权威）：版本与轮播间隔 */
    device_cfg_t device_cfg;
    device_config_get(&device_cfg);
    printf("cfg=v%u interval=%us flip=%u\n", (unsigned)device_cfg.version,
           (unsigned)device_cfg.display.next_interval_sec,
           (unsigned)device_cfg.display.flip);
}

static void handle_line(char *line)
{
    /* 去掉行尾 */
    line[strcspn(line, "\r\n")] = '\0';
    while (*line == ' ') line++;
    if (!line[0]) return;

    if (strncmp(line, "wifi ", 5) == 0) {
        char ssid[33] = "", pass[65] = "";
        if (sscanf(line + 5, "%32s %64s", ssid, pass) >= 1 && ssid[0]) {
            esp_err_t err = wifi_manager_apply_credentials(ssid, pass);
            printf("wifi %s\n", err == ESP_OK ? "ok" : esp_err_to_name(err));
        } else {
            printf("usage: wifi <ssid> <pass>\n");
        }
    } else if (strncmp(line, "server ", 7) == 0) {
        char url[CONFIG_URL_MAX];
        if (sscanf(line + 7, "%255s", url) == 1 && config_model_http_url(url)) {
            /* 只保存服务器地址；地址变化清空令牌重新注册 */
            esp_err_t err = app_config_save_server(url);
            printf("server %s（仅当地址变化时清空令牌并重新注册）\n", err == ESP_OK ? "ok" : esp_err_to_name(err));
        } else {
            printf("usage: server <http://host:port>\n");
        }
    } else if (strcmp(line, "press") == 0) {
        evt_button_t button = {.timestamp_ms = (int64_t)kernel_now()};
        event_publish_payload(EVT_BUTTON, &button, sizeof(button));
        printf("button injected\n");
    } else if (strcmp(line, "enroll") == 0) {
        event_publish_payload(EVT_CMD_BLE_ENROLL, NULL, 0);
        printf("enroll requested\n");
    } else if (strcmp(line, "refresh") == 0) {
        event_publish_payload(EVT_CMD_PAIRING_REFRESH, NULL, 0);
        printf("pairing refresh requested\n");
    } else if (strcmp(line, "restart") == 0) {
        event_publish_payload(EVT_CMD_RESTART, NULL, 0);
        printf("restarting...\n");
    } else if (strcmp(line, "reset") == 0) {
        event_publish_payload(EVT_CMD_FACTORY_RESET, NULL, 0);
        printf("factory reset...\n");
    } else if (strncmp(line, "testurl ", 8) == 0) {
        char url[CONFIG_URL_MAX];
        if (sscanf(line + 8, "%255s", url) == 1 && config_model_http_url(url)) {
            /* 诊断探测走一次性句柄，不与网络任务的复用句柄竞争；
             * 从活动配置拷贝保证 schema 校验通过，只覆盖目标地址 */
            app_config_t probe;
            app_config_get_active(&probe);
            snprintf(probe.api_base_url, sizeof(probe.api_base_url), "%s", url);
            char health[CONFIG_URL_MAX];
            net_result_t result = {.error = ESP_ERR_INVALID_ARG};
            if (config_model_health_url(&probe, health, sizeof(health))) {
                result = http_transport_probe(health, 8000);
            }
            printf("health: err=%s HTTP=%d\n", esp_err_to_name(result.error), result.http_status);
        } else {
            printf("usage: testurl <http://host:port>\n");
        }
    } else if (strcmp(line, "status") == 0) {
        cmd_status();
    } else if (strcmp(line, "help") == 0) {
        cmd_help();
    } else {
        printf("unknown command\n");
        cmd_help();
    }
    fflush(stdout);
}

static void console_task(void *arg)
{
    (void)arg;
    char line[192];
    printf("dev console ready（输入 help 查看命令）\n");
    fflush(stdout);
    for (;;) {
        if (fgets(line, sizeof(line), stdin)) {
            handle_line(line);
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

esp_err_t dev_console_start(void)
{
    static bool started;
    if (started) return ESP_OK;
    if (xTaskCreate(console_task, "dev_console", 4096, NULL, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    started = true;
    return ESP_OK;
}
