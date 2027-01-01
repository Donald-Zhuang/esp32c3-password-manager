#include "app.h"

#include "mgmt/mgmt_command.h"
#include "mgmt/mgmt_serial.h"
#include "mgmt/mgmt_web.h"
#include "ble/ble_hid.h"
#include "core/vault.h"

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "pm_app";

#define SETTINGS_NS "pm_settings"
#define DEFAULT_LOCK_TIMEOUT_S 120
#define MIN_LOCK_TIMEOUT_S 30
#define MAX_UNLOCK_WAIT_S 30

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[] asm("_binary_index_html_end");
extern const uint8_t app_js_start[] asm("_binary_app_js_start");
extern const uint8_t app_js_end[] asm("_binary_app_js_end");
extern const uint8_t style_css_start[] asm("_binary_style_css_start");
extern const uint8_t style_css_end[] asm("_binary_style_css_end");

static SemaphoreHandle_t s_mu;
static app_mgmt_t s_mgmt = APP_MGMT_NONE;
static const char *s_mgmt_last_stage = "";
static bool s_locking;
static bool s_pending_lock;
static uint32_t s_timeout_s = DEFAULT_LOCK_TIMEOUT_S;
static uint64_t s_last_activity_ms;
static uint64_t s_lockout_until_ms;
static uint32_t s_fail_count;
static char s_device_id[9];
static char s_ap_ssid[33];
static char s_ap_wpa[33];
static char s_web_token[33];

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static bool timeout_allowed(uint32_t s)
{
    return s == 30 || s == 60 || s == 120 || s == 300 || s == 600;
}

static uint32_t wait_remaining_s_locked(uint64_t now)
{
    if (s_lockout_until_ms <= now) {
        return 0;
    }
    uint64_t diff = s_lockout_until_ms - now;
    uint64_t sec = (diff + 999) / 1000;
    return sec > MAX_UNLOCK_WAIT_S ? MAX_UNLOCK_WAIT_S : (uint32_t)sec;
}

static void register_auth_failure(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (s_fail_count < 0xFFFF) {
        s_fail_count++;
    }
    uint32_t shift = s_fail_count > 0 ? s_fail_count - 1 : 0;
    if (shift > 5) {
        shift = 5;
    }
    uint32_t wait = 1u << shift; /* 2,4,8,16,30(上限) */
    if (wait > MAX_UNLOCK_WAIT_S) {
        wait = MAX_UNLOCK_WAIT_S;
    }
    s_lockout_until_ms = now_ms() + (uint64_t)wait * 1000;
    xSemaphoreGive(s_mu);
}

static void clear_auth_failures(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_fail_count = 0;
    s_lockout_until_ms = 0;
    xSemaphoreGive(s_mu);
}

static void load_settings(void)
{
    s_timeout_s = DEFAULT_LOCK_TIMEOUT_S;
    nvs_handle_t h;
    if (nvs_open(SETTINGS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint32_t v = 0;
        if (nvs_get_u32(h, "lock_timeout", &v) == ESP_OK && timeout_allowed(v)) {
            s_timeout_s = v;
        }
        nvs_close(h);
    }
}

static esp_err_t save_lock_timeout(uint32_t seconds)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(SETTINGS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u32(h, "lock_timeout", seconds);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

static void clear_settings_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open(SETTINGS_NS, NVS_READWRITE, &h) == ESP_OK) {
        (void)nvs_erase_all(h);
        (void)nvs_commit(h);
        nvs_close(h);
    }
}

static void fill_random_chars(char *dst, size_t len, const char *alphabet)
{
    size_t n = strlen(alphabet);
    for (size_t i = 0; i < len; ++i) {
        /* 无偏拒绝采样 */
        uint32_t r;
        uint32_t limit = 256u - (256u % n);
        do {
            uint8_t b;
            esp_fill_random(&b, 1);
            r = b;
        } while (r >= limit);
        dst[i] = alphabet[r % n];
    }
    dst[len] = 0;
}

