# 内容域服务：next/三元评价/展示节奏 + 纯展示状态机（可主机测试）。
idf_component_register(
    SRCS "content_svc.c" "content_fsm.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys net_broker app_config content media link_svc ui_limits
    device_config config_sync
    PRIV_REQUIRES log esp_common)
