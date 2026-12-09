/* main.cpp：唯一 C++ 文件。只负责进入纯 C 组合根；启动失败时给出兜底画面。 */
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "app_core.h"

extern "C" void app_main()
{
    if (app_core_start() == ESP_OK) {
        app_core_run();   /* 不返回：事件泵 + LVGL 主循环 */
    }
    ESP_LOGE("MAIN", "启动失败，进入降级循环");
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
