/**
 * @file ble_presence.c
 * @brief BLE 手机在场探测：一次性配对获取 IRK，运行期被动扫描解析 RPA
 *
 * 运行期不建立连接，只监听广播并用 IRK 解析 iPhone 轮换的随机地址。
 * IRK 是敏感凭证，只保存在本机 NVS，日志与对外接口只暴露指纹。
 */

#include "ble_presence.h"

#include <esp_log.h>
#include <esp_coexist.h>
#include <esp_mac.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nvs.h>
#include <nvs_flash.h>

#include <host/ble_gap.h>
#include <host/ble_gatt.h>
#include <host/ble_hs.h>
#include <host/ble_sm.h>
#include <host/ble_store.h>
#include <host/util/util.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <os/os_mbuf.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>
#include <store/config/ble_store_config.h>

#include <stdio.h>
#include <string.h>

static const char *TAG = "BLE_PRES";

#define IRK_NVS_NAMESPACE   "ble_presence"
#define IRK_NVS_KEY         "irk"
#define ENROLL_DEFAULT_MS   120000
/* 快照里的 present 只表示“最近有信号”，真正的离场超时由番茄状态机决定。 */
#define PRESENT_WINDOW_MS   5000
/* 扫描占空比约 1/2：在 WiFi/BLE 共存下仍能发现 iPhone 每秒数次的心跳广播，
 * 同时保留足够的网络吞吐。 */
#define SCAN_INTERVAL_UNIT  160   /* 100ms */
#define SCAN_WINDOW_UNIT    80    /* 50ms */
#define ADDR_CACHE_SIZE     32

typedef struct {
    uint8_t addr[6];
    bool    resolved;
} addr_cache_entry_t;

static struct {
    SemaphoreHandle_t lock;
    bool     initialized;
    bool     synced;
    bool     enrolled;
    bool     advertising;
    bool     advertising_requested;
    bool     scanning;
    bool     scan_requested;
    int8_t   rssi;
    int64_t  last_seen_ms;
    uint32_t resolved_count;
    uint32_t generation;
    uint8_t  irk[16];          /* ah() 使用的大端序 */
    char     fingerprint[BLE_IRK_FINGERPRINT_LEN];
    char     device_name[24];
    uint8_t  own_addr_type;
    int64_t  enroll_deadline_ms;
} s_state;

static esp_timer_handle_t s_enroll_timer;
static esp_timer_handle_t s_scan_retry_timer;
/* 配对成功后主动断开连接：iPhone 已连接时会抑制自身广播，
 * 保持连接反而让在场探测失明；IRK 到手后延迟几秒断开，
 * 让 iOS 回到空闲态恢复广播，探测立即生效。 */
static esp_timer_handle_t s_terminate_timer;
static uint16_t s_conn_handle;
static esp_timer_handle_t s_capture_timer;
static esp_timer_handle_t s_adv_retry_timer;
static uint8_t s_capture_attempts;
static addr_cache_entry_t s_addr_cache[ADDR_CACHE_SIZE];
static size_t s_addr_cache_count;
static volatile bool s_cache_invalidate;

static int gap_event(struct ble_gap_event *event, void *arg);

/* NimBLE 的 config store 初始化函数没有公开头文件声明，按 IDF 例程约定引用。 */
void ble_store_config_init(void);

static void state_lock(void)
{
    if (s_state.lock) xSemaphoreTake(s_state.lock, portMAX_DELAY);
}

static void state_unlock(void)
{
    if (s_state.lock) xSemaphoreGive(s_state.lock);
}

static int64_t monotonic_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* ---------- IRK 持久化：只存本机，绝不上报 ---------- */

