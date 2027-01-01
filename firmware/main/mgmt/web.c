#include "mgmt_web.h"

#include "app.h"
#include "mgmt_command.h"

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *TAG = "pm_web";

#define AP_STARTED_BIT BIT0
#define AP_STOPPED_BIT BIT1
#define MAX_REQ_BODY 16384
#define CHUNK_SIZE 1024
#define TOKEN_PLACEHOLDER "__PM_TOKEN__"
/* esp_http_server 内部保留 3 个 LWIP socket。sdkconfig.defaults 中
 * CONFIG_LWIP_MAX_SOCKETS=8，因此 max_open_sockets 的最大合法值为 5；
 * 设为 6 时 httpd_start() 会返回 ESP_ERR_INVALID_ARG（实机 m02998）。 */
#define HTTPD_MAX_OPEN_SOCKETS 5
_Static_assert(HTTPD_MAX_OPEN_SOCKETS <= CONFIG_LWIP_MAX_SOCKETS - 3,
               "httpd max_open_sockets exceeds the LWIP socket budget");
/* 方案 B：SoftAP 启动后堆余量紧张，14,336B 的 HTTPD 任务栈在实机 m03796 创建失败
 * （ESP_ERR_HTTPD_TASK 0xB008）。ESP-IDF 默认 4096B；8,192B 保留充足余量，
 * 同时把更多堆留给 Wi-Fi/LWIP 与网页请求处理。 */
#define HTTPD_TASK_STACK 8192
_Static_assert(HTTPD_TASK_STACK >= 4096, "httpd stack must not be below the IDF default");
/* 浏览器（Chrome/Edge）请求头通常 600~1,000B，超过 IDF 默认 512B 会被 httpd 以
 * 431 “Header fields are too long” 拒绝（实机 m04591）。sdkconfig.defaults 设为 2,048B。 */
_Static_assert(CONFIG_HTTPD_MAX_REQ_HDR_LEN >= 2048,
               "CONFIG_HTTPD_MAX_REQ_HDR_LEN is too small for browser request headers");

static bool s_inited;
static bool s_running;
static bool s_wifi_started;
static bool s_stopping;
static int s_active_handlers;
static esp_netif_t *s_netif;
static EventGroupHandle_t s_events;
static SemaphoreHandle_t s_lock;
static httpd_handle_t s_server;
static esp_err_t s_last_err = ESP_OK;
static const char *s_last_stage = "";

