#ifndef TIME_SERVICE_H
#define TIME_SERVICE_H
/* 时间服务：SNTP 校时与可信时间判断，替代控制器内联的 SNTP 杂务。 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 2024 年之前视为未校时（设备无 RTC，重启后重新同步） */
#define TIME_VALID_THRESHOLD 1700000000

void time_service_start_sntp(void);
/* 成功返回 true 并写入 epoch 毫秒 */
bool time_service_epoch_ms(int64_t *out);
bool time_service_valid(void);
/* 供单元测试注入假时钟；NULL 恢复系统 time() */
void time_service_bind_test(int64_t (*fake_epoch_ms)(void));

#ifdef __cplusplus
}
#endif
#endif
