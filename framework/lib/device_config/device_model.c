/* 设备配置整包纯模型实现：服务端 JSON → device_cfg_t → NVS JSON。 */
#include "device_model.h"

#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t clamp_u16(int value, int min, int max)
{
    if (value < min) return (uint16_t)min;
    if (value > max) return (uint16_t)max;
    return (uint16_t)value;
}

static bool json_bool(const cJSON *object, const char *key, bool fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsBool(item)) return cJSON_IsTrue(item);
    return fallback;
}

static uint16_t json_u16(const cJSON *object, const char *key, uint16_t fallback, int min, int max)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item) || item->valuedouble < 0) return fallback;
    return clamp_u16((int)item->valuedouble, min, max);
}

static bool parse_hhmm(const char *text, uint16_t *out)
{
    if (!text) return false;
    int hour = -1, minute = -1;
    if (sscanf(text, "%d:%d", &hour, &minute) != 2) return false;
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
    *out = (uint16_t)(hour * 60 + minute);
    return true;
}

/* 夜间窗口：非法 HH:MM 保留进入时的值（默认或上次配置），不整包拒绝。 */
static void parse_night(const cJSON *group, device_night_t *night)
{
    night->enabled = json_bool(group, "enabled", night->enabled);
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(group, "start");
    if (cJSON_IsString(item) && item->valuestring) parse_hhmm(item->valuestring, &night->start_min);
    item = cJSON_GetObjectItemCaseSensitive(group, "end");
    if (cJSON_IsString(item) && item->valuestring) parse_hhmm(item->valuestring, &night->end_min);
}

void device_model_defaults(device_cfg_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->version = 0;
    out->display.flip = false;
    out->display.next_interval_sec = 30;
    out->display.night_off.enabled = false;
    out->display.night_off.start_min = 23 * 60;
    out->display.night_off.end_min = 7 * 60;
    out->focus.enabled = true;
    out->focus.sit_minutes = 45;
    out->focus.rest_minutes = 5;
    out->focus.daily_goal = 6;
    out->market.enabled = true;
    out->market.red_up = true;
}

/* 公共解析：以默认值为底，逐组宽容覆盖；version 缺失/非法即失败。 */
static bool parse_common(const cJSON *root, device_cfg_t *out)
{
    if (!cJSON_IsObject(root)) return false;
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (!cJSON_IsNumber(version) || version->valuedouble < 0
        || version->valuedouble > 4294967295.0) return false;
    out->version = (uint32_t)version->valuedouble;

    const cJSON *display = cJSON_GetObjectItemCaseSensitive(root, "display");
    if (cJSON_IsObject(display)) {
        out->display.flip = json_bool(display, "flip", out->display.flip);
        out->display.next_interval_sec =
            json_u16(display, "next_interval_sec", out->display.next_interval_sec, 5, 120);
        const cJSON *night = cJSON_GetObjectItemCaseSensitive(display, "night_off");
        if (cJSON_IsObject(night)) parse_night(night, &out->display.night_off);
    }

    const cJSON *focus = cJSON_GetObjectItemCaseSensitive(root, "focus");
    if (cJSON_IsObject(focus)) {
        out->focus.enabled = json_bool(focus, "enabled", out->focus.enabled);
        out->focus.sit_minutes = json_u16(focus, "sit_minutes", out->focus.sit_minutes, 5, 180);
        out->focus.rest_minutes = json_u16(focus, "rest_minutes", out->focus.rest_minutes, 1, 60);
        out->focus.daily_goal = json_u16(focus, "daily_goal", out->focus.daily_goal, 1, 20);
    }

    const cJSON *market = cJSON_GetObjectItemCaseSensitive(root, "market");
    if (cJSON_IsObject(market)) {
        out->market.enabled = json_bool(market, "enabled", out->market.enabled);
        out->market.red_up = json_bool(market, "red_up", out->market.red_up);
    }
    return true;
}

bool device_model_parse(const char *json, device_cfg_t *out)
{
    if (!json || !out) return false;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    device_cfg_t candidate;
    device_model_defaults(&candidate);
    bool ok = parse_common(root, &candidate) && candidate.version >= 1;
    cJSON_Delete(root);
    if (!ok) return false;
    *out = candidate;
    return true;
}

