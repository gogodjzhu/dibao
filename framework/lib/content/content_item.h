#ifndef CONTENT_ITEM_H
#define CONTENT_ITEM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define CONTENT_TITLE_MAX 384
#define CONTENT_TIME_MAX 32
#define CONTENT_URL_MAX 512

typedef struct {
    uint32_t id;
    char title[CONTENT_TITLE_MAX];
    char published_at[CONTENT_TIME_MAX];
    char image_url[CONTENT_URL_MAX];
    /* 新鲜度：由后端在 next 响应中计算好下发（设备无时钟）。
     * freshness_known 为假（旧后端 / 字段缺失）时首行按绝对时间显示、不画圆点。 */
    bool    freshness_known;
    int64_t age_sec;    /* 已发布秒数，>= 0；缺失按 0（最新） */
    uint8_t open_count; /* NFC 打开次数，缺失按 0 */
    /* 服务端设备配置版本：next 响应携带，内容服务据此发现整包变化；
     * 0 表示字段缺失（无配置行），不触发发现。 */
    uint32_t config_version;
} content_item_t;

/* 解析失败不改变调用方已有内容。行情由独立的 stock_snapshot 接口维护，
 * 内容协议只承载标题、图片和新鲜度。 */
bool content_item_parse(const char *json, content_item_t *out);
#ifdef __cplusplus
}
#endif
#endif
