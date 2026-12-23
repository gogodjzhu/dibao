# 配置同步服务：整包拉取/应用/回报；版本发现由 next/stocks 响应携带。
idf_component_register(
    SRCS "config_sync.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys net_broker app_config device_config link_svc
    PRIV_REQUIRES log)
