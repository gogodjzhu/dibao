# 唯一写屏者：LVGL 显示端口。
idf_component_register(
    SRCS "display_port.c"
    INCLUDE_DIRS "."
    REQUIRES board_config display_driver lvgl esp_timer log esp_common)
