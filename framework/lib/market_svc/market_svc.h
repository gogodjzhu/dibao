#ifndef MARKET_SVC_H
#define MARKET_SVC_H
/*
 * 行情服务：按服务端建议节奏刷新关注列表行情。
 * 行情是装饰数据：失败只退避，不计入内容失败重启计数。
 */
#include "stock_snapshot.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MARKET_STATE_DOMAIN 3
/* 行情失败退避：行情源异常不拖垮设备 */
#define MARKET_FAILURE_RETRY_MS 30000

void market_svc_init(void);

#ifdef __cplusplus
}
#endif
#endif