static void generate_web_credentials(void)
{
    char ssid[33];
    snprintf(ssid, sizeof(ssid), "PM-%s", s_device_id);
    char wpa[16];
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    fill_random_chars(wpa, 12, alphabet);
    uint8_t raw[16];
    esp_fill_random(raw, sizeof(raw));
    char token[33];
    for (int i = 0; i < 16; ++i) {
        snprintf(&token[i * 2], 3, "%02x", raw[i]);
    }
    memcpy(s_ap_ssid, ssid, sizeof(s_ap_ssid));
    snprintf(s_ap_wpa, sizeof(s_ap_wpa), "%s", wpa);
    memcpy(s_web_token, token, sizeof(s_web_token));
    memset(wpa, 0, sizeof(wpa));
    memset(token, 0, sizeof(token));
    memset(raw, 0, sizeof(raw));
}

esp_err_t app_init(void)
{
    s_mu = xSemaphoreCreateMutex();
    if (s_mu == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        (void)nvs_flash_erase();
        nvs_err = nvs_flash_init();
    }
    if (nvs_err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 初始化失败: %s", esp_err_to_name(nvs_err));
    }
    uint8_t mac[6] = {0};
    esp_err_t mac_err = esp_efuse_mac_get_default(mac);
    if (mac_err == ESP_OK) {
        snprintf(s_device_id, sizeof(s_device_id), "%02X%02X", mac[4], mac[5]);
    } else {
        snprintf(s_device_id, sizeof(s_device_id), "%04X", (unsigned)(esp_random() & 0xFFFF));
    }
    load_settings();

    vault_err_t verr = vault_init();
    if (verr != VAULT_OK) {
        ESP_LOGE(TAG, "保险库挂载失败: %s", vault_err_name(verr));
    }
    ESP_LOGI(TAG, "设备 %s，固件 %s，保险库 %s%s", s_device_id, APP_FW_VERSION,
             vault_exists() ? "存在" : (vault_is_fault() ? "损坏" : "不存在"),
             verr == VAULT_OK ? "" : "（需在设备上处理）");

    if (ble_hid_init() != ESP_OK) {
        ESP_LOGE(TAG, "BLE HID 初始化失败，板端与管理功能仍可使用");
    }
    /* 方案 A：串口管理任务/UART 驱动改为在用户开启 PC 管理时按需创建，
     * 未开启管理时不常驻占用约 16KB 堆，留给 Wi-Fi 网页管理。 */
    if (mgmt_web_init() != ESP_OK) {
        ESP_LOGE(TAG, "网页管理服务初始化失败");
    }
    return ESP_OK;
}

void app_get_info(app_info_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    uint64_t now = now_ms();
    app_mgmt_t mode;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    mode = s_mgmt;
    out->mgmt_mode = mode;
    out->lock_timeout_s = s_timeout_s;
    out->unlock_wait_s = wait_remaining_s_locked(now);
    uint64_t elapsed = now > s_last_activity_ms ? now - s_last_activity_ms : 0;
    uint64_t remain_ms = ((uint64_t)s_timeout_s * 1000 > elapsed) ? ((uint64_t)s_timeout_s * 1000 - elapsed) : 0;
    out->idle_remaining_s = (uint32_t)((remain_ms + 999) / 1000);
    snprintf(out->fw_version, sizeof(out->fw_version), "%s", APP_FW_VERSION);
    snprintf(out->device_id, sizeof(out->device_id), "%s", s_device_id);
    if (mode == APP_MGMT_WEB) {
        snprintf(out->ap_ssid, sizeof(out->ap_ssid), "%s", s_ap_ssid);
        snprintf(out->ap_wpa, sizeof(out->ap_wpa), "%s", s_ap_wpa);
        snprintf(out->ap_ip, sizeof(out->ap_ip), "192.168.4.1");
    }
    xSemaphoreGive(s_mu);

    out->vault_exists = vault_exists();
    out->vault_fault = vault_is_fault();
    out->unlocked = vault_is_unlocked();
    if (!out->unlocked) {
        out->idle_remaining_s = 0;
    }
    out->record_count = out->unlocked ? vault_count() : 0;
    out->capacity_used = out->unlocked ? vault_capacity_used() : 0;
    out->capacity_total = out->unlocked ? vault_capacity_total() : 0;
}

bool app_is_unlocked(void)
{
    return vault_is_unlocked();
}

app_mgmt_t app_mgmt_mode(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    app_mgmt_t mode = s_mgmt;
    xSemaphoreGive(s_mu);
    return mode;
}

