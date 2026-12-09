# 番茄域服务：BLE 在场 → 状态机 → 幂等上报；驱动与存储经注入接口。
idf_component_register(
    SRCS "focus_svc.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys net_broker app_config sit_reminder link_svc
    PRIV_REQUIRES log)