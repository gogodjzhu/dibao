# 内核：类型化事件总线、单写者状态仓库、定时器与主循环。
# 纯 C、零 esp_* 依赖（主机测试直接编译）；端口由 kernel_port 注入。
idf_component_register(
    SRCS "kernel.c" "event_bus.c" "state_store.c"
    INCLUDE_DIRS ".")
