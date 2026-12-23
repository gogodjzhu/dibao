# 开发控制台：联调自动化入口。
idf_component_register(
    SRCS "dev_console.c"
    INCLUDE_DIRS "."
    REQUIRES kernel sys app_config wifi net_api device_config
    PRIV_REQUIRES freertos log esp_common)