vault_err_t app_create_vault(const char *password)
{
    if (vault_exists()) {
        return VAULT_ERR_STATE;
    }
    if (!vault_password_valid(password)) {
        return VAULT_ERR_INVALID;
    }
    vault_err_t err = vault_create(password);
    if (err == VAULT_OK) {
        clear_auth_failures();
        xSemaphoreTake(s_mu, portMAX_DELAY);
        s_last_activity_ms = now_ms();
        xSemaphoreGive(s_mu);
    }
    return err;
}

vault_err_t app_unlock(const char *password)
{
    uint64_t now = now_ms();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    uint32_t wait = wait_remaining_s_locked(now);
    bool locking = s_locking;
    xSemaphoreGive(s_mu);
    if (locking) {
        return VAULT_ERR_STATE;
    }
    if (wait > 0) {
        return VAULT_ERR_AUTH;
    }
    vault_err_t err = vault_unlock(password);
    if (err == VAULT_OK) {
        clear_auth_failures();
        xSemaphoreTake(s_mu, portMAX_DELAY);
        s_last_activity_ms = now_ms();
        xSemaphoreGive(s_mu);
        ble_hid_on_unlock();
    } else if (err == VAULT_ERR_AUTH) {
        register_auth_failure();
    }
    return err;
}

uint32_t app_unlock_wait_remaining_s(void)
{
    uint64_t now = now_ms();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    uint32_t wait = wait_remaining_s_locked(now);
    xSemaphoreGive(s_mu);
    return wait;
}

vault_err_t app_verify_password(const char *password)
{
    if (!vault_is_unlocked()) {
        return VAULT_ERR_LOCKED;
    }
    uint64_t now = now_ms();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    uint32_t wait = wait_remaining_s_locked(now);
    xSemaphoreGive(s_mu);
    if (wait > 0) {
        return VAULT_ERR_AUTH;
    }
    vault_err_t err = vault_verify_password(password);
    if (err == VAULT_OK) {
        clear_auth_failures();
        app_notify_activity();
    } else if (err == VAULT_ERR_AUTH) {
        register_auth_failure();
    }
    return err;
}

vault_err_t app_change_password(const char *current, const char *new_password)
{
    if (!vault_is_unlocked()) {
        return VAULT_ERR_LOCKED;
    }
    if (!vault_password_valid(new_password)) {
        return VAULT_ERR_INVALID;
    }
    uint64_t now = now_ms();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    uint32_t wait = wait_remaining_s_locked(now);
    xSemaphoreGive(s_mu);
    if (wait > 0) {
        return VAULT_ERR_AUTH;
    }
    vault_err_t err = vault_change_password_checked(current, new_password);
    if (err == VAULT_OK) {
        clear_auth_failures();
        app_notify_activity();
    } else if (err == VAULT_ERR_AUTH) {
        register_auth_failure();
    }
    return err;
}

void app_notify_activity(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (!s_locking && vault_is_unlocked()) {
        s_last_activity_ms = now_ms();
    }
    xSemaphoreGive(s_mu);
}

vault_err_t app_retry_init(void)
{
    return vault_init();
}

void app_lock(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (s_locking) {
        xSemaphoreGive(s_mu);
        return;
    }
    s_locking = true;
    s_pending_lock = false;
    app_mgmt_t mode = s_mgmt;
    s_mgmt = APP_MGMT_NONE;
    memset(s_ap_ssid, 0, sizeof(s_ap_ssid));
    memset(s_ap_wpa, 0, sizeof(s_ap_wpa));
    memset(s_web_token, 0, sizeof(s_web_token));
    xSemaphoreGive(s_mu);

    if (mode == APP_MGMT_WEB) {
        mgmt_web_stop();
    } else if (mode == APP_MGMT_SERIAL) {
        esp_err_t serr = mgmt_serial_stop();
        if (serr != ESP_OK) {
            ESP_LOGE(TAG, "锁定前停止串口管理失败: 0x%X (%s)", (unsigned)serr, esp_err_to_name(serr));
        }
    }
    vault_lock();
    ble_hid_on_lock();

    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_last_activity_ms = 0;
    s_locking = false;
    xSemaphoreGive(s_mu);
}

