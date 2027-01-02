/* 正式固件 LVGL 界面：保留旧界面的全部板端业务，使用新版视觉布局。
 * 所有数据来自真实保险库、app 与 BLE 接口；本文件不含演示数据。 */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>
#include "lvgl.h"
#include "board_config.h"
#include "fonts.h"
#include "board_display.h"
#include "ui_lvgl.h"
#include "app.h"
#include "core/vault.h"
#include "ble/ble_hid.h"
#include "drivers/keys.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define C_BG_TOP   0x0A1D2F
#define C_BG       0x071522
#define C_SURF     0x0E2234
#define C_SURF2    0x142D44
#define C_FOCUS    0x12344E
#define C_BORDER   0x1E3D57
#define C_ACCENT   0x31D6F2
#define C_TEXT     0xF2F7FB
#define C_MUTED    0x9BB0C3
#define C_DIM      0x708CA3
#define C_SUCCESS  0x42D392
#define C_WARN     0xFF7A6B
#define C_ON_ACC   0x05202B

#define REVEAL_TIMEOUT_MS 10000u
#define CONNECT_TIMEOUT_MS 10000u
#define SEND_CANCEL_SETTLE_MS 2000u

#if BOARD_PANEL_WIDTH >= 300
#define IS_BIG 1
#define F_BIG   (&pm_320_22b)
#define F_H     (&pm_320_16b)
#define F_BODY  (&pm_320_13r)
#define F_SMALL (&pm_320_11r)
#define F_ROW   (&pm_320_13r)
#define HEADER_H 33
#define HINT_Y   158
#define KB_CELL_W 31
#define KB_ROW_H 18
#define KB_KEY_H 17
#define KB_Y0 64
#define KB_X0 5
#else
#define IS_BIG 0
#define F_BIG   (&pm_160_13b)
#define F_H     (&pm_160_13b)
#define F_BODY  (&pm_160_10r)
#define F_SMALL (&pm_160_9r)
#define F_ROW   (&pm_160_9r)
#define HEADER_H 15
#define HINT_Y   68
#define KB_CELL_W 16
#define KB_ROW_H 11
#define KB_KEY_H 10
#define KB_Y0 25
#define KB_X0 0
#endif
#define ROW_Y0 (IS_BIG ? 37 : 17)
#define ROW_VISIBLE (IS_BIG ? 6 : 4)
#define LIST_Y0 (IS_BIG ? 64 : 27)
#define LIST_ROW_H (IS_BIG ? 31 : 13)
#define LIST_VISIBLE 3
#define FOOTER_HINT(narrow, wide) (IS_BIG ? (wide) : (narrow))

static lv_obj_t *s_screen;
static bool s_dirty;
static bool s_was_unlocked;
static uint64_t s_toast_until;
static char s_toast[72];

static uint64_t now_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000); }

static void set_toast(const char *text)
{
    snprintf(s_toast, sizeof(s_toast), "%s", text ? text : "");
    s_toast_until = now_ms() + 2000;
    s_dirty = true;
}

static void toast_expire_check(uint64_t now)
{
    if (s_toast_until != 0 && now >= s_toast_until) {
        s_toast_until = 0;
        s_toast[0] = 0;
        s_dirty = true;
    }
}

static bool ascii_printable_str(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        if (*p < 0x20 || *p > 0x7E) return false;
    }
    return true;
}

static bool ascii_only_str(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        if (*p > 0x7E) return false;
    }
    return true;
}

static bool main_password_valid(const char *pw)
{
    size_t n = pw ? strlen(pw) : 0;
    return n >= VAULT_PASSWORD_MIN_LEN && n <= VAULT_PASSWORD_MAX_LEN && ascii_printable_str(pw);
}

static const char *err_text(vault_err_t e)
{
    switch (e) {
    case VAULT_OK: return "成功";
    case VAULT_ERR_FORMAT: return "保险库格式错误";
    case VAULT_ERR_AUTH: return "主密码错误";
    case VAULT_ERR_CRYPTO: return "加解密失败";
    case VAULT_ERR_IO: return "存储读写失败";
    case VAULT_ERR_FULL: return "存储空间不足";
    case VAULT_ERR_NOT_FOUND: return "未找到";
    case VAULT_ERR_INVALID: return "参数无效";
    case VAULT_ERR_LOCKED: return "保险库已锁定";
    case VAULT_ERR_EXISTS: return "保险库已存在";
    case VAULT_ERR_STATE: return "当前状态不允许";
    case VAULT_ERR_CORRUPT: return "记录已损坏";
    default: return "未知错误";
    }
}

static const char *addr_text(const uint8_t *a, bool full)
{
    static char buf[20];
    if (full) {
        snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                 a[0], a[1], a[2], a[3], a[4], a[5]);
    } else {
        snprintf(buf, sizeof(buf), "%02X:%02X:%02X", a[3], a[4], a[5]);
    }
    return buf;
}

static void fmt_size(size_t n, char *out, size_t cap)
{
    if (n >= 1024 * 1024) snprintf(out, cap, "%.2f MB", (double)n / (1024.0 * 1024.0));
    else if (n >= 1024) snprintf(out, cap, "%.1f KB", (double)n / 1024.0);
    else snprintf(out, cap, "%u B", (unsigned)n);
}

static void ascii_lower_copy(const char *src, char *dst, size_t cap)
{
    size_t i = 0;
    for (; src[i] && i + 1 < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : (char)c;
    }
    dst[i] = 0;
}

/* ------------------------------ 状态 ------------------------------ */
typedef enum {
    S_LOCK = 0, S_SETUP, S_FAULT, S_HOME, S_DETAIL, S_FORM, S_GENERATOR,
    S_KEYBOARD, S_BT_MENU, S_BT_TARGETS, S_BT_TARGET_ACT, S_BT_PAIR,
    S_SEND_CONNECT, S_SEND_CONFIRM, S_SEND_PROGRESS,
    S_MGMT_ENTRY, S_MGMT_MAIN, S_SETTINGS, S_AUTOLOCK, S_SET_PW, S_STORAGE, S_ABOUT
} scr_t;

typedef enum { TAB_ALL = 0, TAB_FAV, TAB_SEARCH, TAB_MENU } tab_t;
typedef enum { KB_TITLE = 0, KB_USERNAME, KB_PASSWORD, KB_LOCK, KB_SETUP1, KB_SETUP2, KB_SEARCH, KB_PW_CUR, KB_PW_NEW, KB_PW_CONF } kb_purpose_t;
typedef enum { GEN_FROM_MENU = 0, GEN_FROM_FORM } gen_origin_t;
typedef enum { FORM_FROM_MENU = 0, FORM_FROM_ALL_EMPTY, FORM_FROM_DETAIL, FORM_FROM_GEN } form_origin_t;

typedef enum {
    MA_NONE = 0, MA_DELETE_REC, MA_CLEAR_RECORDS, MA_DESTROY_INTRO, MA_DESTROY_VAULT,
    MA_START_SERIAL, MA_START_WEB, MA_STOP_MGMT, MA_FORGET_TARGET, MA_CONFIRM_DOWNGRADE,
    MA_PAIR_CANCEL, MA_OPEN_BT, MA_FORM_DISCARD, MA_RETRY_CONNECT, MA_SEND_BACK
} modal_action_t;

typedef struct {
    bool active;
    char title[40];
    char body[384];
    char safe_label[20];
    char danger_label[20];
    bool has_danger;
    uint8_t sel; /* 0=safe, 1=danger */
    modal_action_t safe_action, danger_action;
} modal_t;

static app_info_t s_info;
static modal_t s_modal;
static uint8_t s_scr = S_LOCK;
static uint8_t s_tab = TAB_ALL;
static uint16_t s_sel, s_scroll;

/* 保险库只读缓存与编辑缓存（静态，避免占用 UI 任务栈） */
static vault_record_t s_rec;
static vault_record_t s_work;
static char s_results[96][VAULT_ID_MAX + 1];
static int s_result_count;

static char s_query[65];
static uint16_t s_all_sel, s_all_scroll, s_fav_sel, s_fav_scroll, s_result_sel, s_result_scroll, s_menu_sel, s_menu_scroll;
static uint8_t s_detail_mode; /* 0 信息 1 操作 */
static uint8_t s_detail_field_scroll;
static uint8_t s_detail_action_sel;
static bool s_detail_reveal;
static uint64_t s_detail_reveal_until;
static uint8_t s_detail_origin_tab;
static char s_detail_origin_query[65];

/* 表单 */
static struct {
    bool is_edit;
    form_origin_t origin;
    char title[VAULT_TITLE_MAX + 1];
    char username[VAULT_USERNAME_MAX + 1];
    char password[VAULT_PASSWORD_MAX + 1];
    bool title_locked;
    bool username_locked;
    uint8_t sel;
    uint8_t scroll;
} s_form;

/* 生成器 */
static struct {
    gen_origin_t origin;
    uint8_t len;
    bool upper, lower, digits, symbols;
    char result[VAULT_PASSWORD_MAX_LEN + 1];
    bool reveal;
    uint64_t reveal_until;
    uint8_t sel;
    uint8_t scroll;
} s_gen;

/* 键盘 */
static struct {
    kb_purpose_t purpose;
    uint8_t prev_scr;
    char title[32];
    char buf[VAULT_NOTES_MAX + 1];
    uint16_t len, cap;
    bool secret, has_reveal, revealed;
    uint64_t reveal_until;
    uint8_t page, row, cell;
    bool shift;
} s_kb;

/* 设置 / 改密 */
static uint8_t s_set_sel, s_set_scroll;
static uint8_t s_auto_sel;
static uint8_t s_pw_step; /* 0 旧 1 新 2 确认 3 警告 */
static char s_pw_cur[VAULT_PASSWORD_MAX_LEN + 1];
static char s_pw_new[VAULT_PASSWORD_MAX_LEN + 1];
static char s_pw_conf[VAULT_PASSWORD_MAX_LEN + 1];
static bool s_pw_confirm_sel;

/* 创建保险库 */
static uint8_t s_setup_step;
static char s_setup_pw[VAULT_PASSWORD_MAX_LEN + 1];
static char s_setup_conf[VAULT_PASSWORD_MAX_LEN + 1];

/* BLE */
static ble_status_t s_bt;
static ble_target_info_t s_targets[BLE_TARGETS_MAX];
static size_t s_target_count;
static uint8_t s_tgt_sel;
static uint8_t s_bt_menu_sel;
static bool s_pair_notified;
static uint64_t s_pair_start_ms;
static uint8_t s_send_from; /* 0 详情 1 生成器 */
static ble_send_action_t s_send_action;
static char s_send_target[BLE_TARGET_NAME_MAX + 1];
static uint8_t s_send_origin_scr;
static uint8_t s_send_confirm_sel;
static uint64_t s_send_connect_start;
static uint64_t s_send_start_ms;
static bool s_send_cancel_req;
static uint64_t s_send_cancel_ms;
static uint64_t s_pair_cancel_ms;
static bool s_pair_cancel_req;
static bool s_pair_downgrade_asked;
static uint32_t s_last_send_step;
static uint32_t s_last_send_total;
static uint8_t s_last_send_result;

/* 管理入口 */
static uint8_t s_mgmt_sel;
static uint8_t s_mgmt_wifi_page;

/* 定时轮询 */
static uint64_t s_last_sec;

/* ------------------------------ LVGL 绘制辅助 ------------------------------ */
static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg,
                     int radius, uint32_t border, int border_w)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    if (border_w > 0) {
        lv_obj_set_style_border_color(o, lv_color_hex(border), 0);
        lv_obj_set_style_border_width(o, border_w, 0);
        lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
        lv_obj_set_style_border_side(o, LV_BORDER_SIDE_FULL, 0);
    }
    return o;
}

static lv_obj_t *label_raw(lv_obj_t *parent, const char *text, const lv_font_t *font,
                           uint32_t color, int x, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static lv_obj_t *label_w(lv_obj_t *parent, const char *text, const lv_font_t *font,
                         uint32_t color, int x, int y, int w,
                         lv_text_align_t align, lv_label_long_mode_t mode)
{
    lv_obj_t *l = label_raw(parent, text, font, color, x, y);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_long_mode(l, mode);
    return l;
}

static lv_obj_t *center_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                              uint32_t color, int w, lv_label_long_mode_t mode)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    if (w > 0) {
        lv_obj_set_width(l, w);
        lv_label_set_long_mode(l, mode);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_obj_align(l, LV_ALIGN_CENTER, 0, 0);
    return l;
}

static lv_obj_t *pill(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg,
                      uint32_t border, int border_w, const char *text,
                      const lv_font_t *font, uint32_t fg)
{
    lv_obj_t *o = box(parent, x, y, w, h, bg, h / 2, border, border_w);
    center_label(o, text, font, fg, w - 4, LV_LABEL_LONG_DOT);
    return o;
}

