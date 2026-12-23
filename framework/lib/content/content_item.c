#include "content_item.h"
#include "config_model.h"
#include <cJSON.h>
#include <math.h>
#include <string.h>

static bool copy_field(const cJSON *root, const char *name, char *out, size_t size)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(root, name);
    if (!value || cJSON_IsNull(value)) { out[0] = '\0'; return true; }
    if (!cJSON_IsString(value) || strlen(value->valuestring) >= size) return false;
    strcpy(out, value->valuestring);
    return true;
}

/* 新鲜度是可选字段：缺失或非法时按默认值（0/未知）处理，不影响内容本身 */
static void parse_freshness(const cJSON *root, content_item_t *item)
{
    const cJSON *age = cJSON_GetObjectItemCaseSensitive(root, "age_sec");
    const cJSON *oc  = cJSON_GetObjectItemCaseSensitive(root, "open_count");
    if (cJSON_IsNumber(age) && isfinite(age->valuedouble)) {
        double v = age->valuedouble;
        if (v < 0) {
            item->age_sec = 0;
        } else if (v > (double)INT64_MAX) {
            item->age_sec = INT64_MAX;
        } else {
            item->age_sec = (int64_t)v;
        }
        item->freshness_known = true;
    }
    if (cJSON_IsNumber(oc) && isfinite(oc->valuedouble) && oc->valuedouble > 0) {
        item->open_count = oc->valuedouble >= (double)UINT8_MAX
            ? UINT8_MAX : (uint8_t)oc->valuedouble;
        item->freshness_known = true;
    }
    /* 两个字段都缺失时 freshness_known 保持 false */
}

bool content_item_parse(const char *json, content_item_t *out)
{
    if (!json || !out) return false;
    cJSON *root = cJSON_ParseWithOpts(json, NULL, true);
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "item_id");
    content_item_t item = {0};
    /* 兼容未提供评分标识的后端；此时内容可展示，但不能评分 */
    bool valid = cJSON_IsObject(root) && (!id || (cJSON_IsNumber(id) && isfinite(id->valuedouble)
        && id->valuedouble >= 1 && id->valuedouble <= UINT32_MAX
        && floor(id->valuedouble) == id->valuedouble));
    if (valid) {
        item.id = id ? (uint32_t)id->valuedouble : 0;
        valid = copy_field(root, "title", item.title, sizeof(item.title))
            && copy_field(root, "published_at", item.published_at, sizeof(item.published_at))
            && copy_field(root, "image_url", item.image_url, sizeof(item.image_url))
            && (!item.image_url[0] || config_model_http_url(item.image_url));
        if (valid) parse_freshness(root, &item);
        /* 配置版本为可选字段：缺失按 0，不触发同步发现。 */
        const cJSON *cv = cJSON_GetObjectItemCaseSensitive(root, "config_version");
        if (valid && cJSON_IsNumber(cv) && isfinite(cv->valuedouble) && cv->valuedouble >= 0
            && cv->valuedouble <= UINT32_MAX) {
            item.config_version = (uint32_t)cv->valuedouble;
        }
    }
    cJSON_Delete(root);
    if (valid) *out = item;
    return valid;
}
