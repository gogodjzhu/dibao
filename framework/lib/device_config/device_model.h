#ifndef DEVICE_MODEL_H
#define DEVICE_MODEL_H
/*
 * 服务端设备配置整包的纯模型：解析/序列化/默认值/夜间窗口判定。
 * 不触碰任何平台头，主机测试直接复用；服务端整包是唯一权威，
 * 这里只做宽容解析（越界值收敛到边界，不整包拒绝）。
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* NVS 存储格式的结构标记；服务端响应不带该字段。 */
#define DEVICE_CFG_SCHEMA 1

typedef struct {
    bool enabled;
    uint16_t start_min;   /* 00:00 起的分钟数，0~1439 */
    uint16_t end_min;
} device_night_t;

typedef struct {
    bool flip;
    uint16_t next_interval_sec;   /* 轮播间隔 5~120 秒 */
    device_night_t night_off;
} device_display_t;

typedef struct {
    bool enabled;
    uint16_t sit_minutes;    /* 久坐阈值 5~180 分钟 */
    uint16_t rest_minutes;   /* 休息阈值 1~60 分钟（仅保存，固件暂不使用） */
    uint16_t daily_goal;     /* 每日循环目标 1~20（仅保存，固件暂不使用） */
} device_focus_t;

typedef struct {
    bool enabled;   /* 行情 banner 开关 */
    bool red_up;    /* true=红涨绿跌，false=绿涨红跌 */
} device_market_t;

typedef struct {
    uint32_t version;    /* 0=尚未同步过；服务端整包从 1 起 */
    device_display_t display;
    device_focus_t focus;
    device_market_t market;
} device_cfg_t;

/* 与服务端 DefaultDeviceConfigPayload 一致的兜底默认值（version=0）。 */
void device_model_defaults(device_cfg_t *out);

/* 解析 /v1/device/config 响应：version>=1 才接受，失败不修改 out。 */
bool device_model_parse(const char *json, device_cfg_t *out);
/* 解析 NVS 保存的整包：要求 schema 标记匹配，version=0 合法（从未同步）。 */
bool device_model_parse_stored(const char *json, device_cfg_t *out);
/* 序列化为 NVS 存储格式（含 schema 标记）；调用方 free，失败返回 NULL。 */
char *device_model_json(const device_cfg_t *cfg);

/* epoch 毫秒 → 固定 UTC+8 的当日分钟数（0~1439）；设备无时区配置。 */
int device_model_minutes_utc8(int64_t epoch_ms);
/* 夜间窗口是否覆盖该分钟：跨零点（23:00→07:00）合法；起止相同视为无效。 */
bool device_model_night_active(const device_night_t *night, int minutes_of_day);

/* 逐字段比较（版本号不计）：判断本次应用是否真的改变了行为。 */
bool device_model_same(const device_cfg_t *a, const device_cfg_t *b);

#ifdef __cplusplus
}
#endif
#endif
