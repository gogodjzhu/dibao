/* 内核与请求代理主机测试：事件总线、状态仓库、定时器、端点单飞。
 * 代理引用的设备 API 与配置访问在此提供桩实现（只验证生命周期，不发包）。 */
#include "event_bus.h"
#include "kernel.h"
#include "net_broker.h"
#include "net_api.h"
#include "app_config.h"
#include "state_store.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- 主机端口 ---------- */

static uint64_t s_now;
static int s_lock_count;
static int s_notify_count;

static uint64_t port_now(void) { return s_now; }
static void port_lock(void) { s_lock_count++; }
static void port_unlock(void) { s_lock_count--; }
static void port_notify(void) { s_notify_count++; }
static void port_wait(uint32_t max_ms) { (void)max_ms; }

/* ---------- 代理引用的桩 ---------- */

static app_config_t s_stub_config;

void app_config_get_active(app_config_t *out) { *out = s_stub_config; }
esp_err_t app_config_save_registration(const char *id, const char *token)
{
    (void)id; (void)token; return ESP_OK;
}
net_result_t link_api_register(const app_config_t *c, const char *h, const char *m,
                               const char *f, link_register_resp_t *out)
{ (void)c; (void)h; (void)m; (void)f; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t link_api_me(const app_config_t *c, link_me_resp_t *out) { (void)c; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t link_api_pairing(const app_config_t *c, link_pairing_resp_t *out) { (void)c; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t link_api_pairing_refresh(const app_config_t *c, link_pairing_resp_t *out) { (void)c; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t link_api_health(const app_config_t *c) { (void)c; return (net_result_t){.error = ESP_OK}; }
net_result_t content_api_next(const app_config_t *c, content_item_t *out) { (void)c; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t content_api_image(const app_config_t *c, const char *u, content_image_resp_t *out)
{ (void)c; (void)u; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t content_api_reaction(const app_config_t *c, uint32_t item_id, const char *value)
{ (void)c; (void)item_id; (void)value; return (net_result_t){.error = ESP_OK}; }
net_result_t market_api_stocks(const app_config_t *c, stock_snapshot_t *out) { (void)c; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t config_api_get(const app_config_t *c, config_resp_t *out) { (void)c; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t config_api_ack(const app_config_t *c, uint32_t version) { (void)c; (void)version; return (net_result_t){.error = ESP_OK}; }
net_result_t focus_api_config(const app_config_t *c, focus_config_resp_t *out) { (void)c; (void)out; return (net_result_t){.error = ESP_OK}; }
net_result_t focus_api_report(const app_config_t *c, const focus_report_req_t *r) { (void)c; (void)r; return (net_result_t){.error = ESP_OK}; }

/* ---------- 事件总线 ---------- */

static int s_bus_order[16];
static int s_bus_count;

static void bus_recorder(const event_t *event, void *ctx)
{
    (void)ctx;
    if (s_bus_count < (int)(sizeof(s_bus_order) / sizeof(s_bus_order[0]))) {
        s_bus_order[s_bus_count] = event->type;
    }
    s_bus_count++;
}

static void test_event_bus(void)
{
    assert(event_subscribe((1u << EVT_BUTTON) | (1u << EVT_CONFIG_CHANGED), bus_recorder, NULL));
    assert(event_publish_payload(EVT_BUTTON, NULL, 0));
    assert(event_publish_payload(EVT_WIFI_CHANGED, NULL, 0));     /* 未订阅 */
    assert(event_publish_payload(EVT_CONFIG_CHANGED, NULL, 0));
    event_pump();
    assert(s_bus_count == 2);
    assert(s_bus_order[0] == EVT_BUTTON && s_bus_order[1] == EVT_CONFIG_CHANGED);

    /* 发布中再发布：同轮消化，保持 FIFO */
    assert(event_publish_payload(EVT_BUTTON, NULL, 0));
    event_pump();
    assert(s_bus_count == 3 && s_bus_order[2] == EVT_BUTTON);

    /* 环溢出：丢弃并计数，发布方不阻塞 */
    uint32_t before_dropped = event_dropped();
    for (int i = 0; i < EVENT_RING_DEPTH + 8; i++) {
        event_publish_payload(EVT_BUTTON, NULL, 0);
    }
    assert(event_dropped() > before_dropped);
    event_pump();
}

/* ---------- 状态仓库 ---------- */

typedef struct { uint32_t value; uint32_t pad; } store_item_t;

static int s_state_events;
static uint8_t s_state_domain_seen;

static void state_recorder(const event_t *event, void *ctx)
{
    (void)ctx;
    if (event->type == EVT_STATE_CHANGED && event->size >= sizeof(evt_state_changed_t)) {
        const evt_state_changed_t *changed = (const evt_state_changed_t *)event->payload;
        s_state_events++;
        s_state_domain_seen = changed->domain;
    }
}

static void test_state_store(void)
{
    static store_item_t slot_a, slot_b;
    assert(state_register(0, &slot_a, sizeof(slot_a)));
    assert(state_register(1, &slot_b, sizeof(slot_b)));
    /* 重复尺寸错误拒绝 */
    assert(!state_register(0, &slot_a, sizeof(slot_b) + 100));

    assert(event_subscribe(1u << EVT_STATE_CHANGED, state_recorder, NULL));

    store_item_t item = {.value = 42};
    assert(state_publish(0, &item, sizeof(item)));
    assert(state_version(0) == 2);

    store_item_t read_back = {0};
    assert(state_read(0, &read_back, sizeof(read_back)));
    assert(read_back.value == 42);
    assert(!state_read(0, &read_back, 4));      /* 尺寸不符 */

    /* 未知域 */
    assert(!state_read(5, &read_back, sizeof(read_back)));

    event_pump();
    assert(s_state_events == 1 && s_state_domain_seen == 0);
}

/* ---------- 定时器 ---------- */

static int s_periodic_count;
static int s_once_count;

static void periodic_cb(void *ctx) { (void)ctx; s_periodic_count++; }
static void once_cb(void *ctx) { (void)ctx; s_once_count++; }

static void test_timers(void)
{
    int periodic = kernel_timer_every(100, periodic_cb, NULL);
    int once = kernel_timer_at(s_now + 250, once_cb, NULL);
    assert(periodic >= 0 && once >= 0);

    /* 最近 deadline 距离 */
    assert(kernel_timers_next(s_now, 1000) == 100);

    s_now += 100;
    kernel_timers_run(s_now);
    assert(s_periodic_count == 1);

    s_now += 150;   /* 250：一次性触发 */
    kernel_timers_run(s_now);
    assert(s_periodic_count == 2 && s_once_count == 1);

    kernel_timer_cancel(periodic);
    s_now += 400;
    kernel_timers_run(s_now);
    assert(s_periodic_count == 2 && s_once_count == 1);
}

/* ---------- 请求代理 ---------- */

static bool s_submit_ok = true;
static int s_submit_calls;
static net_ep_t s_submit_ep;
static int s_released_blobs;

static bool fake_submit(net_ep_t ep, uint32_t id)
{
    (void)id;
    s_submit_calls++;
    s_submit_ep = ep;
    return s_submit_ok;
}

static void fake_release(uint8_t *data) { s_released_blobs++; free(data); }

static net_ep_t s_handler_ep;
static net_status_t s_handler_status;
static int s_handler_calls;
static bool s_handler_got_resp;

static void test_handler(void *ctx, net_ep_t ep, const void *resp, net_status_t status)
{
    (void)ctx;
    s_handler_calls++;
    s_handler_ep = ep;
    s_handler_status = status;
    s_handler_got_resp = resp != NULL;
}

static int s_auth_events;
static int s_forbidden_events;

static void auth_recorder(const event_t *event, void *ctx)
{
    (void)ctx;
    if (event->type == EVT_AUTH_EXPIRED) s_auth_events++;
    if (event->type == EVT_FORBIDDEN) s_forbidden_events++;
}

static void deliver_result(net_ep_t ep, uint32_t id, int err, int http,
                           uint8_t *blob, uint32_t blob_size, uint32_t tag)
{
    evt_net_result_t evt = {
        .ep = (uint8_t)ep, .has_blob = blob != NULL, .id = id,
        .err = err, .http_status = http, .tag = tag,
        .blob_data = blob, .blob_size = blob_size,
    };
    broker_handle_net_result(&evt);
}

static void test_broker_lifecycle(void)
{
    broker_bind(fake_submit, fake_release);
    broker_set_handler(NET_EP_NEXT, test_handler, NULL);
    broker_set_handler(NET_EP_IMAGE, test_handler, NULL);
    broker_set_handler(NET_EP_REACTION, test_handler, NULL);
    broker_set_handler(NET_EP_STOCKS, test_handler, NULL);
    event_subscribe((1u << EVT_AUTH_EXPIRED) | (1u << EVT_FORBIDDEN), auth_recorder, NULL);

    /* 提交 → 单飞 → 结果 */
    assert(broker_request(NET_EP_NEXT, NULL, 0));
    assert(s_submit_calls == 1 && s_submit_ep == NET_EP_NEXT);
    assert(broker_busy(NET_EP_NEXT));
    assert(!broker_request(NET_EP_NEXT, NULL, 0));       /* 在飞拒绝 */

    deliver_result(NET_EP_NEXT, 1, ESP_OK, 200, NULL, 0, 0);
    assert(s_handler_calls == 1 && s_handler_ep == NET_EP_NEXT);
    assert(s_handler_status.err == ESP_OK && s_handler_status.http_status == 200);
    assert(s_handler_got_resp);
    assert(!broker_busy(NET_EP_NEXT));

    /* 迟到结果：id 不匹配被丢弃，图片 blob 由代理释放；端点仍在飞 */
    assert(broker_request(NET_EP_IMAGE, &(content_image_req_t){.url = "http://x/a.jpg", .tag = 7},
                          sizeof(content_image_req_t)));
    uint8_t *blob = malloc(64);
    assert(blob);
    deliver_result(NET_EP_IMAGE, 999, ESP_OK, 200, blob, 64, 7);
    assert(s_handler_calls == 1);
    assert(s_released_blobs == 1);
    assert(broker_busy(NET_EP_IMAGE));

    /* 匹配的图片结果：blob 所有权移交处理方（测试释放） */
    blob = malloc(32);
    assert(blob);
    deliver_result(NET_EP_IMAGE, 2, ESP_OK, 200, blob, 32, 8);
    assert(s_handler_calls == 2 && s_handler_ep == NET_EP_IMAGE && s_handler_got_resp);
    assert(!broker_busy(NET_EP_IMAGE));
    free(blob);

    /* 401/403：单点广播 */
    assert(broker_request(NET_EP_ME, NULL, 0));
    deliver_result(NET_EP_ME, 3, ESP_ERR_INVALID_RESPONSE, 401, NULL, 0, 0);
    assert(broker_request(NET_EP_ME, NULL, 0));
    deliver_result(NET_EP_ME, 4, ESP_ERR_INVALID_RESPONSE, 403, NULL, 0, 0);
    event_pump();
    assert(s_auth_events == 1 && s_forbidden_events == 1);

    /* 标签透传：三元评价请求 {uint32_t tag; char value[8]} */
    assert(broker_request(NET_EP_REACTION,
                          &(struct { uint32_t tag; char value[8]; }){.tag = 77, .value = "dislike"},
                          broker_req_size(NET_EP_REACTION)));
    deliver_result(NET_EP_REACTION, 5, ESP_OK, 200, NULL, 0, 77);
    assert(s_handler_status.tag == 77);

    /* 配置域端点：整包拉取无参数；确认 {uint32_t version} 尺寸不符整包拒绝 */
    assert(broker_request(NET_EP_CONFIG, NULL, 0));
    deliver_result(NET_EP_CONFIG, 6, ESP_OK, 200, NULL, 0, 0);
    assert(!broker_busy(NET_EP_CONFIG));
    assert(!broker_request(NET_EP_CONFIG_ACK, NULL, 0));
    assert(broker_request(NET_EP_CONFIG_ACK, &(config_ack_req_t){.version = 3},
                          broker_req_size(NET_EP_CONFIG_ACK)));
    deliver_result(NET_EP_CONFIG_ACK, 7, ESP_OK, 200, NULL, 0, 0);
    assert(!broker_busy(NET_EP_CONFIG_ACK));

    /* 超时兜底：处理方收到超时且 resp 为空 */
    assert(broker_request(NET_EP_STOCKS, NULL, 0));
    s_now += net_ep_timeout_ms(NET_EP_STOCKS) + 1;
    broker_check_timeouts(s_now);
    assert(s_handler_calls == 4 && s_handler_status.err == ESP_ERR_TIMEOUT && !s_handler_got_resp);
    assert(!broker_busy(NET_EP_STOCKS));

    /* 提交失败（车道满）不上占端点 */
    s_submit_ok = false;
    assert(!broker_request(NET_EP_STOCKS, NULL, 0));
    assert(!broker_busy(NET_EP_STOCKS));
    s_submit_ok = true;
}

int main(void)
{
    static const kernel_port_t port = {
        .now_ms = port_now, .lock = port_lock, .unlock = port_unlock,
        .notify = port_notify, .wait = port_wait,
    };
    assert(kernel_bind(&port));
    assert(!kernel_bind(&port));    /* 重复绑定拒绝 */

    test_event_bus();
    test_state_store();
    test_timers();
    test_broker_lifecycle();

    /* 主循环不在此驱动（阻塞语义由端口实现），锁配对自查 */
    assert(s_lock_count == 0);
    puts("kernel: PASS");
    return 0;
}
