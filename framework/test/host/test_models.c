#include "content_fsm.h"
#include "config_model.h"
#include "content_item.h"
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
    config.display_flip = 1;
    config.next_interval_ms = 60000;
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
    assert(parsed.display_flip == 1 && parsed.next_interval_ms == 60000);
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
    assert(config_model_rating_url(&config, 42, url, sizeof(url)));
    assert(!strcmp(url, "http://192.168.1.10:8088/v1/device/rating"));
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
                       "\"published_at\":\"2026-12-04 10:00\",\"age_sec\":120,\"open_count\":2}";
    content_item_t item;
    assert(content_item_parse(json, &item));
    assert(item.id == 7 && !strcmp(item.title, "Hello") && !strcmp(item.image_url, "http://host/a.jpg"));
    assert(item.age_sec == 120 && item.open_count == 2);
}

static void test_stock_snapshot(void)
{
    const char *json = "{\"refresh_seconds\":30,\"watch_count\":2,\"stocks\":["
                       "{\"code\":\"sh000001\",\"name\":\"上证\",\"alias\":\"大盘\",\"change_pct\":0.85},"
                       "{\"code\":\"usAAPL\",\"name\":\"苹果\",\"change_pct\":-1.23},"
                       "{\"name\":\"\",\"change_pct\":1.0}]}";
    stock_snapshot_t snapshot = {0};
    assert(stock_snapshot_parse(json, &snapshot));
    assert(snapshot.watch_count == 2 && snapshot.count == 2 && snapshot.refresh_seconds == 30);
    assert(snapshot.quotes[0].change_bp == 85 && snapshot.quotes[1].change_bp == -123);
    assert(!strcmp(snapshot.quotes[0].alias, "大盘"));
    assert(snapshot.quotes[1].alias[0] == '\0');
    assert(!strcmp(snapshot.quotes[1].code, "usAAPL"));
    assert(stock_snapshot_refresh_ms(&snapshot) == 30000);

    // 服务端暂时没抓到行情但用户仍有关注：保留旧报价。
    stock_snapshot_t empty = {.watch_count = 2, .refresh_seconds = 45};
    stock_snapshot_apply(&snapshot, &empty);
    assert(snapshot.count == 2 && snapshot.watch_count == 2 && snapshot.refresh_seconds == 45);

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
}

int main(void)
{
    test_config_roundtrip();
    test_urls();
    test_hardware_id();
    test_content_parse();
    test_stock_snapshot();
    test_state_machine();
    puts("models: PASS");
    return 0;
}