static bool load_irk(uint8_t irk[16])
{
    nvs_handle_t handle;
    if (nvs_open(IRK_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return false;
    size_t length = 16;
    esp_err_t err = nvs_get_blob(handle, IRK_NVS_KEY, irk, &length);
    nvs_close(handle);
    return err == ESP_OK && length == 16;
}

static esp_err_t save_irk(const uint8_t irk[16])
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(IRK_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, IRK_NVS_KEY, irk, 16);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static void erase_irk(void)
{
    nvs_handle_t handle;
    if (nvs_open(IRK_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    nvs_erase_key(handle, IRK_NVS_KEY);
    nvs_commit(handle);
    nvs_close(handle);
}

/* 用实验里验证过的测试向量检查 AES 实现与字节序。 */
static void irk_selftest(void)
{
    static const uint8_t test_irk[16] = {
        0x7d, 0x6c, 0x57, 0xf0, 0x3e, 0x14, 0xeb, 0x84,
        0xd2, 0x1c, 0x10, 0xfe, 0xdd, 0x2d, 0xc7, 0xba,
    };
    static const uint8_t prand[3] = {0x5d, 0xd9, 0xc0};
    static const uint8_t expected[3] = {0xc4, 0x6e, 0x4f};
    uint8_t out[3];
    if (!ble_irk_ah(test_irk, prand, out) || memcmp(out, expected, 3) != 0) {
        ESP_LOGE(TAG, "IRK ah 自检失败，手机识别不可用");
    } else {
        ESP_LOGI(TAG, "IRK ah 自检通过");
    }
}

/* ---------- GATT：伪装心率外设，让 iOS 蓝牙列表显示设备 ---------- */

static int hr_access(uint16_t conn_handle, uint16_t attr_handle,
                     struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t value[2] = {0x00, 72};
        int rc = os_mbuf_append(ctxt->om, value, sizeof(value));
        return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) return 0;
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180D),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = BLE_UUID16_DECLARE(0x2A37),
                .access_cb = hr_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC,
            },
            {
                .uuid = BLE_UUID16_DECLARE(0x2A39),
                .access_cb = hr_access,
                .flags = BLE_GATT_CHR_F_WRITE,
            },
            {0},
        },
    },
    {0},
};

static int gatt_init(void)
{
    int rc = ble_gatts_count_cfg(s_gatt_svcs);
    if (rc != 0) return rc;
    return ble_gatts_add_svcs(s_gatt_svcs);
}

/* ---------- 扫描与 RPA 解析 ---------- */

static bool resolve_address(const uint8_t addr[6])
{
    /* NimBLE 的 ble_addr_t.val 是小端序：val[5] 是地址最高字节。
     * RPA 的最高两位为 0b01。 */
    if ((addr[5] & 0xC0) != 0x40) return false;

    if (s_cache_invalidate) {
        s_addr_cache_count = 0;
        s_cache_invalidate = false;
    }
    for (size_t i = 0; i < s_addr_cache_count; i++) {
        if (memcmp(s_addr_cache[i].addr, addr, 6) == 0) return s_addr_cache[i].resolved;
    }

    uint8_t irk[16];
    bool enrolled;
    state_lock();
    memcpy(irk, s_state.irk, sizeof(irk));
    enrolled = s_state.enrolled;
    state_unlock();
    if (!enrolled) return false;

    uint8_t prand[3] = {addr[5], addr[4], addr[3]};
    uint8_t hash[3] = {addr[2], addr[1], addr[0]};
    uint8_t computed[3];
    bool match = ble_irk_ah(irk, prand, computed) && memcmp(computed, hash, 3) == 0;

    if (s_addr_cache_count >= ADDR_CACHE_SIZE) s_addr_cache_count = 0;
    memcpy(s_addr_cache[s_addr_cache_count].addr, addr, 6);
    s_addr_cache[s_addr_cache_count].resolved = match;
    s_addr_cache_count++;
    return match;
}

static void handle_disc(const struct ble_gap_disc_desc *disc)
{
    if (!disc) return;
    if (!resolve_address(disc->addr.val)) return;

    state_lock();
    s_state.last_seen_ms = monotonic_ms();
    s_state.rssi = disc->rssi;
    s_state.resolved_count++;
    state_unlock();
}

/* ---------- 配对流程 ---------- */

static void start_scan(void);

/* 配对成功后延迟断开连接（实现在 GAP 事件段）。 */
static void schedule_terminate(void);

static int irk_iter(int obj_type, union ble_store_value *value, void *cookie)
{
    (void)obj_type;
    struct {
        uint8_t raw[16];
        bool found;
    } *capture = cookie;
    if (value->sec.irk_present) {
        memcpy(capture->raw, value->sec.irk, 16);
        capture->found = true;
        return 1; /* 停止遍历 */
    }
    return 0;
}

static void finish_enrollment(void)
{
    if (s_enroll_timer) esp_timer_stop(s_enroll_timer);
    if (s_adv_retry_timer) esp_timer_stop(s_adv_retry_timer);
    state_lock();
    s_state.advertising_requested = false;
    state_unlock();
    ble_gap_adv_stop();
    state_lock();
    s_state.advertising = false;
    bool want_scan = s_state.scan_requested;
    state_unlock();
    if (want_scan) start_scan();
}

