/* 事件总线实现：多生产者单消费者，环 + 分发表都在静态区。 */
#include "event_bus.h"
#include "kernel.h"

#include <string.h>

typedef struct {
    uint32_t mask;
    event_cb_t cb;
    void *ctx;
    bool used;
} subscriber_t;

static event_t s_ring[EVENT_RING_DEPTH];
static volatile uint16_t s_head, s_tail;   /* 生产者推进 head，消费者推进 tail */
static subscriber_t s_subs[EVENT_SUBSCRIBERS_MAX];
static volatile uint32_t s_dropped;

bool event_subscribe(uint32_t mask, event_cb_t cb, void *ctx)
{
    if (!cb) return false;
    for (int i = 0; i < EVENT_SUBSCRIBERS_MAX; i++) {
        if (!s_subs[i].used) {
            s_subs[i].mask = mask;
            s_subs[i].cb = cb;
            s_subs[i].ctx = ctx;
            s_subs[i].used = true;
            return true;
        }
    }
    return false;
}

bool event_publish(const event_t *event)
{
    if (!event || event->type == EVT_NONE || event->type >= EVT_COUNT) return false;

    /* 多生产者：入队在短临界区内完成，保持全局 FIFO 顺序 */
    kernel_lock();
    uint16_t next = (uint16_t)((s_head + 1) % EVENT_RING_DEPTH);
    if (next == s_tail) {
        s_dropped++;
        kernel_unlock();
        kernel_wakeup();
        return false;
    }
    s_ring[s_head] = *event;
    s_head = next;
    kernel_unlock();
    kernel_wakeup();
    return true;
}

bool event_publish_payload(event_type_t type, const void *payload, uint16_t size)
{
    if (size > EVENT_PAYLOAD_MAX) return false;
    event_t event = {.type = (uint8_t)type, .size = size};
    if (payload && size) memcpy(event.payload, payload, size);
    return event_publish(&event);
}

void event_pump(void)
{
    /* 消费者独占 tail；处理过程中生产者可继续入队，本轮全部消化 */
    while (s_tail != s_head) {
        event_t event = s_ring[s_tail];
        s_tail = (uint16_t)((s_tail + 1) % EVENT_RING_DEPTH);
        for (int i = 0; i < EVENT_SUBSCRIBERS_MAX; i++) {
            if (s_subs[i].used && (s_subs[i].mask & (1u << event.type))) {
                s_subs[i].cb(&event, s_subs[i].ctx);
            }
        }
    }
}

uint32_t event_dropped(void)
{
    return s_dropped;
}
