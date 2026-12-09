# 链接域服务：注册/配对/绑定状态机。
idf_component_register(
    SRCS "link_svc.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys net_broker app_config
    PRIV_REQUIRES log)
