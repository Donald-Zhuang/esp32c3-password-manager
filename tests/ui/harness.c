/* 主机侧 UI 桩：无 CRT 依赖，编译为 DLL 供 Python ctypes 调用。 */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

/* ---------- 最小 C 运行时 ---------- */
void *memcpy(void *d, const void *s, size_t n) { uint8_t *a = (uint8_t *)d; const uint8_t *b = (const uint8_t *)s; while (n--) *a++ = *b++; return d; }
void *memmove(void *d, const void *s, size_t n) { uint8_t *a = (uint8_t *)d; const uint8_t *b = (const uint8_t *)s; if (a < b && a + n > b) { a += n; b += n; while (n--) *--a = *--b; } else while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *a = (uint8_t *)d; while (n--) *a++ = (uint8_t)c; return d; }
int memcmp(const void *x, const void *y, size_t n) { const uint8_t *a = (const uint8_t *)x, *b = (const uint8_t *)y; for (; n; n--, a++, b++) if (*a != *b) return (int)*a - (int)*b; return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (int)(uint8_t)*a - (int)(uint8_t)*b; }
int strncmp(const char *a, const char *b, size_t n) { for (; n; n--, a++, b++) { if (*a != *b || !*a) return (int)(uint8_t)*a - (int)(uint8_t)*b; } return 0; }
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++) != 0) {} return r; }
char *strncpy(char *d, const char *s, size_t n) { char *r = d; while (n--) *d++ = *s ? *s++ : 0; return r; }
char *strchr(const char *s, int c) { while (*s) { if (*s == (char)c) return (char *)s; s++; } return c == 0 ? (char *)s : NULL; }
char *strrchr(const char *s, int c) { const char *r = NULL; while (*s) { if (*s == (char)c) r = s; s++; } return c == 0 ? (char *)s : (char *)r; }
char *strstr(const char *h, const char *n) { if (!*n) return (char *)h; for (; *h; h++) { const char *a = h, *b = n; while (*a && *b && *a == *b) { a++; b++; } if (!*b) return (char *)h; } return NULL; }

/* 堆：静态 arena + 简单首次适配 */
#define HEAP_SIZE (4u * 1024u * 1024u)
static uint8_t g_heap[HEAP_SIZE];
typedef struct hdr { size_t size; int used; struct hdr *next; } hdr_t;
static hdr_t *g_heap_head = NULL;
void *malloc(size_t n) {
    if (!g_heap_head) {
        g_heap_head = (hdr_t *)g_heap;
        g_heap_head->size = HEAP_SIZE - sizeof(hdr_t);
        g_heap_head->used = 0;
        g_heap_head->next = NULL;
    }
    n = (n + 7u) & ~7u;
    if (n == 0) n = 8;
    for (hdr_t *h = g_heap_head; h; h = h->next) {
        if (h->used || h->size < n) continue;
        if (h->size >= n + sizeof(hdr_t) + 8u) {
            hdr_t *nh = (hdr_t *)((uint8_t *)h + sizeof(hdr_t) + n);
            nh->size = h->size - n - sizeof(hdr_t);
            nh->used = 0;
            nh->next = h->next;
            h->size = n;
            h->next = nh;
        }
        h->used = 1;
        return (uint8_t *)h + sizeof(hdr_t);
    }
    return NULL;
}
void free(void *p) {
    if (!p) return;
    hdr_t *h = (hdr_t *)((uint8_t *)p - sizeof(hdr_t));
    h->used = 0;
    for (hdr_t *a = g_heap_head; a; a = a->next) {
        while (a->next && !a->used && !a->next->used) {
            a->size += sizeof(hdr_t) + a->next->size;
            a->next = a->next->next;
        }
    }
}
void *calloc(size_t a, size_t b) { size_t n = a * b; void *p = malloc(n); if (p) memset(p, 0, n); return p; }
void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    hdr_t *h = (hdr_t *)((uint8_t *)p - sizeof(hdr_t));
    if (h->size >= n) return p;
    void *np = malloc(n);
    if (!np) return NULL;
    memcpy(np, p, h->size);
    free(p);
    return np;
}
int abs(int x) { return x < 0 ? -x : x; }

