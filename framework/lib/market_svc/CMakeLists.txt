# 行情域服务：关注列表行情节奏与快照。
idf_component_register(
    SRCS "market_svc.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys net_broker app_config stock_snapshot link_svc ui_limits
    PRIV_REQUIRES log)
