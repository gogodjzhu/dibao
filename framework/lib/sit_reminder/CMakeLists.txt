# 久坐提醒状态机（纯 C，可主机测试）与 NVS 配置缓存
idf_component_register(SRCS "sit_reminder.c" "sit_reminder_store.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash freertos log)
