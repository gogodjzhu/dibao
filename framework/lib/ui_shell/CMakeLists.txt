# 展示层：页面路由 + 自治页面 + banner 视图。
# 只读状态快照与事件，不 include 领域服务实现；帧槽只做数据访问。
# LEAK_BISECT：诊断开关（pio -a 或手工 CFLAGS 注入），交付构建不得定义。
idf_component_register(
    SRCS "ui_shell.c" "pages.c" "page_content.c" "banner_view.c"
    INCLUDE_DIRS "."
    REQUIRES kernel lvgl board_config cjk_font media ui_limits display_port
              link_svc content_svc market_svc focus_svc stock_snapshot
              config_sync device_config sys text_utf8
    PRIV_REQUIRES esp_common log heap esp_timer)