/* 记录启动失败的阶段与底层错误码；屏幕只显示短代码，完整名称和堆信息写串口日志。 */
static esp_err_t web_fail(esp_err_t err, const char *stage)
{
    s_last_err = err;
    s_last_stage = stage;
    ESP_LOGE(TAG, "启动网页管理失败: 阶段=%s 错误码=0x%X (%s) heap=%u largest=%u",
             stage, (unsigned)err, esp_err_to_name(err),
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    return err;
}

const char *mgmt_web_last_error_stage(void)
{
    return s_last_stage;
}

esp_err_t mgmt_web_last_error(void)
{
    return s_last_err;
}

/* 以下会话字段由 s_lock 保护。 */
static char s_token_hex[33];
static bool s_token_valid;
static uint8_t s_bound_mac[6];
static bool s_bound_valid;

static const char *CSP =
    "default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; "
    "img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'";

static void set_security_headers(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Security-Policy", CSP);
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Permissions-Policy", "camera=(), microphone=(), geolocation=()");
}

static esp_err_t send_error_json(httpd_req_t *req, const char *status, const char *code, const char *message)
{
    char body[256];
    snprintf(body, sizeof(body), "{\"id\":null,\"ok\":false,\"error\":\"%s\",\"message\":\"%s\"}", code, message);
    set_security_headers(req);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

static bool handler_begin(void)
{
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_stopping) {
        s_active_handlers++;
        ok = true;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

static void handler_end(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_active_handlers > 0) {
        s_active_handlers--;
    }
    xSemaphoreGive(s_lock);
}

/* 仅允许已绑定的唯一客户端；以 Wi-Fi 驱动当前实际关联的 STA 为准。
 * 不依赖 AP_STACONNECTED 事件与首个 HTTP 请求的先后顺序，也不使用 DHCP 事件
 * 缓存的 IP：实机 m04293 中网页首个请求早于事件处理或 IP 不一致时会直接 403。 */
static bool peer_allowed(httpd_req_t *req)
{
    /* 只用 Wi-Fi 驱动当前关联的 STA MAC 鉴权；不调用 getpeername()：
     * 实机 m04591 中 httpd_req_to_sockfd() 的 fd 有效但 getpeername() 失败，
     * 导致首个请求被误拒（网页提示“当前客户端未获授权”）。MAC 绑定不需要客户端 IP。 */
    (void)req;
    wifi_sta_list_t list;
    memset(&list, 0, sizeof(list));
    esp_err_t err = esp_wifi_ap_get_sta_list(&list);
    if (err != ESP_OK || list.num != 1) {
        ESP_LOGW(TAG, "拒绝网页请求: 关联客户端异常 err=0x%X num=%d",
                 (unsigned)err, list.num);
        return false;
    }
    const uint8_t *mac = list.sta[0].mac;
    bool first_bind = false;
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_bound_valid) {
        memcpy(s_bound_mac, mac, 6);
        s_bound_valid = true;
        first_bind = true;
    }
    ok = (memcmp(s_bound_mac, mac, 6) == 0);
    xSemaphoreGive(s_lock);
    if (first_bind) {
        ESP_LOGI(TAG, "网页管理绑定首个请求客户端: mac=%02x:%02x:%02x:%02x:%02x:%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    if (!ok) {
        ESP_LOGW(TAG, "拒绝网页请求: 客户端 MAC 不匹配");
    }
    return ok;
}

static bool session_serving(void)
{
    bool ok;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    ok = s_token_valid && !s_stopping && s_running;
    xSemaphoreGive(s_lock);
    return ok;
}

static bool get_header(httpd_req_t *req, const char *name, char *buf, size_t bufsize)
{
    size_t len = httpd_req_get_hdr_value_len(req, name);
    if (len == 0 || len >= bufsize) {
        return false;
    }
    if (httpd_req_get_hdr_value_str(req, name, buf, bufsize) != ESP_OK) {
        return false;
    }
    return true;
}

static bool origin_allowed(httpd_req_t *req)
{
    size_t len = httpd_req_get_hdr_value_len(req, "Origin");
    if (len == 0) {
        return true; /* 非浏览器客户端可省略 Origin；令牌仍必需。 */
    }
    static const char expected[] = "http://192.168.4.1";
    if (len != sizeof(expected) - 1) {
        return false;
    }
    char buf[40];
    if (!get_header(req, "Origin", buf, sizeof(buf))) {
        return false;
    }
    return strcmp(buf, expected) == 0;
}

static bool token_ok(httpd_req_t *req)
{
    size_t len = httpd_req_get_hdr_value_len(req, "X-PM-Token");
    if (len != 32) {
        return false;
    }
    char presented[33];
    if (!get_header(req, "X-PM-Token", presented, sizeof(presented))) {
        return false;
    }
    char expected[33];
    bool valid = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    valid = s_token_valid;
    memcpy(expected, s_token_hex, sizeof(expected));
    xSemaphoreGive(s_lock);
    if (!valid) {
        memset(expected, 0, sizeof(expected));
        memset(presented, 0, sizeof(presented));
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < 32; ++i) {
        diff |= (uint8_t)presented[i] ^ (uint8_t)expected[i];
    }
    memset(expected, 0, sizeof(expected));
    memset(presented, 0, sizeof(presented));
    return diff == 0;
}

static bool content_type_json(httpd_req_t *req)
{
    size_t len = httpd_req_get_hdr_value_len(req, "Content-Type");
    if (len < 16) {
        return false;
    }
    char buf[64];
    if (!get_header(req, "Content-Type", buf, sizeof(buf))) {
        return false;
    }
    if (strncasecmp(buf, "application/json", 16) != 0) {
        return false;
    }
    return len == 16 || buf[16] == ';' || buf[16] == ' ' || buf[16] == '\t';
}

static httpd_uri_t make_uri(const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *), void *ctx)
{
    httpd_uri_t u;
    memset(&u, 0, sizeof(u));
    u.uri = uri;
    u.method = method;
    u.handler = handler;
    u.user_ctx = ctx;
    return u;
}

static esp_err_t root_handler(httpd_req_t *req);
static esp_err_t asset_handler(httpd_req_t *req);
static esp_err_t api_handler(httpd_req_t *req);

static esp_err_t send_asset_with_token(httpd_req_t *req, const uint8_t *asset, size_t asset_len, const char *mime, const char *token)
{
    size_t ph_len = strlen(TOKEN_PLACEHOLDER);
    size_t tok_len = strlen(token);
    size_t count = 0;
    for (size_t i = 0; i + ph_len <= asset_len; ) {
        if (memcmp(asset + i, TOKEN_PLACEHOLDER, ph_len) == 0) {
            count++;
            i += ph_len;
        } else {
            i++;
        }
    }
    if (count == 0) {
        /* 页面没有令牌占位符时服务端不注入脚本；页面功能会自行报“会话已失效”。 */
        ESP_LOGW(TAG, "内嵌页面缺少令牌占位符");
        set_security_headers(req);
        httpd_resp_set_type(req, mime);
        return httpd_resp_send(req, (const char *)asset, (ssize_t)asset_len);
    }
    size_t out_len = asset_len + count * (tok_len - ph_len);
    char *out = malloc(out_len + 1);
    if (out == NULL) {
        return send_error_json(req, "500 Internal Server Error", "internal", "内存不足");
    }
    size_t si = 0, di = 0;
    while (si < asset_len) {
        if (si + ph_len <= asset_len && memcmp(asset + si, TOKEN_PLACEHOLDER, ph_len) == 0) {
            memcpy(out + di, token, tok_len);
            di += tok_len;
            si += ph_len;
        } else {
            out[di++] = (char)asset[si++];
        }
    }
    out[di] = 0;
    set_security_headers(req);
    httpd_resp_set_type(req, mime);
    esp_err_t ret = httpd_resp_send(req, out, (ssize_t)di);
    memset(out, 0, out_len);
    free(out);
    return ret;
}

static esp_err_t static_common(httpd_req_t *req, const char *path)
{
    esp_err_t ret = ESP_OK;
    if (!peer_allowed(req)) {
        return send_error_json(req, "403 Forbidden", "forbidden", "当前客户端未获授权");
    }
    if (!session_serving() || !app_mgmt_active(APP_MGMT_WEB)) {
        return send_error_json(req, "409 Conflict", "management_closed", "管理会话已关闭");
    }
    size_t asset_len = 0;
    const char *mime = NULL;
    const uint8_t *asset = app_web_asset(path, &asset_len, &mime);
    if (asset == NULL || mime == NULL || asset_len == 0) {
        return send_error_json(req, "404 Not Found", "not_found", "资源不存在");
    }
    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        char token[33];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool valid = s_token_valid;
        memcpy(token, s_token_hex, sizeof(token));
        xSemaphoreGive(s_lock);
        if (!valid) {
            memset(token, 0, sizeof(token));
            return send_error_json(req, "409 Conflict", "management_closed", "管理会话已关闭");
        }
        ret = send_asset_with_token(req, asset, asset_len, mime, token);
        memset(token, 0, sizeof(token));
    } else {
        set_security_headers(req);
        httpd_resp_set_type(req, mime);
        ret = httpd_resp_send(req, (const char *)asset, (ssize_t)asset_len);
    }
    return ret;
}

