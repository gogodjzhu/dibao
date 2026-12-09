#ifndef STATE_STORE_H
#define STATE_STORE_H
/*
 * 单写者状态仓库：版本化只读快照 + 订阅通知。
 * 写路径唯一（泵任务内由各领域服务提交），读路径无锁（seqlock），
 * 替代散落的 portMUX 全局快照与 getter 三件套。
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STATE_DOMAINS_MAX 6
/* 上限需容纳最大的状态域（行情快照约 1.7KB） */
#define STATE_SIZE_MAX     2048

typedef uint8_t state_domain_t;

/* 注册一个状态域：id 由注册方固定分配，storage 由注册方提供并零初始化。
 * 发布只允许在泵任务进行；读取可在任意任务。 */
bool state_register(state_domain_t id, void *storage, size_t size);

/* 提交新版本并广播 EVT_STATE_CHANGED；size 与注册大小一致才生效 */
bool state_publish(state_domain_t id, const void *data, size_t size);

/* 任意任务读取一致快照；写入进行中自动重试 */
bool state_read(state_domain_t id, void *out, size_t size);

uint32_t state_version(state_domain_t id);

#ifdef __cplusplus
}
#endif
#endif
