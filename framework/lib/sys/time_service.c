/* 时间服务实现：SNTP 只启动一次，epoch 有效性由阈值判断。 */
#include "time_service.h"

#include <esp_log.h>
#include <esp_sntp.h>
#include <time.h>

static int64_t (*s_fake_epoch)(void);
static volatile bool s_synced;

static void on_sync(struct timeval *tv)
{
    (void)tv;
    if (!s_synced) {
        s_synced = true;
        ESP_LOGI("TIME", "SNTP 校时完成");
    }
}

void time_service_start_sntp(void)
{
    if (esp_sntp_enabled()) return;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.cloudflare.com");
    esp_sntp_set_time_sync_notification_cb(on_sync);
    esp_sntp_init();
}

bool time_service_epoch_ms(int64_t *out)
{
    if (s_fake_epoch) {
        int64_t ms = s_fake_epoch();
        if (ms < (int64_t)TIME_VALID_THRESHOLD * 1000) return false;
        if (out) *out = ms;
        return true;
    }
    time_t seconds = time(NULL);
    if (seconds < TIME_VALID_THRESHOLD) return false;
    if (out) *out = (int64_t)seconds * 1000;
    return true;
}

bool time_service_valid(void)
{
    return time_service_epoch_ms(NULL);
}

void time_service_bind_test(int64_t (*fake_epoch_ms)(void))
{
    s_fake_epoch = fake_epoch_ms;
}
