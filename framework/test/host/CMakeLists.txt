cmake_minimum_required(VERSION 3.16)
project(framework_host_tests C)
enable_testing()
set(CMAKE_C_STANDARD 11)
option(ENABLE_SANITIZERS "启用地址和未定义行为检查" OFF)
if(NOT IDF_PATH)
    message(FATAL_ERROR "请通过 -DIDF_PATH 指定 ESP-IDF 路径")
endif()
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_library(cjson STATIC "${IDF_PATH}/components/json/cJSON/cJSON.c")
target_include_directories(cjson PUBLIC "${IDF_PATH}/components/json/cJSON")

# 纯模型库：配置、设备配置整包、内容协议、行情、展示状态机、久坐提醒状态机
add_library(models STATIC
    "${ROOT}/lib/app_config/config_model.c"
    "${ROOT}/lib/device_config/device_model.c"
    "${ROOT}/lib/content/content_item.c"
    "${ROOT}/lib/stock_snapshot/stock_snapshot.c"
    "${ROOT}/lib/text_utf8/text_utf8.c"
    "${ROOT}/lib/content_svc/content_fsm.c"
    "${ROOT}/lib/sit_reminder/sit_reminder.c")
target_include_directories(models PUBLIC
    "${ROOT}/lib/app_config" "${ROOT}/lib/device_config" "${ROOT}/lib/content"
    "${ROOT}/lib/stock_snapshot" "${ROOT}/lib/text_utf8" "${ROOT}/lib/content_svc"
    "${ROOT}/lib/sit_reminder" "${ROOT}/lib/ui_limits")
target_link_libraries(models PUBLIC cjson m)
target_compile_options(models PRIVATE -Wall -Wextra -Werror)

# 内核 + 请求代理（纯 C；代理引用的 API 实现由各测试文件提供桩）
add_library(kern STATIC
    "${ROOT}/lib/kernel/kernel.c"
    "${ROOT}/lib/kernel/event_bus.c"
    "${ROOT}/lib/kernel/state_store.c"
    "${ROOT}/lib/net_broker/net_broker.c")
target_include_directories(kern PUBLIC
    "${ROOT}/lib/kernel" "${ROOT}/lib/net_broker" "${ROOT}/lib/net_api"
    "${ROOT}/lib/app_config" "${ROOT}/lib/content" "${ROOT}/lib/http_transport"
    "${ROOT}/lib/stock_snapshot" "${ROOT}/lib/sit_reminder" "${ROOT}/lib/ui_limits"
    "${CMAKE_CURRENT_SOURCE_DIR}/stubs")
target_link_libraries(kern PUBLIC models)
target_compile_options(kern PRIVATE -Wall -Wextra -Werror)

if(ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
    target_compile_options(models PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_compile_options(cjson PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_compile_options(kern PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
endif()

add_executable(test_models test_models.c)
target_link_libraries(test_models PRIVATE models)
target_compile_options(test_models PRIVATE -Wall -Wextra -Werror)
add_test(NAME models COMMAND test_models)

add_executable(test_sit_reminder test_sit_reminder.c)
target_link_libraries(test_sit_reminder PRIVATE models)
target_compile_options(test_sit_reminder PRIVATE -Wall -Wextra -Werror)
add_test(NAME sit_reminder COMMAND test_sit_reminder)

# 内核与代理：事件总线、状态仓库、定时器、端点单飞/超时/迟到释放
add_executable(test_kernel test_kernel.c)
target_link_libraries(test_kernel PRIVATE kern)
target_compile_options(test_kernel PRIVATE -Wall -Wextra -Werror)
add_test(NAME kernel COMMAND test_kernel)

# 传输与按域 API（esp_http_client 桩）
add_executable(test_transport test_transport.c
    "${ROOT}/lib/http_transport/http_transport.c"
    "${ROOT}/lib/net_api/api_util.c"
    "${ROOT}/lib/net_api/link_api.c"
    "${ROOT}/lib/net_api/content_api.c"
    "${ROOT}/lib/net_api/market_api.c"
    "${ROOT}/lib/net_api/config_api.c"
    "${ROOT}/lib/net_api/focus_api.c")
target_include_directories(test_transport PRIVATE stubs
    "${ROOT}/lib/http_transport" "${ROOT}/lib/net_api" "${ROOT}/lib/stock_snapshot")
target_compile_options(test_transport PRIVATE -Wall -Wextra -Werror)
target_link_libraries(test_transport PRIVATE models)
add_test(NAME transport COMMAND test_transport)

# 配置存储（NVS 桩）：原子保存、降级状态
add_executable(test_config_store test_config_store.c "${ROOT}/lib/app_config/app_config.c")
target_include_directories(test_config_store PRIVATE stubs "${ROOT}/lib/nvs_manager")
target_compile_options(test_config_store PRIVATE -Wall -Wextra -Werror)
target_link_libraries(test_config_store PRIVATE models)
foreach(scenario defaults save reload corrupt read-failure nvs-init-failure)
    add_test(NAME "config_${scenario}" COMMAND test_config_store "${scenario}")
endforeach()
