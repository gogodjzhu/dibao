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
#include "pomodoro.h"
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
    NET_EP_RATE,
    NET_EP_STOCKS,
    NET_EP_HEALTH,
    NET_EP_POMODORO_CONFIG,
    NET_EP_POMODORO_STATE,
    NET_EP_POMODORO_SESSIONS,
    NET_EP_COUNT
} net_ep_t;

/* ---------- 车道（数字越小优先级越高） ----------
 * 交互（评分/配对刷新）> 链接 > 内容 > 图片 > 轮询：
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
net_result_t content_api_rate(const app_config_t *config, uint32_t item_id, int rating);
content_next_kind_t content_api_classify(const net_result_t *result);

/* ---------- 行情域（market_api.c） ---------- */
net_result_t market_api_stocks(const app_config_t *config, stock_snapshot_t *out);

/* ---------- 番茄域（focus_api.c） ---------- */
#define FOCUS_ENROLL_NONCE_MAX 40
#define FOCUS_TIME_MAX 32

typedef struct {
    bool     enabled;
    uint16_t focus_minutes;
    uint16_t break_minutes;
    uint16_t away_timeout_seconds;
    int8_t   rssi_threshold;
    uint16_t min_focus_minutes;
    bool     report_sessions;
} focus_settings_t;

typedef struct {
    focus_settings_t settings;
    bool enroll_requested;
    char enroll_nonce[FOCUS_ENROLL_NONCE_MAX];
    char enroll_expires_at[FOCUS_TIME_MAX];
    bool clear_pairing;
    char server_time[FOCUS_TIME_MAX];
} focus_config_resp_t;

typedef struct {
    bool enrolled;
    char fingerprint[16];
    char enrolled_at[FOCUS_TIME_MAX];
    bool present;
    char state[8];
    char since[FOCUS_TIME_MAX];
    char last_seen_at[FOCUS_TIME_MAX];
    int8_t rssi;
    char enroll_nonce[FOCUS_ENROLL_NONCE_MAX];
    char enroll_result[16];
    bool pairing_cleared;
} focus_state_req_t;

typedef struct { uint32_t tag; uint8_t count; pomodoro_session_t sessions[4]; } focus_sessions_req_t;

net_result_t focus_api_config(const app_config_t *config, focus_config_resp_t *out);
net_result_t focus_api_state(const app_config_t *config, const focus_state_req_t *req);
net_result_t focus_api_sessions(const app_config_t *config, const focus_sessions_req_t *req);

#ifdef __cplusplus
}
#endif
#endif