/* ---------- 最小 vsnprintf（支持 %s %d %u %x %X %c %% 及 0/宽度/精度） ---------- */
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    size_t pos = 0;
    #define PUT(ch) do { if (buf && pos + 1 < size) buf[pos] = (ch); pos++; } while (0)
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { PUT(*p); continue; }
        p++;
        int zero = 0, width = 0, prec = -1;
        if (*p == '0') { zero = 1; p++; }
        while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); p++; }
        if (*p == '.') { p++; prec = 0; while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); p++; } }
        if (*p == 'l') { p++; if (*p == 'l') p++; }
        else if (*p == 'z' || *p == 'h') p++;
        switch (*p) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = 0; while (s[len] && (prec < 0 || len < prec)) len++;
            int pad = width > len ? width - len : 0;
            while (pad--) PUT(' ');
            for (int i = 0; i < len; i++) PUT(s[i]);
            break;
        }
        case 'c': { char c = (char)va_arg(ap, int); PUT(c); break; }
        case 'd': case 'i': {
            int sv = va_arg(ap, int); unsigned x; char tmp[32]; int n = 0;
            if (sv < 0) { PUT('-'); x = (unsigned)(-(sv + 1)) + 1u; } else x = (unsigned)sv;
            if (x == 0) tmp[n++] = '0';
            while (x) { tmp[n++] = (char)('0' + (int)(x % 10u)); x /= 10u; }
            int pad = width > n ? width - n : 0;
            while (pad-- > 0) PUT(zero ? '0' : ' ');
            while (n > 0) PUT(tmp[--n]);
            break;
        }
        case 'u': {
            unsigned x = va_arg(ap, unsigned); char tmp[32]; int n = 0;
            if (x == 0) tmp[n++] = '0';
            while (x) { tmp[n++] = (char)('0' + (int)(x % 10u)); x /= 10u; }
            int pad = width > n ? width - n : 0;
            while (pad-- > 0) PUT(zero ? '0' : ' ');
            while (n > 0) PUT(tmp[--n]);
            break;
        }
        case 'x': case 'X': {
            unsigned x = va_arg(ap, unsigned); char tmp[32]; int n = 0;
            const char *dg = (*p == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            if (x == 0) tmp[n++] = '0';
            while (x) { tmp[n++] = dg[x & 15u]; x >>= 4; }
            int pad = width > n ? width - n : 0;
            while (pad-- > 0) PUT(zero ? '0' : ' ');
            while (n > 0) PUT(tmp[--n]);
            break;
        }
        case 'p': {
            unsigned x = (unsigned)(uintptr_t)va_arg(ap, void *); char tmp[32]; int n = 0;
            const char *dg = "0123456789abcdef";
            while (n < 8) { tmp[n++] = dg[x & 15u]; x >>= 4; }
            while (n > 0) PUT(tmp[--n]);
            break;
        }
        case '%': PUT('%'); break;
        default: PUT('%'); PUT(*p); break;
        }
    }
    if (buf && size) buf[pos < size ? pos : size - 1] = 0;
    return (int)pos;
    #undef PUT
}
int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

/* ---------- 数学 ---------- */
float fabsf(float x) { return x < 0 ? -x : x; }
float floorf(float x) { int i = (int)x; if ((float)i > x) i--; return (float)i; }
float ceilf(float x) { int i = (int)x; if ((float)i < x) i++; return (float)i; }
float fminf(float a, float b) { return a < b ? a : b; }
float fmaxf(float a, float b) { return a > b ? a : b; }
float sqrtf(float x) { if (x <= 0) return 0; float g = x > 1 ? x : 1; for (int i = 0; i < 24; i++) g = 0.5f * (g + x / g); return g; }
float atan2f(float y, float x) {
    if (x == 0 && y == 0) return 0;
    float ax = fabsf(x), ay = fabsf(y);
    float a = (ay <= ax) ? (ay / (ax + 1e-20f)) : (ax / (ay + 1e-20f));
    float s = a, term = a, a2 = a * a;
    for (int k = 1; k < 12; k++) { term *= -a2; s += term / (2 * k + 1); }
    float r = (ay <= ax) ? s : 1.5707963f - s;
    if (x < 0) r = 3.14159265f - r;
    if (y < 0) r = -r;
    return r;
}

/* ---------- 平台桩 ---------- */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"

static uint64_t g_now_us = 1000000ULL;
int64_t esp_timer_get_time(void) { return (int64_t)g_now_us; }
static uint32_t g_rng = 0x12345678u;
uint32_t esp_random(void) { g_rng = g_rng * 1664525u + 1013904223u; return g_rng; }
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out) { (void)fn; (void)name; (void)stack; (void)arg; (void)prio; (void)out; return pdPASS; }
void vTaskDelay(TickType_t t) { (void)t; }
void vTaskDelete(TaskHandle_t h) { (void)h; }

/* ---------- 保险库桩 ---------- */
#include "core/vault.h"

typedef struct {
    vault_record_t rec;
    bool corrupt;
} sim_rec_t;
static struct {
    sim_rec_t recs[16];
    int count;
    bool exists;
    bool fault;
    bool unlocked;
    uint64_t seq;
    size_t used;
    size_t total;
    int compact_count;
} g_v = { .seq = 100, .used = 24576, .total = 98304 };

