#ifndef APP_CONTROLLER_H
#define APP_CONTROLLER_H
#include "app_state.h"
#include "config_model.h"
#include "content_item.h"
#include <esp_err.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum { CONTENT_NONE, CONTENT_IMAGE, CONTENT_NO_IMAGE, CONTENT_DOWNLOAD_FALLBACK, CONTENT_DECODE_FALLBACK } content_outcome_t;

typedef enum {
    APP_LINK_OFFLINE,
    APP_LINK_SETUP,
    APP_LINK_REGISTERING,
    APP_LINK_PAIRING,
    APP_LINK_BOUND,
    APP_LINK_ERROR,
} app_link_state_t;

typedef struct {
    app_link_state_t state;
    char device_id[CONFIG_DEVICE_MAX];
    char hardware_id[CONFIG_DEVICE_MAX];
    char pairing_code[8];
    char pairing_expires[32];
    char user_name[64];
    char device_name[64];
    char server_url[CONFIG_URL_MAX];
    char message[96];
} app_pairing_snapshot_t;

typedef struct {
    app_view_state_t view;
    content_item_t item;
    bool network_busy;
    content_outcome_t outcome;
    esp_err_t last_error;
    int last_http_status;
    unsigned failures;
    int64_t last_success_ms;
    unsigned ui_stack_free;
} app_snapshot_t;

/* 在调用任务中运行，拥有全部 UI 和当前内容 */
esp_err_t app_controller_run(void);
void app_controller_get_snapshot(app_snapshot_t *out);
void app_controller_get_pairing(app_pairing_snapshot_t *out);
/* 请求刷新配对码；实际网络请求由网络任务执行。 */
bool app_controller_refresh_pairing(void);
/* 请求在应用任务中惰性初始化 BLE 并打开配对窗口。 */
void app_controller_request_ble_enroll(void);
void app_controller_request_restart(unsigned delay_ms);

#ifdef __cplusplus
}
#endif
#endif