static bool capture_peer_irk(void)
{
    struct {
        uint8_t raw[16];
        bool found;
    } capture = {0};

    if (ble_store_iterate(BLE_STORE_OBJ_TYPE_PEER_SEC, irk_iter, &capture) != 0 || !capture.found) {
        ESP_LOGW(TAG, "绑定记录里没有对端 IRK，请重试配对");
        return false;
    }

    uint8_t irk[16];
    ble_irk_reverse(irk, capture.raw);
    char fingerprint[BLE_IRK_FINGERPRINT_LEN];
    ble_irk_fingerprint(irk, fingerprint);
    ESP_LOGI(TAG, "已获取手机 IRK，指纹 %s", fingerprint);
    esp_err_t save_err = save_irk(irk);
    if (save_err != ESP_OK) {
        ESP_LOGW(TAG, "保存手机 IRK 失败: %s", esp_err_to_name(save_err));
    }

    state_lock();
    memcpy(s_state.irk, irk, sizeof(irk));
    memcpy(s_state.fingerprint, fingerprint, sizeof(fingerprint));
    s_state.enrolled = true;
    s_state.generation++;
    state_unlock();

    s_cache_invalidate = true;
    if (s_capture_timer) esp_timer_stop(s_capture_timer);
    finish_enrollment();
    schedule_terminate();
    return true;
}

/* 部分 iOS 版本在加密完成事件之后才写入绑定记录，短暂重试几次。 */
static void capture_retry(void *arg)
{
    (void)arg;
    state_lock();
    bool enrolled = s_state.enrolled;
    state_unlock();
    if (enrolled) return;
    if (capture_peer_irk()) return;
    if (++s_capture_attempts < 5 && s_capture_timer) {
        esp_timer_start_once(s_capture_timer, 400 * 1000);
    }
}

static void schedule_capture(void)
{
    if (!s_capture_timer) return;
    s_capture_attempts = 0;
    esp_timer_stop(s_capture_timer);
    esp_timer_start_once(s_capture_timer, 300 * 1000);
}

static void start_advertising(void)
{
    bool should;
    state_lock();
    should = s_state.synced && s_state.advertising_requested && !s_state.advertising;
    uint8_t own_addr_type = s_state.own_addr_type;
    state_unlock();
    if (!should) return;

    uint8_t adv[31];
    size_t length = 0;
    const size_t name_length = strlen(s_state.device_name);

    /* Flags：LE 通用可发现、不支持经典蓝牙 */
    adv[length++] = 2;
    adv[length++] = 0x01;
    adv[length++] = 0x06;
    /* Complete Local Name */
    adv[length++] = (uint8_t)(name_length + 1);
    adv[length++] = 0x09;
    memcpy(adv + length, s_state.device_name, name_length);
    length += name_length;
    /* Complete list of 16-bit Service UUIDs：心率服务 */
    adv[length++] = 3;
    adv[length++] = 0x03;
    adv[length++] = 0x0D;
    adv[length++] = 0x18;
    /* Appearance：心率传感器（0x0341） */
    adv[length++] = 3;
    adv[length++] = 0x19;
    adv[length++] = 0x41;
    adv[length++] = 0x03;

    int rc = ble_gap_adv_set_data(adv, (int)length);
    if (rc != 0) {
        ESP_LOGW(TAG, "设置广播数据失败 rc=%d", rc);
        return;
    }

    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_ITVL_MS(500);
    params.itvl_max = BLE_GAP_ADV_ITVL_MS(500);

    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        state_lock();
        s_state.advertising = true;
        state_unlock();
        if (s_adv_retry_timer) esp_timer_stop(s_adv_retry_timer);
        ESP_LOGI(TAG, "配对窗口已打开，设备名 %s", s_state.device_name);
    } else {
        ESP_LOGW(TAG, "启动广播失败 rc=%d", rc);
        if (s_adv_retry_timer) esp_timer_start_once(s_adv_retry_timer, 500 * 1000);
    }
}

static void stop_scan(void)
{
    state_lock();
    bool was_scanning = s_state.scanning;
    state_unlock();
    if (was_scanning) ble_gap_disc_cancel();
    state_lock();
    s_state.scanning = false;
    state_unlock();
}

