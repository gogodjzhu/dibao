/* 配置服务实现：app_config 的代际变化转成事件，读路径统一走这里。 */
#include "config_service.h"
#include "app_config.h"
#include "event_bus.h"
#include "time_service.h"

#include <string.h>

static uint32_t s_generation;

void config_service_init(void)
{
    s_generation = app_config_generation();
}

void config_service_tick(void)
{
    uint32_t generation = app_config_generation();
    if (generation == s_generation) return;
    s_generation = generation;
    evt_config_changed_t payload = {.generation = generation};
    event_publish_payload(EVT_CONFIG_CHANGED, &payload, sizeof(payload));
}

void config_service_get(app_config_t *out)
{
    if (out) app_config_get_active(out);
}

bool config_service_https_ready(void)
{
    app_config_t config;
    config_service_get(&config);
    if (strncmp(config.api_base_url, "https://", 8) != 0) return true;
    return time_service_valid();
}