bool device_model_parse_stored(const char *json, device_cfg_t *out)
{
    if (!json || !out) return false;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    device_cfg_t candidate;
    device_model_defaults(&candidate);
    const cJSON *schema = cJSON_GetObjectItemCaseSensitive(root, "schema");
    bool ok = cJSON_IsNumber(schema) && (int)schema->valuedouble == DEVICE_CFG_SCHEMA
        && parse_common(root, &candidate);
    cJSON_Delete(root);
    if (!ok) return false;
    *out = candidate;
    return true;
}

char *device_model_json(const device_cfg_t *cfg)
{
    if (!cfg) return NULL;
    char buf[320];
    int n = snprintf(buf, sizeof(buf),
        "{\"schema\":%d,\"version\":%u,"
        "\"display\":{\"flip\":%s,\"next_interval_sec\":%u,"
        "\"night_off\":{\"enabled\":%s,\"start\":\"%02u:%02u\",\"end\":\"%02u:%02u\"}},"
        "\"focus\":{\"enabled\":%s,\"sit_minutes\":%u,\"rest_minutes\":%u,\"daily_goal\":%u},"
        "\"market\":{\"enabled\":%s,\"red_up\":%s}}",
        DEVICE_CFG_SCHEMA, (unsigned)cfg->version,
        cfg->display.flip ? "true" : "false", (unsigned)cfg->display.next_interval_sec,
        cfg->display.night_off.enabled ? "true" : "false",
        (unsigned)(cfg->display.night_off.start_min / 60), (unsigned)(cfg->display.night_off.start_min % 60),
        (unsigned)(cfg->display.night_off.end_min / 60), (unsigned)(cfg->display.night_off.end_min % 60),
        cfg->focus.enabled ? "true" : "false",
        (unsigned)cfg->focus.sit_minutes, (unsigned)cfg->focus.rest_minutes, (unsigned)cfg->focus.daily_goal,
        cfg->market.enabled ? "true" : "false", cfg->market.red_up ? "true" : "false");
    if (n < 0 || (size_t)n >= sizeof(buf)) return NULL;
    char *json = malloc((size_t)n + 1);
    if (!json) return NULL;
    memcpy(json, buf, (size_t)n + 1);
    return json;
}

int device_model_minutes_utc8(int64_t epoch_ms)
{
    /* 设备无时区配置，夜间窗口按固定 UTC+8 折算（产品只面向中文时区）。 */
    int64_t seconds = epoch_ms / 1000 + 8 * 3600;
    int minutes = (int)((seconds / 60) % 1440);
    if (minutes < 0) minutes += 1440;
    return minutes;
}

bool device_model_night_active(const device_night_t *night, int minutes_of_day)
{
    if (!night || !night->enabled) return false;
    if (minutes_of_day < 0 || minutes_of_day >= 1440) return false;
    int start = night->start_min, end = night->end_min;
    if (start == end) return false;                 /* 起止相同视为无效窗口 */
    if (start < end) return minutes_of_day >= start && minutes_of_day < end;
    return minutes_of_day >= start || minutes_of_day < end;   /* 跨零点 */
}

bool device_model_same(const device_cfg_t *a, const device_cfg_t *b)
{
    if (!a || !b) return false;
    if (a->display.flip != b->display.flip) return false;
    if (a->display.next_interval_sec != b->display.next_interval_sec) return false;
    if (a->display.night_off.enabled != b->display.night_off.enabled) return false;
    if (a->display.night_off.start_min != b->display.night_off.start_min) return false;
    if (a->display.night_off.end_min != b->display.night_off.end_min) return false;
    if (a->focus.enabled != b->focus.enabled) return false;
    if (a->focus.sit_minutes != b->focus.sit_minutes) return false;
    if (a->focus.rest_minutes != b->focus.rest_minutes) return false;
    if (a->focus.daily_goal != b->focus.daily_goal) return false;
    if (a->market.enabled != b->market.enabled) return false;
    if (a->market.red_up != b->market.red_up) return false;
    return true;
}