void app_request_lock(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_pending_lock = true;
    xSemaphoreGive(s_mu);
}

void app_tick(void)
{
    /* 若上次停止串口管理超时，任务可能已在后台退出；每轮 UI tick 非阻塞回收。 */
    esp_err_t reap_err = mgmt_serial_reap_stopped();
    if (reap_err != ESP_OK && reap_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "回收串口管理资源失败: 0x%X (%s)", (unsigned)reap_err, esp_err_to_name(reap_err));
    }
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool pending = s_pending_lock;
    xSemaphoreGive(s_mu);
    if (pending) {
        app_lock();
        return;
    }
    ble_status_t st;
    memset(&st, 0, sizeof(st));
    ble_hid_get_status(&st);
    uint64_t now = now_ms();
    bool expired = false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (!s_locking && s_pending_lock) {
        /* 稍后由下一轮 app_tick 处理 */
    } else if (!s_locking && vault_is_unlocked() && st.send_result != BLE_SEND_RESULT_RUNNING) {
        if (now > s_last_activity_ms && (now - s_last_activity_ms) >= (uint64_t)s_timeout_s * 1000) {
            expired = true;
        }
    }
    xSemaphoreGive(s_mu);
    if (expired) {
        app_lock();
    }
}

esp_err_t app_mgmt_start(app_mgmt_t mode)
{
    if (mode != APP_MGMT_SERIAL && mode != APP_MGMT_WEB) {
        s_mgmt_last_stage = "参数检查";
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (s_locking || !vault_is_unlocked() || s_mgmt != APP_MGMT_NONE) {
        xSemaphoreGive(s_mu);
        s_mgmt_last_stage = "状态检查";
        return ESP_ERR_INVALID_STATE;
    }
    if (mode == APP_MGMT_SERIAL) {
        s_mgmt = APP_MGMT_SERIAL;
        s_mgmt_last_stage = "";
        s_last_activity_ms = now_ms();
        xSemaphoreGive(s_mu);
        ble_hid_pause(false);
        esp_err_t serr = mgmt_serial_start();
        if (serr != ESP_OK) {
            s_mgmt_last_stage = "启动串口管理";
            ESP_LOGE(TAG, "管理入口开启失败: mode=SERIAL 错误码=0x%X (%s) 阶段=%s",
                     (unsigned)serr, esp_err_to_name(serr), s_mgmt_last_stage);
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_mgmt = APP_MGMT_NONE;
            s_last_activity_ms = 0;
            xSemaphoreGive(s_mu);
            ble_hid_resume_from_management();
            return serr;
        }
        return ESP_OK;
    }
    generate_web_credentials();
    s_mgmt = APP_MGMT_WEB;
    s_last_activity_ms = now_ms();
    char ssid[33];
    char wpa[33];
    char token[33];
    memcpy(ssid, s_ap_ssid, sizeof(ssid));
    memcpy(wpa, s_ap_wpa, sizeof(wpa));
    memcpy(token, s_web_token, sizeof(token));
    xSemaphoreGive(s_mu);
    ble_hid_pause(true);
    esp_err_t err = mgmt_web_start(ssid, wpa, token);
    if (err != ESP_OK) {
        s_mgmt_last_stage = mgmt_web_last_error_stage();
        ESP_LOGE(TAG, "管理入口开启失败: mode=WEB 错误码=0x%X (%s) 阶段=%s",
                 (unsigned)err, esp_err_to_name(err), s_mgmt_last_stage);
    } else {
        s_mgmt_last_stage = "";
    }
    memset(wpa, 0, sizeof(wpa));
    memset(token, 0, sizeof(token));
    if (err != ESP_OK) {
        xSemaphoreTake(s_mu, portMAX_DELAY);
        s_mgmt = APP_MGMT_NONE;
        memset(s_ap_ssid, 0, sizeof(s_ap_ssid));
        memset(s_ap_wpa, 0, sizeof(s_ap_wpa));
        memset(s_web_token, 0, sizeof(s_web_token));
        xSemaphoreGive(s_mu);
        mgmt_web_stop();
        ble_hid_resume_from_management();
        return err;
    }
    return ESP_OK;
}

esp_err_t app_mgmt_stop(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (s_locking) {
        xSemaphoreGive(s_mu);
        s_mgmt_last_stage = "关闭前检查";
        return ESP_ERR_INVALID_STATE;
    }
    app_mgmt_t mode = s_mgmt;
    s_mgmt = APP_MGMT_NONE;
    memset(s_ap_ssid, 0, sizeof(s_ap_ssid));
    memset(s_ap_wpa, 0, sizeof(s_ap_wpa));
    memset(s_web_token, 0, sizeof(s_web_token));
    xSemaphoreGive(s_mu);
    esp_err_t stop_err = ESP_OK;
    if (mode == APP_MGMT_WEB) {
        mgmt_web_stop();
    } else if (mode == APP_MGMT_SERIAL) {
        stop_err = mgmt_serial_stop();
        if (stop_err != ESP_OK) {
            s_mgmt_last_stage = "停止串口管理";
            ESP_LOGE(TAG, "管理入口关闭失败: mode=SERIAL 错误码=0x%X (%s) 阶段=%s",
                     (unsigned)stop_err, esp_err_to_name(stop_err), s_mgmt_last_stage);
        }
    }
    if (mode != APP_MGMT_NONE) {
        ble_hid_resume_from_management();
    }
    if (stop_err == ESP_OK) {
        s_mgmt_last_stage = "";
    }
    return stop_err;
}

const char *app_mgmt_last_error_stage(void)
{
    return s_mgmt_last_stage;
}

bool app_mgmt_active(app_mgmt_t mode)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool ok = !s_locking && s_mgmt == mode && mode != APP_MGMT_NONE && vault_is_unlocked();
    xSemaphoreGive(s_mu);
    return ok;
}

