#include "content_fsm.h"
#include "config_model.h"
#include "content_item.h"
#include "device_model.h"
#include "stock_snapshot.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static app_config_t sample(void)
{
    app_config_t config = {0};
    config.schema_version = APP_CONFIG_SCHEMA;
    snprintf(config.api_base_url, sizeof(config.api_base_url), "http://192.168.1.10:8088/");
    snprintf(config.device_id, sizeof(config.device_id), "db-1234567890");
    snprintf(config.device_token, sizeof(config.device_token), "dbt_example-token");
    snprintf(config.wifi_ssid, sizeof(config.wifi_ssid), "Home");
    snprintf(config.wifi_password, sizeof(config.wifi_password), "secret123");
    return config;
}

static void test_config_roundtrip(void)
{
    app_config_t config = sample();
    assert(config_model_validate(&config));
    char *json = config_model_json(&config, true);
    assert(json);
    app_config_t parsed = {0};
    assert(config_model_parse(json, &parsed));
    assert(!strcmp(parsed.api_base_url, config.api_base_url));
    assert(!strcmp(parsed.device_token, config.device_token));
    assert(!strcmp(parsed.wifi_password, config.wifi_password));
    free(json);

    config.schema_version = 1;
    assert(!config_model_validate(&config));
    config = sample();
    config.device_token[0] = '\0';
    assert(config_model_validate(&config));
    config = sample();
    config.device_id[0] = '\0';
    assert(!config_model_validate(&config));
}

