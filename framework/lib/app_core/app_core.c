/* 组合根实现。
 * 启动顺序：存储/配置 → 内核 → 显示 → 平台 → 网络/媒体 → 系统服务 →
 * 领域服务 → 展示 → 门户/控制台 → WiFi 起飞，最后进入事件泵主循环。 */
#include "app_core.h"
#include "app_config.h"
#include "ble_presence.h"
#include "board_led.h"
#include "button_input.h"
#include "config_service.h"
#include "config_sync.h"
#include "content_svc.h"
#include "dev_console.h"
#include "device_config.h"
#include "display_port.h"
#include "event_bus.h"
#include "focus_svc.h"
#include "kernel.h"
#include "link_svc.h"
#include "market_svc.h"
#include "media.h"
#include "metrics.h"
#include "net_broker.h"
#include "net_pool.h"
#include "nvs_manager.h"
#include "sit_reminder_store.h"
#include "portal.h"
#include "restart_guard.h"
#include "state_store.h"
#include "sys_wifi.h"
#include "system_state.h"
#include "time_service.h"
#include "ui_shell.h"
#include "wifi_manager.h"

#include <cjk_font.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "CORE";

/* ---------- 状态域存储（单写者=本任务，读者任意） ---------- */

static system_state_t s_state_system;
static link_snapshot_t s_state_link;
static content_snapshot_t s_state_content;
static stock_snapshot_t s_state_market;
static focus_snapshot_t s_state_focus;
static config_snapshot_t s_state_config;

/* ---------- 内核端口（FreeRTOS 实现） ---------- */

static portMUX_TYPE s_kernel_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_app_task;

static uint64_t port_now_ms(void)
{
    return (uint64_t)esp_timer_get_time() / 1000;
}

static void port_lock(void)
{
    portENTER_CRITICAL(&s_kernel_mux);
}

static void port_unlock(void)
{
    portEXIT_CRITICAL(&s_kernel_mux);
}

static void port_notify(void)
{
    if (s_app_task) xTaskNotifyGive(s_app_task);
}

static void port_wait(uint32_t max_ms)
{
    /* 先清空忙碌期间积累的通知再阻塞：发布方唤醒的语义是“有事件待泵”，
     * 泵已经清空过环时这些通知是冗余的；不清会让主循环永不真正阻塞，
     * 连续慢渲染叠加后饿死 IDLE 触发看门狗。 */
    ulTaskNotifyTake(pdTRUE, 0);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(max_ms));
}

/* ---------- 代理桥接：网络结果事件 → 代理（泵任务内消化） ---------- */

static void net_result_bridge(const event_t *event, void *ctx)
{
    (void)ctx;
    if (event->size >= sizeof(evt_net_result_t)) {
        broker_handle_net_result((const evt_net_result_t *)event->payload);
    }
}

static void broker_timeout_tick(void *ctx)
{
    (void)ctx;
    broker_check_timeouts(kernel_now());
}

/* ---------- 按键适配：ISR 队列 → 事件总线 ---------- */

static void button_tick(void *ctx)
{
    (void)ctx;
    int64_t timestamp;
    while (button_input_receive(&timestamp)) {
        evt_button_t button = {.timestamp_ms = timestamp};
        event_publish_payload(EVT_BUTTON, &button, sizeof(button));
    }
}

/* ---------- 番茄域注入：BLE 驱动 + NVS 存储 + 时间 ---------- */

static bool env_ble_ready(void)
{
    esp_err_t err = ble_presence_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BLE 初始化失败: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "BLE 初始化后内部堆 %u（最大块 %u）",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    return true;
}

static void env_ble_scan(bool enabled)
{
    ble_presence_set_scanning(enabled);
}

static bool env_ble_enroll(uint32_t timeout_ms)
{
    return ble_presence_start_enroll(timeout_ms) == ESP_OK;
}

static void env_ble_clear(void)
{
    ble_presence_clear_irk();
}

