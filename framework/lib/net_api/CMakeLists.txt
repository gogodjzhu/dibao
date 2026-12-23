# 按域拆分的类型化设备 API：链接/内容/行情/配置/在场五个实现文件共享 JSON 工具。
idf_component_register(
    SRCS "api_util.c" "link_api.c" "content_api.c" "market_api.c" "config_api.c" "focus_api.c"
    INCLUDE_DIRS "."
    REQUIRES app_config content http_transport json stock_snapshot)
