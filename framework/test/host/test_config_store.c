#include "app_config.h"
#include "nvs_manager.h"
#include <nvs.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char persisted[4096];
static bool fail_save, fail_read, fail_init;
static unsigned writes;

esp_err_t nvs_manager_init(void) { return fail_init ? ESP_FAIL : ESP_OK; }
esp_err_t nvs_manager_get_str(const char *key, char *out, size_t *length)
{
    if (fail_read || fail_init) return ESP_FAIL;
    if (strcmp(key, "config_v2") != 0 || !persisted[0]) return ESP_ERR_NVS_NOT_FOUND;
    size_t required = strlen(persisted) + 1;
    if (out && *length < required) return ESP_ERR_INVALID_SIZE;
    if (out) memcpy(out, persisted, required);
    *length = required;
    return ESP_OK;
}
esp_err_t nvs_manager_set_str(const char *key, const char *value)
{
    assert(!strcmp(key, "config_v2") && strlen(value) < sizeof(persisted));
    if (fail_save || fail_init) return ESP_FAIL;
    strcpy(persisted, value);
    writes++;
    return ESP_OK;
}
esp_err_t nvs_manager_erase(const char *key)
{
    (void)key;
    persisted[0] = '\0';
    return ESP_OK;
}

static void check_created(void)
{
    app_config_t active, saved;
    app_config_status_t status;
    assert(app_config_init() == ESP_OK);
    app_config_get_active(&active);
    app_config_get_saved(&saved);
    app_config_get_status(&status);
    assert(status.state == APP_CONFIG_CREATED);
    assert(active.schema_version == APP_CONFIG_SCHEMA);
    assert(!active.device_id[0] && !active.device_token[0]);
    assert(!strcmp(active.wifi_ssid, "") && active.next_interval_ms == 0);
}

static void check_save(void)
{
    app_config_t active;
    assert(app_config_init() == ESP_OK);
    assert(app_config_save_registration("db-abc", "dbt-token") == ESP_OK);
    app_config_get_active(&active);
    assert(!strcmp(active.device_id, "db-abc") && !strcmp(active.device_token, "dbt-token"));

    /* 修改服务器地址会清空旧令牌，强制重新注册。 */
    assert(app_config_save_server("http://new-host:8088/", 1, 30000) == ESP_OK);
    app_config_get_active(&active);
    assert(!strcmp(active.api_base_url, "http://new-host:8088"));
    assert(!active.device_token[0] && !active.device_id[0]);
    assert(active.display_flip == 1 && active.next_interval_ms == 30000);

    assert(app_config_save_wifi("Home", "secret123") == ESP_OK);
    app_config_get_active(&active);
    assert(!strcmp(active.wifi_ssid, "Home") && !strcmp(active.wifi_password, "secret123"));
    assert(writes >= 3);
}

static void check_reload(void)
{
    app_config_t active;
    app_config_status_t status;
    app_config_t config = {.schema_version = APP_CONFIG_SCHEMA};
    strcpy(config.api_base_url, "http://new-host:8088");
    strcpy(config.wifi_ssid, "Home");
    char *json = config_model_json(&config, true);
    assert(json);
    strcpy(persisted, json);
    free(json);
    assert(app_config_init() == ESP_OK);
    app_config_get_active(&active);
    app_config_get_status(&status);
    assert(status.state == APP_CONFIG_LOADED);
    assert(!strcmp(active.api_base_url, "http://new-host:8088"));
    assert(!strcmp(active.wifi_ssid, "Home"));
}

static void check_corrupt(void)
{
    app_config_t active;
    app_config_status_t status;
    strcpy(persisted, "{broken");
    assert(app_config_init() == ESP_OK);
    app_config_get_active(&active);
    app_config_get_status(&status);
    assert(status.state == APP_CONFIG_INVALID_RETAINED);
    assert(!active.api_base_url[0] && !active.device_token[0]);
}

static void check_read_failure(void)
{
    app_config_status_t status;
    fail_read = true;
    assert(app_config_init() == ESP_OK);
    app_config_get_status(&status);
    assert(status.state == APP_CONFIG_READ_FAILED);
}

static void check_storage_failure(void)
{
    app_config_status_t status;
    app_config_t active;
    fail_init = true;
    assert(app_config_init() == ESP_OK);
    app_config_get_status(&status);
    assert(status.state == APP_CONFIG_STORAGE_UNAVAILABLE);
    assert(app_config_is_degraded());
    assert(app_config_save_registration("db-x", "dbt-y") != ESP_OK);
    app_config_get_active(&active);
    assert(!active.device_id[0]);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *scenario = argv[1];
    if (!strcmp(scenario, "defaults")) check_created();
    else if (!strcmp(scenario, "save")) check_save();
    else if (!strcmp(scenario, "reload")) check_reload();
    else if (!strcmp(scenario, "corrupt")) check_corrupt();
    else if (!strcmp(scenario, "read-failure")) check_read_failure();
    else if (!strcmp(scenario, "nvs-init-failure")) check_storage_failure();
    else return 2;
    puts("config_store: PASS");
    return 0;
}