static void env_ble_snapshot(focus_ble_t *out)
{
    ble_presence_snapshot_t ble;
    ble_presence_get_snapshot(&ble);
    out->initialized = ble.initialized;
    out->enrolled = ble.enrolled;
    out->advertising = ble.advertising;
    out->scanning = ble.scanning;
    out->present = ble.present;
    out->rssi = ble.rssi;
    out->last_seen_ms = ble.last_seen_ms;
    out->resolved_count = ble.resolved_count;
    out->enroll_remaining_ms = ble.enroll_remaining_ms;
    snprintf(out->fingerprint, sizeof(out->fingerprint), "%s", ble.fingerprint);
    snprintf(out->device_name, sizeof(out->device_name), "%s", ble.device_name);
}

static uint64_t env_boot_id(void)
{
    static uint64_t id;
    if (!id) id = ((uint64_t)esp_random() << 32) | (uint64_t)esp_random();
    return id;
}

static const focus_env_t s_focus_env = {
    .ble_ready = env_ble_ready,
    .ble_scan = env_ble_scan,
    .ble_enroll = env_ble_enroll,
    .ble_clear = env_ble_clear,
    .ble_snapshot = env_ble_snapshot,
    .store_init = sit_reminder_store_init,
    .store_get_config = sit_reminder_store_get_config,
    .store_set_config = sit_reminder_store_set_config,
    .store_reset = sit_reminder_store_reset,
    .epoch_ms = time_service_epoch_ms,
    .boot_id = env_boot_id,
};

/* ---------- 命令处理 ---------- */

static void on_command(const event_t *event, void *ctx)
{
    (void)ctx;
    uint32_t delay = 100;
    if (event->type == EVT_CMD_RESTART && event->size >= sizeof(evt_cmd_restart_t)) {
        const evt_cmd_restart_t *cmd = (const evt_cmd_restart_t *)event->payload;
        if (cmd->delay_ms) delay = cmd->delay_ms;
    }
    switch (event->type) {
    case EVT_CMD_RESTART:
        restart_guard_request(delay);
        break;
    case EVT_CMD_FACTORY_RESET:
        app_config_reset_all();
        ble_presence_clear_irk();
        sit_reminder_store_reset();
        device_config_reset();
        restart_guard_request(1800);
        break;
    default:
        break;
    }
}

/* ---------- 无参系统服务的定时器适配 ---------- */

static void config_tick_adapter(void *ctx) { (void)ctx; config_service_tick(); }
static void sys_wifi_tick_adapter(void *ctx) { (void)ctx; sys_wifi_tick(); }
static void restart_guard_tick_adapter(void *ctx) { (void)ctx; restart_guard_tick(); }
static void metrics_tick_adapter(void *ctx) { (void)ctx; metrics_periodic_log(); }

/* 代理的图片 blob 释放钩子（http_transport 的 malloc/free 所有权链） */
static void blob_release_adapter(uint8_t *data) { free(data); }

/* ---------- 启动 ---------- */

