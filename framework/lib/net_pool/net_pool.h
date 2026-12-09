#ifndef NET_POOL_H
#define NET_POOL_H
/* 唯一网络任务：按车道取件、串行执行。慢请求只阻塞自己的车道取件顺序，
 * 交互请求总在下一空隙优先执行。 */
#include <esp_err.h>
#include "net_api.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 每车道队列深度 */
#define NET_POOL_LANE_DEPTH 3

esp_err_t net_pool_start(void);
/* broker 的提交钩子：把端点排入对应车道；满返回 false */
bool net_pool_submit(net_ep_t ep, uint32_t id);
unsigned net_pool_stack_free(void);

#ifdef __cplusplus
}
#endif
#endif
