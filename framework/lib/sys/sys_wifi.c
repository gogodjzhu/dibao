/* WiFi 适配器桥实现：领域服务只读 STATE_SYSTEM，不再 include wifi_manager。 */
#include "sys_wifi.h"
#include "event_bus.h"
#include "state_store.h"
#include "system_state.h"
#include "wifi_manager.h"

#include <string.h>

static system_state_t s_state;

void sys_wifi_init(void)
{
    wifi_info_t wifi;
    wifi_manager_get_snapshot(&wifi);
    s_state = (system_state_t){
        .online = wifi.status == WIFI_STATUS_CONNECTED,
        .wifi_status = (uint8_t)wifi.status,
        .wifi_mode = (uint8_t)wifi.mode,
    };
    snprintf(s_state.ssid, sizeof(s_state.ssid), "%s", wifi.ssid);
    snprintf(s_state.ip, sizeof(s_state.ip), "%s", wifi.ip);
    snprintf(s_state.ap_ssid, sizeof(s_state.ap_ssid), "%s", wifi.ap_ssid);
    state_publish(SYSTEM_STATE_DOMAIN, &s_state, sizeof(s_state));
}

void sys_wifi_tick(void)
{
    wifi_info_t wifi;
    wifi_manager_get_snapshot(&wifi);

    bool online = wifi.status == WIFI_STATUS_CONNECTED;
    bool changed = online != s_state.online
        || (uint8_t)wifi.status != s_state.wifi_status
        || (uint8_t)wifi.mode != s_state.wifi_mode
        || strcmp(wifi.ssid, s_state.ssid) != 0
        || strcmp(wifi.ip, s_state.ip) != 0;
    if (!changed) return;

    s_state.online = online;
    s_state.wifi_status = (uint8_t)wifi.status;
    s_state.wifi_mode = (uint8_t)wifi.mode;
    snprintf(s_state.ssid, sizeof(s_state.ssid), "%s", wifi.ssid);
    snprintf(s_state.ip, sizeof(s_state.ip), "%s", wifi.ip);
    state_publish(SYSTEM_STATE_DOMAIN, &s_state, sizeof(s_state));

    evt_wifi_changed_t payload = {.status = (uint8_t)wifi.status, .mode = (uint8_t)wifi.mode};
    event_publish_payload(EVT_WIFI_CHANGED, &payload, sizeof(payload));
}
