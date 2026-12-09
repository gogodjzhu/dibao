# 独立解码任务：图片缓存帧槽 + 帧就绪事件。
idf_component_register(
    SRCS "media.c"
    INCLUDE_DIRS "."
    REQUIRES board_config kernel jpeg_decoder esp_timer
    PRIV_REQUIRES heap freertos log esp_rom esp_common)
