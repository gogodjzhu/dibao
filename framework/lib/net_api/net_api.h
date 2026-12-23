#ifndef NET_API_H
#define NET_API_H
/*
 * 网络端点与车道：设备 API 的类型化定义。
 * 巨型 network_job_t/network_result_t 联合体由此退役：每个端点
 * 有独立的小请求/响应结构，按域拆分实现文件。
 */
#include "config_model.h"
#include "content_item.h"
#include "http_transport.h"
#include "stock_snapshot.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 端点 ---------- */
typedef enum {
    NET_EP_REGISTER = 0,
    NET_EP_ME,
    NET_EP_PAIRING_POLL,
    NET_EP_PAIRING_REFRESH,
    NET_EP_NEXT,
    NET_EP_IMAGE,
    NET_EP_REACTION,
    NET_EP_STOCKS,
    NET_EP_HEALTH,
    NET_EP_CONFIG,
    NET_EP_CONFIG_ACK,
    NET_EP_PRESENCE_CONFIG,
    NET_EP_PRESENCE_REPORT,
    NET_EP_COUNT
} net_ep_t;

/* ---------- 车道（数字越小优先级越高） ----------
 * 交互（评价/配对刷新）> 链接（注册/配置整包）> 内容 > 图片 > 轮询：
 * 慢速图片下载永不允许拖住用户按键触发的请求。 */
typedef enum {
    NET_LANE_INTERACTIVE = 0,
    NET_LANE_LINK,
    NET_LANE_CONTENT,
    NET_LANE_IMAGE,
    NET_LANE_POLL,
    NET_LANE_COUNT
} net_lane_t;

net_lane_t net_ep_lane(net_ep_t ep);
/* 传输层超时 + 余量即为代理兜底超时 */
uint32_t net_ep_timeout_ms(net_ep_t ep);

/* ---------- 链接域（link_api.c） ---------- */
typedef struct {
    char device_id[CONFIG_DEVICE_MAX];
    char device_token[CONFIG_TOKEN_MAX];
    char pairing_code[8];
    char pairing_expires[32];
} link_register_resp_t;

typedef struct {
    bool bound;
    char device_name[64];
    char user_name[64];
    char nfc_url[CONFIG_URL_MAX];
} link_me_resp_t;

typedef struct {
    char status[16];
    char pairing_code[8];
    char device_name[64];
    char user_name[64];
    char expires[32];
} link_pairing_resp_t;

net_result_t link_api_register(const app_config_t *config, const char *hardware_id,
                               const char *model, const char *firmware, link_register_resp_t *out);
net_result_t link_api_me(const app_config_t *config, link_me_resp_t *out);
net_result_t link_api_pairing(const app_config_t *config, link_pairing_resp_t *out);
net_result_t link_api_pairing_refresh(const app_config_t *config, link_pairing_resp_t *out);
net_result_t link_api_health(const app_config_t *config);

/* ---------- 内容域（content_api.c） ---------- */
typedef enum { CONTENT_NEXT_CONTENT, CONTENT_NEXT_NO_CONTENT, CONTENT_NEXT_FAILURE } content_next_kind_t;

typedef struct { char url[CONTENT_URL_MAX]; uint32_t tag; } content_image_req_t;
typedef struct {
    uint8_t *data;
    uint32_t size;
} content_image_resp_t;

net_result_t content_api_next(const app_config_t *config, content_item_t *out);
net_result_t content_api_image(const app_config_t *config, const char *url, content_image_resp_t *out);
/* 三元评价：value 为 "like" / "neutral" / "dislike" */
net_result_t content_api_reaction(const app_config_t *config, uint32_t item_id, const char *value);
content_next_kind_t content_api_classify(const net_result_t *result);

/* ---------- 行情域（market_api.c） ---------- */
net_result_t market_api_stocks(const app_config_t *config, stock_snapshot_t *out);

/* ---------- 配置域（config_api.c） ----------
 * 整包原文透传给 device_config 解析，API 层不解释字段。 */
#define CONFIG_BODY_MAX 512

typedef struct {
    char body[CONFIG_BODY_MAX];   /* /v1/device/config 响应原文，NUL 结尾 */
} config_resp_t;

typedef struct {
    uint32_t version;
} config_ack_req_t;

net_result_t config_api_get(const app_config_t *config, config_resp_t *out);
net_result_t config_api_ack(const app_config_t *config, uint32_t version);

/* ---------- 在场域（focus_api.c） ----------
 * 心跳只携带当前在场状态，服务端按心跳时刻自行切段统计；
 * 配对命令（enroll/clear）的回执借道心跳包顺带上报。
 * 久坐阈值等策略参数由设备配置整包（device_config）下发，本域只承载配对命令。 */
#define FOCUS_ENROLL_NONCE_MAX 40
#define FOCUS_TIME_MAX 32

typedef struct {
    bool     enroll_requested;
    char     enroll_nonce[FOCUS_ENROLL_NONCE_MAX];
    char     enroll_expires_at[FOCUS_TIME_MAX];
    bool     clear_pairing;
    char     server_time[FOCUS_TIME_MAX];
} focus_config_resp_t;

typedef struct {
    char     status[8];          /* "present" / "absent" */
    /* 以下为配对回执字段：仅等待确认时携带 */
    bool     enrolled;
    char     fingerprint[16];
    char     enroll_nonce[FOCUS_ENROLL_NONCE_MAX];
    char     enroll_result[16]; /* "enrolled" / "expired" / "failed" */
    bool     pairing_cleared;
} focus_report_req_t;

net_result_t focus_api_config(const app_config_t *config, focus_config_resp_t *out);
net_result_t focus_api_report(const app_config_t *config, const focus_report_req_t *req);

#ifdef __cplusplus
}
#endif
#endif