static void test_urls(void)
{
    app_config_t config = sample();
    char url[CONFIG_URL_MAX];
    assert(config_model_next_url(&config, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/next"));
    assert(config_model_stocks_url(&config, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/stocks"));
    assert(config_model_reaction_url(&config, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/reaction"));
    assert(config_model_config_url(&config, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/config"));
    assert(config_model_config_ack_url(&config, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/config/ack"));
    assert(config_model_register_url(&config, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/register"));
    assert(config_model_me_url(&config, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/me"));
    assert(config_model_pairing_refresh_url(&config, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/pairing/refresh"));

    config.device_token[0] = '\0';
    assert(!config_model_next_url(&config, url, sizeof(url)));
    assert(config_model_register_url(&config, url, sizeof(url)));
    config.api_base_url[0] = '\0';
    assert(!config_model_register_url(&config, url, sizeof(url)));
}

static void test_hardware_id(void)
{
    const uint8_t mac[6] = {0x00, 0x11, 0x22, 0xaa, 0xbb, 0xcc};
    char id[CONFIG_DEVICE_MAX];
    assert(config_model_hardware_id(mac, id, sizeof(id)));
    assert(!strcmp(id, "esp32s3-001122aabbcc"));
    assert(!config_model_hardware_id(mac, id, 8));
}

static void test_content_parse(void)
{
    const char *json = "{\"item_id\":7,\"title\":\"Hello\",\"image_url\":\"http://host/a.jpg\","
                       "\"published_at\":\"2026-12-04 10:00\",\"age_sec\":120,\"open_count\":2,"
                       "\"config_version\":5}";
    content_item_t item;
    assert(content_item_parse(json, &item));
    assert(item.id == 7 && !strcmp(item.title, "Hello") && !strcmp(item.image_url, "http://host/a.jpg"));
    assert(item.age_sec == 120 && item.open_count == 2);
    /* 配置版本：next 响应携带的同步发现信号；缺失按 0 不触发 */
    assert(item.config_version == 5);
    assert(content_item_parse("{\"item_id\":8,\"title\":\"T\",\"image_url\":\"\","
                              "\"published_at\":\"2026-12-04 10:00\"}", &item));
    assert(item.config_version == 0);
}

static void test_stock_snapshot(void)
{
    const char *json = "{\"refresh_seconds\":30,\"watch_count\":2,\"config_version\":9,\"stocks\":["
                       "{\"code\":\"sh000001\",\"name\":\"上证\",\"alias\":\"大盘\",\"change_pct\":0.85},"
                       "{\"code\":\"usAAPL\",\"name\":\"苹果\",\"change_pct\":-1.23},"
                       "{\"name\":\"\",\"change_pct\":1.0}]}";
    stock_snapshot_t snapshot = {0};
    assert(stock_snapshot_parse(json, &snapshot));
    assert(snapshot.watch_count == 2 && snapshot.count == 2 && snapshot.refresh_seconds == 30);
    assert(snapshot.config_version == 9);
    assert(snapshot.quotes[0].change_bp == 85 && snapshot.quotes[1].change_bp == -123);
    assert(!strcmp(snapshot.quotes[0].alias, "大盘"));
    assert(snapshot.quotes[1].alias[0] == '\0');
    assert(!strcmp(snapshot.quotes[1].code, "usAAPL"));
    assert(stock_snapshot_refresh_ms(&snapshot) == 30000);

    // 服务端暂时没抓到行情但用户仍有关注：保留旧报价。
    stock_snapshot_t empty = {.watch_count = 2, .refresh_seconds = 45};
    stock_snapshot_apply(&snapshot, &empty);
    assert(snapshot.count == 2 && snapshot.watch_count == 2 && snapshot.refresh_seconds == 45);
    assert(snapshot.config_version == 0);   /* 空响应不携带版本：清零不触发发现 */

    // 用户清空关注：清空本地缓存，并放慢轮询。
    stock_snapshot_t none = {0};
    stock_snapshot_apply(&snapshot, &none);
    assert(snapshot.count == 0 && snapshot.watch_count == 0);
    assert(stock_snapshot_refresh_ms(&snapshot) == 60000);

    // 非法响应不修改调用方数据。
    stock_snapshot_t before = snapshot;
    assert(!stock_snapshot_parse("not json", &snapshot));
    assert(!memcmp(&before, &snapshot, sizeof(snapshot)));
}

static void test_state_machine(void)
{
    app_state_t state = {0};
    app_state_shown(&state, 9, 1000, 10000);
    assert(state.view == APP_NORMAL);
    assert(app_state_tick(&state, 2000) == APP_ACTION_NONE);
    app_action_t action = app_state_button(&state, 2000);
    assert(action == APP_ACTION_NONE);
    action = app_state_tick(&state, 2500);
    assert(action == APP_ACTION_NEXT);
    app_state_shown(&state, 9, 3000, 10000);
    app_state_button(&state, 3000);
    assert(app_state_button(&state, 3200) == APP_ACTION_RATING);
    assert(app_state_button(&state, 3500) == APP_ACTION_RATING);
    assert(state.rating == 1);

    /* 三元评价循环：1=赞 → 2=中立 → 3=踩 → 0=未选（取消评价） */
    assert(app_state_button(&state, 3700) == APP_ACTION_RATING);
    assert(state.rating == 2);
    assert(app_state_button(&state, 3900) == APP_ACTION_RATING);
    assert(state.rating == 3);
    assert(app_state_button(&state, 4100) == APP_ACTION_RATING);
    assert(state.rating == 0);

    /* 未选超时：恢复展示，不提交（rating_deadline = 4100 + 5000） */
    assert(app_state_tick(&state, 9101) == APP_ACTION_RESTORE);
    assert(state.view == APP_NORMAL);

    /* 选定档超时：提交（双击进入 → 单击到赞 → 空闲 5 秒） */
    app_state_button(&state, 9200);
    assert(app_state_button(&state, 9400) == APP_ACTION_RATING);
    assert(app_state_button(&state, 9600) == APP_ACTION_RATING);
    assert(state.rating == 1);
    assert(app_state_tick(&state, 14601) == APP_ACTION_SUBMIT);
    app_state_rating_done(&state, 14601);
    assert(state.view == APP_FEEDBACK);
}

static void test_device_model(void)
{
    /* 服务端整包解析：默认值兜底 + 越界收敛到边界（不整包拒绝） */
    const char *server = "{\"version\":3,"
        "\"display\":{\"flip\":true,\"next_interval_sec\":999,"
        "\"night_off\":{\"enabled\":true,\"start\":\"23:30\",\"end\":\"07:15\"}},"
        "\"focus\":{\"enabled\":false,\"sit_minutes\":50,\"rest_minutes\":300,\"daily_goal\":99},"
        "\"market\":{\"enabled\":false,\"red_up\":false}}";
    device_cfg_t cfg;
    assert(device_model_parse(server, &cfg));
    assert(cfg.version == 3);
    assert(cfg.display.flip && cfg.display.next_interval_sec == 120);
    assert(cfg.display.night_off.enabled);
    assert(cfg.display.night_off.start_min == 23 * 60 + 30);
    assert(cfg.display.night_off.end_min == 7 * 60 + 15);
    assert(!cfg.focus.enabled && cfg.focus.sit_minutes == 50);
    assert(cfg.focus.rest_minutes == 60 && cfg.focus.daily_goal == 20);
    assert(!cfg.market.enabled && !cfg.market.red_up);

    /* 服务端响应 version>=1 才接受；缺 version / 非法 JSON 拒绝 */
    assert(!device_model_parse("{\"version\":0}", &cfg));
    assert(!device_model_parse("{\"display\":{}}", &cfg));
    assert(!device_model_parse("not json", &cfg));

    /* NVS 存储格式：schema 标记必须匹配；往返保持逐字段一致 */
    char *stored = device_model_json(&cfg);
    assert(stored);
    device_cfg_t loaded;
    device_model_defaults(&loaded);
    assert(device_model_parse_stored(stored, &loaded));
    assert(loaded.version == 3 && device_model_same(&cfg, &loaded));
    free(stored);
    assert(!device_model_parse_stored("{\"version\":1}", &loaded));   /* 缺 schema 标记 */

    /* 内置默认值（version=0：从未同步） */
    device_cfg_t defaults;
    device_model_defaults(&defaults);
    assert(defaults.version == 0 && defaults.display.next_interval_sec == 30);
    assert(!defaults.display.flip && !defaults.display.night_off.enabled);
    assert(defaults.focus.enabled && defaults.focus.sit_minutes == 45);
    assert(defaults.market.enabled && defaults.market.red_up);

    /* 夜间窗口：固定 UTC+8 折算、跨零点、端点不含、起止相同无效 */
    assert(device_model_minutes_utc8(0) == 8 * 60);
    device_night_t night = {.enabled = true, .start_min = 23 * 60, .end_min = 7 * 60};
    assert(device_model_night_active(&night, 23 * 60));
    assert(device_model_night_active(&night, 3 * 60));
    assert(!device_model_night_active(&night, 12 * 60));
    assert(!device_model_night_active(&night, 7 * 60));      /* end 不含 */
    assert(!device_model_night_active(&night, 23 * 60 - 1)); /* start 前不含 */
    night.start_min = night.end_min = 9 * 60;
    assert(!device_model_night_active(&night, 9 * 60));      /* 起止相同视为无效 */
    night.enabled = false;
    assert(!device_model_night_active(&night, 0));
}

int main(void)
{
    test_config_roundtrip();
    test_urls();
    test_hardware_id();
    test_device_model();
    test_content_parse();
    test_stock_snapshot();
    test_state_machine();
    puts("models: PASS");
    return 0;
}