static esp_err_t root_handler(httpd_req_t *req)
{
    if (!handler_begin()) {
        return ESP_FAIL;
    }
    esp_err_t ret = static_common(req, "/");
    handler_end();
    return ret;
}

static esp_err_t asset_handler(httpd_req_t *req)
{
    if (!handler_begin()) {
        return ESP_FAIL;
    }
    const char *path = (const char *)req->user_ctx;
    esp_err_t ret = static_common(req, path != NULL ? path : req->uri);
    handler_end();
    return ret;
}

static bool content_length_value(httpd_req_t *req, size_t *out)
{
    char buf[24];
    if (httpd_req_get_hdr_value_len(req, "Content-Length") == 0) {
        return false;
    }
    if (!get_header(req, "Content-Length", buf, sizeof(buf))) {
        return false;
    }
    size_t v = 0;
    if (buf[0] == 0) {
        return false;
    }
    for (size_t i = 0; buf[i] != 0; ++i) {
        if (buf[i] < '0' || buf[i] > '9') {
            return false;
        }
        v = v * 10 + (size_t)(buf[i] - '0');
        if (v > MAX_REQ_BODY) {
            return false;
        }
    }
    *out = v;
    return true;
}

static esp_err_t api_handler(httpd_req_t *req)
{
    if (!handler_begin()) {
        return ESP_FAIL;
    }
    esp_err_t ret = ESP_OK;
    char *body = NULL;
    if (!peer_allowed(req)) {
        ret = send_error_json(req, "403 Forbidden", "forbidden", "当前客户端未获授权");
        goto done;
    }
    if (!origin_allowed(req)) {
        ret = send_error_json(req, "403 Forbidden", "forbidden", "请求来源不被允许");
        goto done;
    }
    if (!token_ok(req)) {
        ret = send_error_json(req, "403 Forbidden", "forbidden", "会话令牌无效");
        goto done;
    }
    if (!app_mgmt_active(APP_MGMT_WEB)) {
        ret = send_error_json(req, "409 Conflict", "management_closed", "管理会话已关闭");
        goto done;
    }
    if (!content_type_json(req)) {
        ret = send_error_json(req, "415 Unsupported Media Type", "invalid_argument", "需要 application/json");
        goto done;
    }
    size_t body_len = 0;
    if (!content_length_value(req, &body_len)) {
        ret = send_error_json(req, "413 Payload Too Large", "invalid_argument", "请求体缺失或超出限制");
        goto done;
    }
    if (body_len == 0) {
        ret = send_error_json(req, "400 Bad Request", "invalid_argument", "请求体为空");
        goto done;
    }
    body = malloc(body_len + 1);
    if (body == NULL) {
        ret = send_error_json(req, "500 Internal Server Error", "internal", "内存不足");
        goto done;
    }
    size_t got = 0;
    int timeouts = 0;
    while (got < body_len) {
        int n = httpd_req_recv(req, body + got, body_len - got);
        if (n > 0) {
            got += (size_t)n;
            timeouts = 0;
        } else if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= 3) {
                break;
            }
        } else {
            break;
        }
    }
    if (got != body_len) {
        ret = send_error_json(req, "400 Bad Request", "invalid_argument", "请求体读取不完整");
        goto done;
    }
    body[body_len] = 0;
    bool post_lock = false;
    char *resp = mgmt_command_handle(MGMT_CHANNEL_WEB, body, body_len, &post_lock);
    memset(body, 0, body_len);
    free(body);
    body = NULL;
    if (resp == NULL) {
        ret = send_error_json(req, "500 Internal Server Error", "internal", "内存不足");
        goto done;
    }
    set_security_headers(req);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    ret = httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    mgmt_command_free(resp);
    if (post_lock) {
        /* 保险库提交后立即请求 UI 任务锁定、关闭热点并恢复 BLE。 */
        app_request_lock();
    }

