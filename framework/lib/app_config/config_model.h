#ifndef CONFIG_MODEL_H
#define CONFIG_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* dibao 设备配置 schema：不迁移旧项目键，首次启动生成默认配置。 */
#define APP_CONFIG_SCHEMA 2
#define CONFIG_URL_MAX 256
#define CONFIG_DEVICE_MAX 64
#define CONFIG_TOKEN_MAX 128

typedef struct {
    uint32_t schema_version;
    /* 后端根地址，例如 http://192.168.1.10:8088 */
    char api_base_url[CONFIG_URL_MAX];
    /* 后端签发的公开设备标识与设备令牌 */
    char device_id[CONFIG_DEVICE_MAX];
    char device_token[CONFIG_TOKEN_MAX];
    char wifi_ssid[33];
    char wifi_password[65];
    /* 屏幕方向：0 正常，1 整屏 180° 翻转 */
    uint8_t display_flip;
    /* 每条内容展示时长；0 使用编译期默认值 */
    uint32_t next_interval_ms;
} app_config_t;

/* 校验整份配置；空后端地址、空令牌是合法的未初始化状态。 */
bool config_model_validate(const app_config_t *config);
/* 解析 NVS 中的 schema 2 JSON；失败时不修改 out。 */
bool config_model_parse(const char *json, app_config_t *out);
/* 序列化整份配置；include_wifi=false 时不写 WiFi 密码。 */
char *config_model_json(const app_config_t *config, bool include_wifi);

bool config_model_next_url(const app_config_t *config, char *out, size_t size);
bool config_model_stocks_url(const app_config_t *config, char *out, size_t size);
bool config_model_rating_url(const app_config_t *config, uint32_t item_id, char *out, size_t size);
bool config_model_register_url(const app_config_t *config, char *out, size_t size);
bool config_model_me_url(const app_config_t *config, char *out, size_t size);
bool config_model_pairing_url(const app_config_t *config, char *out, size_t size);
bool config_model_pairing_refresh_url(const app_config_t *config, char *out, size_t size);
bool config_model_health_url(const app_config_t *config, char *out, size_t size);
bool config_model_pomodoro_url(const app_config_t *config, char *out, size_t size);
bool config_model_pomodoro_state_url(const app_config_t *config, char *out, size_t size);
bool config_model_pomodoro_sessions_url(const app_config_t *config, char *out, size_t size);

bool config_model_http_url(const char *url);
/* 由芯片 MAC 生成稳定的硬件标识，作为后端设备注册的唯一键。 */
bool config_model_hardware_id(const uint8_t mac[6], char *out, size_t size);

#ifdef __cplusplus
}
#endif
#endif
