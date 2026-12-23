#ifndef EVENT_BUS_H
#define EVENT_BUS_H
/*
 * 类型化事件总线：唯一的事件通道，替代 volatile 标志、时间戳轮询
 * 与 portMUX 全局快照。发布方可来自任意任务；分发只在泵任务进行。
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 事件负载上限：大块数据一律用句柄/指针随事件移交所有权。
 * 取 40 是为了让含双指针+标签的负载在 64 位主机测试下也不溢出。 */
#define EVENT_PAYLOAD_MAX 40
/* 订阅表容量 */
#define EVENT_SUBSCRIBERS_MAX 12
/* 事件环深度：发布方从不阻塞，溢出丢弃并计数 */
#define EVENT_RING_DEPTH 24

typedef enum {
    EVT_NONE = 0,
    EVT_STATE_CHANGED,      /* 某状态域发布了新版本 */
    EVT_NET_RESULT,         /* 网络端点执行完成（含图片 blob 所有权） */
    EVT_MEDIA_FRAME,        /* 解码任务产出一帧或失败 */
    EVT_BUTTON,             /* 按键时间戳（毫秒） */
    EVT_WIFI_CHANGED,       /* WiFi 适配器状态变化 */
    EVT_CONFIG_CHANGED,     /* 配置代际变化 */
    EVT_TIME_SYNCED,        /* SNTP 完成首次校时 */
    EVT_AUTH_EXPIRED,       /* 任意端点返回 401，令牌失效（单点广播） */
    EVT_FORBIDDEN,          /* 任意端点返回 403，设备已解绑（单点广播） */
    EVT_LINK_BOUND,         /* 链接域进入绑定态：各域立即开始拉取 */
    EVT_LINK_RESET,         /* 链接域重置注册：各域清空本地数据 */
    EVT_DEVICE_CONFIG,      /* 设备配置整包应用完成（服务端唯一权威） */
    EVT_CMD_RESTART,        /* 命令：延迟重启 */
    EVT_CMD_BLE_ENROLL,     /* 命令：打开 BLE 配对窗口 */
    EVT_CMD_PAIRING_REFRESH,/* 命令：刷新配对码 */
    EVT_CMD_FACTORY_RESET,  /* 命令：恢复出厂并重启 */
    EVT_COUNT
} event_type_t;

typedef struct {
    uint8_t  type;
    uint8_t  reserved;
    uint16_t size;                       /* 有效负载字节数 */
    uint8_t  payload[EVENT_PAYLOAD_MAX];
} event_t;

/* ---------- 各事件负载（与具体层解耦的纯 POD 定义） ---------- */

/* domain 为 state_store 注册的状态域句柄 */
typedef struct { uint8_t domain; uint8_t reserved; uint16_t reserved2; } evt_state_changed_t;
/* ep/net 层端点编号；blob 仅对图片端点有效，所有权随事件移交接收方 */
typedef struct {
    uint8_t  ep;
    uint8_t  has_blob;
    uint16_t reserved;
    uint32_t id;
    int32_t  err;
    int32_t  http_status;
    uint32_t tag;                    /* 请求方回执标签（如条目 ID） */
    uint8_t *blob_data;
    uint32_t blob_size;
} evt_net_result_t;
typedef struct { uint8_t slot; uint8_t reserved; uint16_t reserved2; uint32_t item_id; int32_t err; } evt_media_frame_t;
typedef struct { int64_t timestamp_ms; } evt_button_t;
/* status/mode 与 wifi 适配器枚举数值一致 */
typedef struct { uint8_t status; uint8_t mode; uint16_t reserved; } evt_wifi_changed_t;
typedef struct { uint32_t generation; } evt_config_changed_t;
typedef struct { uint32_t version; } evt_device_config_t;
typedef struct { uint32_t delay_ms; } evt_cmd_restart_t;

/* 订阅：mask 为 event_type_t 的位掩码；返回 false 表示订阅表已满 */
typedef void (*event_cb_t)(const event_t *event, void *ctx);
bool event_subscribe(uint32_t type_mask, event_cb_t cb, void *ctx);

/* 发布：任意任务可调用；环满时丢弃并计数，绝不阻塞发布方 */
bool event_publish(const event_t *event);
/* 内联辅助：装入负载并发布 */
bool event_publish_payload(event_type_t type, const void *payload, uint16_t size);

/* 分发：只在泵任务调用；处理期间新事件照常入队并在本轮消化 */
void event_pump(void);
/* 自上次查询以来被丢弃的事件数（原子读，用于观测） */
uint32_t event_dropped(void);

#ifdef __cplusplus
}
#endif
#endif
