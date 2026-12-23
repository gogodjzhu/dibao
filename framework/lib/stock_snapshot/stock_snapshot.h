#ifndef STOCK_SNAPSHOT_H
#define STOCK_SNAPSHOT_H

#include <stdbool.h>
#include <stdint.h>
#include "ui_limits.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 与 banner 的行情上限保持一致；一次展示周期内能完整滚完。 */
#define STOCK_SNAPSHOT_MAX UI_STOCK_MAX
#define STOCK_CODE_MAX     16
#define STOCK_NAME_MAX     32

/* 涨跌以 0.01% 为单位，正数上涨、负数下跌，避免浮点比较误差。 */
typedef struct {
    char    code[STOCK_CODE_MAX];
    char    name[STOCK_NAME_MAX];
    char    alias[STOCK_NAME_MAX];
    int32_t change_bp;
} stock_quote_t;

typedef struct {
    stock_quote_t quotes[STOCK_SNAPSHOT_MAX];
    uint8_t       count;
    /* 用户关注总数：0 表示需要清空本地行情；
     * >0 且 quotes 为空表示服务端暂时没抓到行情，应保留旧缓存。 */
    uint16_t      watch_count;
    uint16_t      refresh_seconds;
    /* 服务端设备配置版本：行情响应携带，行情服务据此发现整包变化。 */
    uint32_t      config_version;
} stock_snapshot_t;

/* 解析 /v1/device/stocks 响应；失败不修改 out。 */
bool stock_snapshot_parse(const char *json, stock_snapshot_t *out);

/* 合并一次服务端响应：
 * - watch_count == 0：用户没有关注，清空本地缓存；
 * - quotes 非空：整体替换；
 * - quotes 为空但仍有 watch_count：保留旧行情，只更新刷新节奏。 */
void stock_snapshot_apply(stock_snapshot_t *snapshot, const stock_snapshot_t *update);

/* 下一次请求前应等待的毫秒数；无关注时放慢轮询，避免空转。 */
uint32_t stock_snapshot_refresh_ms(const stock_snapshot_t *snapshot);

void stock_snapshot_clear(stock_snapshot_t *snapshot);

#ifdef __cplusplus
}
#endif
#endif
