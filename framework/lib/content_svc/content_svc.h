#ifndef CONTENT_SVC_H
#define CONTENT_SVC_H
/*
 * 内容服务：next 候选、图片下载、解码移交、展示节奏、三元评价。
 * 展示状态机（双击评价、展示超时）由纯 C 的 content_fsm 承担；
 * 展示时长与夜间暂停拉取由设备配置整包驱动。
 */
#include "content_item.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CONTENT_STATE_DOMAIN 2

/* 与旧 content_outcome_t 数值一致：门户 JSON 契约不变 */
typedef enum {
    CONTENT_OUTCOME_NONE = 0,
    CONTENT_OUTCOME_IMAGE,
    CONTENT_OUTCOME_NO_IMAGE,
    CONTENT_OUTCOME_DOWNLOAD_FALLBACK,
    CONTENT_OUTCOME_DECODE_FALLBACK,
} content_outcome_t;

/* STATE_CONTENT 域快照：UI 与门户共用的视图模型 */
typedef struct {
    int view;                    /* content_fsm 视图状态数值 */
    uint32_t item_id;
    char title[CONTENT_TITLE_MAX];
    char published_at[CONTENT_TIME_MAX];
    int outcome;
    int last_error;              /* esp_err_t 数值 */
    int last_http_status;
    int64_t last_success_ms;
    bool network_busy;
    bool has_content;            /* 屏上有内容（含降级纯色） */
    bool no_content;             /* 后端 204：等待页提示 */
    bool submit_ok;              /* 最近一次评分提交结果 */
    int progress;                /* 0..100 展示进度 */
    int8_t frame_slot;           /* 解码帧槽；-1 表示无帧（纯色降级） */
    bool freshness_known;        /* 条目新鲜度（banner 首行圆点与相对时间） */
    int64_t age_sec;
    uint8_t open_count;
    int rating;                  /* 评分态当前选中值 */
} content_snapshot_t;

void content_svc_init(void);

#ifdef __cplusplus
}
#endif
#endif
