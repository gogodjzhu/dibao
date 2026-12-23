# 在场域服务：BLE 在场 → 状态机 → 幂等上报；驱动与存储经注入接口。
# 久坐启停/阈值来自设备配置整包（device_config）。
idf_component_register(
    SRCS "focus_svc.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys net_broker app_config sit_reminder link_svc device_config
    PRIV_REQUIRES log)