static void start_scan(void)
{
    bool should;
    uint8_t own_addr_type;
    state_lock();
    should = s_state.synced && s_state.enrolled && s_state.scan_requested
             && !s_state.advertising && !s_state.scanning;
    own_addr_type = s_state.own_addr_type;
    state_unlock();
    if (!should) return;

    struct ble_gap_disc_params params = {0};
    params.itvl = SCAN_INTERVAL_UNIT;
    params.window = SCAN_WINDOW_UNIT;
    params.passive = 1;
    params.filter_duplicates = 0;

    int rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        state_lock();
        s_state.scanning = true;
        state_unlock();
        ESP_LOGI(TAG, "开始被动扫描");
    } else {
        ESP_LOGW(TAG, "启动扫描失败 rc=%d", rc);
    }
}

static void maybe_restart_advertising(void)
{
    state_lock();
    bool should = s_state.advertising_requested && !s_state.enrolled;
    state_unlock();
    if (should) start_advertising();
}

/* 广播启动失败（如扫描刚取消、控制器未完成切换返回 EBUSY）时，
 * 配对窗口内每 500ms 重试，避免一次失败让整个窗口哑掉。 */
static void adv_retry(void *arg)
{
    (void)arg;
    state_lock();
    bool should = s_state.advertising_requested && !s_state.advertising;
    state_unlock();
    if (should) start_advertising();
}

static void enroll_timeout(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "配对窗口结束");
    ble_presence_stop_enroll();
}

static void scan_retry(void *arg)
{
    (void)arg;
    start_scan();
}

/* 延迟断开回调：此时 IRK 已确认写入本机 NVS，连接使命完成。 */
static void terminate_link(void *arg)
{
    (void)arg;
    state_lock();
    uint16_t handle = s_conn_handle;
    state_unlock();
    if (!handle) return;
    ESP_LOGI(TAG, "配对已完成，主动断开连接让手机恢复广播");
    /* 0x13 = Remote User Terminated Connection。 */
    int rc = ble_gap_terminate(handle, 0x13);
    if (rc != 0 && rc != BLE_HS_ENOTCONN) {
        ESP_LOGW(TAG, "主动断开失败 rc=%d", rc);
    }
}

static void schedule_terminate(void)
{
    if (!s_terminate_timer) return;
    esp_timer_stop(s_terminate_timer);
    /* 延迟数秒：留出 iOS 写完绑定记录与 GATT 收尾的时间窗口。 */
    esp_timer_start_once(s_terminate_timer, 3000 * 1000);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            /* 连接建立后控制器的可连接广播已终止，但 NimBLE 不会为本路径
             * 再发 ADV_COMPLETE，必须在这里同步标志位，否则断开后
             * maybe_restart_advertising() 会以为广播还在而无法重试。 */
            state_lock();
            s_state.advertising = false;
            s_conn_handle = event->connect.conn_handle;
            state_unlock();
            ESP_LOGI(TAG, "手机已连接，发起配对");
            int rc = ble_gap_security_initiate(event->connect.conn_handle);
            if (rc != 0) ESP_LOGW(TAG, "发起配对失败 rc=%d", rc);
        } else {
            ESP_LOGW(TAG, "手机连接失败 status=%d", event->connect.status);
            maybe_restart_advertising();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "手机断开 reason=%d", event->disconnect.reason);
        state_lock();
        s_conn_handle = 0;
        state_unlock();
        if (s_terminate_timer) esp_timer_stop(s_terminate_timer);
        /* 有些 iOS 版本在断开前才把 IRK 写入绑定记录。 */
        if (!s_state.enrolled) {
            if (!capture_peer_irk()) schedule_capture();
        }
        maybe_restart_advertising();
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.status == 0) {
            struct ble_gap_conn_desc desc;
            if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) == 0) {
                ESP_LOGI(TAG, "链路加密完成 key_size=%u bonded=%u",
                         desc.sec_state.key_size, desc.sec_state.bonded);
            } else {
                ESP_LOGI(TAG, "链路加密完成");
            }
            if (!capture_peer_irk()) schedule_capture();
        } else {
            ESP_LOGW(TAG, "链路加密失败 status=%d (0x%x)",
                     event->enc_change.status, event->enc_change.status);
        }
        return 0;

    case BLE_GAP_EVENT_PARING_COMPLETE:
        ESP_LOGI(TAG, "配对完成 status=%d (0x%x)",
                 event->pairing_complete.status, event->pairing_complete.status);
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* 手机还留着旧绑定、但本机已清空时，删掉旧记录后直接重试，
         * 否则 iOS 会反复发起配对并最终断开。 */
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
            ESP_LOGI(TAG, "手机重新配对，已删除旧绑定");
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (event->passkey.params.action == BLE_SM_IOACT_NUMCMP) {
            struct ble_sm_io pkey = {0};
            pkey.action = BLE_SM_IOACT_NUMCMP;
            pkey.numcmp_accept = 1;
            ble_sm_inject_io(event->passkey.conn_handle, &pkey);
        }
        return 0;

    case BLE_GAP_EVENT_DISC:
        handle_disc(&event->disc);
        return 0;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        state_lock();
        s_state.scanning = false;
        bool want_scan = s_state.scan_requested && !s_state.advertising;
        state_unlock();
        if (want_scan && s_scan_retry_timer) {
            esp_timer_start_once(s_scan_retry_timer, 500 * 1000);
        }
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        state_lock();
        s_state.advertising = false;
        state_unlock();
        maybe_restart_advertising();
        return 0;

    default:
        return 0;
    }
}

