# BLE 手机在场探测：NimBLE 配对取 IRK + 被动扫描解析 RPA
idf_component_register(SRCS "ble_presence.c" "irk.c"
    INCLUDE_DIRS "."
    REQUIRES bt nvs_flash mbedtls esp_timer freertos log esp_hw_support esp_coex)
