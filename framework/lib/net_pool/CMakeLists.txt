# 唯一网络任务：车道优先级取件、串行执行。
idf_component_register(
    SRCS "net_pool.c"
    INCLUDE_DIRS "."
    REQUIRES net_broker freertos esp_common log)
