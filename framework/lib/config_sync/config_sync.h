#ifndef CONFIG_SYNC_H
#define CONFIG_SYNC_H
/*
 * 配置同步服务：next/stocks 响应携带 config_version，设备零成本发现
 * 整包变化；本服务负责拉取 /v1/device/config → 应用（device_config）
 * → 回报 /v1/device/config/ack。应用成功后广播 EVT_DEVICE_CONFIG
 * 并发布配置状态域快照。失败退避重试，旧配置始终保留。
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIG_STATE_DOMAIN 5
/* 拉取失败退避：配置不可用不拖垮内容链路 */
#define CONFIG_SYNC_RETRY_MS 30000

/* 配置状态域快照：UI 与门户观察设备配置的视图模型。 */
typedef struct {
    uint32_t version;          /* 0=尚未同步 */
    bool flip;
    uint16_t next_interval_sec;
    bool night_enabled;
    uint16_t night_start_min;  /* 00:00 起的分钟数 */
    uint16_t night_end_min;
    bool market_enabled;
    bool red_up;
    bool focus_enabled;
} config_snapshot_t;

void config_sync_init(void);

/* 各域在响应中发现服务端配置版本时上报（泵任务内调用）：
 * 版本前进或本端尚未同步过即安排拉取。 */
void config_sync_observe(uint32_t server_version);

#ifdef __cplusplus
}
#endif
#endif
