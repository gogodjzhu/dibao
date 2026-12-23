# 配网门户适配器：命令进总线、状态读快照；平台操作走适配器。
idf_component_register(
    SRCS "portal.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys app_config wifi ble_presence sit_reminder net_api
              link_svc content_svc focus_svc config_sync device_config display_port
    PRIV_REQUIRES esp_http_server esp_wifi spiffs json heap esp_timer freertos log esp_common)