bool app_touch(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool active = !s_locking && s_mgmt != APP_MGMT_NONE && vault_is_unlocked();
    if (active) {
        s_last_activity_ms = now_ms();
    }
    xSemaphoreGive(s_mu);
    return active;
}

uint32_t app_lock_timeout_s(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    uint32_t v = s_timeout_s;
    xSemaphoreGive(s_mu);
    return v;
}

esp_err_t app_set_lock_timeout_s(uint32_t seconds)
{
    if (!timeout_allowed(seconds)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = save_lock_timeout(seconds);
    if (err != ESP_OK) {
        return err;
    }
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_timeout_s = seconds;
    xSemaphoreGive(s_mu);
    return ESP_OK;
}

const char *app_keyboard_layout_id(void)
{
    return "US";
}

vault_err_t app_destroy_vault(void)
{
    if (vault_is_unlocked()) {
        app_lock();
    }
    vault_err_t err = vault_destroy();
    if (err != VAULT_OK) {
        return err;
    }
    /* 清除蓝牙绑定：先结束 BLE 会话，再逐个删除注册表与 NimBLE 密钥。 */
    ble_hid_on_lock();
    ble_target_info_t targets[BLE_TARGETS_MAX];
    size_t n = ble_hid_list_targets(targets, BLE_TARGETS_MAX);
    for (size_t i = 0; i < n; ++i) {
        (void)ble_hid_forget(targets[i].addr, targets[i].addr_type);
    }
    clear_settings_nvs();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_timeout_s = DEFAULT_LOCK_TIMEOUT_S;
    s_fail_count = 0;
    s_lockout_until_ms = 0;
    s_pending_lock = false;
    s_last_activity_ms = 0;
    xSemaphoreGive(s_mu);
    return VAULT_OK;
}

const uint8_t *app_web_asset(const char *path, size_t *len, const char **mime)
{
    if (path == NULL || len == NULL || mime == NULL) {
        return NULL;
    }
    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        *mime = "text/html; charset=utf-8";
        *len = (size_t)(index_html_end - index_html_start);
        return index_html_start;
    }
    if (strcmp(path, "/app.js") == 0) {
        *mime = "application/javascript; charset=utf-8";
        *len = (size_t)(app_js_end - app_js_start);
        return app_js_start;
    }
    if (strcmp(path, "/style.css") == 0) {
        *mime = "text/css; charset=utf-8";
        *len = (size_t)(style_css_end - style_css_start);
        return style_css_start;
    }
    return NULL;
}