done:
    if (body != NULL) {
        memset(body, 0, body_len);
        free(body);
    }
    handler_end();
    return ret;
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_AP_START) {
            xEventGroupSetBits(s_events, AP_STARTED_BIT);
        } else if (id == WIFI_EVENT_AP_STOP) {
            xEventGroupSetBits(s_events, AP_STOPPED_BIT);
        } else if (id == WIFI_EVENT_AP_STACONNECTED) {
            const wifi_event_ap_staconnected_t *ev = (const wifi_event_ap_staconnected_t *)data;
            bool bound = false;
            bool authorized = false;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            bound = s_bound_valid;
            if (bound) {
                authorized = (memcmp(s_bound_mac, ev->mac, 6) == 0);
            }
            xSemaphoreGive(s_lock);
            if (!bound) {
                ESP_LOGI(TAG, "管理客户端已关联，等待首个网页请求绑定");
            } else if (authorized) {
                ESP_LOGI(TAG, "管理客户端已连接");
            } else {
                ESP_LOGW(TAG, "拒绝非绑定客户端接入");
                esp_wifi_deauth_sta(ev->aid);
            }
        } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
            const wifi_event_ap_stadisconnected_t *ev = (const wifi_event_ap_stadisconnected_t *)data;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (s_bound_valid && memcmp(s_bound_mac, ev->mac, 6) == 0) {
                ESP_LOGI(TAG, "管理客户端已断开");
            }
            xSemaphoreGive(s_lock);
        }
    }
}

