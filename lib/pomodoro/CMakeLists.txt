# 番茄状态机（纯 C，可主机测试）与 NVS 会话缓存
idf_component_register(SRCS "pomodoro.c" "pomodoro_store.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash freertos log)
