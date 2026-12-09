# 请求代理：端点单飞、超时、401/403 单点广播；图片 blob 随事件移交所有权。
idf_component_register(
    SRCS "net_broker.c"
    INCLUDE_DIRS "."
    REQUIRES kernel net_api net_pool app_config)
