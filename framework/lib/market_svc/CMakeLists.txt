# 行情域服务：关注列表行情节奏与快照；开关与轮询下限由设备配置整包驱动。
idf_component_register(
    SRCS "market_svc.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys net_broker app_config stock_snapshot link_svc device_config config_sync
    PRIV_REQUIRES log)
