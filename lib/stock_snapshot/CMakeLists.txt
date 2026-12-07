# 行情本地快照：独立于 next 内容，负责解析、合并和刷新节奏
idf_component_register(SRCS "stock_snapshot.c"
    INCLUDE_DIRS "." REQUIRES json text_utf8 ui_limits)
