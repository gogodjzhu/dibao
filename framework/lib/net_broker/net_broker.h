#ifndef NET_BROKER_H
#define NET_BROKER_H
/*
 * 统一请求代理：替代 11 种 job 的手工 pending/id/retry 簿记。
 * 每端点单飞（一次至多一个在途请求）；结果以事件回流，
 * 401/403 由代理单点广播，图片 blob 的所有权随事件移交。
 */
#include "event_bus.h"
#include "kernel.h"
#include "net_api.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int32_t err; int32_t http_status; uint32_t tag; } net_status_t;

/* 结果回调在泵任务内调用；resp 指向端点响应槽，回调期间有效。
 * IMAGE 端点时 resp 为 content_image_resp_t*，所有权移交回调方。 */
typedef void (*net_result_fn)(void *ctx, net_ep_t ep, const void *resp, net_status_t status);

/* 提交钩子由组合根注入：把端点排入网络车道；满/失败返回 false。
 * 释放钩子用于丢弃迟到的图片 blob。 */
typedef bool (*net_submit_fn)(net_ep_t ep, uint32_t id);
typedef void (*net_blob_release_fn)(uint8_t *data);

bool broker_bind(net_submit_fn submit, net_blob_release_fn release);

/* 服务注册各端点的结果归属；同一端点重复注册覆盖 */
void broker_set_handler(net_ep_t ep, net_result_fn fn, void *ctx);

/* 泵任务内提交：端点忙（已在途）返回 false，由服务自行安排重试 */
bool broker_request(net_ep_t ep, const void *req, size_t size);
bool broker_busy(net_ep_t ep);
/* 服务放弃等待：迟到结果将被丢弃（图片 blob 会被代理释放） */
void broker_cancel(net_ep_t ep);

/* 泵任务：消化网络结果事件、推进超时（由组合根挂接定时器/订阅） */
void broker_handle_net_result(const evt_net_result_t *evt);
void broker_check_timeouts(uint64_t now);

/* 网络任务：同步执行一个端点并发布结果事件；net_pool 调用 */
void broker_execute(net_ep_t ep, uint32_t id);

/* 每端点请求结构尺寸（提交时校验；0 表示无参数端点） */
size_t broker_req_size(net_ep_t ep);

#ifdef __cplusplus
}
#endif
#endif