static void sort_vault(void) {
    for (int i = 1; i < g_v.count; i++) {
        sim_rec_t key = g_v.recs[i];
        int j = i - 1;
        while (j >= 0 && g_v.recs[j].rec.updated < key.rec.updated) { g_v.recs[j + 1] = g_v.recs[j]; j--; }
        g_v.recs[j + 1] = key;
    }
}
static int find_rec(const char *id) {
    for (int i = 0; i < g_v.count; i++) if (strcmp(g_v.recs[i].rec.id, id) == 0) return i;
    return -1;
}
static void demo_add(const char *id, const char *title, const char *user, const char *pw, const char *url, const char *tags, const char *notes, bool fav, uint64_t upd) {
    sim_rec_t *r = &g_v.recs[g_v.count++];
    memset(r, 0, sizeof(*r));
    strncpy(r->rec.id, id, VAULT_ID_MAX); strncpy(r->rec.title, title, VAULT_TITLE_MAX);
    strncpy(r->rec.username, user, VAULT_USERNAME_MAX); strncpy(r->rec.password, pw, VAULT_PASSWORD_MAX);
    strncpy(r->rec.url, url, VAULT_URL_MAX); strncpy(r->rec.tags, tags, VAULT_TAGS_MAX);
    strncpy(r->rec.notes, notes, VAULT_NOTES_MAX); r->rec.favorite = fav; r->rec.updated = upd; r->rec.created = upd;
}
const char *vault_err_name(vault_err_t err) {
    switch (err) {
    case VAULT_OK: return "OK"; case VAULT_ERR_FORMAT: return "FORMAT"; case VAULT_ERR_AUTH: return "AUTH";
    case VAULT_ERR_CRYPTO: return "CRYPTO"; case VAULT_ERR_IO: return "IO"; case VAULT_ERR_FULL: return "FULL";
    case VAULT_ERR_NOT_FOUND: return "NOT_FOUND"; case VAULT_ERR_INVALID: return "INVALID"; case VAULT_ERR_LOCKED: return "LOCKED";
    case VAULT_ERR_EXISTS: return "EXISTS"; case VAULT_ERR_STATE: return "STATE"; case VAULT_ERR_CORRUPT: return "CORRUPT";
    }
    return "?";
}
bool vault_password_valid(const char *pw) {
    size_t n = strlen(pw);
    if (n < VAULT_PASSWORD_MIN_LEN || n > VAULT_PASSWORD_MAX_LEN) return false;
    for (size_t i = 0; i < n; i++) { unsigned char c = (unsigned char)pw[i]; if (c < 0x20 || c > 0x7E) return false; }
    return true;
}
bool vault_exists(void) { return g_v.exists; }
bool vault_is_fault(void) { return g_v.fault; }
bool vault_is_unlocked(void) { return g_v.unlocked; }
size_t vault_count(void) { return g_v.unlocked ? (size_t)g_v.count : 0; }
size_t vault_capacity_total(void) { return g_v.unlocked ? g_v.total : 0; }
size_t vault_capacity_used(void) { return g_v.unlocked ? g_v.used : 0; }
size_t vault_capacity_free(void) { return g_v.unlocked ? g_v.total - g_v.used : 0; }
vault_err_t vault_index_get(size_t index, vault_index_t *out) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    if ((int)index >= g_v.count) return VAULT_ERR_NOT_FOUND;
    memset(out, 0, sizeof(*out));
    strncpy(out->id, g_v.recs[index].rec.id, VAULT_ID_MAX);
    out->updated = g_v.recs[index].rec.updated;
    out->favorite = g_v.recs[index].rec.favorite;
    out->corrupt = g_v.recs[index].corrupt;
    return VAULT_OK;
}
vault_err_t vault_read_at(size_t index, vault_record_t *out) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    if ((int)index >= g_v.count) return VAULT_ERR_NOT_FOUND;
    memset(out, 0, sizeof(*out));
    if (g_v.recs[index].corrupt) return VAULT_ERR_CORRUPT;
    *out = g_v.recs[index].rec;
    return VAULT_OK;
}
vault_err_t vault_get(const char *id, vault_record_t *out) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    int i = find_rec(id);
    if (i < 0) return VAULT_ERR_NOT_FOUND;
    if (g_v.recs[i].corrupt) { memset(out, 0, sizeof(*out)); return VAULT_ERR_CORRUPT; }
    *out = g_v.recs[i].rec;
    return VAULT_OK;
}
vault_err_t vault_put(vault_record_t *rec) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    if (g_v.count >= 15) return VAULT_ERR_FULL;
    int i = rec->id[0] ? find_rec(rec->id) : -1;
    if (i < 0) {
        if (g_v.count >= 15) return VAULT_ERR_FULL;
        i = g_v.count++;
        memset(&g_v.recs[i], 0, sizeof(g_v.recs[i]));
        if (!rec->id[0]) snprintf(rec->id, sizeof(rec->id), "rec-%04u", (unsigned)(++g_v.seq));
        strncpy(g_v.recs[i].rec.id, rec->id, VAULT_ID_MAX);
        rec->favorite = false; rec->created = g_v.seq;
        g_v.used += 512;
    }
    rec->updated = ++g_v.seq;
    strncpy(g_v.recs[i].rec.title, rec->title, VAULT_TITLE_MAX);
    strncpy(g_v.recs[i].rec.username, rec->username, VAULT_USERNAME_MAX);
    strncpy(g_v.recs[i].rec.password, rec->password, VAULT_PASSWORD_MAX);
    strncpy(g_v.recs[i].rec.url, rec->url, VAULT_URL_MAX);
    strncpy(g_v.recs[i].rec.tags, rec->tags, VAULT_TAGS_MAX);
    strncpy(g_v.recs[i].rec.notes, rec->notes, VAULT_NOTES_MAX);
    g_v.recs[i].rec.favorite = rec->favorite;
    g_v.recs[i].rec.updated = rec->updated;
    g_v.recs[i].corrupt = false;
    sort_vault();
    return VAULT_OK;
}
vault_err_t vault_delete(const char *id) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    int i = find_rec(id);
    if (i < 0) return VAULT_ERR_NOT_FOUND;
    for (int j = i; j + 1 < g_v.count; j++) g_v.recs[j] = g_v.recs[j + 1];
    g_v.count--;
    return VAULT_OK;
}
vault_err_t vault_clear_records(void) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    memset(g_v.recs, 0, sizeof(g_v.recs));
    g_v.count = 0;
    g_v.used = 0;
    return VAULT_OK;
}
vault_err_t vault_set_favorite(const char *id, bool fav) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    int i = find_rec(id);
    if (i < 0) return VAULT_ERR_NOT_FOUND;
    g_v.recs[i].rec.favorite = fav;
    g_v.recs[i].rec.updated = ++g_v.seq;
    sort_vault();
    return VAULT_OK;
}
vault_err_t vault_compact(void) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    g_v.used = 8192;
    g_v.compact_count++;
    return VAULT_OK;
}

/* ---------- BLE HID 桩 ---------- */
#include "ble/ble_hid.h"
static struct {
    ble_status_t st;
    ble_target_info_t targets[BLE_TARGETS_MAX];
    int ntargets;
    int pair_auto_ms;      /* 0=不自动成功 */
    uint64_t pair_started_ms;
    uint64_t send_started_ms;
    int send_cancel_req;
    bool reject_unlockless;
} g_b;