esp_err_t app_core_start(void)
{
    s_app_task = xTaskGetCurrentTaskHandle();
    ESP_LOGI(TAG, "内存: 内部 %u（最大块 %u）, PSRAM %u, 总 %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)esp_get_free_heap_size());

    /* 1. 存储与配置（app_config 管 WiFi/身份；device_config 管服务端整包缓存） */
    esp_err_t err = nvs_manager_init();
    if (err != ESP_OK) return err;
    if ((err = app_config_init()) != ESP_OK) return err;
    device_config_init();
    config_service_init();
    restart_guard_init();
    ESP_LOGI(TAG, "阶段1 存储与配置完成");

    /* 2. 内核：端口绑定 + 状态域注册 */
    static const kernel_port_t port = {
        .now_ms = port_now_ms,
        .lock = port_lock,
        .unlock = port_unlock,
        .notify = port_notify,
        .wait = port_wait,
    };
    if (!kernel_bind(&port)) {
        ESP_LOGE(TAG, "内核端口绑定失败");
        return ESP_ERR_INVALID_STATE;
    }
    if (!state_register(SYSTEM_STATE_DOMAIN, &s_state_system, sizeof(s_state_system))
        || !state_register(LINK_STATE_DOMAIN, &s_state_link, sizeof(s_state_link))
        || !state_register(CONTENT_STATE_DOMAIN, &s_state_content, sizeof(s_state_content))
        || !state_register(MARKET_STATE_DOMAIN, &s_state_market, sizeof(s_state_market))
        || !state_register(FOCUS_STATE_DOMAIN, &s_state_focus, sizeof(s_state_focus))
        || !state_register(CONFIG_STATE_DOMAIN, &s_state_config, sizeof(s_state_config))) {
        ESP_LOGE(TAG, "状态域注册失败");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "阶段2 内核就绪");

    /* 3. 显示（LVGL 唯一写屏经 display_port）：翻转位来自设备配置整包 */
    device_cfg_t device_cfg;
    device_config_get(&device_cfg);
    if ((err = display_port_init(device_cfg.display.flip)) != ESP_OK) {
        ESP_LOGE(TAG, "显示初始化失败: %s", esp_err_to_name(err));
        return err;
    }
    cjk_font_init();
    ESP_LOGI(TAG, "阶段3 显示就绪");

    /* 4. 平台 */
    if ((err = wifi_manager_init()) != ESP_OK) {
        ESP_LOGE(TAG, "WiFi 初始化失败: %s", esp_err_to_name(err));
        return err;
    }
    if ((err = button_input_init()) != ESP_OK) return err;
    if ((err = board_led_init()) != ESP_OK) return err;
    ESP_LOGI(TAG, "阶段4 平台就绪");

    /* 5. 网络/媒体 */
    if ((err = net_pool_start()) != ESP_OK) {
        ESP_LOGE(TAG, "网络池启动失败: %s", esp_err_to_name(err));
        return err;
    }
    broker_bind(net_pool_submit, blob_release_adapter);
    if ((err = media_start()) != ESP_OK) {
        ESP_LOGE(TAG, "解码任务启动失败: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "阶段5 网络与媒体就绪");

    /* 6. 系统服务与代理桥接 */
    sys_wifi_init();
    metrics_app_task_register();
    time_service_start_sntp();
    event_subscribe(1u << EVT_NET_RESULT, net_result_bridge, NULL);
    event_subscribe((1u << EVT_CMD_RESTART) | (1u << EVT_CMD_FACTORY_RESET), on_command, NULL);
    kernel_timer_every(500, config_tick_adapter, NULL);
    kernel_timer_every(250, sys_wifi_tick_adapter, NULL);
    kernel_timer_every(250, restart_guard_tick_adapter, NULL);
    kernel_timer_every(250, broker_timeout_tick, NULL);
    kernel_timer_every(20, button_tick, NULL);
    kernel_timer_every(60000, metrics_tick_adapter, NULL);

    /* 7. 领域服务
     * config_sync 紧跟 link_svc：订阅顺序=初始化顺序，解绑事件里
     * 它必须先于 focus_svc 复位设备配置整包（focus 再按默认值重应用）。
     * 事件只在 kernel_loop 起飞后才分发，此处的注册顺序即分发顺序。 */
    uint8_t mac[6];
    char hardware[CONFIG_DEVICE_MAX];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK
        || !config_model_hardware_id(mac, hardware, sizeof(hardware))) return ESP_FAIL;
    link_svc_init(hardware);
    config_sync_init();
    content_svc_init();
    market_svc_init();
    focus_svc_bind(&s_focus_env);
    focus_svc_init();

    /* 8. 展示与门户 */
    ui_shell_init();
    if (!portal_start()) ESP_LOGW(TAG, "配网门户未启动");
    if ((err = dev_console_start()) != ESP_OK) ESP_LOGW(TAG, "控制台未启动: %s", esp_err_to_name(err));

    /* 9. WiFi 起飞 */
    if ((err = wifi_manager_start()) != ESP_OK) return err;
    return ESP_OK;
}

void app_core_run(void)
{
    kernel_loop();
}
