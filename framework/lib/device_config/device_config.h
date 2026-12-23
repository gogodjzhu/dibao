#ifndef DEVICE_CONFIG_H
#define DEVICE_CONFIG_H
/*
 * 设备配置整包的本地仓库：服务端整包是唯一权威，这里只负责
 * NVS 缓存与当前生效值。version=0 表示尚未同步，此时行为按
 * 内置默认值兜底。写 NVS 只发生在服务端整包解析成功之后，
 * 失败重试期间旧配置始终保留。
 */
#include "device_model.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化：读 NVS；损坏/缺失回退内置默认值。 */
void device_config_init(void);
/* 当前生效整包（线程安全拷贝）。 */
void device_config_get(device_cfg_t *out);
/* 当前生效版本；0 表示从未同步成功。 */
uint32_t device_config_version(void);

/* 应用服务端 /v1/device/config 响应原文：
 * 解析成功 + NVS 写入成功才更新生效值并返回 true；
 * 任何一步失败都不动旧配置（由同步服务安排重试）。 */
bool device_config_apply(const char *json);

/* 恢复出厂/解绑清租户：回到未同步状态。 */
void device_config_reset(void);

#ifdef __cplusplus
}
#endif
#endif
