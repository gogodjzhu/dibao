#include "stock_snapshot.h"
#include "text_utf8.h"

#include <cJSON.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* 无关注时的轮询间隔：既能让用户新增股票后较快生效，又避免空转请求。 */
#define STOCK_REFRESH_EMPTY_MS   60000
#define STOCK_REFRESH_MIN_SEC    30
#define STOCK_REFRESH_MAX_SEC    3600

static bool parse_quote(const cJSON *entry, stock_quote_t *out)
{
    if (!cJSON_IsObject(entry)) return false;

    const cJSON *name = cJSON_GetObjectItemCaseSensitive(entry, "name");
    const cJSON *pct  = cJSON_GetObjectItemCaseSensitive(entry, "change_pct");
    if (!cJSON_IsString(name) || !name->valuestring || name->valuestring[0] == '\0') return false;
    if (!cJSON_IsNumber(pct) || !isfinite(pct->valuedouble)) return false;

    text_utf8_copy(name->valuestring, out->name, sizeof(out->name));
    if (out->name[0] == '\0') return false;

    /* 后端用百分比浮点数传涨跌，固件转成 0.01% 的整数，避免浮点显示误差 */
    double bp = pct->valuedouble * 100.0;
    if (!isfinite(bp) || bp < (double)INT32_MIN || bp > (double)INT32_MAX) return false;
    out->change_bp = (int32_t)llround(bp);

    const cJSON *code = cJSON_GetObjectItemCaseSensitive(entry, "code");
    if (cJSON_IsString(code) && code->valuestring) {
        snprintf(out->code, sizeof(out->code), "%s", code->valuestring);
    }

    const cJSON *alias = cJSON_GetObjectItemCaseSensitive(entry, "alias");
    if (cJSON_IsString(alias) && alias->valuestring) {
        text_utf8_copy(alias->valuestring, out->alias, sizeof(out->alias));
    }
    return true;
}

bool stock_snapshot_parse(const char *json, stock_snapshot_t *out)
{
    if (!json || !out) return false;

    cJSON *root = cJSON_ParseWithOpts(json, NULL, true);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    stock_snapshot_t snapshot = {0};
    bool has_watch_count = false;

    const cJSON *watch = cJSON_GetObjectItemCaseSensitive(root, "watch_count");
    if (cJSON_IsNumber(watch) && isfinite(watch->valuedouble) && watch->valuedouble >= 0) {
        snapshot.watch_count = watch->valuedouble >= (double)UINT16_MAX
            ? UINT16_MAX : (uint16_t)watch->valuedouble;
        has_watch_count = true;
    }

    const cJSON *refresh = cJSON_GetObjectItemCaseSensitive(root, "refresh_seconds");
    if (cJSON_IsNumber(refresh) && isfinite(refresh->valuedouble) && refresh->valuedouble > 0) {
        snapshot.refresh_seconds = refresh->valuedouble >= (double)UINT16_MAX
            ? UINT16_MAX : (uint16_t)refresh->valuedouble;
    }

    const cJSON *stocks = cJSON_GetObjectItemCaseSensitive(root, "stocks");
    if (cJSON_IsArray(stocks)) {
        int count = 0;
        const cJSON *entry;
        cJSON_ArrayForEach(entry, stocks) {
            if (count >= STOCK_SNAPSHOT_MAX) break;
            if (!parse_quote(entry, &snapshot.quotes[count])) continue;
            count++;
        }
        snapshot.count = (uint8_t)count;
    }

    /* 配置版本为可选字段：缺失按 0，不触发同步发现。 */
    const cJSON *cv = cJSON_GetObjectItemCaseSensitive(root, "config_version");
    if (cJSON_IsNumber(cv) && isfinite(cv->valuedouble) && cv->valuedouble >= 0
        && cv->valuedouble <= UINT32_MAX) {
        snapshot.config_version = (uint32_t)cv->valuedouble;
    }

    /* 旧服务端没有 watch_count 时，用实际返回条数兜底，避免误清空缓存。 */
    if (!has_watch_count) snapshot.watch_count = snapshot.count;

    cJSON_Delete(root);
    *out = snapshot;
    return true;
}

void stock_snapshot_apply(stock_snapshot_t *snapshot, const stock_snapshot_t *update)
{
    if (!snapshot || !update) return;

    if (update->watch_count == 0) {
        stock_snapshot_clear(snapshot);
        return;
    }

    if (update->count > 0) {
        *snapshot = *update;
        return;
    }

    /* 仍有关注但本次没有行情：保留旧报价，只更新节奏与版本信息。 */
    snapshot->watch_count     = update->watch_count;
    snapshot->refresh_seconds = update->refresh_seconds;
    snapshot->config_version  = update->config_version;
}

uint32_t stock_snapshot_refresh_ms(const stock_snapshot_t *snapshot)
{
    if (!snapshot || snapshot->watch_count == 0) return STOCK_REFRESH_EMPTY_MS;

    uint32_t seconds = snapshot->refresh_seconds;
    if (seconds < STOCK_REFRESH_MIN_SEC) seconds = STOCK_REFRESH_MIN_SEC;
    if (seconds > STOCK_REFRESH_MAX_SEC) seconds = STOCK_REFRESH_MAX_SEC;
    return seconds * 1000U;
}

void stock_snapshot_clear(stock_snapshot_t *snapshot)
{
    if (snapshot) *snapshot = (stock_snapshot_t){0};
}