/* kind: 0=子页（带返回符号），1=首页（已解锁徽章），2=纯标题（锁定/建库/错误页） */
static void page_header(lv_obj_t *scr, const char *title, const char *right, int kind)
{
    if (IS_BIG) {
        lv_obj_t *logo = box(scr, 10, 6, 22, 22, C_ACCENT, 11, 0, 0);
        center_label(logo, "C3", F_SMALL, C_ON_ACC, 0, LV_LABEL_LONG_CLIP);
        label_raw(scr, title, F_H, C_TEXT, 38, 5);
        if (kind == 1) {
            pill(scr, 250, 7, 60, 20, 0x0F3B33, 0, 0, "已解锁", F_SMALL, C_SUCCESS);
        } else if (right && right[0]) {
            label_w(scr, right, F_SMALL, C_MUTED, 190, 11, 120, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
        }
        box(scr, 0, 33, 320, 1, C_BORDER, 0, 0, 0);
    } else {
        label_raw(scr, title, F_H, C_TEXT, kind == 1 ? 4 : 16, 0);
        if (kind == 0) label_raw(scr, "<", F_H, C_ACCENT, 3, 0);
        if (kind == 1) {
            pill(scr, 122, 2, 34, 10, 0x0F3B33, 0, 0, "已解锁", F_SMALL, C_SUCCESS);
        } else if (right && right[0]) {
            label_w(scr, right, F_SMALL, C_MUTED, 92, 1, 64, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
        }
        box(scr, 0, 15, 160, 1, C_BORDER, 0, 0, 0);
    }
}

static void page_footer(lv_obj_t *scr, const char *hint)
{
    const char *text = (s_toast_until != 0 && s_toast[0]) ? s_toast : hint;
    uint32_t color = (s_toast_until != 0 && s_toast[0]) ? C_ACCENT : C_DIM;
    if (IS_BIG) {
        label_w(scr, text, F_SMALL, color, 10, 158, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
    } else {
        label_w(scr, text, F_SMALL, color, 4, 68, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
    }
}

/* ------------------------------ 保险库读取辅助 ------------------------------ */
static int home_list_count(void)
{
    if (s_tab == TAB_ALL) return (int)vault_count();
    if (s_tab == TAB_FAV) {
        int n = (int)vault_count();
        int c = 0;
        for (int i = 0; i < n; ++i) {
            vault_index_t idx;
            if (vault_index_get((size_t)i, &idx) == VAULT_OK && idx.favorite) c++;
        }
        return c;
    }
    if (s_tab == TAB_SEARCH) {
        return s_query[0] ? (2 + s_result_count) : 1;
    }
    return 8;
}

static bool home_pos_to_vault_pos(int pos, int *out)
{
    if (s_tab == TAB_ALL) {
        if (pos < 0 || pos >= (int)vault_count()) return false;
        *out = pos;
        return true;
    }
    if (s_tab == TAB_FAV) {
        int seen = 0;
        int n = (int)vault_count();
        for (int i = 0; i < n; ++i) {
            vault_index_t idx;
            if (vault_index_get((size_t)i, &idx) == VAULT_OK && idx.favorite) {
                if (seen == pos) { *out = i; return true; }
                seen++;
            }
        }
    }
    return false;
}

static bool ascii_ci_contains(const char *hay, const char *needle)
{
    if (!needle || !needle[0]) return true;
    if (!hay) return false;
    for (size_t i = 0; hay[i]; ++i) {
        size_t j = 0;
        while (needle[j]) {
            unsigned char a = (unsigned char)hay[i + j];
            unsigned char b = (unsigned char)needle[j];
            if (a == 0) break;
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (a != b) break;
            j++;
        }
        if (!needle[j]) return true;
    }
    return false;
}

static void run_search(void)
{
    s_result_count = 0;
    if (!s_query[0]) return;
    char needle[65];
    ascii_lower_copy(s_query, needle, sizeof(needle));
    int n = (int)vault_count();
    for (int i = 0; i < n; ++i) {
        vault_index_t idx;
        if (vault_index_get((size_t)i, &idx) != VAULT_OK || idx.corrupt) continue;
        if (vault_read_at((size_t)i, &s_rec) != VAULT_OK) continue;
        if (s_rec.title[0] == 0) continue;
        if (ascii_ci_contains(s_rec.title, needle) || ascii_ci_contains(s_rec.username, needle) ||
            ascii_ci_contains(s_rec.url, needle) || ascii_ci_contains(s_rec.tags, needle)) {
            if (s_result_count < (int)(sizeof(s_results) / sizeof(s_results[0]))) {
                snprintf(s_results[s_result_count], sizeof(s_results[0]), "%s", s_rec.id);
                s_result_count++;
            }
        }
    }
}

static void open_detail_id(const char *id)
{
    if (vault_get(id, &s_rec) != VAULT_OK) {
        modal_t *m = &s_modal;
        memset(m, 0, sizeof(*m));
        m->active = true;
        snprintf(m->title, sizeof(m->title), "打开失败");
        snprintf(m->body, sizeof(m->body), "无法读取该凭据，请重试。");
        snprintf(m->safe_label, sizeof(m->safe_label), "返回");
        s_dirty = true;
        return;
    }
    s_detail_mode = 0;
    s_detail_field_scroll = 0;
    s_detail_action_sel = 0;
    s_detail_reveal = false;
    s_detail_reveal_until = 0;
    s_detail_origin_tab = s_tab;
    snprintf(s_detail_origin_query, sizeof(s_detail_origin_query), "%s", s_query);
    s_scr = S_DETAIL;
    s_dirty = true;
}

static void open_detail_pos(int vaultpos)
{
    if (vault_read_at((size_t)vaultpos, &s_rec) != VAULT_OK) {
        set_toast("读取失败，请重试");
        return;
    }
    s_detail_mode = 0;
    s_detail_field_scroll = 0;
    s_detail_action_sel = 0;
    s_detail_reveal = false;
    s_detail_reveal_until = 0;
    s_detail_origin_tab = s_tab;
    snprintf(s_detail_origin_query, sizeof(s_detail_origin_query), "%s", s_query);
    s_scr = S_DETAIL;
    s_dirty = true;
}

static void home_ensure_visible(void)
{
    int cnt = home_list_count();
    if (cnt <= 0) { s_sel = 0; s_scroll = 0; return; }
    if (s_sel >= cnt) s_sel = (uint16_t)(cnt - 1);
    int vis = LIST_VISIBLE;
    if (s_sel < s_scroll) s_scroll = s_sel;
    if ((int)s_sel >= (int)s_scroll + vis) s_scroll = (uint16_t)(s_sel - vis + 1);
}

static void go_home(tab_t tab, bool reset)
{
    s_tab = (uint8_t)tab;
    s_scr = S_HOME;
    if (tab == TAB_ALL) { if (reset) { s_all_sel = 0; s_all_scroll = 0; } s_sel = s_all_sel; s_scroll = s_all_scroll; }
    else if (tab == TAB_FAV) { if (reset) { s_fav_sel = 0; s_fav_scroll = 0; } s_sel = s_fav_sel; s_scroll = s_fav_scroll; }
    else if (tab == TAB_SEARCH) { if (reset) { s_result_sel = 0; s_result_scroll = 0; } s_sel = s_result_sel; s_scroll = s_result_scroll; }
    else { if (reset) { s_menu_sel = 0; s_menu_scroll = 0; } s_sel = s_menu_sel; s_scroll = s_menu_scroll; }
    home_ensure_visible();
    s_dirty = true;
}

static void save_home_position(void)
{
    if (s_tab == TAB_ALL) { s_all_sel = s_sel; s_all_scroll = s_scroll; }
    else if (s_tab == TAB_FAV) { s_fav_sel = s_sel; s_fav_scroll = s_scroll; }
    else if (s_tab == TAB_SEARCH) { s_result_sel = s_sel; s_result_scroll = s_scroll; }
    else { s_menu_sel = s_sel; s_menu_scroll = s_scroll; }
}

/* ------------------------------ 模态框与清理 ------------------------------ */
static void modal_message(const char *title, const char *body)
{
    memset(&s_modal, 0, sizeof(s_modal));
    s_modal.active = true;
    snprintf(s_modal.title, sizeof(s_modal.title), "%s", title);
    snprintf(s_modal.body, sizeof(s_modal.body), "%s", body);
    snprintf(s_modal.safe_label, sizeof(s_modal.safe_label), "返回");
    s_modal.sel = 0;
    s_dirty = true;
}

static void modal_confirm(const char *title, const char *body, const char *safe,
                          const char *danger, modal_action_t safe_act, modal_action_t danger_act)
{
    memset(&s_modal, 0, sizeof(s_modal));
    s_modal.active = true;
    snprintf(s_modal.title, sizeof(s_modal.title), "%s", title);
    snprintf(s_modal.body, sizeof(s_modal.body), "%s", body);
    snprintf(s_modal.safe_label, sizeof(s_modal.safe_label), "%s", safe ? safe : "取消");
    if (danger) {
        s_modal.has_danger = true;
        snprintf(s_modal.danger_label, sizeof(s_modal.danger_label), "%s", danger);
    }
    s_modal.safe_action = safe_act;
    s_modal.danger_action = danger_act;
    s_modal.sel = 0;
    s_dirty = true;
}

static void modal_error_title(const char *title, const char *prefix, vault_err_t err)
{
    char body[200];
    snprintf(body, sizeof(body), "%s：%s (V%u)。", prefix ? prefix : "操作失败", err_text(err), (unsigned)err);
    modal_message(title, body);
}

static void clear_sensitive(void)
{
    memset(&s_rec, 0, sizeof(s_rec));
    memset(&s_work, 0, sizeof(s_work));
    memset(&s_form, 0, sizeof(s_form));
    memset(&s_gen, 0, sizeof(s_gen));
    memset(&s_kb, 0, sizeof(s_kb));
    memset(s_query, 0, sizeof(s_query));
    memset(s_results, 0, sizeof(s_results));
    s_result_count = 0;
    memset(s_pw_cur, 0, sizeof(s_pw_cur));
    memset(s_pw_new, 0, sizeof(s_pw_new));
    memset(s_pw_conf, 0, sizeof(s_pw_conf));
    memset(s_setup_pw, 0, sizeof(s_setup_pw));
    memset(s_setup_conf, 0, sizeof(s_setup_conf));
    memset(s_targets, 0, sizeof(s_targets));
    s_target_count = 0;
    memset(&s_bt, 0, sizeof(s_bt));
    s_detail_reveal = false;
    s_detail_reveal_until = 0;
    s_modal.active = false;
    s_toast_until = 0;
    s_toast[0] = 0;
}

static void on_locked(void)
{
    uint8_t prev_tab = s_tab;
    (void)prev_tab;
    s_was_unlocked = false;
    clear_sensitive();
    app_get_info(&s_info);
    s_setup_step = 0;
    s_pw_step = 0;
    s_tab = TAB_ALL;
    s_sel = 0; s_scroll = 0;
    s_all_sel = s_all_scroll = 0;
    s_fav_sel = s_fav_scroll = 0;
    s_result_sel = s_result_scroll = 0;
    s_menu_sel = s_menu_scroll = 0;
    if (s_info.vault_fault) s_scr = S_FAULT;
    else if (!s_info.vault_exists) s_scr = S_SETUP;
    else s_scr = S_LOCK;
    s_dirty = true;
}

static void lock_now(void)
{
    app_lock();
    app_get_info(&s_info);
    on_locked();
}

static void unlocked_home(const char *toast)
{
    app_get_info(&s_info);
    s_was_unlocked = true;
    s_tab = TAB_ALL;
    s_all_sel = s_all_scroll = 0;
    s_fav_sel = s_fav_scroll = 0;
    s_result_sel = s_result_scroll = 0;
    s_menu_sel = s_menu_scroll = 0;
    s_sel = 0; s_scroll = 0;
    s_query[0] = 0;
    s_result_count = 0;
    s_scr = S_HOME;
    if (toast) set_toast(toast);
    s_dirty = true;
}

static void refresh_info(void)
{
    app_get_info(&s_info);
}

static void refresh_bt(void)
{
    ble_hid_get_status(&s_bt);
}

/* ------------------------------ 表单与生成器动作 ------------------------------ */
static void trim_copy(char *dst, size_t cap, const char *src)
{
    while (*src == ' ' || *src == '\t') src++;
    size_t n = strlen(src);
    while (n > 0 && (src[n - 1] == ' ' || src[n - 1] == '\t')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void form_open_new(form_origin_t origin)
{
    memset(&s_form, 0, sizeof(s_form));
    s_form.is_edit = false;
    s_form.origin = origin;
    s_form.sel = 0;
    s_form.scroll = 0;
    s_scr = S_FORM;
    s_dirty = true;
}

static void form_open_edit(void)
{
    memset(&s_form, 0, sizeof(s_form));
    s_form.is_edit = true;
    s_form.origin = FORM_FROM_DETAIL;
    snprintf(s_form.title, sizeof(s_form.title), "%s", s_rec.title);
    snprintf(s_form.username, sizeof(s_form.username), "%s", s_rec.username);
    snprintf(s_form.password, sizeof(s_form.password), "%s", s_rec.password);
    s_form.title_locked = !ascii_only_str(s_rec.title);
    s_form.username_locked = !ascii_only_str(s_rec.username);
    s_form.sel = 0;
    s_form.scroll = 0;
    s_scr = S_FORM;
    s_dirty = true;
}

static void form_leave_now(void)
{
    form_origin_t origin = s_form.origin;
    memset(&s_form, 0, sizeof(s_form));
    if (origin == FORM_FROM_DETAIL) {
        s_scr = S_DETAIL;
        s_detail_mode = 0;
    } else if (origin == FORM_FROM_GEN) {
        s_gen.reveal = false;
        s_scr = S_GENERATOR;
    } else {
        go_home(origin == FORM_FROM_MENU ? TAB_MENU : TAB_ALL, false);
    }
    s_dirty = true;
}

static void form_try_cancel(void)
{
    bool changed = false;
    if (s_form.is_edit) {
        changed = strcmp(s_form.title, s_rec.title) != 0 ||
                  strcmp(s_form.username, s_rec.username) != 0 ||
                  strcmp(s_form.password, s_rec.password) != 0;
    } else {
        changed = s_form.title[0] || s_form.username[0] || s_form.password[0];
    }
    if (changed) {
        modal_confirm("放弃更改？", "当前修改尚未保存，确定放弃吗？", "继续编辑", "放弃", MA_NONE, MA_FORM_DISCARD);
    } else {
        form_leave_now();
    }
}

static void form_save(void)
{
    if (s_form.is_edit) s_work = s_rec;
    else memset(&s_work, 0, sizeof(s_work));
    trim_copy(s_work.title, sizeof(s_work.title), s_form.title);
    trim_copy(s_work.username, sizeof(s_work.username), s_form.username);
    snprintf(s_work.password, sizeof(s_work.password), "%s", s_form.password);
    if (s_work.title[0] == 0) {
        modal_message("保存失败", "标题不能为空。");
        return;
    }
    if (!ascii_printable_str(s_work.password)) {
        modal_message("保存失败", "密码只能包含可打印 ASCII 字符。");
        return;
    }
    vault_err_t err = vault_put(&s_work);
    if (err != VAULT_OK) {
        modal_error_title("保存失败", "保存失败", err);
        return;
    }
    char id[VAULT_ID_MAX + 1];
    snprintf(id, sizeof(id), "%s", s_work.id);
    refresh_info();
    memset(&s_form, 0, sizeof(s_form));
    memset(&s_gen, 0, sizeof(s_gen));
    s_tab = TAB_ALL;
    s_all_sel = s_all_scroll = 0;
    open_detail_id(id);
    refresh_info();
    set_toast("已保存");
}

static void gen_generate(void)
{
    static const char *const U = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static const char *const L = "abcdefghijklmnopqrstuvwxyz";
    static const char *const D = "0123456789";
    static const char *const S = "!@#$%^&*()-_=+[]{}:;,.?/";
    char all[128];
    size_t n = 0, len = 0;
    uint8_t u = s_gen.len;
    if (u < 8) u = 8;
    if (u > VAULT_PASSWORD_MAX_LEN) u = VAULT_PASSWORD_MAX_LEN;
    int classes = (s_gen.upper ? 1 : 0) + (s_gen.lower ? 1 : 0) + (s_gen.digits ? 1 : 0) + (s_gen.symbols ? 1 : 0);
    if (classes == 0) { s_gen.upper = s_gen.lower = s_gen.digits = true; classes = 3; }
    if (u < (uint8_t)classes) u = (uint8_t)classes;
    s_gen.len = u;
    if (s_gen.upper) { for (size_t i = 0; U[i]; ++i) all[n++] = U[i]; }
    if (s_gen.lower) { for (size_t i = 0; L[i]; ++i) all[n++] = L[i]; }
    if (s_gen.digits) { for (size_t i = 0; D[i]; ++i) all[n++] = D[i]; }
    if (s_gen.symbols) { for (size_t i = 0; S[i]; ++i) all[n++] = S[i]; }
    if (n == 0) return;
    if (s_gen.upper) s_gen.result[len++] = U[esp_random() % 26];
    if (s_gen.lower) s_gen.result[len++] = L[esp_random() % 26];
    if (s_gen.digits) s_gen.result[len++] = D[esp_random() % 10];
    if (s_gen.symbols) s_gen.result[len++] = S[esp_random() % (sizeof("!@#$%^&*()-_=+[]{}:;,.?/") - 1)];
    while (len < s_gen.len) s_gen.result[len++] = all[esp_random() % n];
    for (size_t i = s_gen.len; i > 1; --i) {
        size_t j = esp_random() % i;
        char t = s_gen.result[i - 1];
        s_gen.result[i - 1] = s_gen.result[j];
        s_gen.result[j] = t;
    }
    s_gen.result[s_gen.len] = 0;
    s_gen.reveal = false;
    s_gen.reveal_until = 0;
}

static void gen_open(gen_origin_t origin)
{
    memset(&s_gen, 0, sizeof(s_gen));
    s_gen.origin = origin;
    s_gen.len = 20;
    s_gen.upper = true;
    s_gen.lower = true;
    s_gen.digits = true;
    s_gen.symbols = false;
    s_gen.sel = 0;
    s_gen.scroll = 0;
    gen_generate();
    s_scr = S_GENERATOR;
    s_dirty = true;
}

static void gen_leave(void)
{
    gen_origin_t origin = s_gen.origin;
    memset(&s_gen, 0, sizeof(s_gen));
    if (origin == GEN_FROM_FORM) {
        s_scr = S_FORM;
        s_form.sel = 2;
    } else {
        go_home(TAB_MENU, false);
    }
    s_dirty = true;
}

/* ------------------------------ 屏幕键盘 ------------------------------ */
enum { KBK_CHAR = 0, KBK_DEL, KBK_SPACE, KBK_PAGE, KBK_SYM, KBK_DONE, KBK_CANCEL, KBK_REVEAL, KBK_SHIFT };
typedef struct {
    char label[16];
    char ch;
    uint8_t kind;
    uint8_t span;
} kb_key_t;

static void kb_open(kb_purpose_t purpose, const char *title, const char *initial,
                    uint16_t cap, bool secret, bool has_reveal)
{
    memset(&s_kb, 0, sizeof(s_kb));
    s_kb.purpose = purpose;
    s_kb.prev_scr = s_scr;
    snprintf(s_kb.title, sizeof(s_kb.title), "%s", title ? title : "输入");
    s_kb.cap = cap;
    if (cap > VAULT_NOTES_MAX) s_kb.cap = VAULT_NOTES_MAX;
    if (initial) {
        size_t n = strlen(initial);
        if (n > s_kb.cap) n = s_kb.cap;
        memcpy(s_kb.buf, initial, n);
        s_kb.buf[n] = 0;
        s_kb.len = (uint16_t)n;
    }
    s_kb.secret = secret;
    s_kb.has_reveal = has_reveal;
    s_kb.page = 0; s_kb.row = 0; s_kb.cell = 0;
    s_scr = S_KEYBOARD;
    s_dirty = true;
}

static int kb_row_items(kb_key_t *store, uint8_t row)
{
    int n = 0;
    static const char *const page0[3] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };
    static const char *const rows_digit[3] = { "1234567890", "!@#$%^&*()", "-_+=[]{}|~" };
    static const char *const rows_sym[3] = { "~!@#$%^&*", "():;'\"<>?", ",./\\|[]{}~" };
    memset(store, 0, sizeof(kb_key_t) * 12);
    if (row < 3) {
        if (s_kb.page == 0 && row == 2) {
            snprintf(store[n].label, sizeof(store[n].label), "大小写");
            store[n].kind = KBK_SHIFT;
            store[n].span = 3;
            n++;
        }
        const char *s = NULL;
        if (s_kb.page == 0) s = page0[row];
        else if (s_kb.page == 1) s = rows_digit[row];
        else s = rows_sym[row];
        for (size_t i = 0; s && s[i]; ++i) {
            char c = s[i];
            if (s_kb.page == 0 && s_kb.shift && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            store[n].ch = c;
            store[n].label[0] = c;
            store[n].label[1] = 0;
            store[n].kind = KBK_CHAR;
            store[n].span = 1;
            n++;
            if (n >= 10) break;
        }
        return n;
    }
    if (row == 3) {
        static const struct { const char *label; uint8_t kind; uint8_t span; } f[4] = {
            { "删除", KBK_DEL, 2 }, { "空格", KBK_SPACE, 3 }, { "切页", KBK_PAGE, 2 }, { "符号", KBK_SYM, 3 }
        };
        for (int i = 0; i < 4; ++i) {
            snprintf(store[n].label, sizeof(store[n].label), "%s", f[i].label);
            store[n].kind = f[i].kind;
            store[n].span = f[i].span;
            n++;
        }
        return n;
    }
    if (s_kb.has_reveal) {
        snprintf(store[n].label, sizeof(store[n].label), "完成"); store[n].kind = KBK_DONE; store[n].span = 4; n++;
        snprintf(store[n].label, sizeof(store[n].label), "取消"); store[n].kind = KBK_CANCEL; store[n].span = 3; n++;
        snprintf(store[n].label, sizeof(store[n].label), "%s", s_kb.revealed ? "隐藏" : "显示");
        store[n].kind = KBK_REVEAL; store[n].span = 3; n++;
    } else {
        snprintf(store[n].label, sizeof(store[n].label), "完成"); store[n].kind = KBK_DONE; store[n].span = 5; n++;
        snprintf(store[n].label, sizeof(store[n].label), "取消"); store[n].kind = KBK_CANCEL; store[n].span = 5; n++;
    }
    return n;
}

static void pw_after_input(void);
static void setup_after_input(void);

static void kb_cancel(void)
{
    uint8_t prev = s_kb.prev_scr;
    memset(s_kb.buf, 0, sizeof(s_kb.buf));
    s_kb.len = 0;
    s_kb.revealed = false;
    s_scr = prev;
    if (s_scr == S_HOME && s_tab == TAB_SEARCH) home_ensure_visible();
    s_dirty = true;
}

static void kb_finish(void)
{
    kb_purpose_t p = s_kb.purpose;
    if (p == KB_LOCK) {
        char pw[VAULT_PASSWORD_MAX_LEN + 1];
        snprintf(pw, sizeof(pw), "%s", s_kb.buf);
        memset(s_kb.buf, 0, sizeof(s_kb.buf));
        s_kb.len = 0;
        if (pw[0] == 0) {
            s_scr = S_LOCK;
            set_toast("请输入主密码");
            return;
        }
        vault_err_t err = app_unlock(pw);
        memset(pw, 0, sizeof(pw));
        if (err == VAULT_OK) {
            unlocked_home("已解锁");
        } else {
            refresh_info();
            s_scr = S_LOCK;
            modal_message("解锁失败", "请检查主密码后重试。");
        }
        return;
    }
    if (p == KB_SETUP1 || p == KB_SETUP2) {
        char *dst = (p == KB_SETUP1) ? s_setup_pw : s_setup_conf;
        snprintf(dst, VAULT_PASSWORD_MAX_LEN + 1, "%s", s_kb.buf);
        memset(s_kb.buf, 0, sizeof(s_kb.buf));
        s_kb.len = 0;
        s_scr = S_SETUP;
        setup_after_input();
        return;
    }
    if (p == KB_TITLE || p == KB_USERNAME || p == KB_PASSWORD) {
        char *dst = (p == KB_TITLE) ? s_form.title : (p == KB_USERNAME ? s_form.username : s_form.password);
        size_t cap = (p == KB_TITLE) ? sizeof(s_form.title) : (p == KB_USERNAME ? sizeof(s_form.username) : sizeof(s_form.password));
        snprintf(dst, cap, "%s", s_kb.buf);
        memset(s_kb.buf, 0, sizeof(s_kb.buf));
        s_kb.len = 0;
        s_scr = S_FORM;
        s_dirty = true;
        return;
    }
    if (p == KB_SEARCH) {
        snprintf(s_query, sizeof(s_query), "%s", s_kb.buf);
        memset(s_kb.buf, 0, sizeof(s_kb.buf));
        s_kb.len = 0;
        run_search();
        go_home(TAB_SEARCH, true);
        return;
    }
    if (p == KB_PW_CUR || p == KB_PW_NEW || p == KB_PW_CONF) {
        char *dst = (p == KB_PW_CUR) ? s_pw_cur : (p == KB_PW_NEW ? s_pw_new : s_pw_conf);
        snprintf(dst, VAULT_PASSWORD_MAX_LEN + 1, "%s", s_kb.buf);
        memset(s_kb.buf, 0, sizeof(s_kb.buf));
        s_kb.len = 0;
        s_scr = S_SET_PW;
        pw_after_input();
        return;
    }
    s_scr = s_kb.prev_scr;
    s_dirty = true;
}

static void kb_key_activate(const kb_key_t *k)
{
    if (k->kind != KBK_REVEAL && s_kb.revealed) {
        s_kb.revealed = false;
        s_kb.reveal_until = 0;
        s_dirty = true;
    }
    if (k->kind == KBK_SHIFT) { s_kb.shift = !s_kb.shift; s_dirty = true; return; }
    if (k->kind == KBK_PAGE) { s_kb.page = (uint8_t)((s_kb.page + 1) % 3); s_kb.cell = 0; s_dirty = true; return; }
    if (k->kind == KBK_SYM) { s_kb.page = (s_kb.page == 1) ? 0 : 1; s_kb.cell = 0; s_dirty = true; return; }
    if (k->kind == KBK_DONE) { kb_finish(); return; }
    if (k->kind == KBK_CANCEL) { kb_cancel(); return; }
    if (k->kind == KBK_REVEAL) {
        if (s_kb.has_reveal) {
            s_kb.revealed = !s_kb.revealed;
            s_kb.reveal_until = s_kb.revealed ? now_ms() + 10000 : 0;
            s_dirty = true;
        }
        return;
    }
    if (k->kind == KBK_DEL) {
        if (s_kb.len > 0) { s_kb.buf[--s_kb.len] = 0; s_dirty = true; }
        return;
    }
    if (k->kind == KBK_CHAR || k->kind == KBK_SPACE) {
        char c = (k->kind == KBK_SPACE) ? ' ' : k->ch;
        if (s_kb.len >= s_kb.cap) { set_toast("已达最大长度"); return; }
        s_kb.buf[s_kb.len++] = c;
        s_kb.buf[s_kb.len] = 0;
        s_dirty = true;
    }
}

/* ------------------------------ 设置、创建、改密动作 ------------------------------ */
static void pw_clear_all(void)
{
    memset(s_pw_cur, 0, sizeof(s_pw_cur));
    memset(s_pw_new, 0, sizeof(s_pw_new));
    memset(s_pw_conf, 0, sizeof(s_pw_conf));
}

static void pw_after_input(void)
{
    if (s_pw_step == 0) {
        vault_err_t err = app_verify_password(s_pw_cur);
        if (err != VAULT_OK) {
            memset(s_pw_cur, 0, sizeof(s_pw_cur));
            modal_error_title("验证失败", "当前主密码验证失败", err);
            return;
        }
        s_pw_step = 1;
        set_toast("已验证，请输入新主密码");
    } else if (s_pw_step == 1) {
        if (!main_password_valid(s_pw_new)) {
            memset(s_pw_new, 0, sizeof(s_pw_new));
            modal_message("新主密码不符合要求", "新主密码需为 12–64 位可打印 ASCII 字符。");
            return;
        }
        s_pw_step = 2;
    } else if (s_pw_step == 2) {
        if (strcmp(s_pw_new, s_pw_conf) != 0) {
            memset(s_pw_conf, 0, sizeof(s_pw_conf));
            modal_message("两次输入不一致", "请重新输入确认主密码。");
            return;
        }
        s_pw_step = 3;
        s_pw_confirm_sel = false;
        s_dirty = true;
    }
}

static void setup_after_input(void)
{
    if (s_setup_step == 0) {
        if (!main_password_valid(s_setup_pw)) {
            memset(s_setup_pw, 0, sizeof(s_setup_pw));
            modal_message("主密码不符合要求", "主密码需为 12–64 位可打印 ASCII 字符。");
            return;
        }
        s_setup_step = 1;
        s_dirty = true;
        return;
    }
    if (strcmp(s_setup_pw, s_setup_conf) != 0) {
        memset(s_setup_conf, 0, sizeof(s_setup_conf));
        modal_message("两次输入不一致", "请重新输入确认主密码。");
        return;
    }
    vault_err_t err = app_create_vault(s_setup_pw);
    if (err != VAULT_OK) {
        char body[160];
        if (err == VAULT_ERR_FULL) snprintf(body, sizeof(body), "存储空间不足，未创建。");
        else snprintf(body, sizeof(body), "创建失败：%s。未改变现有数据。", err_text(err));
        modal_message("创建失败", body);
        return;
    }
    memset(s_setup_pw, 0, sizeof(s_setup_pw));
    memset(s_setup_conf, 0, sizeof(s_setup_conf));
    s_setup_step = 0;
    refresh_info();
    /* 规范：创建成功后强制回锁定页，必须用刚设置的主密码解锁一次。 */
    if (s_info.unlocked) app_lock();
    refresh_info();
    s_was_unlocked = false;
    s_scr = S_LOCK;
    set_toast("保险库已创建，请用新主密码解锁");
}

/* ------------------------------ 模态框绘制 ------------------------------ */
static void build_modal(lv_obj_t *scr)
{
    int W = 320, H = 172;
    int px = IS_BIG ? 24 : 4, py = IS_BIG ? 18 : 8;
    int pw = IS_BIG ? 272 : 152, ph = IS_BIG ? 136 : 64;
    lv_obj_t *back = box(scr, 0, 0, W, H, C_BG, 0, 0, 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_80, 0);
    lv_obj_t *panel = box(scr, px, py, pw, ph, C_SURF, IS_BIG ? 10 : 5, C_BORDER, 1);
    int pad = IS_BIG ? 12 : 8;
    label_w(panel, s_modal.title, F_H, C_TEXT, pad, IS_BIG ? 7 : 4, pw - 2 * pad,
            LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
    label_w(panel, s_modal.body, IS_BIG ? F_BODY : F_SMALL, C_TEXT, pad, IS_BIG ? 30 : 20,
            pw - 2 * pad, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_WRAP);
    int bh = IS_BIG ? 22 : 11;
    int by = py + ph - bh - (IS_BIG ? 8 : 4);
    if (s_modal.has_danger) {
        int bw = (pw - 2 * pad - 6) / 2;
        for (int i = 0; i < 2; ++i) {
            bool s = (s_modal.sel == i);
            uint32_t bg = s ? (i == 0 ? C_ACCENT : C_WARN) : C_SURF2;
            uint32_t fg = s ? (i == 0 ? C_ON_ACC : C_TEXT) : C_MUTED;
            uint32_t bd = s ? bg : C_BORDER;
            lv_obj_t *b = pill(panel, pad + i * (bw + 6), by, bw, bh, bg, bd, 1,
                               i == 0 ? s_modal.safe_label : s_modal.danger_label, IS_BIG ? F_BODY : F_SMALL, fg);
            (void)b;
        }
    } else {
        int bw = pw - 2 * pad;
        pill(panel, pad, by, bw, bh, C_ACCENT, C_ACCENT, 1, s_modal.safe_label, IS_BIG ? F_BODY : F_SMALL, C_ON_ACC);
    }
}

/* ------------------------------ 锁定、建库、错误页 ------------------------------ */
static void build_lock(lv_obj_t *scr)
{
    page_header(scr, "密码管理器", "已锁定", 2);
    char hint[64];
    if (s_info.unlock_wait_s > 0) snprintf(hint, sizeof(hint), "请等待 %u 秒后再试", (unsigned)s_info.unlock_wait_s);
    else snprintf(hint, sizeof(hint), "%s", IS_BIG ? "忘记主密码无法恢复，请妥善保管" : "忘记主密码无法解锁");
    if (IS_BIG) {
        lv_obj_t *ic = box(scr, 139, 42, 42, 42, C_SURF, 21, C_ACCENT, 1);
        center_label(ic, "密", F_BIG, C_ACCENT, 0, LV_LABEL_LONG_CLIP);
        label_w(scr, "输入主密码", F_BIG, C_TEXT, 10, 92, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "••••••••", F_BODY, C_DIM, 10, 121, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, hint, F_SMALL, s_info.unlock_wait_s > 0 ? C_WARN : C_MUTED, 10, 138, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 输入主密码   长按 无操作");
    } else {
        lv_obj_t *ic = box(scr, 65, 18, 30, 30, C_SURF, 15, C_ACCENT, 1);
        center_label(ic, "密", F_H, C_ACCENT, 0, LV_LABEL_LONG_CLIP);
        label_w(scr, "输入主密码", F_H, C_TEXT, 4, 48, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, hint, F_SMALL, s_info.unlock_wait_s > 0 ? C_WARN : C_MUTED, 4, 62, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 输入主密码");
    }
}

static void build_setup(lv_obj_t *scr)
{
    page_header(scr, "创建保险库", "新建", 2);
    const char *title = s_setup_step == 0 ? "设置主密码" : "再次输入主密码";
    const char *field = s_setup_step == 0 ? "按中键输入主密码" : "按中键再次输入";
    if (IS_BIG) {
        label_w(scr, title, F_BIG, C_TEXT, 10, 52, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        lv_obj_t *fb = box(scr, 40, 88, 240, 36, C_SURF, 8, C_ACCENT, 1);
        center_label(fb, field, F_BODY, C_MUTED, 0, LV_LABEL_LONG_CLIP);
        label_w(scr, "12–64 位可打印 ASCII，区分大小写和首尾空格", F_SMALL, C_MUTED, 10, 132, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "忘记主密码将无法解锁，请妥善记住", F_SMALL, C_WARN, 10, 143, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 输入主密码   长按 返回上一步");
    } else {
        label_w(scr, title, F_H, C_TEXT, 4, 20, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        lv_obj_t *fb = box(scr, 8, 38, 144, 14, C_SURF, 4, C_ACCENT, 1);
        center_label(fb, field, F_SMALL, C_MUTED, 0, LV_LABEL_LONG_CLIP);
        label_w(scr, "12–64 位 ASCII，忘记无法恢复", F_SMALL, C_MUTED, 4, 55, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 输入主密码   长按 返回");
    }
}

static void build_fault(lv_obj_t *scr)
{
    page_header(scr, "保险库错误", NULL, 2);
    static const char *const items[2] = { "重试初始化", "清除保险库…" };
    if (IS_BIG) {
        label_w(scr, "无法读取保险库。可重试初始化；若仍失败，只能清除本机保险库后重建。", F_BODY, C_TEXT,
                16, 46, 288, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_WRAP);
        for (int i = 0; i < 2; ++i) {
            bool s = (s_sel == i);
            int y = 108 + i * 26;
            lv_obj_t *rb = box(scr, 36, y, 248, 22, s ? C_FOCUS : C_SURF, 6, s ? C_ACCENT : C_BORDER, 1);
            label_raw(rb, items[i], F_BODY, s ? C_TEXT : C_MUTED, 10, 3);
        }
        page_footer(scr, "上下 选择   中键 执行   长按 清除保险库");
    } else {
        label_w(scr, "无法读取保险库。可重试初始化；若仍失败，只能清除本机保险库后重建。", F_SMALL, C_TEXT,
                6, 18, 148, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_WRAP);
        for (int i = 0; i < 2; ++i) {
            bool s = (s_sel == i);
            int y = 46 + i * 13;
            lv_obj_t *rb = box(scr, 8, y, 144, 11, s ? C_FOCUS : C_SURF, 3, s ? C_ACCENT : C_BORDER, 1);
            label_raw(rb, items[i], F_SMALL, s ? C_TEXT : C_MUTED, 6, 0);
        }
        page_footer(scr, "上下选择 中键执行 长按清除");
    }
}

/* ------------------------------ 首页四个标签 ------------------------------ */
static void build_home(lv_obj_t *scr)
{
    static const char *const tabs[4] = { "全部", "收藏", "搜索", "菜单" };
    static const char *const menu_items[8] = { "新建凭据", "密码生成器", "蓝牙键盘", "管理入口", "设置", "清空凭据", "清除保险库", "锁定" };
    if (s_tab == TAB_MENU) refresh_bt();
    home_ensure_visible();
    page_header(scr, "密码管理器", NULL, 1);
    for (int t = 0; t < 4; ++t) {
        int x = IS_BIG ? (10 + t * 66) : (4 + t * 38);
        int y = IS_BIG ? 38 : 16;
        int w = IS_BIG ? 62 : 36;
        int h = IS_BIG ? 22 : 10;
        bool a = (s_tab == t);
        lv_obj_t *tb = pill(scr, x, y, w, h, a ? C_ACCENT : C_SURF2, a ? C_ACCENT : C_BORDER, 1, tabs[t],
                            IS_BIG ? F_BODY : F_SMALL, a ? C_ON_ACC : C_MUTED);
        (void)tb;
    }
    int bx = IS_BIG ? 10 : 3;
    int bw = IS_BIG ? 300 : 154;
    int bh = IS_BIG ? 28 : 12;
    if (s_tab == TAB_MENU) {
        for (int r = 0; r < LIST_VISIBLE; ++r) {
            int pos = s_scroll + r;
            if (pos >= 8) break;
            int y = LIST_Y0 + r * LIST_ROW_H;
            bool s = (pos == s_sel);
            lv_obj_t *rb = box(scr, bx, y, bw, bh, s ? C_FOCUS : C_SURF, IS_BIG ? 8 : 3, s ? C_ACCENT : C_BORDER, 1);
            uint32_t fg = s ? C_TEXT : ((pos >= 5) ? C_WARN : C_MUTED);
            if (s && pos >= 6) fg = C_WARN;
            label_raw(rb, menu_items[pos], F_ROW, fg, IS_BIG ? 10 : 5, IS_BIG ? 6 : 0);
            const char *val = NULL;
            char vb[24];
            if (pos == 2) val = s_bt.connected ? "已连接" : (s_bt.has_target ? "未连接" : "未绑定");
            else if (pos == 4) { snprintf(vb, sizeof(vb), "%u 秒", (unsigned)s_info.lock_timeout_s); val = vb; }
            if (val) {
                label_w(rb, val, F_SMALL, s ? C_ACCENT : C_DIM, IS_BIG ? 200 : 104, IS_BIG ? 9 : 1,
                        IS_BIG ? 90 : 48, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
            }
        }
        page_footer(scr, FOOTER_HINT("上下选择 中键执行 左右分类", "上下 选择   中键 执行   左右 分类   长按 锁定"));
        return;
    }
    int cnt = home_list_count();
    if (cnt == 0) {
        label_w(scr, s_tab == TAB_FAV ? "暂无收藏凭据" : "暂无凭据", F_BODY, C_MUTED,
                10, IS_BIG ? 86 : 38, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        if (IS_BIG) label_w(scr, s_tab == TAB_FAV ? "可在凭据操作中收藏" : "按中键新建第一条凭据", F_SMALL, C_DIM, 10, 106, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, FOOTER_HINT("上下选择 中键打开 长按锁定", "上下 选择   中键 打开   左右 分类   长按 锁定"));
        return;
    }
    for (int r = 0; r < LIST_VISIBLE; ++r) {
        int pos = s_scroll + r;
        if (pos >= cnt) break;
        bool s = (pos == s_sel);
        char title[160], sub[80];
        bool ok = true;
        if (s_tab == TAB_SEARCH && pos < 2) {
            if (pos == 0) {
                snprintf(title, sizeof(title), "%s", s_query[0] ? s_query : "输入关键字搜索");
                snprintf(sub, sizeof(sub), "%s", "按中键输入关键字");
            } else {
                snprintf(title, sizeof(title), "清除搜索");
                snprintf(sub, sizeof(sub), "按中键清除当前关键字");
            }
        } else if (s_tab == TAB_SEARCH) {
            const char *id = s_results[pos - 2];
            if (vault_get(id, &s_rec) == VAULT_OK) {
                snprintf(title, sizeof(title), "%s", s_rec.title[0] ? s_rec.title : "（无标题）");
                snprintf(sub, sizeof(sub), "%s", s_rec.username[0] ? s_rec.username : "（无账号）");
            } else { snprintf(title, sizeof(title), "（无法读取）"); sub[0] = 0; }
        } else {
            int vp = 0;
            if (home_pos_to_vault_pos(pos, &vp) && vault_read_at((size_t)vp, &s_rec) == VAULT_OK) {
                snprintf(title, sizeof(title), "%s", s_rec.title[0] ? s_rec.title : "（无标题）");
                snprintf(sub, sizeof(sub), "%s", s_rec.username[0] ? s_rec.username : "（无账号）");
            } else { snprintf(title, sizeof(title), "（无法读取）"); sub[0] = 0; ok = false; }
        }
        (void)ok;
        int y = LIST_Y0 + r * LIST_ROW_H;
        lv_obj_t *rb = box(scr, bx, y, bw, bh, s ? C_FOCUS : C_SURF, IS_BIG ? 8 : 3, s ? C_ACCENT : C_BORDER, 1);
        int ty = IS_BIG ? 6 : 0;
        int tw = IS_BIG ? 150 : 78;
        int uw = IS_BIG ? 132 : 62;
        label_w(rb, title, F_ROW, s ? C_TEXT : C_MUTED, IS_BIG ? 10 : 5, ty, tw, LV_TEXT_ALIGN_LEFT,
                s ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
        label_w(rb, sub, F_ROW, s ? C_ACCENT : C_DIM, IS_BIG ? 164 : 86, ty, uw, LV_TEXT_ALIGN_RIGHT,
                s ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
    }
    if (s_tab == TAB_SEARCH && s_query[0] && s_result_count == 0) {
        label_w(scr, "无匹配结果", F_SMALL, C_DIM, bx, IS_BIG ? 126 : 55, bw, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
    }
    page_footer(scr, FOOTER_HINT("上下选择 中键打开 长按锁定", "上下 选择   中键 打开   左右 分类   长按 锁定"));
}

/* ------------------------------ 凭据详情 ------------------------------ */
/* 320 布局右侧卡片字段下标：0 账号、1 密码、2 网址、3 标签、4 收藏状态、5 备注。 */
static void detail_value(int idx, char *out, size_t cap)
{
    const char *v = "";
    if (idx == 0) v = s_rec.username;
    else if (idx == 1) v = s_rec.password;
    else if (idx == 2) v = s_rec.url;
    else if (idx == 3) v = s_rec.tags;
    else if (idx == 4) v = s_rec.favorite ? "已收藏" : "未收藏";
    else v = s_rec.notes;
    snprintf(out, cap, "%s", v[0] ? v : "（空）");
}

static void build_detail(lv_obj_t *scr)
{
    static const char *const labels_big[6] = { "账号", "密码", "网址", "标签", "收藏状态", "备注" };
    static const char *const labels_small[7] = { "标题", "账号", "密码", "网址", "标签", "收藏", "备注" };
    page_header(scr, "凭据详情", s_detail_mode == 0 ? "信息" : "操作", 0);
    if (s_detail_mode == 0) {
        if (IS_BIG) {
            lv_obj_t *card = box(scr, 10, 39, 96, 104, C_SURF, 8, C_BORDER, 1);
            box(card, 12, 12, 22, 3, C_ACCENT, 1, 0, 0);
            label_w(card, s_rec.title[0] ? s_rec.title : "（无标题）", F_BODY, C_TEXT, 8, 22, 80,
                    LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_SCROLL_CIRCULAR);
            label_w(card, s_rec.tags[0] ? s_rec.tags : "标签：无", F_SMALL, C_ACCENT, 8, 48, 80,
                    LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
            label_w(card, s_rec.favorite ? "已收藏" : "未收藏", F_SMALL, C_MUTED, 8, 66, 80,
                    LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
            for (int r = 0; r < 3; ++r) {
                int fi = (int)s_detail_field_scroll + r;
                if (fi >= 6) break;
                int y = 38 + r * 34;
                label_raw(scr, labels_big[fi], F_SMALL, C_ACCENT, 116, y);
                if (fi == 1) {
                    char v[160];
                    const char *pv = s_rec.password[0] ? (s_detail_reveal ? s_rec.password : "••••••••") : "（空）";
                    snprintf(v, sizeof(v), "%s", pv);
                    label_w(scr, v, F_BODY, s_detail_reveal ? C_WARN : C_TEXT, 116, y + 13, 130,
                            LV_TEXT_ALIGN_LEFT, s_detail_reveal ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
                    if (s_rec.password[0]) {
                        pill(scr, 252, y + 10, 54, 20, C_SURF2, C_ACCENT, 1, s_detail_reveal ? "隐藏" : "显示", F_SMALL, C_ACCENT);
                    }
                } else {
                    char v[300];
                    detail_value(fi, v, sizeof(v));
                    if (fi == 2) {
                        label_w(scr, v, F_BODY, C_TEXT, 116, y + 13, 190, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_SCROLL_CIRCULAR);
                    } else {
                        label_w(scr, v, F_BODY, C_TEXT, 116, y + 13, 190, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
                    }
                }
            }
            page_footer(scr, "上下滚动 中键显隐 左右切换 长按返回");
        } else {
            for (int r = 0; r < 4; ++r) {
                int fi = (int)s_detail_field_scroll + r;
                if (fi >= 7) break;
                int y = 18 + r * 12;
                label_raw(scr, labels_small[fi], F_SMALL, C_ACCENT, 4, y);
                if (fi == 2) {
                    const char *pv = s_rec.password[0] ? (s_detail_reveal ? s_rec.password : "••••••••") : "（空）";
                    label_w(scr, pv, F_SMALL, s_detail_reveal ? C_WARN : C_TEXT, 32, y, 122,
                            LV_TEXT_ALIGN_LEFT, s_detail_reveal ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
                } else {
                    char v[300];
                    const char *src = "";
                    if (fi == 0) src = s_rec.title;
                    else if (fi == 1) src = s_rec.username;
                    else if (fi == 3) src = s_rec.url;
                    else if (fi == 4) src = s_rec.tags;
                    else if (fi == 5) src = s_rec.favorite ? "已收藏" : "未收藏";
                    else src = s_rec.notes;
                    snprintf(v, sizeof(v), "%s", src[0] ? src : "（空）");
                    label_w(scr, v, F_SMALL, C_TEXT, 32, y, 122, LV_TEXT_ALIGN_LEFT,
                            fi == 0 ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
                }
            }
            page_footer(scr, "上下滚动 中键显隐 左右切换 长按返回");
        }
        return;
    }
    /* 操作页 */
    if (IS_BIG) {
        label_w(scr, s_rec.title[0] ? s_rec.title : "（无标题）", F_BODY, C_TEXT, 12, 37, 296,
                LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_SCROLL_CIRCULAR);
        for (int r = 0; r < 5; ++r) {
            int ai = (int)s_detail_action_sel <= 2 ? 0 : ((int)s_detail_action_sel - 2);
            (void)ai;
            int pos = s_detail_field_scroll + r;
            if (pos >= 7) break;
            const char *lb = NULL;
            bool disabled = false;
            switch (pos) {
            case 0: lb = "发送密码"; disabled = s_rec.password[0] == 0; break;
            case 1: lb = "发送账号"; disabled = s_rec.username[0] == 0; break;
            case 2: lb = "发送账号+Tab+密码+Enter"; disabled = s_rec.username[0] == 0 || s_rec.password[0] == 0; break;
            case 3: lb = s_detail_reveal ? "隐藏密码" : "显示密码"; disabled = s_rec.password[0] == 0; break;
            case 4: lb = "编辑"; break;
            case 5: lb = s_rec.favorite ? "取消收藏" : "收藏"; break;
            default: lb = "删除凭据"; break;
            }
            int y = 57 + r * 19;
            bool s = (pos == s_detail_action_sel);
            lv_obj_t *rb = box(scr, 10, y, 300, 17, s ? C_FOCUS : C_SURF, 6, s ? C_ACCENT : C_BORDER, 1);
            uint32_t fg = disabled ? C_DIM : (s ? C_TEXT : C_MUTED);
            if (s && pos == 6) fg = C_WARN;
            label_raw(rb, lb, F_BODY, fg, 10, 0);
        }
        page_footer(scr, "上下选择 中键执行 左右切换 长按返回");
    } else {
        label_w(scr, s_rec.title[0] ? s_rec.title : "（无标题）", F_SMALL, C_TEXT, 4, 16, 152,
                LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_SCROLL_CIRCULAR);
        for (int r = 0; r < 3; ++r) {
            int pos = s_detail_field_scroll + r;
            if (pos >= 7) break;
            const char *lb = NULL;
            bool disabled = false;
            switch (pos) {
            case 0: lb = "发送密码"; disabled = s_rec.password[0] == 0; break;
            case 1: lb = "发送账号"; disabled = s_rec.username[0] == 0; break;
            case 2: lb = "账号+Tab+密码+Enter"; disabled = s_rec.username[0] == 0 || s_rec.password[0] == 0; break;
            case 3: lb = s_detail_reveal ? "隐藏密码" : "显示密码"; disabled = s_rec.password[0] == 0; break;
            case 4: lb = "编辑"; break;
            case 5: lb = s_rec.favorite ? "取消收藏" : "收藏"; break;
            default: lb = "删除凭据"; break;
            }
            int y = 29 + r * 12;
            bool s = (pos == s_detail_action_sel);
            lv_obj_t *rb = box(scr, 3, y, 154, 11, s ? C_FOCUS : C_SURF, 3, s ? C_ACCENT : C_BORDER, 1);
            uint32_t fg = disabled ? C_DIM : (s ? C_TEXT : C_MUTED);
            if (s && pos == 6) fg = C_WARN;
            label_raw(rb, lb, F_ROW, fg, 6, 0);
        }
        page_footer(scr, "上下选择 中键执行 长按返回");
    }
}

/* ------------------------------ 新建/编辑表单 ------------------------------ */
static void build_form(lv_obj_t *scr)
{
    static const char *const labels[9] = { "标题", "账号", "密码", "生成密码…", "保存", "取消", "网址", "分类标签", "备注" };
    page_header(scr, s_form.is_edit ? "编辑凭据" : "新建凭据", "表单", 0);
    for (int r = 0; r < ROW_VISIBLE; ++r) {
        int pos = (int)s_form.scroll + r;
        if (pos >= 9) break;
        int y = ROW_Y0 + r * (IS_BIG ? 19 : 12);
        bool s = (pos == s_form.sel);
        lv_obj_t *rb = box(scr, IS_BIG ? 10 : 3, y, IS_BIG ? 300 : 154, IS_BIG ? 18 : 11,
                           s ? C_FOCUS : C_SURF, IS_BIG ? 6 : 3, s ? C_ACCENT : C_BORDER, 1);
        char text[400];
        const char *val = NULL;
        if (pos == 0) val = s_form.title[0] ? s_form.title : "（必填）";
        else if (pos == 1) val = s_form.username[0] ? s_form.username : "（空）";
        else if (pos == 2) val = s_form.password[0] ? (IS_BIG ? "••••••••" : "********") : "（空）";
        else if (pos == 6) val = (s_form.is_edit && s_rec.url[0]) ? s_rec.url : "（无）";
        else if (pos == 7) val = (s_form.is_edit && s_rec.tags[0]) ? s_rec.tags : "（无）";
        else if (pos == 8) val = (s_form.is_edit && s_rec.notes[0]) ? s_rec.notes : "（无）";
        if (pos <= 2 || pos >= 6) snprintf(text, sizeof(text), "%s：%s", labels[pos], val);
        else snprintf(text, sizeof(text), "%s", labels[pos]);
        uint32_t fg = (pos == 5) ? (s ? C_WARN : C_MUTED) : (s ? C_TEXT : C_MUTED);
        if ((pos == 6 || pos == 7 || pos == 8) && !s) fg = C_DIM;
        label_w(rb, text, F_ROW, fg, IS_BIG ? 10 : 5, IS_BIG ? 1 : 0, IS_BIG ? 280 : 144,
                LV_TEXT_ALIGN_LEFT, s ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
    }
    const char *hint = "上下选择 中键执行 长按返回";
    if (s_form.sel == 6 || s_form.sel == 7 || s_form.sel == 8) hint = "只读：请在 PC / 网页编辑";
    else if (s_form.sel == 0 && s_form.title_locked) hint = "非 ASCII 字段仅 PC / 网页可编辑";
    else if (s_form.sel == 1 && s_form.username_locked) hint = "非 ASCII 字段仅 PC / 网页可编辑";
    page_footer(scr, hint);
}

/* ------------------------------ 密码生成器 ------------------------------ */
static void build_generator(lv_obj_t *scr)
{
    int cnt = (s_gen.origin == GEN_FROM_FORM) ? 9 : 10;
    if (s_gen.sel >= cnt) s_gen.sel = 0;
    page_header(scr, "密码生成器", NULL, 0);
    for (int r = 0; r < ROW_VISIBLE; ++r) {
        int pos = (int)s_gen.scroll + r;
        if (pos >= cnt) break;
        int y = ROW_Y0 + r * (IS_BIG ? 19 : 12);
        bool s = (pos == s_gen.sel);
        lv_obj_t *rb = box(scr, IS_BIG ? 10 : 3, y, IS_BIG ? 300 : 154, IS_BIG ? 18 : 11,
                           s ? C_FOCUS : C_SURF, IS_BIG ? 6 : 3, s ? C_ACCENT : C_BORDER, 1);
        const char *lb = "";
        char v[100];
        v[0] = 0;
        bool scrollv = false;
        switch (pos) {
        case 0: lb = "长度"; snprintf(v, sizeof(v), "%u", (unsigned)s_gen.len); break;
        case 1: lb = "大写字母"; snprintf(v, sizeof(v), "%s", s_gen.upper ? "开" : "关"); break;
        case 2: lb = "小写字母"; snprintf(v, sizeof(v), "%s", s_gen.lower ? "开" : "关"); break;
        case 3: lb = "数字"; snprintf(v, sizeof(v), "%s", s_gen.digits ? "开" : "关"); break;
        case 4: lb = "符号"; snprintf(v, sizeof(v), "%s", s_gen.symbols ? "开" : "关"); break;
        case 5: lb = "结果";
            if (s_gen.reveal) { snprintf(v, sizeof(v), "%s", s_gen.result); scrollv = true; }
            else snprintf(v, sizeof(v), "••••••••");
            break;
        case 6: lb = "重新生成"; break;
        default:
            if (s_gen.origin == GEN_FROM_FORM) {
                lb = (pos == 7) ? "使用此密码" : "返回";
            } else {
                lb = (pos == 7) ? "发送密码…" : (pos == 8 ? "保存为新凭据" : "返回");
            }
            break;
        }
        uint32_t fg = s ? C_TEXT : C_MUTED;
        if (pos == 5 && s_gen.reveal) fg = C_WARN;
        label_raw(rb, lb, F_ROW, fg, IS_BIG ? 12 : 5, IS_BIG ? 1 : 0);
        if (v[0]) {
            label_w(rb, v, IS_BIG ? F_SMALL : F_SMALL, (pos == 5 && s_gen.reveal) ? C_WARN : C_ACCENT,
                    IS_BIG ? 180 : 86, IS_BIG ? 3 : 0, IS_BIG ? 110 : 64, LV_TEXT_ALIGN_RIGHT,
                    (scrollv && s) ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
        }
    }
    page_footer(scr, "上下选择 中键执行 左右调值 长按返回");
}

/* ------------------------------ 键盘绘制 ------------------------------ */
static void build_keyboard(lv_obj_t *scr)
{
    char page[12];
    snprintf(page, sizeof(page), "%u/3", (unsigned)(s_kb.page + 1));
    page_header(scr, s_kb.title, page, 0);
    int px = IS_BIG ? 10 : 3;
    int py = IS_BIG ? 36 : 16;
    int pw = IS_BIG ? 300 : 154;
    int ph = IS_BIG ? 22 : 10;
    lv_obj_t *pb = box(scr, px, py, pw, ph, C_SURF, IS_BIG ? 6 : 3, C_BORDER, 1);
    char disp[VAULT_NOTES_MAX + 2];
    if (s_kb.buf[0] == 0) {
        snprintf(disp, sizeof(disp), "按选择键输入");
    } else if (s_kb.secret && !s_kb.revealed) {
        /* 密码输入时固定显示 8 个星号，不随已输入长度变化。 */
        snprintf(disp, sizeof(disp), "********");
    } else {
        snprintf(disp, sizeof(disp), "%s", s_kb.buf);
    }
    lv_obj_t *pl = label_w(pb, disp, IS_BIG ? F_BODY : F_SMALL,
                           (s_kb.buf[0] == 0) ? C_DIM : ((s_kb.secret && s_kb.revealed) ? C_WARN : C_TEXT),
                           IS_BIG ? 6 : 3, IS_BIG ? 2 : 0, pw - (IS_BIG ? 12 : 6), LV_TEXT_ALIGN_LEFT,
                           s_kb.buf[0] ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
    (void)pl;
    for (uint8_t row = 0; row < 5; ++row) {
        kb_key_t store[12];
        int n = kb_row_items(store, row);
        if (row == s_kb.row && s_kb.cell >= n) s_kb.cell = (uint8_t)(n > 0 ? n - 1 : 0);
        int x = KB_X0;
        int y = KB_Y0 + (int)row * KB_ROW_H;
        for (int i = 0; i < n; ++i) {
            int w = store[i].span * KB_CELL_W - 1;
            bool sel = (row == s_kb.row) && (i == s_kb.cell);
            bool fn = (store[i].span > 1) || (store[i].kind != KBK_CHAR);
            uint32_t bg = sel ? C_ACCENT : (fn ? C_SURF2 : C_SURF);
            uint32_t bd = sel ? C_ACCENT : C_BORDER;
            lv_obj_t *kb = box(scr, x, y, w, KB_KEY_H, bg, IS_BIG ? 5 : 2, bd, 1);
            uint32_t fg = sel ? C_ON_ACC : (fn ? C_MUTED : C_TEXT);
            center_label(kb, store[i].label, F_ROW, fg, w - 2, LV_LABEL_LONG_DOT);
            x += store[i].span * KB_CELL_W;
        }
    }
    if (IS_BIG) page_footer(scr, "方向键选择 中键输入 长按返回上一步");
}

/* ------------------------------ 蓝牙键盘页面 ------------------------------ */
static void build_bt_menu(lv_obj_t *scr)
{
    static const char *const items[3] = { "配对新设备", "已绑定设备", "返回" };
    refresh_bt();
    page_header(scr, "蓝牙键盘", NULL, 0);
    char status[140];
    if (!s_bt.ready) snprintf(status, sizeof(status), "蓝牙键盘不可用");
    else if (s_bt.suspended) snprintf(status, sizeof(status), "蓝牙已暂停（管理入口占用）");
    else if (!s_bt.has_target) snprintf(status, sizeof(status), "尚未选择蓝牙键盘目标");
    else snprintf(status, sizeof(status), "当前目标：%s · %s", s_bt.target_name[0] ? s_bt.target_name : "未命名设备",
                  s_bt.connected ? "已连接" : "未连接");
    if (IS_BIG) {
        label_w(scr, status, F_SMALL, C_MUTED, 12, 38, 296, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
        for (int i = 0; i < 3; ++i) {
            int y = 62 + i * 26;
            bool s = (s_bt_menu_sel == i);
            lv_obj_t *rb = box(scr, 10, y, 300, 22, s ? C_FOCUS : C_SURF, 7, s ? C_ACCENT : C_BORDER, 1);
            label_raw(rb, items[i], F_BODY, s ? C_TEXT : C_MUTED, 12, 2);
        }
        page_footer(scr, "上下选择 中键执行 长按返回");
    } else {
        label_w(scr, status, F_SMALL, C_MUTED, 4, 16, 152, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
        for (int i = 0; i < 3; ++i) {
            int y = 29 + i * 13;
            bool s = (s_bt_menu_sel == i);
            lv_obj_t *rb = box(scr, 3, y, 154, 11, s ? C_FOCUS : C_SURF, 3, s ? C_ACCENT : C_BORDER, 1);
            label_raw(rb, items[i], F_ROW, s ? C_TEXT : C_MUTED, 6, 0);
        }
        page_footer(scr, "上下选择 中键执行 长按返回");
    }
}

static void build_bt_targets(lv_obj_t *scr)
{
    s_target_count = ble_hid_list_targets(s_targets, BLE_TARGETS_MAX);
    if (s_target_count == 0) {
        page_header(scr, "蓝牙键盘", "已绑定", 0);
        label_w(scr, "尚未绑定蓝牙键盘", F_BODY, C_MUTED, 10, IS_BIG ? 76 : 34, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "按中键开始配对新设备", F_SMALL, C_DIM, 10, IS_BIG ? 98 : 48, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 配对新设备 长按返回");
        return;
    }
    if (s_tgt_sel >= s_target_count) s_tgt_sel = (uint8_t)(s_target_count - 1);
    if (s_tgt_sel < s_scroll) s_scroll = s_tgt_sel;
    if ((int)s_tgt_sel >= (int)s_scroll + LIST_VISIBLE) s_scroll = (uint16_t)(s_tgt_sel - LIST_VISIBLE + 1);
    page_header(scr, "蓝牙键盘", "已绑定", 0);
    for (int r = 0; r < LIST_VISIBLE; ++r) {
        int pos = (int)s_scroll + r;
        if (pos >= (int)s_target_count) break;
        ble_target_info_t *t = &s_targets[pos];
        bool s = (pos == s_tgt_sel);
        int y = IS_BIG ? 54 : 16;
        y += r * (IS_BIG ? 31 : 13);
        lv_obj_t *rb = box(scr, IS_BIG ? 10 : 3, y, IS_BIG ? 300 : 154, IS_BIG ? 28 : 12,
                           s ? C_FOCUS : C_SURF, IS_BIG ? 7 : 3, s ? C_ACCENT : C_BORDER, 1);
        const char *nm = t->name[0] ? t->name : "未命名设备";
        const char *st = t->connected ? "已连接" : (t->current ? "当前" : "");
        if (IS_BIG) {
            label_w(rb, nm, F_BODY, s ? C_TEXT : C_MUTED, 10, 3, 175, LV_TEXT_ALIGN_LEFT,
                    s ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
            label_w(rb, st, F_SMALL, C_ACCENT, 196, 4, 94, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
            label_raw(rb, addr_text(t->addr, true), F_SMALL, C_DIM, 10, 19);
        } else {
            label_w(rb, nm, F_ROW, s ? C_TEXT : C_MUTED, 6, 0, 92, LV_TEXT_ALIGN_LEFT,
                    s ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
            label_w(rb, st, F_SMALL, C_ACCENT, 100, 0, 50, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
        }
    }
    page_footer(scr, "上下选择 中键操作 长按返回");
}

static void build_bt_target_act(lv_obj_t *scr)
{
    static const char *const items[3] = { "设为当前并连接", "重新连接", "删除绑定" };
    s_target_count = ble_hid_list_targets(s_targets, BLE_TARGETS_MAX);
    if (s_tgt_sel >= s_target_count) s_tgt_sel = 0;
    page_header(scr, "设备操作", NULL, 0);
    const ble_target_info_t *t = (s_target_count > 0) ? &s_targets[s_tgt_sel] : NULL;
    char nm[64];
    snprintf(nm, sizeof(nm), "%s", (t && t->name[0]) ? t->name : "未命名设备");
    if (IS_BIG) {
        label_w(scr, nm, F_H, C_TEXT, 12, 40, 296, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_SCROLL_CIRCULAR);
        if (t) label_raw(scr, addr_text(t->addr, true), F_SMALL, C_DIM, 12, 60);
        for (int i = 0; i < 3; ++i) {
            int y = 82 + i * 24;
            bool s = (s_sel == i);
            lv_obj_t *rb = box(scr, 10, y, 300, 20, s ? C_FOCUS : C_SURF, 6, s ? C_ACCENT : C_BORDER, 1);
            uint32_t fg = (i == 3 || i == 2) && s ? C_WARN : (s ? C_TEXT : C_MUTED);
            label_raw(rb, items[i], F_BODY, fg, 12, 2);
        }
        page_footer(scr, "上下选择 中键执行 长按返回");
    } else {
        label_w(scr, nm, F_ROW, C_TEXT, 4, 16, 152, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_SCROLL_CIRCULAR);
        for (int i = 0; i < 3; ++i) {
            int y = 29 + i * 12;
            bool s = (s_sel == i);
            lv_obj_t *rb = box(scr, 3, y, 154, 11, s ? C_FOCUS : C_SURF, 3, s ? C_ACCENT : C_BORDER, 1);
            uint32_t fg = (i == 2) && s ? C_WARN : (s ? C_TEXT : C_MUTED);
            label_raw(rb, items[i], F_ROW, fg, 6, 0);
        }
        page_footer(scr, "上下选择 中键执行 长按返回");
    }
}

static void build_bt_pair(lv_obj_t *scr)
{
    refresh_bt();
    page_header(scr, "配对新设备", "配对", 0);
    const char *code = s_bt.pairing_code[0] ? s_bt.pairing_code : "------";
    char rem[48];
    snprintf(rem, sizeof(rem), "剩余 %u 秒", (unsigned)s_bt.pair_remaining_s);
    if (IS_BIG) {
        label_w(scr, code, F_BIG, C_ACCENT, 10, 46, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "在目标系统中输入此配对码", F_BODY, C_TEXT, 10, 86, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, rem, F_BODY, C_ACCENT, 10, 112, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "等待目标设备…", F_SMALL, C_MUTED, 10, 134, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 取消配对");
    } else {
        label_w(scr, code, F_BIG, C_ACCENT, 4, 18, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "在目标系统输入此配对码", F_SMALL, C_TEXT, 4, 36, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, rem, F_SMALL, C_ACCENT, 4, 50, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 取消配对");
    }
}

/* ------------------------------ 发送流程页面 ------------------------------ */
static const char *send_action_text(ble_send_action_t a)
{
    if (a == BLE_ACTION_PASSWORD) return "发送密码";
    if (a == BLE_ACTION_USERNAME) return "发送账号";
    return "发送账号 + Tab + 密码 + Enter";
}

static void build_send_connect(lv_obj_t *scr)
{
    page_header(scr, "正在连接", "发送", 0);
    if (IS_BIG) {
        label_w(scr, "正在连接蓝牙键盘…", F_BIG, C_TEXT, 10, 56, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        char t[80];
        snprintf(t, sizeof(t), "目标：%s", s_send_target);
        label_w(scr, t, F_BODY, C_MUTED, 10, 96, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "连接成功后会再次确认，尚未发送", F_SMALL, C_DIM, 10, 122, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "请稍候   长按 返回");
    } else {
        label_w(scr, "正在连接蓝牙键盘…", F_H, C_TEXT, 4, 26, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        char t[80];
        snprintf(t, sizeof(t), "目标：%s", s_send_target);
        label_w(scr, t, F_SMALL, C_MUTED, 4, 46, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "请稍候   长按 返回");
    }
}

static void build_send_confirm(lv_obj_t *scr)
{
    page_header(scr, "确认发送", "发送", 0);
    char t[80];
    snprintf(t, sizeof(t), "目标：%s", s_send_target);
    if (IS_BIG) {
        label_w(scr, send_action_text(s_send_action), F_H, C_TEXT, 10, 44, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, t, F_BODY, C_MUTED, 10, 74, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "请先把光标放到要输入的位置", F_BODY, C_WARN, 10, 100, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "不会自动重发，发送中可长按取消", F_SMALL, C_MUTED, 10, 122, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        for (int i = 0; i < 2; ++i) {
            bool s = (s_send_confirm_sel == i);
            uint32_t bg = s ? (i == 0 ? C_ACCENT : C_WARN) : C_SURF2;
            uint32_t fg = s ? (i == 0 ? C_ON_ACC : C_TEXT) : C_MUTED;
            pill(scr, i == 0 ? 32 : 168, 138, 120, 22, bg, s ? bg : C_BORDER, 1,
                 i == 0 ? "取消" : "发送", F_BODY, fg);
        }
        page_footer(scr, "左右选择 中键执行 长按 取消");
    } else {
        label_w(scr, send_action_text(s_send_action), F_H, C_TEXT, 4, 17, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, t, F_SMALL, C_MUTED, 4, 31, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, "请把光标放到输入位置", F_SMALL, C_WARN, 4, 43, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        for (int i = 0; i < 2; ++i) {
            bool s = (s_send_confirm_sel == i);
            uint32_t bg = s ? (i == 0 ? C_ACCENT : C_WARN) : C_SURF2;
            uint32_t fg = s ? (i == 0 ? C_ON_ACC : C_TEXT) : C_MUTED;
            pill(scr, i == 0 ? 8 : 84, 55, 68, 11, bg, s ? bg : C_BORDER, 1,
                 i == 0 ? "取消" : "发送", F_SMALL, fg);
        }
        page_footer(scr, "左右选择 中键执行 长按取消");
    }
}

static void build_send_progress(lv_obj_t *scr)
{
    refresh_bt();
    page_header(scr, "正在发送", "发送", 0);
    char t[90], prog[48];
    snprintf(t, sizeof(t), "正在向「%s」发送", s_send_target);
    if (s_bt.send_total > 0) snprintf(prog, sizeof(prog), "进度 %u/%u", (unsigned)s_bt.send_step, (unsigned)s_bt.send_total);
    else snprintf(prog, sizeof(prog), "请稍候");
    if (IS_BIG) {
        label_w(scr, t, F_BODY, C_MUTED, 10, 44, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        lv_obj_t *bar = box(scr, 30, 74, 260, 16, C_SURF2, 8, C_BORDER, 1);
        uint32_t fw = 0;
        if (s_bt.send_total > 0) fw = (uint32_t)((uint64_t)s_bt.send_step * 256 / s_bt.send_total);
        if (fw > 0) {
            lv_obj_t *fill = box(bar, 0, 0, (int)fw, 16, C_ACCENT, 8, 0, 0);
            (void)fill;
        }
        label_w(scr, prog, F_BODY, C_ACCENT, 10, 104, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, s_send_cancel_req ? "正在取消…" : "长按中键 取消发送", F_SMALL, C_MUTED, 10, 130, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "发送中请勿移动目标光标");
    } else {
        label_w(scr, t, F_SMALL, C_MUTED, 4, 17, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        lv_obj_t *bar = box(scr, 12, 32, 136, 9, C_SURF2, 4, C_BORDER, 1);
        uint32_t fw = 0;
        if (s_bt.send_total > 0) fw = (uint32_t)((uint64_t)s_bt.send_step * 134 / s_bt.send_total);
        if (fw > 0) {
            lv_obj_t *fill = box(bar, 0, 0, (int)fw, 9, C_ACCENT, 4, 0, 0);
            (void)fill;
        }
        label_w(scr, prog, F_SMALL, C_ACCENT, 4, 46, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        label_w(scr, s_send_cancel_req ? "正在取消…" : "长按中键 取消发送", F_SMALL, C_MUTED, 4, 57, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
    }
}

/* ------------------------------ 管理入口页面 ------------------------------ */
static void build_mgmt_entry(lv_obj_t *scr)
{
    static const char *const items[3] = { "PC 管理（USB 串口）", "Wi-Fi 管理（无线热点）", "返回" };
    page_header(scr, "管理入口", NULL, 0);
    if (IS_BIG) {
        label_w(scr, "进入将暂停蓝牙 HID 连接", F_SMALL, C_WARN, 12, 36, 296, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
        for (int i = 0; i < 3; ++i) {
            int y = 58 + i * 26;
            bool s = (s_mgmt_sel == i);
            lv_obj_t *rb = box(scr, 10, y, 300, 22, s ? C_FOCUS : C_SURF, 7, s ? C_ACCENT : C_BORDER, 1);
            label_raw(rb, items[i], F_BODY, s ? C_TEXT : C_MUTED, 12, 2);
        }
        page_footer(scr, "上下选择 中键执行 长按返回");
    } else {
        label_w(scr, "进入将暂停蓝牙连接", F_SMALL, C_WARN, 4, 17, 152, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
        for (int i = 0; i < 3; ++i) {
            int y = 30 + i * 12;
            bool s = (s_mgmt_sel == i);
            lv_obj_t *rb = box(scr, 3, y, 154, 11, s ? C_FOCUS : C_SURF, 3, s ? C_ACCENT : C_BORDER, 1);
            label_w(rb, items[i], F_ROW, s ? C_TEXT : C_MUTED, 6, 0, 144, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
        }
        page_footer(scr, "上下选择 中键执行 长按返回");
    }
}

static void build_mgmt_main(lv_obj_t *scr)
{
    refresh_info();
    if (s_info.mgmt_mode == APP_MGMT_SERIAL) {
        page_header(scr, "PC 管理已开启", "已开启", 0);
        if (IS_BIG) {
            label_w(scr, "请在 PC 工具管理", F_BIG, C_TEXT, 10, 58, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "连接串口后即可读取和管理凭据", F_BODY, C_MUTED, 10, 98, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "管理期间蓝牙配对与发送暂停", F_SMALL, C_WARN, 10, 124, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            page_footer(scr, "中键 关闭（需确认）   长按 锁定");
        } else {
            label_w(scr, "请在 PC 工具管理", F_H, C_TEXT, 4, 22, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "中键 关闭（需确认）", F_SMALL, C_MUTED, 4, 42, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "长按 锁定并结束管理", F_SMALL, C_MUTED, 4, 54, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            page_footer(scr, "长按 锁定并结束管理");
        }
        return;
    }
    /* WEB */
    char right[16];
    snprintf(right, sizeof(right), "%u/2", (unsigned)(s_mgmt_wifi_page + 1));
    page_header(scr, "Wi-Fi 管理", right, 0);
    if (s_mgmt_wifi_page == 0) {
        char rem[32];
        snprintf(rem, sizeof(rem), "%u 秒", (unsigned)s_info.idle_remaining_s);
        const char *labels[4] = { "SSID", "口令", "地址", "剩余" };
        const char *vals[4] = { s_info.ap_ssid[0] ? s_info.ap_ssid : "（无）",
                                s_info.ap_wpa[0] ? s_info.ap_wpa : "（无）",
                                s_info.ap_ip[0] ? s_info.ap_ip : "（无）", rem };
        for (int i = 0; i < 4; ++i) {
            if (IS_BIG) {
                int y = 38 + i * 28;
                label_raw(scr, labels[i], F_SMALL, C_ACCENT, 12, y);
                label_w(scr, vals[i], F_BODY, C_TEXT, 78, y + 12, 230, LV_TEXT_ALIGN_LEFT,
                        (i < 2) ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
            } else {
                int y = 17 + i * 12;
                label_raw(scr, labels[i], F_SMALL, C_ACCENT, 4, y);
                label_w(scr, vals[i], F_SMALL, C_TEXT, 36, y, 120, LV_TEXT_ALIGN_LEFT,
                        (i < 2) ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
            }
        }
        page_footer(scr, FOOTER_HINT("左右切页 中键关 长按锁", "左右 切页   中键 关闭   长按 锁定"));
    } else {
        if (IS_BIG) {
            label_w(scr, "关闭 Wi-Fi 管理", F_BIG, C_WARN, 10, 62, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "中键确认关闭管理入口", F_BODY, C_MUTED, 10, 104, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "左右切页返回热点信息", F_SMALL, C_DIM, 10, 130, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            page_footer(scr, "左右切页 中键关闭 长按锁定");
        } else {
            label_w(scr, "关闭 Wi-Fi 管理", F_H, C_WARN, 4, 24, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "中键确认关闭管理入口", F_SMALL, C_MUTED, 4, 44, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "长按 锁定并结束管理", F_SMALL, C_MUTED, 4, 56, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            page_footer(scr, "左右切页 中键关闭 长按锁定");
        }
    }
}

/* ------------------------------ 设置、改密、存储、关于 ------------------------------ */
static void build_settings(lv_obj_t *scr)
{
    static const char *const items[5] = { "自动锁定", "键盘布局", "修改主密码", "整理存储", "关于" };
    page_header(scr, "设置", NULL, 0);
    if (s_set_sel < s_set_scroll) s_set_scroll = s_set_sel;
    if ((int)s_set_sel >= (int)s_set_scroll + ROW_VISIBLE) s_set_scroll = (uint8_t)(s_set_sel - ROW_VISIBLE + 1);
    for (int r = 0; r < ROW_VISIBLE; ++r) {
        int pos = (int)s_set_scroll + r;
        if (pos >= 5) break;
        int y = ROW_Y0 + r * (IS_BIG ? 19 : 12);
        bool s = (pos == s_set_sel);
        lv_obj_t *rb = box(scr, IS_BIG ? 10 : 3, y, IS_BIG ? 300 : 154, IS_BIG ? 18 : 11,
                           s ? C_FOCUS : C_SURF, IS_BIG ? 6 : 3, s ? C_ACCENT : C_BORDER, 1);
        label_raw(rb, items[pos], F_ROW, s ? C_TEXT : C_MUTED, IS_BIG ? 10 : 5, IS_BIG ? 1 : 0);
        if (pos == 0) {
            char v[24];
            snprintf(v, sizeof(v), "%u 秒", (unsigned)s_info.lock_timeout_s);
            label_w(rb, v, F_SMALL, C_ACCENT, IS_BIG ? 200 : 100, IS_BIG ? 3 : 0, IS_BIG ? 92 : 50, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
        } else if (pos == 1) {
            label_w(rb, app_keyboard_layout_id(), F_SMALL, C_ACCENT, IS_BIG ? 200 : 100, IS_BIG ? 3 : 0,
                    IS_BIG ? 92 : 50, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
        }
    }
    page_footer(scr, "上下选择 中键进入 长按返回");
}

static void build_autolock(lv_obj_t *scr)
{
    static const uint32_t opts[5] = { 30, 60, 120, 300, 600 };
    int vis = IS_BIG ? 5 : 4;
    page_header(scr, "自动锁定", "中键生效", 0);
    int sc = (int)s_auto_sel - vis + 1;
    if (sc < 0) sc = 0;
    if (sc > 5 - vis) sc = 5 - vis;
    for (int r = 0; r < vis; ++r) {
        int pos = sc + r;
        if (pos >= 5) break;
        int y = ROW_Y0 + r * (IS_BIG ? 24 : 12);
        bool s = (pos == s_auto_sel);
        lv_obj_t *rb = box(scr, IS_BIG ? 10 : 3, y, IS_BIG ? 300 : 154, IS_BIG ? 22 : 11,
                           s ? C_FOCUS : C_SURF, IS_BIG ? 6 : 3, s ? C_ACCENT : C_BORDER, 1);
        char v[32];
        snprintf(v, sizeof(v), "%u 秒", (unsigned)opts[pos]);
        label_raw(rb, v, F_ROW, s ? C_TEXT : C_MUTED, IS_BIG ? 12 : 5, IS_BIG ? 3 : 0);
        if (opts[pos] == s_info.lock_timeout_s) {
            label_w(rb, "当前", F_SMALL, C_ACCENT, IS_BIG ? 220 : 110, IS_BIG ? 5 : 0, IS_BIG ? 70 : 40, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
        }
    }
    page_footer(scr, "上下选择 中键生效 长按返回");
}

static void build_set_pw(lv_obj_t *scr)
{
    page_header(scr, "修改主密码", NULL, 0);
    if (s_pw_step == 3) {
        if (IS_BIG) {
            label_w(scr, "不可恢复警告", F_H, C_WARN, 10, 42, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "修改后旧主密码立即失效；忘记新主密码将无法恢复数据。请先确认新主密码已妥善记住。",
                    F_BODY, C_TEXT, 24, 72, 272, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_WRAP);
            for (int i = 0; i < 2; ++i) {
                bool s = ((s_pw_confirm_sel ? 1 : 0) == i);
                uint32_t bg = s ? (i == 0 ? C_ACCENT : C_WARN) : C_SURF2;
                uint32_t fg = s ? (i == 0 ? C_ON_ACC : C_TEXT) : C_MUTED;
                pill(scr, i == 0 ? 32 : 168, 134, 120, 22, bg, s ? bg : C_BORDER, 1,
                     i == 0 ? "返回修改" : "确认修改", F_BODY, fg);
            }
            page_footer(scr, "左右选择 中键执行 长按 返回修改");
        } else {
            label_w(scr, "不可恢复警告", F_H, C_WARN, 4, 17, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
            label_w(scr, "旧主密码立即失效；忘记新主密码将无法恢复数据。", F_SMALL, C_TEXT, 6, 32, 148,
                    LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_WRAP);
            for (int i = 0; i < 2; ++i) {
                bool s = ((s_pw_confirm_sel ? 1 : 0) == i);
                uint32_t bg = s ? (i == 0 ? C_ACCENT : C_WARN) : C_SURF2;
                uint32_t fg = s ? (i == 0 ? C_ON_ACC : C_TEXT) : C_MUTED;
                pill(scr, i == 0 ? 8 : 84, 54, 68, 11, bg, s ? bg : C_BORDER, 1,
                     i == 0 ? "返回修改" : "确认修改", F_SMALL, fg);
            }
            page_footer(scr, "左右选择 中键执行");
        }
        return;
    }
    const char *const steps_big[3] = { "第 1 步：验证当前主密码", "第 2 步：输入新主密码", "第 3 步：再次输入新主密码" };
    const char *const steps_small[3] = { "验证当前主密码", "输入新主密码", "再次输入新主密码" };
    const char *pw = s_pw_step == 0 ? s_pw_cur : (s_pw_step == 1 ? s_pw_new : s_pw_conf);
    if (IS_BIG) {
        label_w(scr, steps_big[s_pw_step], F_H, C_TEXT, 10, 54, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        lv_obj_t *fb = box(scr, 40, 94, 240, 36, C_SURF, 8, C_ACCENT, 1);
        center_label(fb, pw[0] ? "••••••••" : "按中键输入", F_BODY, pw[0] ? C_TEXT : C_MUTED, 0, LV_LABEL_LONG_CLIP);
        label_w(scr, "12–64 位可打印 ASCII，可含空格", F_SMALL, C_MUTED, 10, 138, 300, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 输入 长按 返回");
    } else {
        label_w(scr, steps_small[s_pw_step], F_H, C_TEXT, 4, 19, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        lv_obj_t *fb = box(scr, 8, 37, 144, 14, C_SURF, 4, C_ACCENT, 1);
        center_label(fb, pw[0] ? "********" : "按中键输入", F_SMALL, pw[0] ? C_TEXT : C_MUTED, 0, LV_LABEL_LONG_CLIP);
        label_w(scr, "12–64 位可打印 ASCII", F_SMALL, C_MUTED, 4, 55, 152, LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);
        page_footer(scr, "中键 输入 长按 返回");
    }
}

static void build_storage(lv_obj_t *scr)
{
    refresh_info();
    page_header(scr, "存储", NULL, 0);
    char used[24], avail[24], total[24], cnt[24];
    size_t tu = s_info.capacity_used, tt = s_info.capacity_total;
    fmt_size(tu, used, sizeof(used));
    fmt_size(tt > tu ? tt - tu : 0, avail, sizeof(avail));
    fmt_size(tt, total, sizeof(total));
    snprintf(cnt, sizeof(cnt), "%u 条", (unsigned)s_info.record_count);
    const char *labels[4] = { "已用", "可用", "总容量", "有效条数" };
    const char *vals[4] = { used, avail, total, cnt };
    for (int i = 0; i < 4; ++i) {
        if (IS_BIG) {
            int y = 48 + i * 24;
            label_raw(scr, labels[i], F_BODY, C_ACCENT, 20, y);
            label_raw(scr, vals[i], F_BODY, C_TEXT, 110, y);
        } else {
            int y = 20 + i * 12;
            label_raw(scr, labels[i], F_SMALL, C_ACCENT, 6, y);
            label_raw(scr, vals[i], F_SMALL, C_TEXT, 62, y);
        }
    }
    page_footer(scr, "中键 整理存储 长按返回");
}

static void build_about(lv_obj_t *scr)
{
    page_header(scr, "关于", NULL, 0);
    const char *labels[3] = { "固件版本", "设备短标识", "键盘布局" };
    const char *vals[3] = { s_info.fw_version[0] ? s_info.fw_version : APP_FW_VERSION,
                            s_info.device_id[0] ? s_info.device_id : "－", app_keyboard_layout_id() };
    for (int i = 0; i < 3; ++i) {
        if (IS_BIG) {
            int y = 48 + i * 28;
            label_raw(scr, labels[i], F_BODY, C_ACCENT, 20, y);
            label_raw(scr, vals[i], F_BODY, C_TEXT, 128, y);
        } else {
            int y = 20 + i * 14;
            label_raw(scr, labels[i], F_SMALL, C_ACCENT, 6, y);
            label_raw(scr, vals[i], F_SMALL, C_TEXT, 68, y);
        }
    }
    page_footer(scr, "长按返回");
}
/* ------------------------------ 业务动作与页面流程 ------------------------------ */
static void detail_hide_reveal(void)
{
    if (s_detail_reveal || s_detail_reveal_until) {
        s_detail_reveal = false;
        s_detail_reveal_until = 0;
        s_dirty = true;
    }
}

static void detail_close(void)
{
    uint8_t tab = s_detail_origin_tab;
    s_detail_reveal = false;
    s_detail_reveal_until = 0;
    if (tab == TAB_SEARCH) {
        snprintf(s_query, sizeof(s_query), "%s", s_detail_origin_query);
        run_search();
    }
    memset(&s_rec, 0, sizeof(s_rec));
    go_home((tab_t)tab, false);
}

static void detail_move_action(int delta)
{
    int v = (int)s_detail_action_sel + delta;
    if (v < 0) v = 6;
    if (v > 6) v = 0;
    s_detail_action_sel = (uint8_t)v;
    s_dirty = true;
}

static void send_precheck(ble_send_action_t action);

static void detail_do_action(uint8_t a)
{
    if (a == 0) {
        if (!s_rec.password[0]) { set_toast("密码为空，无法发送"); return; }
        s_send_from = 0; s_send_origin_scr = S_DETAIL; send_precheck(BLE_ACTION_PASSWORD);
    } else if (a == 1) {
        if (!s_rec.username[0]) { set_toast("账号为空，无法发送"); return; }
        s_send_from = 0; s_send_origin_scr = S_DETAIL; send_precheck(BLE_ACTION_USERNAME);
    } else if (a == 2) {
        if (!s_rec.username[0] || !s_rec.password[0]) { set_toast("账号或密码为空，无法发送"); return; }
        s_send_from = 0; s_send_origin_scr = S_DETAIL; send_precheck(BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER);
    } else if (a == 3) {
        if (!s_rec.password[0]) { set_toast("密码为空"); return; }
        if (s_detail_reveal) {
            detail_hide_reveal();
        } else {
            s_detail_reveal = true;
            s_detail_reveal_until = now_ms() + REVEAL_TIMEOUT_MS;
            s_detail_mode = 0;
            s_detail_field_scroll = IS_BIG ? 1 : 2;
        }
        s_dirty = true;
    } else if (a == 4) {
        form_open_edit();
    } else if (a == 5) {
        vault_err_t err = vault_set_favorite(s_rec.id, !s_rec.favorite);
        if (err != VAULT_OK) {
            modal_error_title("收藏失败", "收藏状态未更改", err);
        } else {
            s_rec.favorite = !s_rec.favorite;
            refresh_info();
            set_toast(s_rec.favorite ? "已收藏" : "已取消收藏");
        }
    } else if (a == 6) {
        modal_confirm("删除凭据？", "删除后不可恢复；该凭据将从本机保险库中移除。", "取消", "删除", MA_NONE, MA_DELETE_REC);
    }
}

static void home_move(int delta)
{
    int cnt = home_list_count();
    if (cnt <= 0) return;
    int v = (int)s_sel + delta;
    v %= cnt;
    if (v < 0) v += cnt;
    s_sel = (uint16_t)v;
    home_ensure_visible();
    s_dirty = true;
}

static void home_switch_tab(int nt)
{
    nt %= 4;
    if (nt < 0) nt += 4;
    if (nt == (int)s_tab) return;
    save_home_position();
    if (s_tab == TAB_SEARCH) {
        s_query[0] = 0;
        s_result_count = 0;
        s_result_sel = 0;
        s_result_scroll = 0;
    }
    go_home((tab_t)nt, false);
}

static void cycle_u8(uint8_t *v, uint8_t *scroll, int count, int visible, int delta)
{
    if (count <= 0) return;
    int nv = (int)(*v) + delta;
    nv %= count;
    if (nv < 0) nv += count;
    *v = (uint8_t)nv;
    if (scroll && visible > 0) {
        if (nv < (int)*scroll) *scroll = (uint8_t)nv;
        else if (nv >= (int)*scroll + visible) *scroll = (uint8_t)(nv - visible + 1);
    }
    s_dirty = true;
}

/* 发送流程 */
static void send_return_to_origin(void)
{
    s_send_cancel_req = false;
    s_send_cancel_ms = 0;
    s_scr = s_send_from ? S_GENERATOR : S_DETAIL;
    s_dirty = true;
}

static void send_enter_confirm(void)
{
    s_send_confirm_sel = 0;
    s_scr = S_SEND_CONFIRM;
    s_dirty = true;
}

static void send_start_connect(void)
{
    s_send_connect_start = now_ms();
    s_send_cancel_req = false;
    s_send_cancel_ms = 0;
    s_scr = S_SEND_CONNECT;
    s_dirty = true;
}

static void send_precheck(ble_send_action_t action)
{
    refresh_bt();
    if (!s_bt.ready) { modal_message("蓝牙键盘不可用", "蓝牙尚未就绪，未发送任何内容。"); return; }
    if (s_bt.suspended || app_mgmt_mode() != APP_MGMT_NONE) {
        modal_message("蓝牙已暂停", "管理入口开启时会暂停蓝牙 HID；请先关闭管理入口并重试。");
        return;
    }
    if (!s_bt.has_target) {
        modal_message("尚未绑定蓝牙设备", "请先在 蓝牙键盘 中配对新设备，并确保目标系统已连接。");
        return;
    }
    s_send_action = action;
    snprintf(s_send_target, sizeof(s_send_target), "%s",
             s_bt.target_name[0] ? s_bt.target_name : addr_text(s_bt.target_addr, true));
    if (s_bt.connected) {
        send_enter_confirm();
        return;
    }
    esp_err_t err = ble_hid_reconnect();
    if (err != ESP_OK) {
        char body[200];
        snprintf(body, sizeof(body), "无法开始连接；未发送任何内容。请确认目标设备已开启并靠近本机。错误码: 0x%X", (unsigned)err);
        modal_message("无法连接", body);
        return;
    }
    send_start_connect();
}

static void send_confirm_start(void)
{
    const char *user = s_send_from ? "" : s_rec.username;
    const char *pw = s_send_from ? s_gen.result : s_rec.password;
    esp_err_t err = ble_hid_send_begin(s_send_action, user, pw);
    if (err != ESP_OK) {
        char body[200];
        snprintf(body, sizeof(body), "未能开始发送，未输入任何内容。错误码: 0x%X", (unsigned)err);
        modal_message("无法发送", body);
        return;
    }
    s_send_cancel_req = false;
    s_send_cancel_ms = 0;
    s_send_start_ms = now_ms();
    s_last_send_result = 0xff;
    s_last_send_step = 0xffffffffu;
    s_last_send_total = 0xffffffffu;
    s_scr = S_SEND_PROGRESS;
    s_dirty = true;
}

static void send_finish(ble_send_result_t r)
{
    s_send_cancel_req = false;
    s_send_cancel_ms = 0;
    s_scr = s_send_from ? S_GENERATOR : S_DETAIL;
    char body[240];
    if (r == BLE_SEND_RESULT_DONE) {
        if (s_send_action == BLE_ACTION_PASSWORD) snprintf(body, sizeof(body), "已向「%s」发送密码。", s_send_target);
        else if (s_send_action == BLE_ACTION_USERNAME) snprintf(body, sizeof(body), "已向「%s」发送账号。", s_send_target);
        else snprintf(body, sizeof(body), "已向「%s」发送账号、Tab、密码和 Enter。", s_send_target);
        modal_message("发送完成", body);
    } else if (r == BLE_SEND_RESULT_CANCELLED) {
        snprintf(body, sizeof(body), "已取消向「%s」发送；已输入的部分字符不会撤回。", s_send_target);
        modal_message("已取消发送", body);
    } else {
        snprintf(body, sizeof(body), "向「%s」发送失败；可能已有部分字符被输入。请检查目标设备后重试。", s_send_target);
        modal_message("发送失败", body);
    }
}

/* 蓝牙配对与绑定 */
static void pair_finish(ble_pair_result_t r)
{
    s_pair_notified = true;
    s_scr = S_BT_MENU;
    s_bt_menu_sel = 0;
    s_scroll = 0;
    if (r == BLE_PAIR_RESULT_SUCCESS) {
        refresh_bt();
        modal_message("配对成功", "新设备已保存为当前蓝牙键盘目标，可在目标系统中测试连接。");
    } else if (r == BLE_PAIR_RESULT_TIMEOUT) {
        modal_message("配对超时", "未在有效期内完成配对；请重新开始配对。");
    } else if (r == BLE_PAIR_RESULT_CANCELLED) {
        modal_message("已取消配对", "未保存新的蓝牙绑定。");
    } else {
        modal_message("配对失败", "未能完成配对；请检查目标设备后重试。");
    }
}

static void do_pair_start(void)
{
    refresh_bt();
    if (!s_bt.ready) { modal_message("蓝牙键盘不可用", "蓝牙尚未就绪，请稍后再试。"); return; }
    if (s_bt.suspended || app_mgmt_mode() != APP_MGMT_NONE) {
        modal_message("蓝牙已暂停", "管理入口开启时会暂停蓝牙配对；请先关闭管理入口并重试。");
        return;
    }
    if (!ble_hid_pairing_start()) {
        modal_message("无法开始配对", "请确认当前没有正在发送，且保险库保持解锁，然后重试。");
        return;
    }
    s_pair_notified = false;
    s_pair_downgrade_asked = false;
    s_pair_cancel_req = false;
    s_pair_cancel_ms = 0;
    s_pair_start_ms = now_ms();
    s_scr = S_BT_PAIR;
    s_dirty = true;
}

static void pair_check(uint64_t now)
{
    if (s_scr != S_BT_PAIR || s_pair_notified) return;
    refresh_bt();
    if (s_bt.pair_downgrade_pending && !s_pair_downgrade_asked) {
        s_pair_downgrade_asked = true;
        modal_confirm("安全配对不可用",
                      "目标设备只支持较低安全级别。继续配对会降低安全性，容易受到中间人攻击；建议取消并更换设备。",
                      "取消", "继续", MA_PAIR_CANCEL, MA_CONFIRM_DOWNGRADE);
        return;
    }
    if (s_modal.active) return;
    if (s_pair_cancel_req) {
        if (!s_bt.pairing_active && now - s_pair_cancel_ms >= 300) {
            pair_finish(BLE_PAIR_RESULT_CANCELLED);
            return;
        }
    }
    ble_pair_result_t r = s_bt.pair_result;
    if (r == BLE_PAIR_RESULT_SUCCESS || r == BLE_PAIR_RESULT_TIMEOUT ||
        r == BLE_PAIR_RESULT_CANCELLED || r == BLE_PAIR_RESULT_FAILED) {
        if (s_pair_cancel_req && r != BLE_PAIR_RESULT_SUCCESS) r = BLE_PAIR_RESULT_CANCELLED;
        pair_finish(r);
    }
}

/* 管理入口 */
static void do_mgmt_start(app_mgmt_t mode)
{
    refresh_info();
    esp_err_t err = app_mgmt_start(mode);
    refresh_info();
    if (err != ESP_OK) {
        char body[220];
        const char *stage = app_mgmt_last_error_stage();
        snprintf(body, sizeof(body), "阶段：%s；错误码: 0x%X。管理入口未开启，蓝牙已恢复。",
                 (stage && stage[0]) ? stage : "未提供", (unsigned)err);
        s_scr = S_MGMT_ENTRY;
        s_mgmt_sel = 0;
        modal_message("开启失败", body);
        return;
    }
    s_mgmt_wifi_page = 0;
    s_scr = S_MGMT_MAIN;
    s_dirty = true;
}

static void do_mgmt_stop(void)
{
    esp_err_t err = app_mgmt_stop();
    refresh_info();
    s_scr = S_MGMT_ENTRY;
    s_mgmt_sel = 0;
    if (err == ESP_OK) {
        set_toast("管理入口已关闭");
    } else {
        char body[220];
        const char *stage = app_mgmt_last_error_stage();
        snprintf(body, sizeof(body), "阶段：%s；错误码: 0x%X。请稍后重试。",
                 (stage && stage[0]) ? stage : "未提供", (unsigned)err);
        modal_message("关闭失败", body);
    }
}

/* 修改主密码 */
static void pw_finish_confirm(void)
{
    vault_err_t err = app_change_password(s_pw_cur, s_pw_new);
    if (err != VAULT_OK) {
        pw_clear_all();
        s_pw_step = 0;
        refresh_info();
        s_scr = S_SETTINGS;
        modal_error_title("修改失败", "主密码未修改", err);
        return;
    }
    pw_clear_all();
    s_pw_step = 0;
    refresh_info();
    s_scr = S_SETTINGS;
    set_toast("主密码已修改");
}

static void do_modal_action(modal_action_t act)
{
    switch (act) {
    case MA_DELETE_REC: {
        char id[VAULT_ID_MAX + 1];
        snprintf(id, sizeof(id), "%s", s_rec.id);
        vault_err_t err = vault_delete(id);
        if (err == VAULT_OK) {
            refresh_info();
            detail_close();
            set_toast("已删除");
        } else {
            modal_error_title("删除失败", "凭据未删除", err);
        }
        break;
    }
    case MA_CLEAR_RECORDS: {
        vault_err_t err = vault_clear_records();
        if (err == VAULT_OK) {
            refresh_info();
            go_home(TAB_ALL, true);
            set_toast("已清空全部凭据");
        } else {
            modal_error_title("清空失败", "凭据未清空", err);
        }
        break;
    }
    case MA_DESTROY_INTRO:
        modal_confirm("最后确认：清除保险库？",
                      "此操作不可恢复。将删除保险库、主密码、设置和全部蓝牙绑定。",
                      "取消", "清除保险库", MA_NONE, MA_DESTROY_VAULT);
        break;
    case MA_DESTROY_VAULT: {
        vault_err_t err = app_destroy_vault();
        if (err == VAULT_OK) {
            memset(&s_rec, 0, sizeof(s_rec));
            memset(&s_work, 0, sizeof(s_work));
            memset(&s_form, 0, sizeof(s_form));
            memset(&s_gen, 0, sizeof(s_gen));
            memset(&s_kb, 0, sizeof(s_kb));
            memset(s_setup_pw, 0, sizeof(s_setup_pw));
            memset(s_setup_conf, 0, sizeof(s_setup_conf));
            memset(&s_bt, 0, sizeof(s_bt));
            memset(s_pw_cur, 0, sizeof(s_pw_cur));
            memset(s_pw_new, 0, sizeof(s_pw_new));
            memset(s_pw_conf, 0, sizeof(s_pw_conf));
            s_was_unlocked = false;
            s_setup_step = 0;
            s_pw_step = 0;
            s_modal.active = false;
            refresh_info();
            s_scr = S_SETUP;
            set_toast("保险库已清除，可重新创建");
        } else {
            refresh_info();
            modal_error_title("清除失败", "保险库可能仍然存在", err);
        }
        break;
    }
    case MA_START_SERIAL: do_mgmt_start(APP_MGMT_SERIAL); break;
    case MA_START_WEB: do_mgmt_start(APP_MGMT_WEB); break;
    case MA_STOP_MGMT: do_mgmt_stop(); break;
    case MA_FORGET_TARGET: {
        s_target_count = ble_hid_list_targets(s_targets, BLE_TARGETS_MAX);
        if (s_tgt_sel >= s_target_count) { s_scr = S_BT_TARGETS; break; }
        ble_target_info_t t = s_targets[s_tgt_sel];
        esp_err_t err = ble_hid_forget(t.addr, t.addr_type);
        if (err == ESP_OK) {
            refresh_bt();
            s_target_count = ble_hid_list_targets(s_targets, BLE_TARGETS_MAX);
            if (s_tgt_sel >= s_target_count && s_tgt_sel > 0) s_tgt_sel--;
            s_scr = S_BT_TARGETS;
            set_toast("已删除绑定");
        } else {
            char body[160];
            snprintf(body, sizeof(body), "未能删除该绑定，请稍后重试。错误码: 0x%X", (unsigned)err);
            modal_message("删除失败", body);
        }
        break;
    }
    case MA_CONFIRM_DOWNGRADE: {
        esp_err_t err = ble_hid_pairing_confirm_downgrade();
        if (err != ESP_OK) {
            char body[180];
            snprintf(body, sizeof(body), "未能继续配对；配对窗口可能已结束。错误码: 0x%X", (unsigned)err);
            modal_message("无法继续配对", body);
        }
        s_dirty = true;
        break;
    }
    case MA_PAIR_CANCEL:
        if (!s_pair_cancel_req) {
            s_pair_cancel_req = true;
            s_pair_cancel_ms = now_ms();
            ble_hid_pairing_cancel();
            s_dirty = true;
        }
        break;
    case MA_OPEN_BT:
        refresh_bt();
        s_bt_menu_sel = 0;
        s_scroll = 0;
        s_scr = S_BT_MENU;
        s_dirty = true;
        break;
    case MA_FORM_DISCARD: form_leave_now(); break;
    case MA_RETRY_CONNECT: send_start_connect(); break;
    case MA_SEND_BACK: send_return_to_origin(); break;
    case MA_NONE:
    default: break;
    }
}


/* ------------------------------ 按键处理 ------------------------------ */
static void handle_lock_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        kb_open(KB_LOCK, "输入主密码", "", VAULT_PASSWORD_MAX_LEN, true, true);
    }
}

static void handle_setup_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        if (s_setup_step == 0) kb_open(KB_SETUP1, "设置主密码", s_setup_pw, VAULT_PASSWORD_MAX_LEN, true, true);
        else kb_open(KB_SETUP2, "确认主密码", s_setup_conf, VAULT_PASSWORD_MAX_LEN, true, true);
    } else if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) {
        if (s_setup_step == 1) {
            memset(s_setup_pw, 0, sizeof(s_setup_pw));
            memset(s_setup_conf, 0, sizeof(s_setup_conf));
            s_setup_step = 0;
            s_dirty = true;
        }
    }
}

static void handle_fault_key(key_event_t ev)
{
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        s_sel = (s_sel == 0) ? 1 : 0;
        s_dirty = true;
        return;
    }
    if (ev.key != KEY_CENTER) return;
    if (ev.type == KEY_EV_LONG) {
        modal_confirm("清除保险库？", "将永久删除本机保险库和全部凭据、设置与蓝牙绑定，且无法恢复。", "取消", "继续", MA_NONE, MA_DESTROY_INTRO);
        return;
    }
    if (ev.type != KEY_EV_SHORT) return;
    if (s_sel == 0) {
        vault_err_t err = app_retry_init();
        refresh_info();
        if (err == VAULT_OK && !s_info.vault_fault) on_locked();
        else modal_message("重试失败", "仍无法读取保险库；可再次重试或清除保险库。");
    } else {
        modal_confirm("清除保险库？", "将永久删除本机保险库和全部凭据、设置与蓝牙绑定，且无法恢复。", "取消", "继续", MA_NONE, MA_DESTROY_INTRO);
    }
}

static void handle_home_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { lock_now(); return; }
    if ((ev.key == KEY_LEFT || ev.key == KEY_RIGHT) && ev.type != KEY_EV_LONG) {
        int nt = (int)s_tab + (ev.key == KEY_RIGHT ? 1 : -1);
        home_switch_tab(nt);
        return;
    }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        home_move(ev.key == KEY_DOWN ? 1 : -1);
        return;
    }
    if (ev.key != KEY_CENTER || ev.type != KEY_EV_SHORT) return;
    if (s_tab == TAB_MENU) {
        save_home_position();
        switch (s_sel) {
        case 0: form_open_new(FORM_FROM_MENU); break;
        case 1: gen_open(GEN_FROM_MENU); break;
        case 2: s_bt_menu_sel = 0; s_scroll = 0; refresh_bt(); s_scr = S_BT_MENU; s_dirty = true; break;
        case 3: s_mgmt_sel = 0; s_scr = S_MGMT_ENTRY; s_dirty = true; break;
        case 4: s_set_sel = 0; s_set_scroll = 0; s_scr = S_SETTINGS; s_dirty = true; break;
        case 5: {
            if (vault_count() == 0) { set_toast("没有可清空的凭据"); break; }
            char body[220];
            snprintf(body, sizeof(body), "全部 %u 条凭据将被永久删除，不可恢复。主密码、设置与蓝牙绑定保留。", (unsigned)vault_count());
            modal_confirm("清空凭据？", body, "取消", "清空", MA_NONE, MA_CLEAR_RECORDS);
            break;
        }
        case 6:
            modal_confirm("清除保险库？", "将永久删除本机保险库和全部凭据、设置与蓝牙绑定，且无法恢复。", "取消", "继续", MA_NONE, MA_DESTROY_INTRO);
            break;
        case 7: lock_now(); break;
        default: break;
        }
        return;
    }
    if (s_tab == TAB_SEARCH) {
        if (s_sel == 0) {
            kb_open(KB_SEARCH, "搜索凭据", s_query, 64, false, false);
        } else if (s_sel == 1) {
            s_query[0] = 0;
            run_search();
            go_home(TAB_SEARCH, true);
        } else {
            const char *id = s_results[s_sel - 2];
            save_home_position();
            open_detail_id(id);
        }
        return;
    }
    int cnt = home_list_count();
    if (cnt == 0) {
        if (s_tab == TAB_ALL) { save_home_position(); form_open_new(FORM_FROM_ALL_EMPTY); }
        else set_toast("暂无收藏凭据");
        return;
    }
    int vp = 0;
    if (!home_pos_to_vault_pos((int)s_sel, &vp)) { set_toast("读取失败，请重试"); return; }
    save_home_position();
    open_detail_pos(vp);
}

static void handle_detail_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { detail_close(); return; }
    if (s_detail_reveal) { detail_hide_reveal(); return; }
    if ((ev.key == KEY_LEFT || ev.key == KEY_RIGHT) && ev.type != KEY_EV_LONG) {
        s_detail_mode = s_detail_mode ? 0 : 1;
        s_detail_field_scroll = 0;
        s_dirty = true;
        return;
    }
    if (s_detail_mode == 0) {
        if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
            int v = (int)s_detail_field_scroll + (ev.key == KEY_DOWN ? 1 : -1);
            if (v < 0) v = 0;
            if (v > 3) v = 3;
            if (v != (int)s_detail_field_scroll) { s_detail_field_scroll = (uint8_t)v; s_dirty = true; }
        } else if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
            if (!s_rec.password[0]) { set_toast("密码为空"); return; }
            s_detail_reveal = true;
            s_detail_reveal_until = now_ms() + REVEAL_TIMEOUT_MS;
            s_detail_field_scroll = IS_BIG ? 1 : 2;
            s_dirty = true;
        }
        return;
    }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        detail_move_action(ev.key == KEY_DOWN ? 1 : -1);
    } else if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        detail_do_action(s_detail_action_sel);
    }
}

static void handle_form_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { form_try_cancel(); return; }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        cycle_u8(&s_form.sel, &s_form.scroll, 9, ROW_VISIBLE, ev.key == KEY_DOWN ? 1 : -1);
        return;
    }
    if (ev.key != KEY_CENTER || ev.type != KEY_EV_SHORT) return;
    switch (s_form.sel) {
    case 0:
        if (s_form.title_locked) set_toast("非 ASCII 字段仅 PC / 网页可编辑");
        else kb_open(KB_TITLE, "编辑标题", s_form.title, VAULT_TITLE_MAX, false, false);
        break;
    case 1:
        if (s_form.username_locked) set_toast("非 ASCII 字段仅 PC / 网页可编辑");
        else kb_open(KB_USERNAME, "编辑账号", s_form.username, VAULT_USERNAME_MAX, false, false);
        break;
    case 2:
        kb_open(KB_PASSWORD, "编辑密码", s_form.password, VAULT_PASSWORD_MAX, true, true);
        break;
    case 3: gen_open(GEN_FROM_FORM); break;
    case 4: form_save(); break;
    case 5: form_try_cancel(); break;
    default: set_toast("只读：请在 PC 或网页编辑"); break;
    }
}

static void gen_adjust(int delta)
{
    if (s_gen.sel == 0) {
        int v = (int)s_gen.len + delta;
        if (v < 8) v = 8;
        if (v > VAULT_PASSWORD_MAX_LEN) v = VAULT_PASSWORD_MAX_LEN;
        if (v != (int)s_gen.len) { s_gen.len = (uint8_t)v; gen_generate(); }
        return;
    }
    bool *b = NULL;
    if (s_gen.sel == 1) b = &s_gen.upper;
    else if (s_gen.sel == 2) b = &s_gen.lower;
    else if (s_gen.sel == 3) b = &s_gen.digits;
    else if (s_gen.sel == 4) b = &s_gen.symbols;
    if (!b) return;
    *b = !*b;
    gen_generate();
}

static void handle_generator_key(key_event_t ev)
{
    int cnt = (s_gen.origin == GEN_FROM_FORM) ? 9 : 10;
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { gen_leave(); return; }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        cycle_u8(&s_gen.sel, &s_gen.scroll, cnt, ROW_VISIBLE, ev.key == KEY_DOWN ? 1 : -1);
        return;
    }
    if ((ev.key == KEY_LEFT || ev.key == KEY_RIGHT) && ev.type != KEY_EV_LONG) {
        gen_adjust(ev.key == KEY_RIGHT ? 1 : -1);
        s_dirty = true;
        return;
    }
    if (ev.key != KEY_CENTER || ev.type != KEY_EV_SHORT) return;
    int pos = s_gen.sel;
    if (pos == 0) return;
    if (pos >= 1 && pos <= 4) { gen_adjust(1); s_dirty = true; return; }
    if (pos == 5) {
        s_gen.reveal = !s_gen.reveal;
        s_gen.reveal_until = s_gen.reveal ? now_ms() + REVEAL_TIMEOUT_MS : 0;
        s_dirty = true;
        return;
    }
    if (pos == 6) { gen_generate(); s_dirty = true; return; }
    if (s_gen.origin == GEN_FROM_FORM) {
        if (pos == 7) {
            snprintf(s_form.password, sizeof(s_form.password), "%s", s_gen.result);
            gen_leave();
        } else {
            gen_leave();
        }
        return;
    }
    if (pos == 7) {
        if (!s_gen.result[0]) { set_toast("密码为空，无法发送"); return; }
        s_send_from = 1;
        s_send_origin_scr = S_GENERATOR;
        s_gen.reveal = false;
        s_gen.reveal_until = 0;
        send_precheck(BLE_ACTION_PASSWORD);
    } else if (pos == 8) {
        char pw[VAULT_PASSWORD_MAX_LEN + 1];
        snprintf(pw, sizeof(pw), "%s", s_gen.result);
        form_open_new(FORM_FROM_MENU);
        snprintf(s_form.password, sizeof(s_form.password), "%s", pw);
        memset(&s_gen, 0, sizeof(s_gen));
        s_dirty = true;
    } else {
        gen_leave();
    }
}

static void handle_keyboard_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { kb_cancel(); return; }
    if (ev.key != KEY_CENTER && ev.type != KEY_EV_LONG && s_kb.revealed) {
        s_kb.revealed = false;
        s_kb.reveal_until = 0;
        s_dirty = true;
    }
    if ((ev.key == KEY_LEFT || ev.key == KEY_RIGHT) && ev.type != KEY_EV_LONG) {
        kb_key_t store[12];
        int n = kb_row_items(store, s_kb.row);
        if (n <= 0) return;
        int c = (int)s_kb.cell + (ev.key == KEY_RIGHT ? 1 : -1);
        if (c < 0) c = n - 1;
        if (c >= n) c = 0;
        s_kb.cell = (uint8_t)c;
        if (s_kb.revealed) { s_kb.revealed = false; s_kb.reveal_until = 0; }
        s_dirty = true;
        return;
    }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        int r = (int)s_kb.row + (ev.key == KEY_DOWN ? 1 : -1);
        if (r < 0) r = 4;
        if (r > 4) r = 0;
        s_kb.row = (uint8_t)r;
        kb_key_t store[12];
        int n = kb_row_items(store, s_kb.row);
        if (s_kb.cell >= n) s_kb.cell = (uint8_t)(n > 0 ? n - 1 : 0);
        s_dirty = true;
        return;
    }
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        kb_key_t store[12];
        int n = kb_row_items(store, s_kb.row);
        if (s_kb.cell < n) kb_key_activate(&store[s_kb.cell]);
    }
}

static void handle_bt_menu_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { go_home(TAB_MENU, false); return; }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        cycle_u8(&s_bt_menu_sel, NULL, 3, 3, ev.key == KEY_DOWN ? 1 : -1);
        return;
    }
    if (ev.key != KEY_CENTER || ev.type != KEY_EV_SHORT) return;
    if (s_bt_menu_sel == 0) do_pair_start();
    else if (s_bt_menu_sel == 1) { s_tgt_sel = 0; s_scroll = 0; s_scr = S_BT_TARGETS; s_dirty = true; }
    else go_home(TAB_MENU, false);
}

static void handle_bt_targets_key(key_event_t ev)
{
    s_target_count = ble_hid_list_targets(s_targets, BLE_TARGETS_MAX);
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { s_bt_menu_sel = 0; s_scr = S_BT_MENU; s_dirty = true; return; }
    if (s_target_count == 0) {
        if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) do_pair_start();
        return;
    }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        int v = (int)s_tgt_sel + (ev.key == KEY_DOWN ? 1 : -1);
        if (v < 0) v = (int)s_target_count - 1;
        if (v >= (int)s_target_count) v = 0;
        s_tgt_sel = (uint8_t)v;
        if (s_tgt_sel < s_scroll) s_scroll = s_tgt_sel;
        if ((int)s_tgt_sel >= (int)s_scroll + LIST_VISIBLE) s_scroll = (uint16_t)(s_tgt_sel - LIST_VISIBLE + 1);
        s_dirty = true;
        return;
    }
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        s_sel = 0;
        s_scr = S_BT_TARGET_ACT;
        s_dirty = true;
    }
}

static void handle_bt_target_act_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { s_scr = S_BT_TARGETS; s_dirty = true; return; }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        s_sel = (uint8_t)((s_sel + (ev.key == KEY_DOWN ? 1 : 2)) % 3);
        s_dirty = true;
        return;
    }
    if (ev.key != KEY_CENTER || ev.type != KEY_EV_SHORT) return;
    s_target_count = ble_hid_list_targets(s_targets, BLE_TARGETS_MAX);
    if (s_tgt_sel >= s_target_count) { s_scr = S_BT_TARGETS; s_dirty = true; return; }
    ble_target_info_t t = s_targets[s_tgt_sel];
    if (s_sel == 0) {
        esp_err_t err = ble_hid_set_current(t.addr, t.addr_type);
        if (err != ESP_OK) {
            char body[180];
            snprintf(body, sizeof(body), "无法设为当前输出目标，请重试。错误码: 0x%X", (unsigned)err);
            modal_message("切换失败", body);
            return;
        }
        s_scr = S_BT_TARGETS;
        set_toast("已设为当前输出，正在等待设备重连");
        return;
    }
    if (s_sel == 1) {
        if (!t.current) { set_toast("请先设为当前输出目标"); return; }
        esp_err_t err = ble_hid_reconnect();
        if (err != ESP_OK) {
            char body[220];
            snprintf(body, sizeof(body), "请确认该设备为当前输出目标，且蓝牙未被管理入口暂停。错误码: 0x%X", (unsigned)err);
            modal_message("无法重连", body);
            return;
        }
        s_scr = S_BT_TARGETS;
        set_toast("正在等待设备重连");
        return;
    }
    modal_confirm("删除绑定？", "删除后本机将忘记该设备；请在目标系统也忽略或忘记它。", "取消", "删除", MA_NONE, MA_FORGET_TARGET);
}

static void handle_bt_pair_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT && !s_pair_cancel_req) {
        s_pair_cancel_req = true;
        s_pair_cancel_ms = now_ms();
        ble_hid_pairing_cancel();
        set_toast("正在取消配对…");
    }
}

static void handle_send_connect_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) send_return_to_origin();
}

static void handle_send_confirm_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { send_return_to_origin(); return; }
    if ((ev.key == KEY_LEFT || ev.key == KEY_RIGHT) && ev.type != KEY_EV_LONG) {
        s_send_confirm_sel = s_send_confirm_sel ? 0 : 1;
        s_dirty = true;
        return;
    }
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        if (s_send_confirm_sel == 1) send_confirm_start();
        else send_return_to_origin();
    }
}

static void handle_send_progress_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG && !s_send_cancel_req) {
        s_send_cancel_req = true;
        s_send_cancel_ms = now_ms();
        ble_hid_send_cancel();
        set_toast("正在取消发送…");
    }
}

static void handle_mgmt_entry_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { go_home(TAB_MENU, false); return; }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        cycle_u8(&s_mgmt_sel, NULL, 3, 3, ev.key == KEY_DOWN ? 1 : -1);
        return;
    }
    if (ev.key != KEY_CENTER || ev.type != KEY_EV_SHORT) return;
    if (s_mgmt_sel == 0) {
        modal_confirm("开启 PC 管理？", "管理入口开启时将断开当前 HID 连接，并暂停蓝牙配对与发送。", "取消", "进入", MA_NONE, MA_START_SERIAL);
    } else if (s_mgmt_sel == 1) {
        modal_confirm("开启 Wi-Fi 管理？", "管理入口开启时将断开当前 HID 连接，并暂停蓝牙配对与发送。", "取消", "进入", MA_NONE, MA_START_WEB);
    } else {
        go_home(TAB_MENU, false);
    }
}

static void handle_mgmt_main_key(key_event_t ev)
{
    refresh_info();
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { lock_now(); return; }
    if (s_info.mgmt_mode == APP_MGMT_WEB) {
        if ((ev.key == KEY_LEFT || ev.key == KEY_RIGHT) && ev.type != KEY_EV_LONG) {
            s_mgmt_wifi_page = s_mgmt_wifi_page ? 0 : 1;
            s_dirty = true;
            return;
        }
        if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT && s_mgmt_wifi_page == 1) {
            modal_confirm("关闭 Wi-Fi 管理？", "关闭后无线热点与网页管理入口将停止。", "取消", "关闭", MA_NONE, MA_STOP_MGMT);
        }
    } else if (s_info.mgmt_mode == APP_MGMT_SERIAL) {
        if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
            modal_confirm("关闭 PC 管理？", "关闭后 PC 工具将无法继续访问管理入口。", "取消", "关闭", MA_NONE, MA_STOP_MGMT);
        }
    }
}

static void handle_settings_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { go_home(TAB_MENU, false); return; }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        cycle_u8(&s_set_sel, &s_set_scroll, 5, ROW_VISIBLE, ev.key == KEY_DOWN ? 1 : -1);
        return;
    }
    if (ev.key != KEY_CENTER || ev.type != KEY_EV_SHORT) return;
    if (s_set_sel == 0) {
        static const uint32_t opts[5] = { 30, 60, 120, 300, 600 };
        s_auto_sel = 2;
        for (int i = 0; i < 5; ++i) if (opts[i] == s_info.lock_timeout_s) s_auto_sel = (uint8_t)i;
        s_scr = S_AUTOLOCK;
        s_dirty = true;
    } else if (s_set_sel == 1) {
        set_toast("已切换，请确保目标系统布局一致");
    } else if (s_set_sel == 2) {
        pw_clear_all();
        s_pw_step = 0;
        s_pw_confirm_sel = false;
        s_scr = S_SET_PW;
        s_dirty = true;
    } else if (s_set_sel == 3) {
        s_scr = S_STORAGE;
        s_dirty = true;
    } else {
        s_scr = S_ABOUT;
        s_dirty = true;
    }
}

static void handle_autolock_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { s_scr = S_SETTINGS; s_dirty = true; return; }
    if ((ev.key == KEY_UP || ev.key == KEY_DOWN) && ev.type != KEY_EV_LONG) {
        cycle_u8(&s_auto_sel, NULL, 5, 5, ev.key == KEY_DOWN ? 1 : -1);
        return;
    }
    if (ev.key != KEY_CENTER || ev.type != KEY_EV_SHORT) return;
    static const uint32_t opts[5] = { 30, 60, 120, 300, 600 };
    uint32_t want = opts[s_auto_sel];
    esp_err_t err = app_set_lock_timeout_s(want);
    refresh_info();
    if (err == ESP_OK && s_info.lock_timeout_s == want) {
        char msg[48];
        snprintf(msg, sizeof(msg), "自动锁定已设为 %u 秒", (unsigned)want);
        s_scr = S_SETTINGS;
        set_toast(msg);
    } else {
        set_toast("设置失败，未更改自动锁定");
    }
}

static void handle_set_pw_key(key_event_t ev)
{
    if (s_pw_step == 3) {
        if ((ev.key == KEY_LEFT || ev.key == KEY_RIGHT) && ev.type != KEY_EV_LONG) {
            s_pw_confirm_sel = !s_pw_confirm_sel;
            s_dirty = true;
            return;
        }
        bool back = (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG);
        if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
            if (s_pw_confirm_sel) pw_finish_confirm();
            else back = true;
        }
        if (back) {
            s_pw_step = 1;
            memset(s_pw_new, 0, sizeof(s_pw_new));
            memset(s_pw_conf, 0, sizeof(s_pw_conf));
            s_pw_confirm_sel = false;
            s_dirty = true;
        }
        return;
    }
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) {
        pw_clear_all();
        s_pw_step = 0;
        s_pw_confirm_sel = false;
        s_scr = S_SETTINGS;
        s_dirty = true;
        return;
    }
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        if (s_pw_step == 0) kb_open(KB_PW_CUR, "验证当前主密码", s_pw_cur, VAULT_PASSWORD_MAX_LEN, true, true);
        else if (s_pw_step == 1) kb_open(KB_PW_NEW, "输入新主密码", s_pw_new, VAULT_PASSWORD_MAX_LEN, true, true);
        else kb_open(KB_PW_CONF, "再次输入新主密码", s_pw_conf, VAULT_PASSWORD_MAX_LEN, true, true);
    }
}

static void handle_storage_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { s_scr = S_SETTINGS; s_dirty = true; return; }
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        vault_err_t err = vault_compact();
        refresh_info();
        if (err == VAULT_OK) set_toast("整理完成");
        else modal_error_title("整理失败", "整理失败", err);
    }
}

static void handle_about_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_LONG) { s_scr = S_SETTINGS; s_dirty = true; }
}

static void handle_key(key_event_t ev)
{
    switch (s_scr) {
    case S_LOCK: handle_lock_key(ev); break;
    case S_SETUP: handle_setup_key(ev); break;
    case S_FAULT: handle_fault_key(ev); break;
    case S_HOME: handle_home_key(ev); break;
    case S_DETAIL: handle_detail_key(ev); break;
    case S_FORM: handle_form_key(ev); break;
    case S_GENERATOR: handle_generator_key(ev); break;
    case S_KEYBOARD: handle_keyboard_key(ev); break;
    case S_BT_MENU: handle_bt_menu_key(ev); break;
    case S_BT_TARGETS: handle_bt_targets_key(ev); break;
    case S_BT_TARGET_ACT: handle_bt_target_act_key(ev); break;
    case S_BT_PAIR: handle_bt_pair_key(ev); break;
    case S_SEND_CONNECT: handle_send_connect_key(ev); break;
    case S_SEND_CONFIRM: handle_send_confirm_key(ev); break;
    case S_SEND_PROGRESS: handle_send_progress_key(ev); break;
    case S_MGMT_ENTRY: handle_mgmt_entry_key(ev); break;
    case S_MGMT_MAIN: handle_mgmt_main_key(ev); break;
    case S_SETTINGS: handle_settings_key(ev); break;
    case S_AUTOLOCK: handle_autolock_key(ev); break;
    case S_SET_PW: handle_set_pw_key(ev); break;
    case S_STORAGE: handle_storage_key(ev); break;
    case S_ABOUT: handle_about_key(ev); break;
    default: break;
    }
}

static void handle_modal_key(key_event_t ev)
{
    if (ev.key == KEY_CENTER && ev.type == KEY_EV_SHORT) {
        modal_action_t act = s_modal.has_danger ? (s_modal.sel ? s_modal.danger_action : s_modal.safe_action) : s_modal.safe_action;
        s_modal.active = false;
        do_modal_action(act);
        s_dirty = true;
    } else if (s_modal.has_danger && ev.type != KEY_EV_LONG &&
               (ev.key == KEY_LEFT || ev.key == KEY_RIGHT || ev.key == KEY_UP || ev.key == KEY_DOWN)) {
        s_modal.sel = (uint8_t)(s_modal.sel ? 0 : 1);
        s_dirty = true;
    }
}

/* ------------------------------ 轮询、重建与入口 ------------------------------ */
static void build_screen(lv_obj_t *scr)
{
    switch (s_scr) {
    case S_LOCK: build_lock(scr); break;
    case S_SETUP: build_setup(scr); break;
    case S_FAULT: build_fault(scr); break;
    case S_HOME: build_home(scr); break;
    case S_DETAIL: build_detail(scr); break;
    case S_FORM: build_form(scr); break;
    case S_GENERATOR: build_generator(scr); break;
    case S_KEYBOARD: build_keyboard(scr); break;
    case S_BT_MENU: build_bt_menu(scr); break;
    case S_BT_TARGETS: build_bt_targets(scr); break;
    case S_BT_TARGET_ACT: build_bt_target_act(scr); break;
    case S_BT_PAIR: build_bt_pair(scr); break;
    case S_SEND_CONNECT: build_send_connect(scr); break;
    case S_SEND_CONFIRM: build_send_confirm(scr); break;
    case S_SEND_PROGRESS: build_send_progress(scr); break;
    case S_MGMT_ENTRY: build_mgmt_entry(scr); break;
    case S_MGMT_MAIN: build_mgmt_main(scr); break;
    case S_SETTINGS: build_settings(scr); break;
    case S_AUTOLOCK: build_autolock(scr); break;
    case S_SET_PW: build_set_pw(scr); break;
    case S_STORAGE: build_storage(scr); break;
    case S_ABOUT: build_about(scr); break;
    default: build_lock(scr); break;
    }
}

static void rebuild(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    build_screen(scr);
    if (s_modal.active) build_modal(scr);
    lv_screen_load(scr);
    if (s_screen) lv_obj_delete(s_screen);
    s_screen = scr;
}

static void poll_ui(uint64_t now)
{
    if (s_was_unlocked && !app_is_unlocked()) { on_locked(); return; }
    toast_expire_check(now);
    if (s_kb.revealed && s_kb.reveal_until && now >= s_kb.reveal_until) {
        s_kb.revealed = false; s_kb.reveal_until = 0; s_dirty = true;
    }
    if (s_detail_reveal && s_detail_reveal_until && now >= s_detail_reveal_until) detail_hide_reveal();
    if (s_gen.reveal && s_gen.reveal_until && now >= s_gen.reveal_until) {
        s_gen.reveal = false; s_gen.reveal_until = 0; s_dirty = true;
    }
    if (now - s_last_sec >= 1000) {
        s_last_sec = now;
        refresh_info();
        if (s_scr == S_LOCK || s_scr == S_BT_PAIR) s_dirty = true;
        if (s_scr == S_MGMT_MAIN) {
            if (s_info.mgmt_mode == APP_MGMT_NONE) {
                go_home(TAB_MENU, false);
                set_toast("管理入口已关闭");
            } else {
                s_dirty = true;
            }
        }
    }
    if (s_scr == S_BT_PAIR) pair_check(now);
    if (s_scr == S_SEND_CONNECT && !s_modal.active) {
        refresh_bt();
        if (s_bt.connected) {
            send_enter_confirm();
        } else if (now - s_send_connect_start >= CONNECT_TIMEOUT_MS) {
            char body[240];
            snprintf(body, sizeof(body), "无法连接「%s」；未发送任何内容。请确认目标设备已开启并靠近本机。", s_send_target);
            modal_confirm("连接超时", body, "返回", "重试", MA_SEND_BACK, MA_RETRY_CONNECT);
        }
    }
    if (s_scr == S_SEND_PROGRESS) {
        refresh_bt();
        if ((uint32_t)s_bt.send_step != s_last_send_step || (uint32_t)s_bt.send_total != s_last_send_total ||
            (uint8_t)s_bt.send_result != s_last_send_result) {
            s_last_send_step = (uint32_t)s_bt.send_step;
            s_last_send_total = (uint32_t)s_bt.send_total;
            s_last_send_result = (uint8_t)s_bt.send_result;
            s_dirty = true;
        }
        if (!s_modal.active) {
            ble_send_result_t r = s_bt.send_result;
            if ((r == BLE_SEND_RESULT_DONE || r == BLE_SEND_RESULT_CANCELLED || r == BLE_SEND_RESULT_FAILED) &&
                now - s_send_start_ms >= 100) {
                send_finish(r);
                return;
            }
            if (s_send_cancel_req && r == BLE_SEND_RESULT_RUNNING && now - s_send_cancel_ms >= SEND_CANCEL_SETTLE_MS) {
                send_finish(BLE_SEND_RESULT_CANCELLED);
                return;
            }
        }
    } else {
        s_last_send_step = 0xffffffffu;
        s_last_send_total = 0xffffffffu;
        s_last_send_result = 0xff;
    }
}

void ui_lvgl_start(void)
{
    s_screen = NULL;
    refresh_info();
    s_was_unlocked = app_is_unlocked();
    if (s_info.vault_fault) s_scr = S_FAULT;
    else if (!s_info.vault_exists) s_scr = S_SETUP;
    else if (s_was_unlocked) unlocked_home(NULL);
    else s_scr = S_LOCK;
    s_last_sec = now_ms();
    rebuild();
    s_dirty = false;
    for (;;) {
        key_event_t ev;
        if (keys_poll(&ev)) {
            app_notify_activity();
            if (s_modal.active) handle_modal_key(ev);
            else handle_key(ev);
        }
        app_tick();
        uint64_t now = now_ms();
        poll_ui(now);
        if (s_dirty) {
            s_dirty = false;
            rebuild();
        }
        lv_timer_handler();
        /* 1000Hz 系统节拍下让出 2ms：缩短按键响应与动画帧之间的空等。 */
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}
