/* 状态仓库实现：每域一个 seqlock。
 * 单写者（泵任务）推进版本号；跨任务读取以乐观拷贝 + 校验完成。 */
#include "state_store.h"
#include "event_bus.h"

#include <string.h>

typedef struct {
    void *storage;
    size_t size;
    volatile uint32_t seq;   /* 偶数=稳定，奇数=写入中 */
    bool registered;
} state_slot_t;

static state_slot_t s_slots[STATE_DOMAINS_MAX];

/* 编译器与内存屏障：保证数据拷贝不会被重排到版本号操作之外 */
#define BARRIER() __asm__ volatile("" ::: "memory")

bool state_register(state_domain_t id, void *storage, size_t size)
{
    if (id >= STATE_DOMAINS_MAX || !storage || size == 0 || size > STATE_SIZE_MAX) return false;
    state_slot_t *slot = &s_slots[id];
    if (slot->registered && slot->size != size) return false;   /* 尺寸漂移视为编程错误 */
    if (slot->registered) return true;                          /* 幂等重复注册 */
    slot->storage = storage;
    slot->size = size;
    slot->seq = 0;
    slot->registered = true;
    memset(storage, 0, size);
    return true;
}

bool state_publish(state_domain_t id, const void *data, size_t size)
{
    if (id >= STATE_DOMAINS_MAX || !data) return false;
    state_slot_t *slot = &s_slots[id];
    if (!slot->registered || slot->size != size) return false;

    slot->seq++;              /* 进入奇数：读者重试 */
    BARRIER();
    memcpy(slot->storage, data, size);
    BARRIER();
    slot->seq++;              /* 回到偶数：版本发布完成 */

    evt_state_changed_t payload = {.domain = id};
    event_publish_payload(EVT_STATE_CHANGED, &payload, sizeof(payload));
    return true;
}

bool state_read(state_domain_t id, void *out, size_t size)
{
    if (id >= STATE_DOMAINS_MAX || !out) return false;
    state_slot_t *slot = &s_slots[id];
    if (!slot->registered || slot->size != size) return false;

    for (int attempt = 0; attempt < 8; attempt++) {
        uint32_t before = slot->seq;
        if (before & 1u) continue;               /* 写入中，稍后重试 */
        BARRIER();
        memcpy(out, slot->storage, size);
        BARRIER();
        if (slot->seq == before) return true;    /* 拷贝期间无新版本 */
    }
    return false;
}

uint32_t state_version(state_domain_t id)
{
    if (id >= STATE_DOMAINS_MAX) return 0;
    return s_slots[id].seq;
}
