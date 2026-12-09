# 系统服务：时间、配置、重启守卫、观测与 WiFi 适配器桥。
idf_component_register(
    SRCS "time_service.c" "config_service.c" "restart_guard.c" "sys_wifi.c" "metrics.c"
    INCLUDE_DIRS "."
    REQUIRES kernel app_config wifi net_pool
    PRIV_REQUIRES esp_timer esp_hw_support esp_system log freertos)
