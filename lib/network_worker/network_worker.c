#include "network_worker.h"
#include "app_config.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <stdlib.h>

static QueueHandle_t s_jobs, s_results;
static TaskHandle_t s_task;

static void worker(void *arg)
{
    (void)arg;
    network_job_t job;
    while (xQueueReceive(s_jobs, &job, portMAX_DELAY) == pdTRUE) {
        network_result_t result = {.job = job};
        app_config_t config;
        /* 每次任务读取最新配置：注册成功后立即使用新令牌，无需重启。 */
        app_config_get_active(&config);
        switch (job.kind) {
        case NETWORK_REGISTER:
            result.api = backend_client_register(&config, job.hardware_id, job.model, job.firmware, &result.reg);
            if (result.api.error == ESP_OK) {
                esp_err_t err = app_config_save_registration(result.reg.device_id, result.reg.device_token);
                if (err != ESP_OK) result.api.error = err;
            }
            break;
        case NETWORK_ME:
            result.api = backend_client_me(&config, &result.me);
            break;
        case NETWORK_POLL_PAIRING:
            result.api = backend_client_pairing(&config, &result.pairing);
            break;
        case NETWORK_REFRESH_PAIRING:
            result.api = backend_client_pairing_refresh(&config, &result.pairing);
            break;
        case NETWORK_NEXT:
            result.api = backend_client_next(&config, &result.item);
            if (backend_client_classify_next(&result.api) == BACKEND_NEXT_CONTENT
                && result.item.image_url[0]) {
                /* 图片不携带设备令牌，避免把凭证发给图片主机。
                 * PSRAM 已启用，放宽上限避免 320x240 JPEG 被 32KB 截断。 */
                result.image = http_transport_get(result.item.image_url, NULL, 65536, 15000, &result.jpeg);
            }
            break;
        case NETWORK_STOCKS:
            result.api = backend_client_stocks(&config, &result.stocks);
            break;
        case NETWORK_RATE:
            result.api = backend_client_rate(&config, job.item_id, job.rating);
            break;
        case NETWORK_HEALTH:
            result.api = backend_client_health(&config);
            break;
        case NETWORK_POMODORO_CONFIG:
            result.api = backend_client_pomodoro_config(&config, &result.pomodoro);
            break;
        case NETWORK_POMODORO_STATE:
            result.api = backend_client_pomodoro_state(&config, job.enrolled,
                job.fingerprint, job.enrolled_at, job.present, job.state, job.since,
                job.last_seen_at, job.rssi, job.enroll_nonce, job.enroll_result,
                job.pairing_cleared);
            break;
        case NETWORK_POMODORO_SESSIONS:
            result.api = backend_client_pomodoro_sessions(&config, job.sessions, job.session_count);
            break;
        }
        if (xQueueSend(s_results, &result, portMAX_DELAY) != pdTRUE) free(result.jpeg.data);
    }
}

esp_err_t network_worker_start(void)
{
    if (s_task) return ESP_OK;
    s_jobs = xQueueCreate(4, sizeof(network_job_t));
    s_results = xQueueCreate(4, sizeof(network_result_t));
    if (!s_jobs || !s_results || xTaskCreate(worker, "network", 16384, NULL, 4, &s_task) != pdPASS) {
        if (s_jobs) vQueueDelete(s_jobs);
        if (s_results) vQueueDelete(s_results);
        s_jobs = s_results = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool network_worker_submit(const network_job_t *job)
{
    return s_jobs && xQueueSend(s_jobs, job, 0) == pdTRUE;
}

bool network_worker_receive(network_result_t *out)
{
    return s_results && xQueueReceive(s_results, out, 0) == pdTRUE;
}

unsigned network_worker_stack_free(void)
{
    return s_task ? uxTaskGetStackHighWaterMark(s_task) : 0;
}