/* ---------- NimBLE 任务 ---------- */

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE 复位 reason=%d", reason);
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "BLE 地址初始化失败 rc=%d", rc);
        return;
    }
    uint8_t own_addr_type = 0;
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "BLE 地址类型推导失败 rc=%d", rc);
        return;
    }

    state_lock();
    s_state.synced = true;
    s_state.own_addr_type = own_addr_type;
    bool advertising = s_state.advertising_requested;
    bool scanning = s_state.scan_requested;
    state_unlock();

    if (advertising) start_advertising();
    else if (scanning) start_scan();
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---------- 对外接口 ---------- */

esp_err_t ble_presence_init(void)
{
    if (s_state.initialized) return ESP_OK;

    s_state.lock = xSemaphoreCreateMutex();
    if (!s_state.lock) return ESP_ERR_NO_MEM;

    const esp_timer_create_args_t enroll_args = {
        .callback = enroll_timeout,
        .name = "ble_enroll",
    };
    const esp_timer_create_args_t scan_args = {
        .callback = scan_retry,
        .name = "ble_scan_retry",
    };
    const esp_timer_create_args_t capture_args = {
        .callback = capture_retry,
        .name = "ble_capture",
    };
    const esp_timer_create_args_t adv_retry_args = {
        .callback = adv_retry,
        .name = "ble_adv_retry",
    };
    const esp_timer_create_args_t terminate_args = {
        .callback = terminate_link,
        .name = "ble_terminate",
    };
    esp_err_t err = esp_timer_create(&enroll_args, &s_enroll_timer);
    if (err == ESP_OK) err = esp_timer_create(&scan_args, &s_scan_retry_timer);
    if (err == ESP_OK) err = esp_timer_create(&capture_args, &s_capture_timer);
    if (err == ESP_OK) err = esp_timer_create(&adv_retry_args, &s_adv_retry_timer);
    if (err == ESP_OK) err = esp_timer_create(&terminate_args, &s_terminate_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "创建 BLE 定时器失败: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_BT) == ESP_OK) {
        snprintf(s_state.device_name, sizeof(s_state.device_name), "Dibao-%02X%02X", mac[4], mac[5]);
    } else {
        snprintf(s_state.device_name, sizeof(s_state.device_name), "Dibao-BLE");
    }

    uint8_t irk[16];
    if (load_irk(irk)) {
        memcpy(s_state.irk, irk, sizeof(irk));
        ble_irk_fingerprint(irk, s_state.fingerprint);
        s_state.enrolled = true;
        ESP_LOGI(TAG, "已加载手机 IRK 指纹 %s", s_state.fingerprint);
    } else {
        ESP_LOGI(TAG, "尚未配对手机");
    }

    irk_selftest();

    err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NimBLE 初始化失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 设备以 WiFi 内容拉取为主，BLE 只做低频在场扫描；优先保 WiFi/TLS。 */
    esp_err_t coex_err = esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
    if (coex_err != ESP_OK) {
        ESP_LOGW(TAG, "设置 WiFi 共存优先失败: %s", esp_err_to_name(coex_err));
    }

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    /* 先使用 legacy Just Works：同样建立 128 位加密链路并分发 IRK。
     * 之前 SC 也失败，但真正的死锁在密钥分发阶段（见下方 our_key_dist），
     * 与 SC 本身无关；等配对稳定后再单独验证 SC。 */
    ble_hs_cfg.sm_sc = 0;
    /* 关键：本机不对外分发 ID/IRK。NimBLE 只有在 BLE_HS_PVCY（host privacy）
     * 打开时才会真正发送自己的 Identity Information；我们为省 RAM 关掉了
     * PVCY，如果 Pairing Response 里仍声明会分发 ID 密钥，手机就会一直等
     * 本机的 IRK，双方在 key exchange 阶段互等 30 秒直到 iPhone 断开。
     * 所以本机只声明 ENC（LTK），但要向手机索取 ENC|ID（IRK）。 */
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = gatt_init();
    if (rc != 0) {
        ESP_LOGE(TAG, "注册 GATT 服务失败 rc=%d", rc);
        return ESP_FAIL;
    }
    ble_svc_gap_device_name_set(s_state.device_name);
    ble_store_config_init();

    nimble_port_freertos_init(host_task);
    s_state.initialized = true;
    ESP_LOGI(TAG, "BLE 初始化完成，设备名 %s", s_state.device_name);
    return ESP_OK;
}

