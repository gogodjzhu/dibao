#ifndef APP_CONFIG_H
#define APP_CONFIG_H

#include "config_model.h"
#include <esp_err.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_CONFIG_LOADED = 0,
    APP_CONFIG_CREATED,
    APP_CONFIG_SAVED,
    APP_CONFIG_INVALID_RETAINED,
    APP_CONFIG_READ_FAILED,
    APP_CONFIG_STORAGE_UNAVAILABLE,
    APP_CONFIG_STATE_COUNT
} app_config_state_t;

typedef struct {
    app_config_state_t state;
} app_config_status_t;

esp_err_t app_config_init(void);
void app_config_get_active(app_config_t *out);
void app_config_get_saved(app_config_t *out);
void app_config_get_status(app_config_status_t *out);
const char *app_config_state_name(app_config_state_t state);
bool app_config_is_degraded(void);

/* 配置变更序号：注册、服务器地址、WiFi 等保存后递增，控制器据此重新同步。 */
uint32_t app_config_generation(void);

esp_err_t app_config_save(const app_config_t *config);
esp_err_t app_config_save_wifi(const char *ssid, const char *password);
/* 只保存服务器地址；地址变化清空旧令牌强制重新注册（展示/专注/行情
 * 等设备配置由服务端整包下发，不再经门户）。 */
esp_err_t app_config_save_server(const char *api_base_url);
esp_err_t app_config_save_registration(const char *device_id, const char *device_token);
esp_err_t app_config_clear_registration(void);
esp_err_t app_config_clear_wifi(void);
/* 清除全部配置（恢复出厂）；调用方负责重启。 */
esp_err_t app_config_reset_all(void);

#ifdef __cplusplus
}
#endif
#endif
