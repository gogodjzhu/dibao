# 组合根：装配端口、系统服务、领域服务与展示层。
idf_component_register(
    SRCS "app_core.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys net_broker net_pool media link_svc content_svc market_svc focus_svc
              config_sync device_config
              display_port ui_shell portal dev_console
              app_config nvs_manager wifi ble_presence sit_reminder cjk_font button_input board_led
    PRIV_REQUIRES esp_timer esp_system esp_hw_support freertos log heap esp_http_server)