esp_err_t mgmt_web_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    s_last_err = ESP_OK;
    s_last_stage = "";
    s_lock = xSemaphoreCreateMutex();
    s_events = xEventGroupCreate();
    if (s_lock == NULL || s_events == NULL) {
        return web_fail(ESP_ERR_NO_MEM, "初始化事件组");
    }
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return web_fail(err, "网络初始化");
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return web_fail(err, "事件循环");
    }
    s_netif = esp_netif_create_default_wifi_ap();
    if (s_netif == NULL) {
        return web_fail(ESP_FAIL, "创建热点接口");
    }
    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wcfg);
    if (err != ESP_OK) {
        return web_fail(err, "初始化 Wi-Fi");
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        return web_fail(err, "设置 Wi-Fi 存储");
    }
    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
    if (err != ESP_OK) {
        return web_fail(err, "注册 Wi-Fi 事件");
    }
    s_inited = true;
    return ESP_OK;
}

static esp_err_t start_httpd(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = HTTPD_TASK_STACK;
    config.max_uri_handlers = 8;
    config.max_open_sockets = HTTPD_MAX_OPEN_SOCKETS;
    config.backlog_conn = 3;
    config.lru_purge_enable = true;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.server_port = 80;
    ESP_LOGI(TAG, "启动网页服务前: heap=%u largest=%u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        s_server = NULL;
        s_last_err = err;
        s_last_stage = "启动网页服务";
        return err;
    }
    ESP_LOGI(TAG, "网页服务已启动: stack=%d heap=%u largest=%u",
             HTTPD_TASK_STACK, (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    static const char *ASSET_JS = "/app.js";
    static const char *ASSET_CSS = "/style.css";
    httpd_uri_t uris[] = {
        make_uri("/", HTTP_GET, root_handler, NULL),
        make_uri("/index.html", HTTP_GET, root_handler, NULL),
        make_uri("/app.js", HTTP_GET, asset_handler, (void *)ASSET_JS),
        make_uri("/style.css", HTTP_GET, asset_handler, (void *)ASSET_CSS),
        make_uri("/api/cmd", HTTP_POST, api_handler, NULL),
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); ++i) {
        err = httpd_register_uri_handler(s_server, &uris[i]);
        if (err != ESP_OK) {
            s_last_err = err;
            s_last_stage = "注册网页路由";
            ESP_LOGE(TAG, "注册 HTTP 路由 %s 失败: %s", uris[i].uri, esp_err_to_name(err));
            httpd_stop(s_server);
            s_server = NULL;
            return err;
        }
    }
    return ESP_OK;
}

esp_err_t mgmt_web_start(const char *ssid, const char *wpa, const char *token)
{
    if (!s_inited) {
        return web_fail(s_last_err != ESP_OK ? s_last_err : ESP_ERR_INVALID_STATE,
                        s_last_stage[0] ? s_last_stage : "Wi-Fi 未初始化");
    }
    s_last_err = ESP_OK;
    s_last_stage = "";
    if (ssid == NULL || wpa == NULL || token == NULL) {
        return web_fail(ESP_ERR_INVALID_ARG, "参数检查");
    }
    size_t ssid_len = strlen(ssid);
    size_t wpa_len = strlen(wpa);
    size_t token_len = strlen(token);
    if (ssid_len == 0 || ssid_len > 32 || wpa_len < 8 || wpa_len > 63 || token_len != 32) {
        return web_fail(ESP_ERR_INVALID_ARG, "参数检查");
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_running || s_stopping) {
        xSemaphoreGive(s_lock);
        return web_fail(ESP_ERR_INVALID_STATE, "状态检查");
    }
    s_running = true;
    s_stopping = false;
    s_token_valid = true;
    memcpy(s_token_hex, token, sizeof(s_token_hex));
    s_bound_valid = false;
    memset(s_bound_mac, 0, sizeof(s_bound_mac));
    xSemaphoreGive(s_lock);

    ESP_LOGI(TAG, "开始启动网页管理: heap=%u largest=%u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    esp_err_t err = ESP_OK;
    if (s_wifi_started) {
        s_last_stage = "停止旧热点";
        xEventGroupClearBits(s_events, AP_STOPPED_BIT);
        esp_wifi_stop();
        xEventGroupWaitBits(s_events, AP_STOPPED_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(5000));
        s_wifi_started = false;
    }
    xEventGroupClearBits(s_events, AP_STARTED_BIT | AP_STOPPED_BIT);
    wifi_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    memcpy(cfg.ap.ssid, ssid, ssid_len);
    cfg.ap.ssid[ssid_len] = 0;
    cfg.ap.ssid_len = (uint8_t)ssid_len;
    memcpy(cfg.ap.password, wpa, wpa_len);
    cfg.ap.password[wpa_len] = 0;
    cfg.ap.channel = 6;
    cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.ap.ssid_hidden = 0;
    cfg.ap.max_connection = 1;
    cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    cfg.ap.pmf_cfg.required = false;
    cfg.ap.pmf_cfg.capable = false;

    s_last_stage = "设置模式";
    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err == ESP_OK) {
        s_last_stage = "设置热点参数";
        err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
    }
    memset(&cfg, 0, sizeof(cfg));
    if (err == ESP_OK) {
        s_last_stage = "启动热点";
        err = esp_wifi_start();
    }
    if (err == ESP_OK) {
        s_wifi_started = true;
        s_last_stage = "等待热点就绪";
        EventBits_t bits = xEventGroupWaitBits(s_events, AP_STARTED_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(6000));
        if ((bits & AP_STARTED_BIT) == 0) {
            err = ESP_ERR_TIMEOUT;
        }
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "热点已启动，准备网页服务: heap=%u largest=%u",
                 (unsigned)esp_get_free_heap_size(),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        s_last_stage = "启动网页服务";
        err = start_httpd();
    }
    if (err != ESP_OK) {
        s_last_err = err;
        ESP_LOGE(TAG, "启动网页管理失败: 阶段=%s 错误码=0x%X (%s) heap=%u largest=%u",
                 s_last_stage, (unsigned)err, esp_err_to_name(err),
                 (unsigned)esp_get_free_heap_size(),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        if (s_server != NULL) {
            httpd_stop(s_server);
            s_server = NULL;
        }
        if (s_wifi_started) {
            xEventGroupClearBits(s_events, AP_STOPPED_BIT);
            esp_wifi_stop();
            xEventGroupWaitBits(s_events, AP_STOPPED_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(5000));
            s_wifi_started = false;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_running = false;
        s_token_valid = false;
        memset(s_token_hex, 0, sizeof(s_token_hex));
        s_bound_valid = false;
        xSemaphoreGive(s_lock);
        return err;
    }
    s_last_err = ESP_OK;
    ESP_LOGI(TAG, "SoftAP 与网页管理已启动（802.11 信道 6，仅 WPA2-PSK） heap=%u largest=%u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    return ESP_OK;
}

void mgmt_web_stop(void)
{
    if (!s_inited) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool running = s_running;
    s_stopping = true;
    s_token_valid = false;
    memset(s_token_hex, 0, sizeof(s_token_hex));
    xSemaphoreGive(s_lock);
    /* 先等待正在执行的处理器退出；新处理器看到 s_stopping 直接返回失败。 */
    for (int i = 0; i < 200; ++i) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        int active = s_active_handlers;
        xSemaphoreGive(s_lock);
        if (active == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_server != NULL) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    xEventGroupClearBits(s_events, AP_STOPPED_BIT);
    if (s_wifi_started) {
        esp_wifi_stop();
        xEventGroupWaitBits(s_events, AP_STOPPED_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(5000));
        s_wifi_started = false;
    }
    (void)running;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_token_valid = false;
    memset(s_token_hex, 0, sizeof(s_token_hex));
    s_bound_valid = false;
    memset(s_bound_mac, 0, sizeof(s_bound_mac));
    s_running = false;
    s_stopping = false;
    xSemaphoreGive(s_lock);
}

bool mgmt_web_running(void)
{
    bool running;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    running = s_running;
    xSemaphoreGive(s_lock);
    return running;
}
