# 设备配置整包：纯模型（主机可测）+ NVS 仓库。服务端整包唯一权威的设备侧落点。
idf_component_register(SRCS "device_model.c" "device_config.c"
    INCLUDE_DIRS "." REQUIRES nvs_manager json freertos log)
