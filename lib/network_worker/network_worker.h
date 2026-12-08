#ifndef NETWORK_WORKER_H
#define NETWORK_WORKER_H
#include "backend_client.h"
#include "pomodoro.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NETWORK_REGISTER,
    NETWORK_ME,
    NETWORK_POLL_PAIRING,
    NETWORK_REFRESH_PAIRING,
    NETWORK_NEXT,
    NETWORK_STOCKS,
    NETWORK_RATE,
    NETWORK_HEALTH,
    NETWORK_POMODORO_CONFIG,
    NETWORK_POMODORO_STATE,
    NETWORK_POMODORO_SESSIONS,
} network_job_kind_t;

#define NETWORK_POMODORO_BATCH 4
#define NETWORK_POMODORO_FINGERPRINT_MAX 16

typedef struct {
    network_job_kind_t kind;
    uint32_t request_id;
    uint32_t item_id;
    int rating;
    char hardware_id[CONFIG_DEVICE_MAX];
    char model[48];
    char firmware[16];

    /* 番茄状态上报与批处理字段 */
    bool enrolled;
    bool present;
    int8_t rssi;
    char fingerprint[NETWORK_POMODORO_FINGERPRINT_MAX];
    char enrolled_at[BACKEND_TIME_MAX];
    char state[8];
    char since[BACKEND_TIME_MAX];
    char last_seen_at[BACKEND_TIME_MAX];
    char enroll_nonce[BACKEND_ENROLL_NONCE_MAX];
    char enroll_result[16];
    bool pairing_cleared;
    uint8_t session_count;
    pomodoro_session_t sessions[NETWORK_POMODORO_BATCH];
} network_job_t;

typedef struct {
    network_job_t job;
    net_result_t api;
    net_result_t image;
    content_item_t item;
    stock_snapshot_t stocks;
    http_blob_t jpeg;
    backend_register_t reg;
    backend_pairing_t pairing;
    backend_me_t me;
    backend_pomodoro_config_t pomodoro;
} network_result_t;

esp_err_t network_worker_start(void);
bool network_worker_submit(const network_job_t *job);
/* 接收成功即移交 jpeg.data 所有权，调用方必须释放 */
bool network_worker_receive(network_result_t *out);
unsigned network_worker_stack_free(void);
#ifdef __cplusplus
}
#endif
#endif