static void sim_ble_targets_init(void) {
    memset(g_b.targets, 0, sizeof(g_b.targets));
    g_b.ntargets = 2;
    strncpy(g_b.targets[0].name, "Pixel 7", BLE_TARGET_NAME_MAX);
    g_b.targets[0].addr[0] = 0x11; g_b.targets[0].addr[5] = 0x01;
    g_b.targets[0].current = true; g_b.targets[0].connected = true;
    strncpy(g_b.targets[1].name, "iPad Air", BLE_TARGET_NAME_MAX);
    g_b.targets[1].addr[0] = 0x22; g_b.targets[1].addr[5] = 0x02;
}
esp_err_t ble_hid_init(void) { return ESP_OK; }
void ble_hid_on_unlock(void) {
    g_b.st.ready = true; g_b.st.suspended = false; g_b.st.has_target = true;
    strncpy(g_b.st.target_name, g_b.targets[0].name, BLE_TARGET_NAME_MAX);
    g_b.st.connected = true;
}
void ble_hid_on_lock(void) {
    g_b.st.connected = false; g_b.st.advertising = false; g_b.st.pairing_active = false;
    g_b.st.pairing_code[0] = 0; g_b.st.pair_result = BLE_PAIR_RESULT_NONE; g_b.st.pair_downgrade_pending = false;
    g_b.st.send_result = BLE_SEND_RESULT_NONE; g_b.st.send_step = 0; g_b.st.send_total = 0;
}
void ble_hid_pause(bool disconnect) { if (disconnect) g_b.st.connected = false; g_b.st.suspended = true; }
void ble_hid_resume_from_management(void) { g_b.st.suspended = false; g_b.st.connected = g_b.st.has_target; }
bool ble_hid_pairing_start(void) {
    if (!g_v.unlocked || g_b.st.suspended) return false;
    g_b.st.pairing_active = true; g_b.st.pair_result = BLE_PAIR_RESULT_WAITING;
    strncpy(g_b.st.pairing_code, "482913", 7); g_b.st.pair_remaining_s = 120;
    g_b.st.connected = false; g_b.st.advertising = true;
    g_b.pair_started_ms = g_now_us / 1000ULL;
    return true;
}
void ble_hid_pairing_cancel(void) {
    if (g_b.st.pairing_active) { g_b.st.pairing_active = false; g_b.st.pair_result = BLE_PAIR_RESULT_CANCELLED; g_b.st.pairing_code[0] = 0; g_b.st.pair_downgrade_pending = false; }
}
esp_err_t ble_hid_pairing_confirm_downgrade(void) { g_b.st.pair_downgrade_pending = false; g_b.st.pair_result = BLE_PAIR_RESULT_SUCCESS; g_b.st.connected = true; return ESP_OK; }
esp_err_t ble_hid_send_begin(ble_send_action_t action, const char *username, const char *password) {
    (void)username; (void)password;
    if (!g_v.unlocked) return ESP_ERR_INVALID_STATE;
    g_b.st.send_action = action; g_b.st.send_result = BLE_SEND_RESULT_RUNNING;
    g_b.st.send_step = 0; g_b.st.send_total = 12;
    g_b.send_started_ms = g_now_us / 1000ULL; g_b.send_cancel_req = 0;
    return ESP_OK;
}
void ble_hid_send_cancel(void) { if (g_b.st.send_result == BLE_SEND_RESULT_RUNNING) { g_b.st.send_result = BLE_SEND_RESULT_CANCELLED; g_b.send_cancel_req = 1; } }
size_t ble_hid_list_targets(ble_target_info_t *out, size_t max) {
    size_t n = (size_t)g_b.ntargets < max ? (size_t)g_b.ntargets : max;
    for (size_t i = 0; i < n; i++) out[i] = g_b.targets[i];
    return n;
}
esp_err_t ble_hid_set_current(const uint8_t addr[BLE_TARGET_ADDR_LEN], uint8_t addr_type) {
    (void)addr_type;
    for (int i = 0; i < g_b.ntargets; i++) {
        g_b.targets[i].current = memcmp(g_b.targets[i].addr, addr, BLE_TARGET_ADDR_LEN) == 0;
        if (g_b.targets[i].current) {
            strncpy(g_b.st.target_name, g_b.targets[i].name, BLE_TARGET_NAME_MAX);
            g_b.targets[i].connected = true; g_b.st.connected = true; g_b.st.has_target = true;
        }
    }
    return ESP_OK;
}
esp_err_t ble_hid_reconnect(void) { if (!g_v.unlocked || g_b.st.suspended) return ESP_ERR_INVALID_STATE; g_b.st.connected = true; return ESP_OK; }
esp_err_t ble_hid_forget(const uint8_t addr[BLE_TARGET_ADDR_LEN], uint8_t addr_type) {
    (void)addr_type;
    for (int i = 0; i < g_b.ntargets; i++) {
        if (memcmp(g_b.targets[i].addr, addr, BLE_TARGET_ADDR_LEN) == 0) {
            for (int j = i; j + 1 < g_b.ntargets; j++) g_b.targets[j] = g_b.targets[j + 1];
            g_b.ntargets--;
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}
void ble_hid_get_status(ble_status_t *out) {
    uint64_t now_ms = g_now_us / 1000ULL;
    if (g_b.st.pairing_active) {
        uint64_t el = now_ms - g_b.pair_started_ms;
        g_b.st.pair_remaining_s = el >= BLE_PAIR_WINDOW_MS ? 0 : (uint32_t)((BLE_PAIR_WINDOW_MS - el + 999) / 1000);
        if (g_b.pair_auto_ms > 0 && el >= (uint64_t)g_b.pair_auto_ms) {
            g_b.st.pairing_active = false; g_b.st.pair_result = BLE_PAIR_RESULT_SUCCESS;
            g_b.st.connected = true; g_b.st.advertising = false;
            g_b.st.has_target = true; strncpy(g_b.st.target_name, "新蓝牙键盘", BLE_TARGET_NAME_MAX);
        } else if (el >= BLE_PAIR_WINDOW_MS) {
            g_b.st.pair_result = BLE_PAIR_RESULT_TIMEOUT; g_b.st.pairing_active = false; g_b.st.pairing_code[0] = 0;
        }
    }
    if (g_b.st.send_result == BLE_SEND_RESULT_RUNNING) {
        uint64_t el = now_ms - g_b.send_started_ms;
        uint32_t step = (uint32_t)(el / 40);
        if (step >= g_b.st.send_total) { g_b.st.send_step = g_b.st.send_total; g_b.st.send_result = BLE_SEND_RESULT_DONE; }
        else g_b.st.send_step = step;
    }
    *out = g_b.st;
}

/* ---------- 应用桩 ---------- */
#include "app.h"
static struct {
    uint64_t idle_deadline_ms;
    bool reset_wait;
    uint32_t wait_s;
    char master[VAULT_PASSWORD_MAX_LEN + 1];
    uint64_t fail_until_ms;
    bool last_unlock;
    app_mgmt_t mgmt_mode;
    esp_err_t mgmt_fail_err;
    const char *mgmt_fail_stage;
    uint32_t lock_timeout_s;
} g_a = { .master = "Master-Pass-1234", .lock_timeout_s = 60 };

static void app_reset_state(void) {
    g_v.exists = false; g_v.fault = false; g_v.unlocked = false; g_v.count = 0;
    g_v.seq = 100; g_v.used = 24576; g_v.total = 98304; g_v.compact_count = 0;
    memset(&g_b.st, 0, sizeof(g_b.st));
    g_b.st.ready = true; g_b.st.has_target = false;
    g_a.master[0] = 0; g_a.idle_deadline_ms = 0; g_a.wait_s = 0; g_a.fail_until_ms = 0;
    g_a.reset_wait = false;
    g_a.mgmt_fail_err = ESP_OK;
    g_a.mgmt_fail_stage = "";
}
esp_err_t app_init(void) {
    app_reset_state();
    strncpy(g_a.master, "Master-Pass-1234", VAULT_PASSWORD_MAX_LEN);
    g_a.master[VAULT_PASSWORD_MAX_LEN] = 0;
    g_v.exists = true; g_v.unlocked = false;
    demo_add("a1", "工作账号", "alice@example.com", "P@ssw0rd-Demo-123", "https://bank.example.com", "开发, 工作", "备注：凭据仅用于工作。", true, 40);
    demo_add("b2", "GitHub", "octocat", "gh-token-demo-456", "https://github.com", "开发", "", false, 30);
    demo_add("c3", "开发账号", "demo-dev", "vpn-demo-pass-789", "", "工作", "", false, 20);
    demo_add("d4", "损坏的记录", "broken", "", "", "", "", false, 10);
    g_v.recs[3].corrupt = true;
    sim_ble_targets_init();
    return ESP_OK;
}
void app_get_info(app_info_t *out) {
    memset(out, 0, sizeof(*out));
    out->vault_exists = g_v.exists; out->vault_fault = g_v.fault; out->unlocked = g_v.unlocked;
    out->mgmt_mode = g_a.mgmt_mode;
    out->lock_timeout_s = g_a.lock_timeout_s ? g_a.lock_timeout_s : 60;
    uint64_t now_ms = g_now_us / 1000ULL;
    out->idle_remaining_s = (g_v.unlocked && g_a.idle_deadline_ms > now_ms) ? (uint32_t)((g_a.idle_deadline_ms - now_ms) / 1000ULL) : 0;
    out->record_count = g_v.unlocked ? (size_t)g_v.count : 0;
    out->capacity_used = g_v.unlocked ? g_v.used : 0;
    out->capacity_total = g_v.unlocked ? g_v.total : 0;
    out->unlock_wait_s = app_unlock_wait_remaining_s();
    strncpy(out->fw_version, APP_FW_VERSION, sizeof(out->fw_version) - 1);
    strncpy(out->device_id, "7F3A", sizeof(out->device_id) - 1);
    strncpy(out->ap_ssid, "PWM-7F3A", sizeof(out->ap_ssid) - 1);
    strncpy(out->ap_wpa, "DemoWpa2Pass9876", sizeof(out->ap_wpa) - 1);
    strncpy(out->ap_ip, "192.168.4.1", sizeof(out->ap_ip) - 1);
}
bool app_is_unlocked(void) { return g_v.unlocked; }
app_mgmt_t app_mgmt_mode(void) { return g_a.mgmt_mode; }
uint32_t app_unlock_wait_remaining_s(void) {
    uint64_t now_ms = g_now_us / 1000ULL;
    if (g_a.fail_until_ms > now_ms) return (uint32_t)((g_a.fail_until_ms - now_ms + 999) / 1000ULL);
    return 0;
}
static void app_touch_locked_reset(void) { g_a.idle_deadline_ms = g_now_us / 1000ULL + (uint64_t)(g_a.lock_timeout_s ? g_a.lock_timeout_s : 60) * 1000ULL; }
vault_err_t app_create_vault(const char *password) {
    if (g_v.exists) return VAULT_ERR_EXISTS;
    if (!vault_password_valid(password)) return VAULT_ERR_INVALID;
    strncpy(g_a.master, password, VAULT_PASSWORD_MAX_LEN); g_a.master[VAULT_PASSWORD_MAX_LEN] = 0;
    g_v.exists = true; g_v.fault = false; g_v.unlocked = false;
    return VAULT_OK;
}
vault_err_t app_unlock(const char *password) {
    if (app_unlock_wait_remaining_s() > 0) return VAULT_ERR_LOCKED;
    if (!g_v.exists) return VAULT_ERR_STATE;
    if (strcmp(password, g_a.master) != 0) {
        g_a.fail_until_ms = g_now_us / 1000ULL + 15000ULL;
        return VAULT_ERR_AUTH;
    }
    g_v.unlocked = true; app_touch_locked_reset(); ble_hid_on_unlock();
    return VAULT_OK;
}
vault_err_t app_verify_password(const char *password) {
    if (app_unlock_wait_remaining_s() > 0) return VAULT_ERR_LOCKED;
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    if (strcmp(password, g_a.master) != 0) {
        g_a.fail_until_ms = g_now_us / 1000ULL + 15000ULL;
        return VAULT_ERR_AUTH;
    }
    return VAULT_OK;
}
vault_err_t app_change_password(const char *current, const char *new_password) {
    if (!g_v.unlocked) return VAULT_ERR_LOCKED;
    if (app_unlock_wait_remaining_s() > 0) return VAULT_ERR_LOCKED;
    if (strcmp(current, g_a.master) != 0) {
        g_a.fail_until_ms = g_now_us / 1000ULL + 15000ULL;
        return VAULT_ERR_AUTH;
    }
    if (!vault_password_valid(new_password)) return VAULT_ERR_INVALID;
    strncpy(g_a.master, new_password, VAULT_PASSWORD_MAX_LEN); g_a.master[VAULT_PASSWORD_MAX_LEN] = 0;
    return VAULT_OK;
}
void app_notify_activity(void) { if (g_v.unlocked) app_touch_locked_reset(); }
vault_err_t app_retry_init(void) {
    if (g_v.fault) { g_v.fault = false; }
    return VAULT_OK;
}
vault_err_t app_destroy_vault(void) {
    g_v.exists = false; g_v.unlocked = false; g_v.count = 0; g_v.fault = false;
    g_a.mgmt_mode = APP_MGMT_NONE;
    ble_hid_on_lock();
    return VAULT_OK;
}
esp_err_t app_mgmt_start(app_mgmt_t mode) {
    if (g_a.mgmt_fail_err != ESP_OK) return g_a.mgmt_fail_err;
    if (!g_v.unlocked || g_a.mgmt_mode != APP_MGMT_NONE) return ESP_ERR_INVALID_STATE;
    g_a.mgmt_mode = mode;
    ble_hid_pause(mode == APP_MGMT_WEB);
    return ESP_OK;
}
const char *app_mgmt_last_error_stage(void) { return g_a.mgmt_fail_stage ? g_a.mgmt_fail_stage : ""; }
esp_err_t app_mgmt_stop(void) {
    if (g_a.mgmt_mode == APP_MGMT_NONE) return ESP_ERR_INVALID_STATE;
    g_a.mgmt_mode = APP_MGMT_NONE;
    ble_hid_resume_from_management();
    return ESP_OK;
}
void app_tick(void) {
    if (g_v.unlocked) {
        uint64_t now_ms = g_now_us / 1000ULL;
        if (now_ms >= g_a.idle_deadline_ms) app_lock();
    }
}
void app_lock(void) {
    if (!g_v.unlocked) return;
    g_v.unlocked = false; g_a.mgmt_mode = APP_MGMT_NONE;
    g_v.used = 0; /* 锁定后容量查询返回 0，解锁时恢复占位 */
    ble_hid_on_lock();
}
void app_request_lock(void) { app_lock(); }
bool app_mgmt_active(app_mgmt_t mode) { return g_a.mgmt_mode == mode && g_v.unlocked; }
bool app_touch(void) { if (g_v.unlocked) { app_touch_locked_reset(); return true; } return false; }
uint32_t app_lock_timeout_s(void) { return g_a.lock_timeout_s ? g_a.lock_timeout_s : 60; }
esp_err_t app_set_lock_timeout_s(uint32_t seconds) {
    if (seconds != 30 && seconds != 60 && seconds != 120 && seconds != 300 && seconds != 600) return ESP_ERR_INVALID_ARG;
    g_a.lock_timeout_s = seconds; app_touch_locked_reset();
    return ESP_OK;
}
const char *app_keyboard_layout_id(void) { return "US"; }
const uint8_t *app_web_asset(const char *path, size_t *len, const char **mime) { (void)path; if (len) *len = 0; if (mime) *mime = "text/html"; return NULL; }

/* ---------- 显示与按键桩 ---------- */
#include "drivers/display.h"
static int g_flush_count = 0;
void display_init(void) {}
esp_err_t display_flush(uint16_t *fb) { (void)fb; g_flush_count++; return ESP_OK; }
bool display_wait_flush(uint32_t ms) { (void)ms; return true; }

#include "drivers/keys.h"
static key_event_t g_q[64];
static int g_qh = 0, g_qt = 0;
bool keys_poll(key_event_t *out) {
    if (g_qh == g_qt) return false;
    *out = g_q[g_qh];
    g_qh = (g_qh + 1) % 64;
    return true;
}
void keys_init(void) {}
void keys_inject(key_id_t key, key_event_type_t type) { (void)key; (void)type; }
static void q_push(int key, int type) {
    int nt = (g_qt + 1) % 64;
    if (nt == g_qh) return;
    g_q[g_qt].key = (key_id_t)key; g_q[g_qt].type = (key_event_type_t)type;
    g_qt = nt;
}

/* ---------- 被测 UI ---------- */
#include "ui.c"

static void sim_iteration(void) {
    ui_poll();
    key_event_t ev;
    while (keys_poll(&ev)) handle_key(&ev);
    render_if_dirty();
}

__declspec(dllexport) void harness_init(void) {
    app_init();
    g_now_us = 1000000ULL;
    g_qh = g_qt = 0;
    g_flush_count = 0;
    app_get_info(&s_info);
    F9 = &ui_font_9r; F10 = &ui_font_10r; F11 = &ui_font_11b; F12 = &ui_font_12b;
    display_init();
    keys_drain();
    s_scr = SCR_BOOT; s_prev_unlocked = false;
    on_locked();
    s_prev_unlocked = s_info.unlocked;
    s_dirty = true;
    sim_iteration();
}
__declspec(dllexport) void harness_key(int key, int type) {
    q_push(key, type);
    g_now_us += 2000ULL;
    sim_iteration();
}
__declspec(dllexport) void harness_settle(int ms) {
    for (int t = 0; t < ms; t += 30) {
        g_now_us += 30000ULL;
        sim_iteration();
    }
}
__declspec(dllexport) void *harness_fb_ptr(void) { return (void *)s_fb; }
__declspec(dllexport) int harness_flush_count(void) { return g_flush_count; }
__declspec(dllexport) int harness_scr(void) { return (int)s_scr; }
__declspec(dllexport) int harness_dialog(void) { return (int)s_dlg; }
__declspec(dllexport) int harness_dirty(void) { return s_dirty ? 1 : 0; }
static void dbg_add(char *buf, int n, int *pos, const char *name, const char *val) {
    int i;
    if (*pos >= n - 1) return;
    for (i = 0; name[i] && *pos < n - 1; i++) buf[(*pos)++] = name[i];
    for (i = 0; val && val[i] && *pos < n - 1; i++) buf[(*pos)++] = val[i];
    buf[*pos] = 0;
}
static void dbg_num(char *buf, int n, int *pos, const char *name, long v) {
    char t[24]; int k = 0; unsigned long u; int neg = v < 0;
    if (neg) u = (unsigned long)(-v); else u = (unsigned long)v;
    if (!u) t[k++] = '0';
    while (u) { t[k++] = (char)('0' + (u % 10)); u /= 10; }
    if (neg) t[k++] = '-';
    t[k] = 0;
    if (*pos >= n - 1) return;
    { int i; for (i = 0; name[i] && *pos < n - 1; i++) buf[(*pos)++] = name[i]; }
    while (k > 0 && *pos < n - 1) buf[(*pos)++] = t[--k];
    buf[*pos] = 0;
}
__declspec(dllexport) void harness_debug(char *buf, int n) {
    int pos = 0;
    if (!buf || n <= 0) return;
    buf[0] = 0;
    dbg_num(buf, n, &pos, "scr=", (long)s_scr);
    dbg_num(buf, n, &pos, " tab=", (long)s_tab);
    dbg_num(buf, n, &pos, " dlg=", (long)s_dlg);
    dbg_add(buf, n, &pos, " toast=[", s_toast); dbg_add(buf, n, &pos, "]", "");
    dbg_add(buf, n, &pos, " msg_title=[", s_msg_title); dbg_add(buf, n, &pos, "]", "");
    dbg_add(buf, n, &pos, " msg_body=[", s_msg_body); dbg_add(buf, n, &pos, "]", "");
    dbg_add(buf, n, &pos, " msg_code=[", s_msg_code); dbg_add(buf, n, &pos, "]", "");
    dbg_num(buf, n, &pos, " form_sel=", (long)s_form.sel);
    dbg_add(buf, n, &pos, " form_title=[", s_form.title); dbg_add(buf, n, &pos, "]", "");
    dbg_add(buf, n, &pos, " form_user=[", s_form.username); dbg_add(buf, n, &pos, "]", "");
    dbg_num(buf, n, &pos, " form_pwlen=", (long)strlen(s_form.password));
    dbg_num(buf, n, &pos, " gen_sel=", (long)s_gen.sel);
    dbg_num(buf, n, &pos, " gen_len=", (long)s_gen.len);
    dbg_num(buf, n, &pos, " gen_rev=", s_gen.revealed ? 1 : 0);
    dbg_add(buf, n, &pos, " gen_res=[", s_gen.result); dbg_add(buf, n, &pos, "]", "");
    dbg_num(buf, n, &pos, " kb_row=", (long)s_kb.row);
    dbg_num(buf, n, &pos, " kb_cell=", (long)s_kb.cell);
    dbg_num(buf, n, &pos, " kb_page=", (long)s_kb.page);
    dbg_num(buf, n, &pos, " kb_len=", (long)s_kb.len);
    dbg_num(buf, n, &pos, " kb_shift=", s_kb.shift ? 1 : 0);
    dbg_num(buf, n, &pos, " lock_focus=", (long)s_lock_focus);
    dbg_num(buf, n, &pos, " lock_pwlen=", (long)strlen(s_lock_pw));
    dbg_num(buf, n, &pos, " detail_sub=", (long)s_detail_sub);
    dbg_num(buf, n, &pos, " act_sel=", (long)s_act_sel);
    dbg_num(buf, n, &pos, " info_top=", (long)s_info_top);
    dbg_num(buf, n, &pos, " reveal=", s_reveal ? 1 : 0);
    dbg_num(buf, n, &pos, " set_sel=", (long)s_set_sel);
    dbg_num(buf, n, &pos, " menu_sel=", (long)s_menu_sel);
    dbg_num(buf, n, &pos, " setup_focus=", (long)s_setup_focus);
    dbg_num(buf, n, &pos, " bt_menu_sel=", (long)s_bt_menu_sel);
    dbg_num(buf, n, &pos, " targets_sel=", (long)s_targets_sel);
    dbg_num(buf, n, &pos, " mgmt_entry_sel=", (long)s_mgmt_entry_sel);
    dbg_num(buf, n, &pos, " autolock_sel=", (long)s_autolock_sel);
    dbg_num(buf, n, &pos, " all_sel=", (long)s_all_sel);
    dbg_num(buf, n, &pos, " fav_sel=", (long)s_fav_sel);
    dbg_num(buf, n, &pos, " result_sel=", (long)s_result_sel);
    dbg_num(buf, n, &pos, " target_act_sel=", (long)s_target_act_sel);
    dbg_num(buf, n, &pos, " setup_warn_sel=", (long)s_setup_warn_sel);
    dbg_num(buf, n, &pos, " pw_warn_sel=", (long)s_pw_warn_sel);
    dbg_num(buf, n, &pos, " reset_sel=", (long)s_reset_sel);
    dbg_num(buf, n, &pos, " fault_sel=", (long)s_fault_sel);
    dbg_num(buf, n, &pos, " pw_step=", (long)s_pw_step);
    dbg_num(buf, n, &pos, " pw_focus=", (long)s_pw_focus);
    dbg_num(buf, n, &pos, " send_sel=", (long)s_send_confirm_sel);
    dbg_num(buf, n, &pos, " send_act=", (long)g_b.st.send_action);
    dbg_num(buf, n, &pos, " pair_rem=", (long)s_bt.pair_remaining_s);
    dbg_num(buf, n, &pos, " bt_pair=", (long)s_bt.pair_result);
    dbg_num(buf, n, &pos, " send_res=", (long)s_bt.send_result);
    dbg_num(buf, n, &pos, " mgmt_mode=", (long)s_info.mgmt_mode);
    dbg_num(buf, n, &pos, " mgmt_wifi_page=", (long)s_mgmt_wifi_page);
    dbg_num(buf, n, &pos, " unlock_wait=", (long)s_info.unlock_wait_s);
}
__declspec(dllexport) void harness_ble_set(int what, int value) {
    if (what == 0) g_b.pair_auto_ms = value;            /* 配对自动成功毫秒；0=不自动 */
    else if (what == 1) g_b.st.pair_downgrade_pending = value ? true : false;
    else if (what == 2) { g_b.st.pairing_active = false; g_b.st.pairing_code[0] = 0; g_b.st.pair_result = (ble_pair_result_t)value; }
    else if (what == 3) g_b.st.send_result = (ble_send_result_t)value;
    else if (what == 4) g_b.st.connected = value ? true : false;
    else if (what == 5) g_v.fault = value ? true : false;
    else if (what == 6) { g_v.unlocked = value ? true : false; if (g_v.unlocked) app_touch_locked_reset(); }
    else if (what == 7) g_b.st.target_name[0] = 0;      /* 模拟无目标名称 */
    else if (what == 8) g_a.mgmt_fail_err = (esp_err_t)value; /* 注入管理启动错误码 */
    else if (what == 9) g_a.mgmt_fail_stage = value ? "启动网页服务" : "";
}
__declspec(dllexport) int harness_vault_count(void) { return g_v.count; }
__declspec(dllexport) int harness_compact_count(void) { return g_v.compact_count; }
__declspec(dllexport) const char *harness_record_title(int i) {
    if (i < 0 || i >= g_v.count) return "";
    return g_v.recs[i].rec.title;
}
__declspec(dllexport) void harness_fmt_diy(char *out, int n, int v) {
    char t[16]; int k = snprintf(t, sizeof(t), "%d", v); (void)n;
    for (int i = 0; i < k && i < 15; i++) out[i] = t[i];
    out[k < 15 ? k : 15] = 0;
}
__declspec(dllexport) void harness_fmt_probe(char *out, int n, int which) {
    if (which == 0) strcpy(out, "plain");
    else if (which == 1) snprintf(out, (size_t)n, "%d", 20);
    else if (which == 2) snprintf(out, (size_t)n, "abc %d xyz", 20);
    else if (which == 3) snprintf(out, (size_t)n, "%s", "hi");
    else snprintf(out, (size_t)n, "len=%u", (unsigned)20);
}
__declspec(dllexport) void harness_open_gen(int origin) { gen_open((uint8_t)origin); }
__declspec(dllexport) void harness_render_now(void) { s_dirty = true; render_if_dirty(); }
__declspec(dllexport) void harness_set_str(int what, const char *s) {
    if (!s) s = "";
    switch (what) {
    case 0: copy_str(s_lock_pw, sizeof(s_lock_pw), s); break;
    case 1: copy_str(s_form.title, sizeof(s_form.title), s); break;
    case 2: copy_str(s_form.username, sizeof(s_form.username), s); break;
    case 3: copy_str(s_form.password, sizeof(s_form.password), s); break;
    case 4: copy_str(s_pw_cur, sizeof(s_pw_cur), s); break;
    case 5: copy_str(s_pw_new, sizeof(s_pw_new), s); break;
    case 6: copy_str(s_pw_conf, sizeof(s_pw_conf), s); break;
    case 7: copy_str(s_setup_pw1, sizeof(s_setup_pw1), s); break;
    case 8: copy_str(s_setup_pw2, sizeof(s_setup_pw2), s); break;
    default: break;
    }
}