esp_err_t ble_presence_start_enroll(uint32_t timeout_ms)
{
    if (!s_state.initialized) return ESP_ERR_INVALID_STATE;
    if (timeout_ms == 0) timeout_ms = ENROLL_DEFAULT_MS;

    state_lock();
    bool already = s_state.advertising;
    s_state.advertising_requested = true;
    s_state.enroll_deadline_ms = monotonic_ms() + timeout_ms;
    state_unlock();

    if (s_enroll_timer) {
        esp_timer_stop(s_enroll_timer);
        esp_timer_start_once(s_enroll_timer, (uint64_t)timeout_ms * 1000);
    }
    if (s_capture_timer) esp_timer_stop(s_capture_timer);
    s_capture_attempts = 0;
    if (!already) {
        /* 每次重新配对前清空 NimBLE 绑定记录，避免旧手机的 IRK 被优先读到。
         * 本机保存的 IRK 不动：用户取消配对时仍可用旧手机继续探测。 */
        ble_store_clear();
        stop_scan();
        start_advertising();
    }
    return ESP_OK;
}

void ble_presence_stop_enroll(void)
{
    if (s_enroll_timer) esp_timer_stop(s_enroll_timer);
    if (s_adv_retry_timer) esp_timer_stop(s_adv_retry_timer);
    state_lock();
    s_state.advertising_requested = false;
    state_unlock();
    ble_gap_adv_stop();
    state_lock();
    s_state.advertising = false;
    bool want_scan = s_state.scan_requested;
    state_unlock();
    if (want_scan) start_scan();
}

esp_err_t ble_presence_clear_irk(void)
{
    if (!s_state.initialized) {
        /* BLE 尚未惰性初始化：只清掉 NVS，避免残留上一台手机。 */
        erase_irk();
        return ESP_OK;
    }

    ble_presence_stop_enroll();
    stop_scan();
    if (s_capture_timer) esp_timer_stop(s_capture_timer);
    s_capture_attempts = 0;
    erase_irk();
    ble_store_clear();

    state_lock();
    memset(s_state.irk, 0, sizeof(s_state.irk));
    s_state.fingerprint[0] = '\0';
    s_state.enrolled = false;
    s_state.last_seen_ms = 0;
    s_state.resolved_count = 0;
    s_state.rssi = 0;
    s_state.generation++;
    state_unlock();

    s_cache_invalidate = true;
    ESP_LOGI(TAG, "已清除手机配对");
    return ESP_OK;
}

void ble_presence_set_scanning(bool enabled)
{
    state_lock();
    s_state.scan_requested = enabled;
    state_unlock();
    if (enabled) start_scan();
    else stop_scan();
}

void ble_presence_get_snapshot(ble_presence_snapshot_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    int64_t now = monotonic_ms();

    state_lock();
    out->initialized = s_state.initialized;
    out->enrolled = s_state.enrolled;
    out->advertising = s_state.advertising;
    out->scanning = s_state.scanning;
    out->rssi = s_state.rssi;
    out->last_seen_ms = s_state.last_seen_ms;
    out->resolved_count = s_state.resolved_count;
    out->generation = s_state.generation;
    memcpy(out->fingerprint, s_state.fingerprint, sizeof(out->fingerprint));
    memcpy(out->device_name, s_state.device_name, sizeof(out->device_name));
    if (s_state.advertising && s_state.enroll_deadline_ms > now) {
        out->enroll_remaining_ms = (uint32_t)(s_state.enroll_deadline_ms - now);
    }
    out->present = s_state.enrolled && s_state.last_seen_ms > 0
                   && now - s_state.last_seen_ms < PRESENT_WINDOW_MS;
    state_unlock();
}

uint32_t ble_presence_generation(void)
{
    state_lock();
    uint32_t generation = s_state.generation;
    state_unlock();
    return generation;
}
