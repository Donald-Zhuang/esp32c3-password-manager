/* 板端中文 UI：单一事件循环 + 自管帧缓冲的状态机。
 * 安全约束：
 *  - 不记录/打印主密码、凭据密码、生成结果等任何明文；
 *  - 锁定/自动锁定时清空 RAM 内所有敏感暂存并释放动态数据；
 *  - 阻塞调用（解锁、创建、保存、清除、整理、改密、开启管理）期间显示进度并丢弃按键；
 *  - 配对/发送为异步，只轮询 ble_hid_get_status()。 */
#include "ui.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

#include "app.h"
#include "core/vault.h"
#include "ble/ble_hid.h"
#include "drivers/keys.h"
#include "drivers/display.h"
#include "gfx/gfx.h"
#include "fonts.h"

/* ------------------------------ 样式与布局 ------------------------------ */
/* 逻辑界面为 160x80；物理屏尺寸、旋转、缩放与留边由板级显示适配层处理。 */
#define SCR_W BOARD_UI_WIDTH
#define SCR_H BOARD_UI_HEIGHT
#define HDR_H 15
#define BODY_Y 15
#define BODY_BOTTOM 64
#define FOOT_Y 65
#define FOOT_H 15
#define FOOT_TEXT_Y 66
#define LIST_ROW_H 25
#define LIST_ROWS 2
#define LIST_Y 15
#define MENU_ROW_H 15
#define MENU_ROWS 3
#define MENU_Y 15
#define ACTION_ROWS 4
#define SEARCH_ROWS 2
#define KB_X 4
#define KB_CELL_W 15
#define KB_GAP 1
#define KB_KEY_H 10
#define KB_ROW_H 11
#define KB_ROWS 5
#define KB_Y 26
#define REVEAL_TIMEOUT_MS 10000u
#define TOAST_MS 2000u
#define CONNECT_TIMEOUT_MS 10000u
#define PAIR_SUCCESS_SETTLE_MS 1200u
#define SEND_CANCEL_SETTLE_MS 2000u
#define LOOP_PERIOD_MS 30u

#define COL_BG        GFX_RGB565(11, 17, 26)
#define COL_HEADER    GFX_RGB565(17, 26, 40)
#define COL_PANEL     GFX_RGB565(27, 39, 56)
#define COL_PANEL_HI  GFX_RGB565(38, 55, 78)
#define COL_LINE      GFX_RGB565(44, 60, 82)
#define COL_TEXT      GFX_RGB565(236, 241, 247)
#define COL_MUTED     GFX_RGB565(150, 164, 184)
#define COL_DIM       GFX_RGB565(96, 110, 130)
#define COL_ACCENT    GFX_RGB565(64, 150, 245)
#define COL_ACCENT_DK GFX_RGB565(24, 52, 88)
#define COL_SELECT    GFX_RGB565(28, 64, 112)
#define COL_DANGER    GFX_RGB565(244, 92, 92)
#define COL_DANGER_DK GFX_RGB565(96, 32, 36)
#define COL_WARN      GFX_RGB565(250, 190, 80)
#define COL_OK        GFX_RGB565(90, 208, 136)

#define GEN_MIN_LEN 8
#define GEN_MAX_LEN 64
#define GEN_DEFAULT_LEN 20

/* ------------------------------ 类型定义 ------------------------------ */
typedef enum {
    SCR_BOOT = 0,
    SCR_WELCOME,       /* 尚无保险库 */
    SCR_FAULT,         /* 保险库校验失败 */
    SCR_LOCK,          /* 锁定页 */
    SCR_SETUP,         /* 首次设置主密码 */
    SCR_HOME,          /* 解锁后顶层标签页 */
    SCR_DETAIL,        /* 凭据详情（信息/操作） */
    SCR_FORM,          /* 新建/编辑凭据表单 */
    SCR_GENERATOR,     /* 密码生成器 */
    SCR_BT_MENU,
    SCR_BT_TARGETS,
    SCR_BT_TARGET_ACT,
    SCR_BT_PAIR_WAIT,
    SCR_BT_RESULT,
    SCR_SEND_CONNECT,
    SCR_SEND_CONFIRM,
    SCR_SEND_PROGRESS,
    SCR_SEND_RESULT,
    SCR_MGMT_ENTRY,
    SCR_MGMT_PC,
    SCR_MGMT_WIFI,
    SCR_SETTINGS,
    SCR_SET_AUTOLOCK,
    SCR_SET_LAYOUT,
    SCR_SET_PW,
    SCR_SET_STORAGE,
    SCR_ABOUT,
    SCR_RESET_INTRO,
    SCR_KEYBOARD,
    SCR_MSG,
} screen_t;

typedef enum {
    TAB_ALL = 0,
    TAB_FAV,
    TAB_SEARCH,
    TAB_MENU,
    TAB_COUNT
} home_tab_t;

typedef enum {
    DLG_NONE = 0,
    DLG_RESET_WARN,
    DLG_RESET_FINAL,
    DLG_DELETE_RECORD,
    DLG_CLEAR_RECORDS,
    DLG_FORM_DISCARD,
    DLG_PAIR_INTRO,
    DLG_BT_FORGET,
    DLG_MGMT_PC_START,
    DLG_MGMT_WEB_START,
    DLG_MGMT_PC_CLOSE,
    DLG_MGMT_WEB_CLOSE,
    DLG_COMPACT,
} dialog_t;

#define DLG_PAIR_DOWNGRADE 20

typedef enum {
    ACT_NONE = 0,
    ACT_LOCK_FIELD,       /* 回锁定页并聚焦输入框 */
    ACT_WELCOME,          /* 回欢迎页（清空设置暂存） */
    ACT_CREATE_RETRY,     /* 用已输入的主密码重试创建 */
    ACT_DESTROY_RETRY,    /* 重试清除保险库 */
    ACT_LOCK_OR_FAULT,    /* 清除失败后回来源页（锁定或错误页） */
    ACT_FORM,             /* 回当前表单 */
    ACT_DETAIL_ACTIONS,   /* 回详情操作页 */
    ACT_DETAIL_INFO,      /* 回详情信息页 */
    ACT_BT_MENU,
    ACT_BT_TARGET_ACT,
    ACT_SEND_ORIGIN,      /* 回发送发起页（详情操作页或生成器） */
    ACT_SEND_CONNECT_RETRY,
    ACT_FAULT,
    ACT_MGMT_ENTRY,
    ACT_MGMT_STATUS,      /* 按当前管理入口回状态页，无则回菜单 */
    ACT_HOME_MENU,
    ACT_SETTINGS,
    ACT_SET_PW_CURRENT,   /* 修改主密码第 1 步 */
    ACT_STORAGE,
    ACT_SET_AUTOLOCK,
} msg_act_t;

typedef enum {
    LINE_LABEL = 0,   /* 12r 强调色标签 */
    LINE_VALUE,       /* 15b 正文 */
    LINE_EMPTY,       /* 15b 弱化（空/占位） */
} line_style_t;

typedef struct {
    char *text;
    char label[16];   /* 字段标签（仅字段首行非空；160px 宽下标签占左列） */
    uint8_t style;
} ui_line_t;

typedef struct {
    ui_line_t *v;
    int n;
    int cap;
} ui_lines_t;

/* 屏幕键盘 */
typedef enum {
    KB_TITLE = 0,
    KB_USERNAME,
    KB_PASSWORD,
    KB_LOCK,
    KB_SETUP1,
    KB_SETUP2,
    KB_SEARCH,
    KB_PW_CUR,
    KB_PW_NEW,
    KB_PW_CONF,
} kb_purpose_t;

typedef enum {
    KBK_CHAR = 0,
    KBK_DEL,
    KBK_SPACE,
    KBK_DONE,
    KBK_CANCEL,
    KBK_PAGE,
    KBK_CASE,
    KBK_SYMBOL,
    KBK_REVEAL,
} kb_key_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t span;
    char ch;
    const char *label;
} kb_cell_t;

typedef struct {
    const kb_cell_t *cells;
    uint8_t count;
} kb_row_t;

typedef struct {
    kb_purpose_t purpose;
    bool active;
    bool secret;      /* 掩码输入 */
    bool has_reveal;  /* 提供 显示/隐藏 功能格 */
    bool revealed;
    uint64_t reveal_ms;
    uint8_t prev_scr;
    char title[24];
    char buf[VAULT_TITLE_MAX + 1];
    int len;
    int cap;
    int row;
    int cell;
    int page;        /* 0 字母 / 1 符号1 / 2 符号2 */
    bool shift;
} kb_state_t;

/* 表单 */
typedef enum {
    FORM_FROM_MENU = 0,
    FORM_FROM_ALL_EMPTY,
    FORM_FROM_DETAIL,
    FORM_FROM_GEN,
} form_origin_t;

typedef struct {
    bool active;
    bool is_edit;
    vault_record_t orig;
    char title[VAULT_TITLE_MAX + 1];
    char username[VAULT_USERNAME_MAX + 1];
    char password[VAULT_PASSWORD_MAX + 1];
    bool title_locked;
    bool username_locked;
    int sel;
    int scroll;
    uint8_t origin;
} form_state_t;

/* 生成器 */
typedef enum {
    GEN_FROM_MENU = 0,
    GEN_FROM_FORM,
} gen_origin_t;

typedef struct {
    int len;
    bool upper;
    bool lower;
    bool digits;
    bool symbols;
    char result[GEN_MAX_LEN + 1];
    bool result_valid;
    bool revealed;
    uint64_t reveal_ms;
    int sel;
    int scroll;
    uint8_t origin;
} gen_state_t;

/* 发送流程来源 */
typedef enum {
    SEND_FROM_DETAIL = 0,
    SEND_FROM_GEN,
} send_origin_t;

/* ------------------------------ 全局状态 ------------------------------ */
static uint16_t s_fb[GFX_WIDTH * GFX_HEIGHT];
static uint8_t s_scr = SCR_BOOT;
static bool s_dirty = true;
static app_info_t s_info;
static bool s_prev_unlocked = false;

static char s_toast[96];
static uint64_t s_toast_until = 0;

/* 160x80 专用字号：9r 提示/标签，10r 正文，11b 列表/按钮，12b 页头/标题。 */
static const gfx_font_t *F9;
static const gfx_font_t *F10;
static const gfx_font_t *F11;
static const gfx_font_t *F12;

/* 保留消息页 */
static char s_msg_title[40];
static char s_msg_body[640];
static char s_msg_code[96];   /* 可选：错误码/阶段，绘制在正文之前，便于上报诊断 */
static bool s_msg_show_wait = false;
static const char *s_msg_btn[2];
static uint8_t s_msg_act[2];
static uint8_t s_msg_nbtn = 1;
static uint8_t s_msg_sel = 0;
static uint32_t s_msg_wait_shown = 0xFFFFFFFFu;

/* 确认对话框 */
static uint8_t s_dlg = DLG_NONE;
static char s_dlg_title[40];
static char s_dlg_body[320];
static char s_dlg_btn[2][16];
static uint8_t s_dlg_sel = 0;
static bool s_dlg_danger2 = false;

/* 顶层标签与列表 */
static uint8_t s_tab = TAB_ALL;
static int s_all_sel = 0, s_all_scroll = 0;
static int s_fav_sel = 0, s_fav_scroll = 0;
static int s_menu_sel = 0, s_menu_scroll = 0;
static char s_query[65];
static char (*s_results)[VAULT_ID_MAX + 1] = NULL;
static int s_result_count = 0, s_result_cap = 0;
static int s_result_sel = 0; /* 0 字段 1 清空 2+ 结果 */
static int s_result_scroll = 0;

/* 详情 */
static vault_record_t s_rec;
static bool s_rec_valid = false;
static char s_rec_id[VAULT_ID_MAX + 1];
static uint8_t s_detail_sub = 0; /* 0 信息 1 操作 */
static uint8_t s_detail_origin = TAB_ALL;
static int s_detail_search_pos = 0;
static int s_act_sel = 0, s_act_scroll = 0;
static ui_lines_t s_info_lines;
static int s_info_top = 0;
static int s_info_pw_line = 0;
static bool s_reveal = false;
static uint64_t s_reveal_ms = 0;

/* 锁定页 / 错误页 / 首次设置 */
static char s_lock_pw[VAULT_PASSWORD_MAX_LEN + 1];
static int s_lock_focus = 0; /* 0 字段 1 解锁按钮 */
static int s_fault_sel = 0;
static bool s_retrying_init = false;
/* 清除保险库流程的来源：锁定页/错误页/解锁后的菜单页。 */
enum { CLEAR_SRC_LOCK = 0, CLEAR_SRC_FAULT = 1, CLEAR_SRC_MENU = 2 };
static uint8_t s_clear_source = CLEAR_SRC_LOCK;
static int s_reset_sel = 0;
static int s_setup_step = 0; /* 0 输入 1 确认 2 警告 */
static int s_setup_focus = 0; /* 0 字段 1 动作 2 取消 */
static char s_setup_pw1[VAULT_PASSWORD_MAX_LEN + 1];
static char s_setup_pw2[VAULT_PASSWORD_MAX_LEN + 1];
static char s_setup_hint[96];
static int s_setup_warn_sel = 0;

/* 表单/生成器/键盘 */
static form_state_t s_form;
static gen_state_t s_gen;
static kb_state_t s_kb;

/* 蓝牙菜单/目标/配对 */
static ble_status_t s_bt;
static ble_target_info_t s_targets[BLE_TARGETS_MAX];
static int s_target_count = 0, s_targets_sel = 0, s_targets_scroll = 0;
static ble_target_info_t s_target_cur;
static bool s_target_cur_valid = false;
static int s_target_act_sel = 0;
static uint32_t s_bt_sig = 0;
static uint64_t s_pair_enter_ms = 0;
static uint64_t s_pair_success_ms = 0;
static uint64_t s_pair_result_ms = 0;
static ble_pair_result_t s_pair_last_result = BLE_PAIR_RESULT_NONE;
static bool s_pair_downgrade_shown = false;
static uint32_t s_pair_last_rem = 0xFFFFFFFFu;
static char s_btres_title[32];
static char s_btres_body[160];
static bool s_btres_ok = false;
static bool s_btres_connected = false;

/* 发送 */
static uint8_t s_send_action = BLE_ACTION_PASSWORD;
static uint8_t s_send_origin = SEND_FROM_DETAIL;
static uint64_t s_send_connect_ms = 0;
static uint64_t s_send_begin_ms = 0;
static int s_send_confirm_sel = 0;
static char s_send_target_name[BLE_TARGET_NAME_MAX + 1];
static uint32_t s_send_sig = 0;
static bool s_send_cancel_req = false;
static uint64_t s_send_cancel_ms = 0;
static uint8_t s_send_result = BLE_SEND_RESULT_NONE;

/* 管理 */
static int s_mgmt_entry_sel = 0;
static uint8_t s_mgmt_wifi_page = 0; /* 0 接入信息 1 关闭管理 */
static int s_mgmt_wifi_scroll = 0;
static uint32_t s_mgmt_remaining_shown = 0xFFFFFFFFu;

/* 设置 */
static int s_set_sel = 0, s_set_scroll = 0;
static int s_autolock_sel = 0;
static int s_pw_step = 0; /* 0 当前 1 新 2 确认 3 警告 */
static int s_pw_focus = 0; /* 0 字段 1 确认 2 取消 */
static char s_pw_cur[VAULT_PASSWORD_MAX_LEN + 1];
static char s_pw_new[VAULT_PASSWORD_MAX_LEN + 1];
static char s_pw_conf[VAULT_PASSWORD_MAX_LEN + 1];
static char s_pw_hint[96];
static int s_pw_warn_sel = 0;
static uint32_t s_storage_before_free = 0;
static int s_storage_sel = 0;
static int s_layout_sel = 0;

/* 静态超时/选项表 */
static const uint32_t s_autolock_opts[] = { 30, 60, 120, 300, 600 };
#define AUTOLOCK_OPT_COUNT ((int)(sizeof(s_autolock_opts) / sizeof(s_autolock_opts[0])))

/* ------------------------------ 前向声明 ------------------------------ */
static void on_locked(void);
static void ui_clear_sensitive(void);
static void lock_now(void);
static void enter_home_all(void);
static void go_home_tab(uint8_t tab, bool reset_tab);
static void open_reset_intro(uint8_t source);
static void msg_open(const char *title, const char *body, const char *b0, uint8_t a0,
                     const char *b1, uint8_t a1, bool show_wait);
static void msg_exec(uint8_t act);
static void dlg_close(void);
static void dlg_open(uint8_t kind, const char *title, const char *body,
                     const char *b0, const char *b1, bool danger2);
static void dlg_exec_confirm(void);
static void kb_open(kb_purpose_t purpose, uint8_t prev_scr, const char *title,
                    int cap, bool secret, bool has_reveal, const char *initial);
static void kb_close(void);
static void open_detail_rec(const vault_record_t *rec, uint8_t origin, int search_pos);
static void open_detail_by_index(size_t idx, uint8_t origin, int search_pos);
static void open_detail_by_id(const char *id, uint8_t origin, int search_pos);
static void build_info_lines(void);
static void close_detail(void);
static void form_open_new(uint8_t origin);
static void form_open_edit(uint8_t origin);
static void form_leave(void);
static void gen_open(uint8_t origin);
static void gen_leave(void);
static void gen_reroll(void);
static void search_free_results(void);
static void search_run(void);
static void bt_refresh_targets(void);
static void send_precheck(uint8_t action);
static void send_start_connect(void);
static void send_enter_confirm(void);
static void send_finish_to_origin(void);
static bool ui_text_ok(const char *text);

/* ------------------------------ 基础工具 ------------------------------ */
static inline uint64_t ui_now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static void secure_zero(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

static inline int clamp_i(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* 环形移动：在 count 个选项/行中按 step(+1/-1) 移动，首项向上到末项、末项向下回首项。 */
static int cycle_i(int cur, int step, int count)
{
    if (count <= 1) return 0;
    int v = cur % count;
    if (v < 0) v += count;
    v = (v + step) % count;
    if (v < 0) v += count;
    return v;
}

static bool ascii_printable(const char *s)
{
    if (s == NULL) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p > 0x7E) return false;
    }
    return true;
}

/* 当前 BLE 布局（English US）只保证可输入的字符集：可打印 ASCII。 */
static bool ui_text_ok(const char *text)
{
    return ascii_printable(text);
}

/* 标题/账号含非 ASCII 或控制字节时，板端只读（保留 PC/网页原值）。 */
static bool field_locked_for_board(const char *s)
{
    if (s == NULL) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p > 0x7E) return true;
    }
    return false;
}

/* 轻提示：约 2 秒，显示在底部提示区（不遮挡主体）。 */
static void ui_toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_toast, sizeof(s_toast), fmt, ap);
    va_end(ap);
    s_toast_until = ui_now_ms() + TOAST_MS;
    s_dirty = true;
}

static void ui_activity(void)
{
    app_notify_activity();
}

static void fmt_size(size_t bytes, char *out, size_t out_len)
{
    if (bytes >= 1024u * 1024u) {
        size_t mb = bytes / (1024u * 1024u);
        size_t frac = ((bytes % (1024u * 1024u)) * 100u) / (1024u * 1024u);
        snprintf(out, out_len, "%u.%02u MB", (unsigned)mb, (unsigned)frac);
    } else if (bytes >= 1024u) {
        size_t kb = bytes / 1024u;
        size_t frac = ((bytes % 1024u) * 10u) / 1024u;
        snprintf(out, out_len, "%u.%u KB", (unsigned)kb, (unsigned)frac);
    } else {
        snprintf(out, out_len, "%u B", (unsigned)bytes);
    }
}

/* 裁剪首尾 ASCII 空白（空格）后的标题是否为空。 */
static bool title_is_blank(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    while (*s) {
        if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') return false;
        s++;
    }
    return true;
}

/* ------------------------------ 行列表与换行 ------------------------------ */
static void lines_free(ui_lines_t *L)
{
    if (L->v) {
        for (int i = 0; i < L->n; i++) {
            if (L->v[i].text) {
                free(L->v[i].text);
            }
        }
        free(L->v);
    }
    L->v = NULL;
    L->n = 0;
    L->cap = 0;
}

static void lines_add(ui_lines_t *L, const char *text, size_t len, uint8_t style)
{
    if (L->n == L->cap) {
        int nc = L->cap ? L->cap * 2 : 24;
        ui_line_t *nv = (ui_line_t *)realloc(L->v, (size_t)nc * sizeof(ui_line_t));
        if (!nv) return;
        L->v = nv;
        L->cap = nc;
    }
    char *s = (char *)malloc(len + 1);
    if (!s) return;
    memcpy(s, text, len);
    s[len] = 0;
    L->v[L->n].text = s;
    L->v[L->n].label[0] = 0;
    L->v[L->n].style = style;
    L->n++;
}

/* 给自 first 起刚加入的首行设置字段标签。 */
static void line_set_label(ui_lines_t *L, int first, const char *label)
{
    if (first >= 0 && first < L->n) {
        snprintf(L->v[first].label, sizeof(L->v[first].label), "%s", label ? label : "");
    }
}

static const gfx_font_t *line_font(uint8_t style)
{
    return (style == LINE_LABEL) ? F9 : F10;
}

static void lines_wrap(ui_lines_t *L, const char *text, const gfx_font_t *font, int max_w, uint8_t style)
{
    char line[400];
    size_t ll = 0;
    int lw = 0;
    const unsigned char *p = (const unsigned char *)text;
    if (text == NULL || *p == 0) {
        lines_add(L, "空", 3, LINE_EMPTY);
        return;
    }
    while (*p) {
        if (*p == '\n') {
            lines_add(L, line, ll, style);
            ll = 0;
            lw = 0;
            p++;
            continue;
        }
        int n = 1;
        if ((*p & 0xE0) == 0xC0 && p[1]) n = 2;
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) n = 3;
        else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) n = 4;
        char cp[5];
        memcpy(cp, p, (size_t)n);
        cp[n] = 0;
        int cw = gfx_text_width(font, cp);
        int w = (cw > 0) ? cw : (n * 6);
        if (ll > 0 && lw + w > max_w) {
            lines_add(L, line, ll, style);
            ll = 0;
            lw = 0;
        }
        if (ll + (size_t)n < sizeof(line)) {
            memcpy(line + ll, p, (size_t)n);
            ll += (size_t)n;
            lw += w;
        }
        p += n;
    }
    if (ll > 0) {
        lines_add(L, line, ll, style);
    }
}

/* ------------------------------ 绘图基础 ------------------------------ */
static void fb_fill(int x, int y, int w, int h, gfx_color_t c)
{
    gfx_fill_rect(s_fb, x, y, w, h, c);
}

static void fb_round(int x, int y, int w, int h, int r, gfx_color_t c)
{
    gfx_fill_round_rect(s_fb, (float)x, (float)y, (float)w, (float)h, (float)r, c);
}

static void txt(int x, int y, const char *t, const gfx_font_t *f, gfx_color_t c)
{
    gfx_text(s_fb, x, y, t, f, c);
}

static void txt_fit(int x, int y, int max_w, const char *t, const gfx_font_t *f, gfx_color_t c)
{
    gfx_text_fit(s_fb, x, y, max_w, t, f, c);
}

static void txt_right(int x_right, int y, const char *t, const gfx_font_t *f, gfx_color_t c)
{
    gfx_text_aligned(s_fb, x_right, y, t, f, c, GFX_ALIGN_RIGHT);
}

static void txt_center(int cx, int y, const char *t, const gfx_font_t *f, gfx_color_t c)
{
    gfx_text_aligned(s_fb, cx, y, t, f, c, GFX_ALIGN_CENTER);
}

static void draw_header(const char *title, const char *right)
{
    fb_fill(0, 0, SCR_W, HDR_H, COL_HEADER);
    int rw = (right && right[0]) ? (gfx_text_width(F9, right) + 5) : 0;
    txt_fit(4, 0, SCR_W - 8 - rw, title, F12, COL_TEXT);
    if (rw) {
        txt_right(SCR_W - 4, 1, right, F9, COL_ACCENT);
    }
    fb_fill(0, HDR_H - 1, SCR_W, 1, COL_LINE);
}

static void draw_footer(const char *hint)
{
    fb_fill(0, FOOT_Y, SCR_W, SCR_H - FOOT_Y, COL_HEADER);
    fb_fill(0, FOOT_Y, SCR_W, 1, COL_LINE);
    if (s_toast[0] && ui_now_ms() < s_toast_until) {
        fb_fill(0, FOOT_Y + 1, SCR_W, FOOT_H - 1, COL_ACCENT_DK);
        txt_fit(4, FOOT_Y + 2, SCR_W - 8, s_toast, F9, COL_TEXT);
    } else {
        txt_fit(4, FOOT_Y + 2, SCR_W - 8, hint, F9, COL_MUTED);
    }
}

static void draw_tab_bar(void)
{
    static const char *names[TAB_COUNT] = { "全部", "收藏", "搜索", "菜单" };
    fb_fill(0, 0, SCR_W, HDR_H, COL_HEADER);
    for (int i = 0; i < TAB_COUNT; i++) {
        int cx = i * (SCR_W / TAB_COUNT) + (SCR_W / TAB_COUNT) / 2;
        txt_center(cx, 0, names[i], F10, (i == s_tab) ? COL_TEXT : COL_MUTED);
        if (i == s_tab) {
            fb_round(cx - 12, 12, 24, 2, 1, COL_ACCENT);
        }
    }
    fb_fill(0, HDR_H - 1, SCR_W, 1, COL_LINE);
}

/* 右侧纵向滚动条：仅在 total > visible 时显示。 */
static void draw_scrollbar(int x, int y, int h, int top, int total, int visible, gfx_color_t c)
{
    if (total <= visible || visible <= 0 || h <= 0) return;
    fb_fill(x, y, 2, h, COL_LINE);
    int th = h * visible / total;
    if (th < 4) th = 4;
    if (th > h) th = h;
    int max_top = total - visible;
    if (max_top < 1) max_top = 1;
    int ty = y + (h - th) * clamp_i(top, 0, max_top) / max_top;
    fb_fill(x, ty, 2, th, c);
}

/* 两个按钮（或单按钮）的横向按钮组；y 为按钮顶边。 */
static void draw_buttons(const char *const labels[2], int n, int sel, int y, bool danger2)
{
    if (n <= 0) return;
    if (n == 1) {
        fb_round(40, y, 80, 14, 3, COL_ACCENT);
        txt_center(80, y + 2, labels[0], F9, COL_TEXT);
        return;
    }
    const int w = 72, h = 14;
    for (int i = 0; i < 2; i++) {
        int x = i == 0 ? 6 : (SCR_W - 6 - w);
        bool focused = (i == sel);
        gfx_color_t bg = focused ? ((i == 1 && danger2) ? COL_DANGER : COL_ACCENT) : COL_PANEL_HI;
        fb_round(x, y, w, h, 3, bg);
        txt_center(x + w / 2, y + 2, labels[i], F9, focused ? COL_TEXT : COL_MUTED);
    }
}

static void draw_selection_row(int x, int y, int w, int h, bool selected)
{
    if (!selected) return;
    fb_round(x, y, w, h, 3, COL_SELECT);
    fb_fill(x, y + 2, 2, h - 4, COL_ACCENT);
}

/* 阻塞进度页：直接刷新到屏并等待一次，期间不处理按键。 */
static void draw_blocking(const char *title, const char *sub)
{
    fb_fill(0, 0, SCR_W, SCR_H, COL_BG);
    fb_round(12, 18, 136, 46, 5, COL_PANEL);
    txt_center(80, 26, title, F12, COL_TEXT);
    if (sub && sub[0]) {
        txt_center(80, 43, sub, F9, COL_MUTED);
    }
    fb_round(28, 55, 104, 4, 2, COL_ACCENT_DK);
    fb_round(28, 55, 52, 4, 2, COL_ACCENT);
    (void)display_flush(s_fb);
    (void)display_wait_flush(200u);
}

/* 确认对话框：覆盖画面（含页脚），按钮默认选中左侧保护项。 */
static void draw_dialog(void)
{
    ui_lines_t L;
    memset(&L, 0, sizeof(L));
    const int x = 4, y = 4, w = 152, h = 72;
    /* 先盖住底层页面（含页脚），避免对话框边缘透出旧文字。 */
    fb_fill(0, 0, SCR_W, SCR_H, COL_BG);
    fb_round(x, y, w, h, 5, COL_PANEL);
    txt_fit(x + 5, y + 2, w - 10, s_dlg_title, F10, COL_WARN);
    fb_fill(x + 4, y + 16, w - 8, 1, COL_LINE);
    lines_wrap(&L, s_dlg_body, F9, w - 12, LINE_VALUE);
    int ty = y + 18;
    for (int i = 0; i < L.n && i < 3; i++) {
        txt_fit(x + 5, ty, w - 10, L.v[i].text, F9, COL_TEXT);
        ty += 12;
    }
    lines_free(&L);
    const char *labels[2] = { s_dlg_btn[0], s_dlg_btn[1] };
    const int bw = 68, bh = 14, by = y + h - 18;
    for (int i = 0; i < 2; i++) {
        int bx = i == 0 ? (x + 4) : (x + w - 4 - bw);
        bool focused = (i == s_dlg_sel);
        gfx_color_t bg = focused ? ((i == 1 && s_dlg_danger2) ? COL_DANGER : COL_ACCENT) : COL_PANEL_HI;
        fb_round(bx, by, bw, bh, 3, bg);
        txt_center(bx + bw / 2, by + 2, labels[i], F9, focused ? COL_TEXT : COL_MUTED);
    }
}

/* 消息页：正文最多 4 行（F9，行距 12），按钮占页脚位置，按键提示写在页头右侧。 */
static void draw_msg(void)
{
    fb_fill(0, 0, SCR_W, SCR_H, COL_BG);
    draw_header(s_msg_title, s_msg_nbtn == 2 ? "←→ 中键" : "中键");
    ui_lines_t L;
    memset(&L, 0, sizeof(L));
    if (s_msg_code[0]) lines_wrap(&L, s_msg_code, F9, SCR_W - 12, LINE_VALUE);
    lines_wrap(&L, s_msg_body, F9, SCR_W - 12, LINE_VALUE);
    if (s_msg_show_wait) {
        uint32_t w = app_unlock_wait_remaining_s();
        if (w > 0) {
            char b[48];
            snprintf(b, sizeof(b), "请等待 %u 秒后再试。", (unsigned)w);
            lines_wrap(&L, b, F9, SCR_W - 12, LINE_VALUE);
        }
    }
    int ty = 16;
    for (int i = 0; i < L.n && i < 4; i++) {
        txt_fit(6, ty, SCR_W - 12, L.v[i].text, F9, COL_TEXT);
        ty += 12;
    }
    lines_free(&L);
    draw_buttons(s_msg_btn, s_msg_nbtn, s_msg_sel, FOOT_Y, false);
}
/* ------------------------------ 屏幕键盘键位表（160x80，10 槽位 × 5 行） ------------------------------ */
#define KB_CH(c) { KBK_CHAR, 1, (c), NULL }
#define KB_CH2(c) { KBK_CHAR, 2, (c), NULL }
#define KB_FN(k, lbl, sp) { (k), (sp), 0, (lbl) }

static const kb_cell_t s_kb_alpha_row0[] = {
    KB_CH('q'), KB_CH('w'), KB_CH('e'), KB_CH('r'), KB_CH('t'), KB_CH('y'), KB_CH('u'), KB_CH('i'), KB_CH('o'), KB_CH('p'),
};
static const kb_cell_t s_kb_alpha_row1[] = {
    KB_CH('a'), KB_CH('s'), KB_CH('d'), KB_CH('f'), KB_CH('g'), KB_CH('h'), KB_CH('j'), KB_CH('k'), KB_CH2('l'),
};
static const kb_cell_t s_kb_alpha_row2[] = {
    KB_FN(KBK_CASE, "大小写", 3),
    KB_CH('z'), KB_CH('x'), KB_CH('c'), KB_CH('v'), KB_CH('b'), KB_CH('n'), KB_CH('m'),
};
static const kb_cell_t s_kb_sym1_row0[] = {
    KB_CH('1'), KB_CH('2'), KB_CH('3'), KB_CH('4'), KB_CH('5'), KB_CH('6'), KB_CH('7'), KB_CH('8'), KB_CH('9'), KB_CH('0'),
};
static const kb_cell_t s_kb_sym1_row1[] = {
    KB_CH('!'), KB_CH('@'), KB_CH('#'), KB_CH('$'), KB_CH('%'), KB_CH('^'), KB_CH('&'), KB_CH('*'), KB_CH('('), KB_CH(')'),
};
static const kb_cell_t s_kb_sym1_row2[] = {
    KB_CH('-'), KB_CH('_'), KB_CH('='), KB_CH('+'), KB_CH('['), KB_CH(']'), KB_CH('{'), KB_CH('}'), KB_CH('\\'), KB_CH('|'),
};
static const kb_cell_t s_kb_sym2_row0[] = {
    KB_CH('\''), KB_CH('"'), KB_CH('\x60'), KB_CH('~'), KB_CH(';'), KB_CH(':'), KB_CH('<'), KB_CH('>'), KB_CH('.'), KB_CH(','),
};
static const kb_cell_t s_kb_sym2_row1[] = {
    KB_CH('/'), KB_CH('?'), KB_CH('@'), KB_CH('#'), KB_CH('$'), KB_CH('%'), KB_CH('&'), KB_CH('*'), KB_CH('('), KB_CH(')'),
};
static const kb_cell_t s_kb_sym2_row2[] = {
    KB_CH('-'), KB_CH('_'), KB_CH('='), KB_CH('+'), KB_CH('['), KB_CH(']'), KB_CH('{'), KB_CH('}'), KB_CH('^'), KB_CH('~'),
};
static const kb_cell_t s_kb_func_r3[] = {
    KB_FN(KBK_DEL, "删除", 2), KB_FN(KBK_SPACE, "空格", 3), KB_FN(KBK_PAGE, "切页", 2), KB_FN(KBK_SYMBOL, "符号", 3),
};
static const kb_cell_t s_kb_func_r4_plain[] = {
    KB_FN(KBK_DONE, "完成", 5), KB_FN(KBK_CANCEL, "取消", 5),
};
static const kb_cell_t s_kb_func_r4_reveal[] = {
    KB_FN(KBK_DONE, "完成", 4), KB_FN(KBK_CANCEL, "取消", 3), KB_FN(KBK_REVEAL, "显示", 3),
};
#define KB_FUNC_R3_COUNT 4
#define KB_FUNC_R4_PLAIN_COUNT 2
#define KB_FUNC_R4_REVEAL_COUNT 3

static const kb_row_t s_kb_pages[3][3] = {
    { { s_kb_alpha_row0, 10 }, { s_kb_alpha_row1, 9 }, { s_kb_alpha_row2, 8 } },
    { { s_kb_sym1_row0, 10 }, { s_kb_sym1_row1, 10 }, { s_kb_sym1_row2, 10 } },
    { { s_kb_sym2_row0, 10 }, { s_kb_sym2_row1, 10 }, { s_kb_sym2_row2, 10 } },
};

static const kb_cell_t *kb_row_cells(int page, int row, int *count)
{
    if (row == 3) {
        *count = KB_FUNC_R3_COUNT;
        return s_kb_func_r3;
    }
    if (row == 4) {
        if (s_kb.has_reveal) {
            *count = KB_FUNC_R4_REVEAL_COUNT;
            return s_kb_func_r4_reveal;
        }
        *count = KB_FUNC_R4_PLAIN_COUNT;
        return s_kb_func_r4_plain;
    }
    if (page < 0 || page > 2) page = 0;
    if (row < 0 || row > 2) row = 0;
    *count = s_kb_pages[page][row].count;
    return s_kb_pages[page][row].cells;
}

/* ------------------------------ 阻塞调用与流程函数前向声明 ------------------------------ */
static void do_unlock(void);
static void do_create_vault(void);
static void do_destroy_vault(void);
static void do_compact(void);
static void do_save_record(void);
static void do_toggle_favorite(void);
static void do_delete_record(void);
static void do_clear_records(void);
static void do_change_password(void);
static void do_mgmt_start(uint8_t mode);
static void do_mgmt_stop(void);
static void do_pair_start(void);
static void do_forget_target(void);
static void do_set_current(void);
static void do_reconnect(void);
static void bt_enter_menu(void);
static void send_return_to_origin(void);
static void send_start_connect(void);
static void mgmt_return_status(void);
static void pw_reset_and_open_current(void);
static void open_autolock(void);
static void do_form_discard(void);
static void do_kb_commit(void);
static void pair_wait_enter(void);

static void keys_drain(void)
{
    key_event_t ev;
    while (keys_poll(&ev)) {
        /* 阻塞操作期间丢弃按键 */
    }
}

static void blocking_begin(const char *title, const char *sub)
{
    keys_drain();
    draw_blocking(title, sub);
}

static void blocking_end(void)
{
    keys_drain();
    s_dirty = true;
}

static void copy_str(char *dst, size_t dst_size, const char *src)
{
    if (dst_size == 0) return;
    snprintf(dst, dst_size, "%s", src ? src : "");
}

/* ------------------------------ 搜索 ------------------------------ */
static void search_free_results(void)
{
    if (s_results) {
        free(s_results);
        s_results = NULL;
    }
    s_result_count = 0;
    s_result_cap = 0;
    s_result_scroll = 0;
}

/* ASCII 大小写不敏感的子串查找；hay 可以是 UTF-8（中文中的 ASCII 子串也命中）。 */
static bool ascii_contains_ci(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (nl == 0) return true;
    for (size_t i = 0; hay[i]; i++) {
        size_t j = 0;
        while (j < nl && hay[i + j]) {
            unsigned char a = (unsigned char)hay[i + j];
            unsigned char b = (unsigned char)needle[j];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
            if (a != b) break;
            j++;
        }
        if (j == nl) return true;
    }
    return false;
}

/* 搜索范围：标题/账号/网址/分类标签；不搜密码与备注。 */
static void search_run(void)
{
    search_free_results();
    if (s_query[0] == 0) return;
    size_t n = vault_count();
    for (size_t i = 0; i < n; i++) {
        vault_index_t idx;
        if (vault_index_get(i, &idx) != VAULT_OK || idx.corrupt) continue;
        vault_record_t *rec = (vault_record_t *)malloc(sizeof(*rec));
        if (!rec) continue;
        if (vault_read_at(i, rec) == VAULT_OK) {
            bool hit = ascii_contains_ci(rec->title, s_query) || ascii_contains_ci(rec->username, s_query) ||
                       ascii_contains_ci(rec->url, s_query) || ascii_contains_ci(rec->tags, s_query);
            if (hit) {
                if (s_result_count == s_result_cap) {
                    int nc = s_result_cap ? s_result_cap * 2 : 8;
                    void *nv = realloc(s_results, (size_t)nc * sizeof(*s_results));
                    if (nv) {
                        s_results = (char(*)[VAULT_ID_MAX + 1])nv;
                        s_result_cap = nc;
                    }
                }
                if (s_result_count < s_result_cap) {
                    copy_str(s_results[s_result_count], VAULT_ID_MAX + 1, rec->id);
                    s_result_count++;
                }
            }
        }
        secure_zero(rec, sizeof(*rec));
        free(rec);
    }
    s_result_scroll = 0;
}

/* ------------------------------ 列表辅助 ------------------------------ */
static int home_fav_count(void)
{
    int c = 0;
    size_t n = vault_count();
    for (size_t i = 0; i < n; i++) {
        vault_index_t idx;
        if (vault_index_get(i, &idx) == VAULT_OK && idx.favorite) c++;
    }
    return c;
}

static bool fav_vault_index_at(int pos, size_t *out_i, vault_index_t *out_idx)
{
    int c = 0;
    size_t n = vault_count();
    for (size_t i = 0; i < n; i++) {
        vault_index_t idx;
        if (vault_index_get(i, &idx) != VAULT_OK) continue;
        if (!idx.favorite) continue;
        if (c == pos) {
            if (out_i) *out_i = i;
            if (out_idx) *out_idx = idx;
            return true;
        }
        c++;
    }
    return false;
}

static void list_scroll_adjust(int sel, int *scroll, int count, int rows)
{
    if (count <= rows) {
        *scroll = 0;
        return;
    }
    if (sel < *scroll) *scroll = sel;
    if (sel >= *scroll + rows) *scroll = sel - rows + 1;
    *scroll = clamp_i(*scroll, 0, count - rows);
}

/* ------------------------------ 敏感状态清理与锁定 ------------------------------ */
static void setup_clear(void)
{
    secure_zero(s_setup_pw1, sizeof(s_setup_pw1));
    secure_zero(s_setup_pw2, sizeof(s_setup_pw2));
    secure_zero(s_setup_hint, sizeof(s_setup_hint));
    s_setup_step = 0;
    s_setup_focus = 0;
    s_setup_warn_sel = 0;
}

static void pw_clear_state(void)
{
    secure_zero(s_pw_cur, sizeof(s_pw_cur));
    secure_zero(s_pw_new, sizeof(s_pw_new));
    secure_zero(s_pw_conf, sizeof(s_pw_conf));
    secure_zero(s_pw_hint, sizeof(s_pw_hint));
    s_pw_step = 0;
    s_pw_focus = 0;
    s_pw_warn_sel = 0;
}

static void ui_clear_sensitive(void)
{
    lines_free(&s_info_lines);
    s_info_top = 0;
    s_info_pw_line = 0;
    secure_zero(&s_rec, sizeof(s_rec));
    s_rec_valid = false;
    s_rec_id[0] = 0;
    search_free_results();
    secure_zero(s_query, sizeof(s_query));
    s_result_sel = 0;
    s_result_scroll = 0;
    secure_zero(&s_form, sizeof(s_form));
    secure_zero(&s_gen, sizeof(s_gen));
    secure_zero(&s_kb, sizeof(s_kb));
    s_kb.active = false;
    setup_clear();
    pw_clear_state();
    secure_zero(s_lock_pw, sizeof(s_lock_pw));
    s_lock_focus = 0;
    s_fault_sel = 0;
    s_retrying_init = false;
    s_clear_source = CLEAR_SRC_LOCK;
    s_reset_sel = 0;
    s_target_count = 0;
    s_targets_sel = 0;
    s_targets_scroll = 0;
    secure_zero(&s_target_cur, sizeof(s_target_cur));
    s_target_cur_valid = false;
    s_target_act_sel = 0;
    secure_zero(s_send_target_name, sizeof(s_send_target_name));
    s_send_action = BLE_ACTION_PASSWORD;
    s_send_origin = SEND_FROM_DETAIL;
    s_send_connect_ms = 0;
    s_send_begin_ms = 0;
    s_send_confirm_sel = 0;
    s_send_sig = 0;
    s_send_cancel_req = false;
    s_send_cancel_ms = 0;
    s_send_result = BLE_SEND_RESULT_NONE;
    s_pair_enter_ms = 0;
    s_pair_success_ms = 0;
    s_pair_result_ms = 0;
    s_pair_last_result = BLE_PAIR_RESULT_NONE;
    s_pair_downgrade_shown = false;
    s_btres_title[0] = 0;
    s_btres_body[0] = 0;
    s_btres_ok = false;
    s_btres_connected = false;
    s_reveal = false;
    s_reveal_ms = 0;
    s_dlg = DLG_NONE;
    s_dlg_sel = 0;
    s_dlg_title[0] = 0;
    s_dlg_body[0] = 0;
    s_dlg_btn[0][0] = 0;
    s_dlg_btn[1][0] = 0;
    s_dlg_danger2 = false;
    s_msg_title[0] = 0;
    s_msg_body[0] = 0;
    s_msg_code[0] = 0;
    s_msg_nbtn = 1;
    s_msg_sel = 0;
    s_msg_show_wait = false;
    s_msg_btn[0] = NULL;
    s_msg_btn[1] = NULL;
    s_msg_act[0] = ACT_NONE;
    s_msg_act[1] = ACT_NONE;
    s_mgmt_entry_sel = 0;
    s_mgmt_wifi_page = 0;
    s_mgmt_wifi_scroll = 0;
    s_mgmt_remaining_shown = 0xFFFFFFFFu;
    s_storage_sel = 0;
    s_storage_before_free = 0;
    s_autolock_sel = 0;
    s_layout_sel = 0;
    s_set_sel = 0;
    s_set_scroll = 0;
    s_toast[0] = 0;
    s_toast_until = 0;
}

static void on_locked(void)
{
    ui_clear_sensitive();
    s_tab = TAB_ALL;
    s_all_sel = 0;
    s_all_scroll = 0;
    s_fav_sel = 0;
    s_fav_scroll = 0;
    s_menu_sel = 0;
    s_menu_scroll = 0;
    if (s_info.vault_fault) {
        s_scr = SCR_FAULT;
    } else if (!s_info.vault_exists) {
        s_scr = SCR_WELCOME;
    } else {
        s_scr = SCR_LOCK;
    }
    s_prev_unlocked = false;
    s_dirty = true;
}

static void lock_now(void)
{
    app_lock();
    app_get_info(&s_info);
    on_locked();
}

/* ------------------------------ 顶层标签 ------------------------------ */
static void go_home_tab(uint8_t tab, bool reset_tab)
{
    if (tab >= TAB_COUNT) tab = TAB_ALL;
    if (s_tab == TAB_SEARCH && tab != TAB_SEARCH) {
        s_query[0] = 0;
        search_free_results();
    }
    s_tab = tab;
    if (reset_tab) {
        if (tab == TAB_ALL) {
            s_all_sel = 0;
            s_all_scroll = 0;
        } else if (tab == TAB_FAV) {
            s_fav_sel = 0;
            s_fav_scroll = 0;
        } else if (tab == TAB_SEARCH) {
            s_query[0] = 0;
            search_free_results();
            s_result_sel = 0;
            s_result_scroll = 0;
        } else {
            s_menu_sel = 0;
            s_menu_scroll = 0;
        }
    }
    s_scr = SCR_HOME;
    s_dirty = true;
}

static void enter_home_all(void)
{
    go_home_tab(TAB_ALL, true);
}

/* ------------------------------ 详情 ------------------------------ */
/* 详情信息区的值列宽度：标签列 x=4..40，值列 x=42..154。 */
#define INFO_VAL_X 42
#define INFO_VAL_W (SCR_W - 6 - INFO_VAL_X)

static void info_add(ui_lines_t *L, const char *label, const char *text, uint8_t style)
{
    int first = L->n;
    lines_wrap(L, text, F10, INFO_VAL_W, style);
    line_set_label(L, first, label);
}

static void info_add_plain(ui_lines_t *L, const char *label, const char *text, uint8_t style)
{
    int first = L->n;
    lines_add(L, text, strlen(text), style);
    line_set_label(L, first, label);
}

static void build_info_lines(void)
{
    if (!s_rec_valid) return;
    lines_free(&s_info_lines);
    s_info_pw_line = 0;
    info_add(&s_info_lines, "标题", s_rec.title, LINE_VALUE);
    info_add(&s_info_lines, "账号", s_rec.username, LINE_VALUE);
    s_info_pw_line = s_info_lines.n;
    if (s_rec.password[0] == 0) {
        info_add(&s_info_lines, "密码", "", LINE_EMPTY);
    } else if (s_reveal) {
        info_add(&s_info_lines, "密码", s_rec.password, LINE_VALUE);
    } else {
        info_add_plain(&s_info_lines, "密码", "••••••••", LINE_VALUE);
    }
    info_add(&s_info_lines, "网址", s_rec.url, LINE_VALUE);
    info_add(&s_info_lines, "分类标签", s_rec.tags, LINE_VALUE);
    if (s_rec.favorite) {
        info_add_plain(&s_info_lines, "收藏状态", "已收藏", LINE_VALUE);
    } else {
        info_add_plain(&s_info_lines, "收藏状态", "未收藏", LINE_EMPTY);
    }
    info_add(&s_info_lines, "备注", s_rec.notes, LINE_VALUE);
}

static void open_detail_rec(const vault_record_t *rec, uint8_t origin, int search_pos)
{
    s_reveal = false;
    secure_zero(&s_rec, sizeof(s_rec));
    s_rec = *rec;
    s_rec_valid = true;
    copy_str(s_rec_id, sizeof(s_rec_id), rec->id);
    s_detail_sub = 0;
    s_detail_origin = origin;
    s_detail_search_pos = search_pos;
    s_act_sel = 0;
    s_act_scroll = 0;
    s_info_top = 0;
    build_info_lines();
    s_scr = SCR_DETAIL;
    s_dirty = true;
}

static void open_detail_by_index(size_t idx, uint8_t origin, int search_pos)
{
    vault_index_t vi;
    if (vault_index_get(idx, &vi) != VAULT_OK) {
        ui_toast("读取失败，请重试");
        return;
    }
    if (vi.corrupt) {
        ui_toast("记录已损坏，无法打开");
        return;
    }
    vault_record_t *rec = (vault_record_t *)malloc(sizeof(*rec));
    if (!rec) {
        ui_toast("内存不足，无法打开");
        return;
    }
    vault_err_t err = vault_read_at(idx, rec);
    if (err == VAULT_ERR_CORRUPT) {
        ui_toast("记录已损坏，无法打开");
    } else if (err != VAULT_OK) {
        ui_toast("读取失败，请重试");
    } else {
        open_detail_rec(rec, origin, search_pos);
    }
    secure_zero(rec, sizeof(*rec));
    free(rec);
}

static void open_detail_by_id(const char *id, uint8_t origin, int search_pos)
{
    vault_record_t *rec = (vault_record_t *)malloc(sizeof(*rec));
    if (!rec) {
        ui_toast("内存不足，无法打开");
        return;
    }
    vault_err_t err = vault_get(id, rec);
    if (err == VAULT_ERR_CORRUPT) {
        ui_toast("记录已损坏，无法打开");
    } else if (err != VAULT_OK) {
        ui_toast("读取失败，请重试");
    } else {
        open_detail_rec(rec, origin, search_pos);
    }
    secure_zero(rec, sizeof(*rec));
    free(rec);
}

static void close_detail(void)
{
    uint8_t origin = s_detail_origin;
    int search_pos = s_detail_search_pos;
    lines_free(&s_info_lines);
    s_info_top = 0;
    s_info_pw_line = 0;
    s_reveal = false;
    s_reveal_ms = 0;
    s_rec_valid = false;
    secure_zero(&s_rec, sizeof(s_rec));
    s_rec_id[0] = 0;
    s_scr = SCR_HOME;
    if (origin == TAB_FAV) {
        s_tab = TAB_FAV;
        int c = home_fav_count();
        s_fav_sel = clamp_i(s_fav_sel, 0, c > 0 ? c - 1 : 0);
        list_scroll_adjust(s_fav_sel, &s_fav_scroll, c, LIST_ROWS);
    } else if (origin == TAB_SEARCH) {
        s_tab = TAB_SEARCH;
        search_run();
        if (s_result_count <= 0) {
            s_result_sel = s_query[0] ? 1 : 0;
            s_result_scroll = 0;
        } else {
            int pos = clamp_i(search_pos, 0, s_result_count - 1);
            s_result_sel = 2 + pos;
            s_result_scroll = clamp_i(pos - (SEARCH_ROWS - 1), 0, s_result_count > SEARCH_ROWS ? s_result_count - SEARCH_ROWS : 0);
        }
    } else {
        s_tab = TAB_ALL;
        int c = (int)vault_count();
        s_all_sel = clamp_i(s_all_sel, 0, c > 0 ? c - 1 : 0);
        list_scroll_adjust(s_all_sel, &s_all_scroll, c, LIST_ROWS);
    }
    s_dirty = true;
}

/* ------------------------------ 表单 ------------------------------ */
static bool form_is_dirty(void)
{
    if (!s_form.active) return false;
    if (!s_form.is_edit) {
        return s_form.title[0] != 0 || s_form.username[0] != 0 || s_form.password[0] != 0;
    }
    return strcmp(s_form.title, s_form.orig.title) != 0 ||
           strcmp(s_form.username, s_form.orig.username) != 0 ||
           strcmp(s_form.password, s_form.orig.password) != 0;
}

static void form_open_new(uint8_t origin)
{
    secure_zero(&s_form, sizeof(s_form));
    s_form.active = true;
    s_form.is_edit = false;
    s_form.origin = origin;
    s_form.sel = 0;
    s_form.scroll = 0;
    s_reveal = false;
    s_scr = SCR_FORM;
    s_dirty = true;
}

static void form_open_edit(uint8_t origin)
{
    if (!s_rec_valid) return;
    secure_zero(&s_form, sizeof(s_form));
    s_form.active = true;
    s_form.is_edit = true;
    s_form.orig = s_rec;
    copy_str(s_form.title, sizeof(s_form.title), s_rec.title);
    copy_str(s_form.username, sizeof(s_form.username), s_rec.username);
    copy_str(s_form.password, sizeof(s_form.password), s_rec.password);
    s_form.title_locked = field_locked_for_board(s_rec.title);
    s_form.username_locked = field_locked_for_board(s_rec.username);
    s_form.origin = origin;
    s_form.sel = 0;
    s_form.scroll = 0;
    s_reveal = false;
    s_scr = SCR_FORM;
    s_dirty = true;
}

static void do_form_discard(void)
{
    uint8_t origin = s_form.origin;
    bool was_edit = s_form.is_edit;
    secure_zero(&s_form, sizeof(s_form));
    s_reveal = false;
    if (origin == FORM_FROM_GEN) {
        s_scr = SCR_GENERATOR;
    } else if (was_edit && origin == FORM_FROM_DETAIL && s_rec_valid) {
        s_reveal = false;
        build_info_lines();
        s_scr = SCR_DETAIL;
    } else if (origin == FORM_FROM_MENU) {
        go_home_tab(TAB_MENU, false);
    } else {
        go_home_tab(TAB_ALL, false);
        s_all_sel = 0;
        s_all_scroll = 0;
    }
    s_dirty = true;
}

static void form_leave(void)
{
    if (form_is_dirty()) {
        dlg_open(DLG_FORM_DISCARD, "放弃更改", "放弃未保存的更改并返回？", "继续编辑", "放弃", true);
    } else {
        do_form_discard();
    }
}

/* ------------------------------ 生成器 ------------------------------ */
static const char GEN_SET_UPPER[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char GEN_SET_LOWER[] = "abcdefghijklmnopqrstuvwxyz";
static const char GEN_SET_DIGITS[] = "0123456789";
static const char GEN_SET_SYMBOLS[] = "!@#$%^&*()-_=+[]{}:;,.?/";

static char gen_pick(const char *set)
{
    size_t n = strlen(set);
    if (n == 0) return 'a';
    return set[esp_random() % (uint32_t)n];
}

static bool gen_has_class(void)
{
    return s_gen.upper || s_gen.lower || s_gen.digits || s_gen.symbols;
}

static void gen_reroll(void)
{
    if (!gen_has_class()) return;
    char pool[112];
    size_t pl = 0;
    if (s_gen.upper) { memcpy(pool + pl, GEN_SET_UPPER, strlen(GEN_SET_UPPER)); pl += strlen(GEN_SET_UPPER); }
    if (s_gen.lower) { memcpy(pool + pl, GEN_SET_LOWER, strlen(GEN_SET_LOWER)); pl += strlen(GEN_SET_LOWER); }
    if (s_gen.digits) { memcpy(pool + pl, GEN_SET_DIGITS, strlen(GEN_SET_DIGITS)); pl += strlen(GEN_SET_DIGITS); }
    if (s_gen.symbols) { memcpy(pool + pl, GEN_SET_SYMBOLS, strlen(GEN_SET_SYMBOLS)); pl += strlen(GEN_SET_SYMBOLS); }
    pool[pl] = 0;
    int len = clamp_i(s_gen.len, GEN_MIN_LEN, GEN_MAX_LEN);
    char out[GEN_MAX_LEN + 1];
    int pos = 0;
    if (s_gen.upper) out[pos++] = gen_pick(GEN_SET_UPPER);
    if (s_gen.lower) out[pos++] = gen_pick(GEN_SET_LOWER);
    if (s_gen.digits) out[pos++] = gen_pick(GEN_SET_DIGITS);
    if (s_gen.symbols) out[pos++] = gen_pick(GEN_SET_SYMBOLS);
    while (pos < len) {
        out[pos++] = gen_pick(pool);
    }
    for (int i = len - 1; i > 0; i--) {
        int j = (int)(esp_random() % (uint32_t)(i + 1));
        char t = out[i];
        out[i] = out[j];
        out[j] = t;
    }
    out[len] = 0;
    memcpy(s_gen.result, out, (size_t)len + 1);
    secure_zero(out, sizeof(out));
    secure_zero(pool, sizeof(pool));
    s_gen.result_valid = true;
    s_gen.revealed = false;
    s_gen.reveal_ms = 0;
}

static void gen_open(uint8_t origin)
{
    secure_zero(&s_gen, sizeof(s_gen));
    s_gen.origin = origin;
    s_gen.len = GEN_DEFAULT_LEN;
    s_gen.upper = true;
    s_gen.lower = true;
    s_gen.digits = true;
    s_gen.symbols = false;
    s_gen.sel = 0;
    s_gen.scroll = 0;
    gen_reroll();
    s_scr = SCR_GENERATOR;
    s_dirty = true;
}

static void gen_leave(void)
{
    uint8_t origin = s_gen.origin;
    secure_zero(&s_gen, sizeof(s_gen));
    if (origin == GEN_FROM_FORM) {
        s_form.sel = 2;
        s_scr = SCR_FORM;
    } else {
        go_home_tab(TAB_MENU, false);
    }
    s_dirty = true;
}

/* ------------------------------ 屏幕键盘状态 ------------------------------ */
static void kb_open(kb_purpose_t purpose, uint8_t prev_scr, const char *title, int cap, bool secret, bool has_reveal, const char *initial)
{
    secure_zero(&s_kb, sizeof(s_kb));
    s_kb.purpose = purpose;
    s_kb.active = true;
    s_kb.secret = secret;
    s_kb.has_reveal = has_reveal;
    s_kb.prev_scr = prev_scr;
    copy_str(s_kb.title, sizeof(s_kb.title), title);
    s_kb.cap = clamp_i(cap, 1, VAULT_TITLE_MAX);
    if (initial) {
        copy_str(s_kb.buf, sizeof(s_kb.buf), initial);
        s_kb.len = (int)strlen(s_kb.buf);
        if (s_kb.len > s_kb.cap) {
            s_kb.len = s_kb.cap;
            s_kb.buf[s_kb.len] = 0;
        }
    }
    s_kb.row = 0;
    s_kb.cell = 0;
    s_kb.page = 0;
    s_kb.shift = false;
    s_scr = SCR_KEYBOARD;
    s_dirty = true;
}

static void kb_close(void)
{
    secure_zero(&s_kb, sizeof(s_kb));
    s_kb.active = false;
}

static void kb_append(char c)
{
    if (s_kb.len >= s_kb.cap || s_kb.len >= (int)(sizeof(s_kb.buf) - 1)) {
        ui_toast("已达长度上限");
        return;
    }
    s_kb.buf[s_kb.len++] = c;
    s_kb.buf[s_kb.len] = 0;
    s_dirty = true;
}

static void kb_backspace(void)
{
    if (s_kb.len > 0) {
        s_kb.buf[--s_kb.len] = 0;
        s_dirty = true;
    }
}

/* 完成：仅提交到页面暂存字段，不落盘。 */
static void do_kb_commit(void)
{
    uint8_t prev = s_kb.prev_scr;
    kb_purpose_t purpose = s_kb.purpose;
    char val[VAULT_TITLE_MAX + 1];
    memcpy(val, s_kb.buf, (size_t)s_kb.len);
    val[s_kb.len] = 0;
    kb_close();
    s_scr = prev;
    switch (purpose) {
    case KB_TITLE:
        copy_str(s_form.title, sizeof(s_form.title), val);
        break;
    case KB_USERNAME:
        copy_str(s_form.username, sizeof(s_form.username), val);
        break;
    case KB_PASSWORD:
        copy_str(s_form.password, sizeof(s_form.password), val);
        break;
    case KB_LOCK:
        copy_str(s_lock_pw, sizeof(s_lock_pw), val);
        s_lock_focus = 1;
        break;
    case KB_SETUP1:
        copy_str(s_setup_pw1, sizeof(s_setup_pw1), val);
        s_setup_focus = 1;
        s_setup_hint[0] = 0;
        break;
    case KB_SETUP2:
        copy_str(s_setup_pw2, sizeof(s_setup_pw2), val);
        s_setup_focus = 1;
        s_setup_hint[0] = 0;
        break;
    case KB_SEARCH:
        copy_str(s_query, sizeof(s_query), val);
        search_run();
        s_result_sel = s_result_count > 0 ? 2 : (s_query[0] ? 1 : 0);
        s_result_scroll = 0;
        break;
    case KB_PW_CUR:
        copy_str(s_pw_cur, sizeof(s_pw_cur), val);
        s_pw_focus = 1;
        s_pw_hint[0] = 0;
        break;
    case KB_PW_NEW:
        copy_str(s_pw_new, sizeof(s_pw_new), val);
        s_pw_focus = 1;
        s_pw_hint[0] = 0;
        break;
    case KB_PW_CONF:
        copy_str(s_pw_conf, sizeof(s_pw_conf), val);
        s_pw_focus = 1;
        s_pw_hint[0] = 0;
        break;
    default:
        break;
    }
    secure_zero(val, sizeof(val));
    s_dirty = true;
}

/* 输入框显示串：密码掩码（空格用 □ 标记）；显式显示或非密码字段用原文。 */
static void kb_build_display(char *out, size_t out_size)
{
    if (!s_kb.secret || s_kb.revealed) {
        copy_str(out, out_size, s_kb.buf);
        return;
    }
    size_t o = 0;
    for (int i = 0; i < s_kb.len && o + 4 < out_size; i++) {
        const char *rep = (s_kb.buf[i] == ' ') ? "□" : "•";
        size_t rl = strlen(rep);
        memcpy(out + o, rep, rl);
        o += rl;
    }
    out[o] = 0;
}

/* ------------------------------ 消息页与确认对话框 ------------------------------ */
static void msg_open(const char *title, const char *body, const char *b0, uint8_t a0,
                     const char *b1, uint8_t a1, bool show_wait)
{
    copy_str(s_msg_title, sizeof(s_msg_title), title);
    copy_str(s_msg_body, sizeof(s_msg_body), body);
    s_msg_code[0] = 0;
    s_msg_btn[0] = b0;
    s_msg_btn[1] = b1;
    s_msg_act[0] = a0;
    s_msg_act[1] = a1;
    s_msg_nbtn = b1 ? 2 : 1;
    s_msg_sel = 0;
    s_msg_wait_shown = 0xFFFFFFFFu;
    s_msg_show_wait = show_wait;
    s_dlg = DLG_NONE;
    s_scr = SCR_MSG;
    s_dirty = true;
}

/* 带错误码的消息页：code 可含换行，绘制在正文之前（最多 4 行，优先保证错误码可见）。 */
static void msg_open_code(const char *title, const char *body, const char *code,
                          const char *b0, uint8_t a0, const char *b1, uint8_t a1,
                          bool show_wait)
{
    msg_open(title, body, b0, a0, b1, a1, show_wait);
    copy_str(s_msg_code, sizeof(s_msg_code), code ? code : "");
    s_dirty = true;
}

static void err_code_vault(vault_err_t err, char *buf, size_t n)
{
    snprintf(buf, n, "错误码: V%u", (unsigned)err);
}

static void err_code_esp(esp_err_t err, char *buf, size_t n)
{
    snprintf(buf, n, "错误码: 0x%X", (unsigned)err);
}

static void dlg_open(uint8_t kind, const char *title, const char *body,
                     const char *b0, const char *b1, bool danger2)
{
    s_dlg = kind;
    copy_str(s_dlg_title, sizeof(s_dlg_title), title);
    copy_str(s_dlg_body, sizeof(s_dlg_body), body);
    copy_str(s_dlg_btn[0], sizeof(s_dlg_btn[0]), b0);
    copy_str(s_dlg_btn[1], sizeof(s_dlg_btn[1]), b1);
    s_dlg_sel = 0;
    s_dlg_danger2 = danger2;
    s_dirty = true;
}

static void dlg_close(void)
{
    s_dlg = DLG_NONE;
    s_dlg_sel = 0;
    s_dirty = true;
}

static void reset_flow_cancel_to_source(void)
{
    s_dlg = DLG_NONE;
    if (s_clear_source == CLEAR_SRC_FAULT) {
        s_scr = SCR_FAULT;
        s_fault_sel = 0;
    } else if (s_clear_source == CLEAR_SRC_MENU) {
        go_home_tab(TAB_MENU, false);
    } else {
        secure_zero(s_lock_pw, sizeof(s_lock_pw));
        s_lock_focus = 0;
        s_scr = SCR_LOCK;
    }
    s_dirty = true;
}

static void mgmt_return_status(void)
{
    app_get_info(&s_info);
    if (s_info.mgmt_mode == APP_MGMT_SERIAL) {
        s_scr = SCR_MGMT_PC;
    } else if (s_info.mgmt_mode == APP_MGMT_WEB) {
        s_scr = SCR_MGMT_WIFI;
        s_mgmt_wifi_page = 0;
        s_mgmt_wifi_scroll = 0;
    } else {
        go_home_tab(TAB_MENU, false);
    }
    s_dirty = true;
}

static void bt_enter_menu(void)
{
    ble_hid_get_status(&s_bt);
    s_scr = SCR_BT_MENU;
    s_dirty = true;
}

static void send_return_to_origin(void)
{
    s_send_cancel_req = false;
    if (s_send_origin == SEND_FROM_GEN && s_gen.result_valid) {
        s_gen.revealed = false;
        s_gen.reveal_ms = 0;
        s_scr = SCR_GENERATOR;
        s_dirty = true;
    } else if (s_rec_valid) {
        s_reveal = false;
        s_reveal_ms = 0;
        build_info_lines();
        s_detail_sub = 1;
        s_scr = SCR_DETAIL;
        s_dirty = true;
    } else {
        go_home_tab(TAB_ALL, false);
    }
}

static void pw_reset_and_open_current(void)
{
    pw_clear_state();
    s_scr = SCR_SET_PW;
    s_pw_step = 0;
    s_pw_focus = 0;
    s_dirty = true;
}

static void open_autolock(void)
{
    uint32_t cur = s_info.lock_timeout_s;
    s_autolock_sel = 0;
    for (int i = 0; i < AUTOLOCK_OPT_COUNT; i++) {
        if (s_autolock_opts[i] == cur) {
            s_autolock_sel = i;
            break;
        }
    }
    s_scr = SCR_SET_AUTOLOCK;
    s_dirty = true;
}

static void msg_exec(uint8_t act)
{
    switch (act) {
    case ACT_LOCK_FIELD:
        secure_zero(s_lock_pw, sizeof(s_lock_pw));
        s_lock_focus = 0;
        s_scr = SCR_LOCK;
        break;
    case ACT_WELCOME:
        setup_clear();
        s_scr = SCR_WELCOME;
        break;
    case ACT_CREATE_RETRY:
        do_create_vault();
        return;
    case ACT_DESTROY_RETRY:
        do_destroy_vault();
        return;
    case ACT_LOCK_OR_FAULT:
        if (s_clear_source == CLEAR_SRC_FAULT) {
            s_clear_source = CLEAR_SRC_LOCK;
            s_scr = SCR_FAULT;
            s_fault_sel = 0;
        } else if (s_clear_source == CLEAR_SRC_MENU) {
            s_clear_source = CLEAR_SRC_LOCK;
            go_home_tab(TAB_MENU, false);
        } else {
            secure_zero(s_lock_pw, sizeof(s_lock_pw));
            s_lock_focus = 0;
            s_scr = SCR_LOCK;
        }
        break;
    case ACT_FORM:
        if (s_form.active) s_scr = SCR_FORM;
        break;
    case ACT_DETAIL_ACTIONS:
        if (s_rec_valid) {
            s_reveal = false;
            s_detail_sub = 1;
            build_info_lines();
            s_scr = SCR_DETAIL;
        } else {
            go_home_tab(TAB_ALL, false);
        }
        break;
    case ACT_DETAIL_INFO:
        if (s_rec_valid) {
            s_reveal = false;
            s_detail_sub = 0;
            build_info_lines();
            s_scr = SCR_DETAIL;
        } else {
            go_home_tab(TAB_ALL, false);
        }
        break;
    case ACT_BT_MENU:
        bt_enter_menu();
        return;
    case ACT_BT_TARGET_ACT:
        if (s_target_cur_valid) {
            s_scr = SCR_BT_TARGET_ACT;
            s_target_act_sel = 0;
        } else {
            bt_enter_menu();
            return;
        }
        break;
    case ACT_SEND_ORIGIN:
        send_return_to_origin();
        return;
    case ACT_SEND_CONNECT_RETRY:
        send_start_connect();
        return;
    case ACT_FAULT:
        s_scr = SCR_FAULT;
        s_fault_sel = 0;
        break;
    case ACT_MGMT_ENTRY:
        s_scr = SCR_MGMT_ENTRY;
        s_mgmt_entry_sel = 0;
        break;
    case ACT_MGMT_STATUS:
        mgmt_return_status();
        return;
    case ACT_HOME_MENU:
        go_home_tab(TAB_MENU, true);
        return;
    case ACT_SETTINGS:
        s_scr = SCR_SETTINGS;
        s_set_sel = 0;
        s_set_scroll = 0;
        break;
    case ACT_SET_PW_CURRENT:
        pw_reset_and_open_current();
        return;
    case ACT_STORAGE:
        s_scr = SCR_SET_STORAGE;
        s_storage_sel = 0;
        break;
    case ACT_SET_AUTOLOCK:
        open_autolock();
        return;
    default:
        return;
    }
    s_dirty = true;
}

static void dlg_exec_confirm(void)
{
    uint8_t kind = s_dlg;
    s_dlg = DLG_NONE;
    s_dlg_sel = 0;
    switch (kind) {
    case DLG_RESET_WARN:
        dlg_open(DLG_RESET_FINAL, "最终确认",
                 "永久清除后本机数据无法恢复，也无法再访问旧的加密数据；只能重新开始。",
                 "取消", "永久清除", true);
        break;
    case DLG_RESET_FINAL:
        do_destroy_vault();
        break;
    case DLG_DELETE_RECORD:
        do_delete_record();
        break;
    case DLG_CLEAR_RECORDS:
        do_clear_records();
        break;
    case DLG_FORM_DISCARD:
        do_form_discard();
        break;
    case DLG_PAIR_INTRO:
        do_pair_start();
        break;
    case DLG_BT_FORGET:
        do_forget_target();
        break;
    case DLG_MGMT_PC_START:
        do_mgmt_start(APP_MGMT_SERIAL);
        break;
    case DLG_MGMT_WEB_START:
        do_mgmt_start(APP_MGMT_WEB);
        break;
    case DLG_MGMT_PC_CLOSE:
    case DLG_MGMT_WEB_CLOSE:
        do_mgmt_stop();
        break;
    case DLG_COMPACT:
        do_compact();
        break;
    case DLG_PAIR_DOWNGRADE:
        ble_hid_pairing_confirm_downgrade();
        break;
    default:
        break;
    }
    s_dirty = true;
}

/* ------------------------------ 流程动作 ------------------------------ */

static const char *err_text(vault_err_t err)
{
    switch (err) {
    case VAULT_OK: return "成功";
    case VAULT_ERR_FORMAT: return "存储格式损坏";
    case VAULT_ERR_AUTH: return "认证失败";
    case VAULT_ERR_CRYPTO: return "加密操作失败";
    case VAULT_ERR_IO: return "存储读写失败";
    case VAULT_ERR_FULL: return "存储空间不足";
    case VAULT_ERR_NOT_FOUND: return "记录不存在";
    case VAULT_ERR_INVALID: return "参数不合法";
    case VAULT_ERR_LOCKED: return "保险库已锁定";
    case VAULT_ERR_EXISTS: return "记录已存在";
    case VAULT_ERR_STATE: return "当前状态不允许";
    case VAULT_ERR_CORRUPT: return "记录已损坏";
    default: return "未知错误";
    }
}

static uint32_t bt_sig_of(const ble_status_t *s)
{
    uint32_t h = 2166136261u;
#define MIX(v) do { h ^= (uint32_t)(v); h *= 16777619u; } while (0)
    MIX(s->ready); MIX(s->suspended); MIX(s->has_target); MIX(s->advertising); MIX(s->connected);
    MIX(s->pairing_active); MIX(s->pair_result); MIX(s->pair_remaining_s);
    MIX(s->pair_downgrade_pending);
    MIX(s->send_action); MIX(s->send_result); MIX(s->send_step); MIX(s->send_total);
    for (size_t i = 0; s->target_name[i]; i++) MIX((unsigned char)s->target_name[i]);
    for (size_t i = 0; s->pairing_code[i]; i++) MIX((unsigned char)s->pairing_code[i]);
#undef MIX
    return h;
}

static void do_unlock(void)
{
    if (s_lock_pw[0] == 0) {
        ui_toast("请先输入主密码");
        return;
    }
    uint32_t wait = app_unlock_wait_remaining_s();
    if (wait > 0) {
        msg_open("请稍候", "解锁尝试过于频繁。", "好", ACT_LOCK_FIELD, NULL, ACT_NONE, true);
        return;
    }
    blocking_begin("正在验证", "请稍候");
    vault_err_t err = app_unlock(s_lock_pw);
    secure_zero(s_lock_pw, sizeof(s_lock_pw));
    blocking_end();
    app_get_info(&s_info);
    if (err == VAULT_OK && s_info.unlocked) {
        s_prev_unlocked = true;
        s_lock_focus = 0;
        enter_home_all();
        return;
    }
    s_lock_focus = 0;
    s_dirty = true;
    if (err == VAULT_ERR_AUTH || err == VAULT_ERR_LOCKED) {
        /* 统一失败文案：不区分主密码错误、密钥解包或其他认证失败。 */
        char code[32];
        err_code_vault(err, code, sizeof(code));
        msg_open_code("解锁失败", "解锁失败，请检查主密码后重试", code, "好", ACT_LOCK_FIELD, NULL, ACT_NONE, true);
    } else {
        char body[160];
        char code[32];
        snprintf(body, sizeof(body), "解锁未完成：%s。请稍后重试。", err_text(err));
        err_code_vault(err, code, sizeof(code));
        msg_open_code("解锁失败", body, code, "好", ACT_LOCK_FIELD, NULL, ACT_NONE, false);
    }
}

static void setup_enter_step0(void)
{
    setup_clear();
    s_setup_step = 0;
    s_setup_focus = 0;
    s_scr = SCR_SETUP;
    s_dirty = true;
}

static void setup_validate_first(void)
{
    if (!vault_password_valid(s_setup_pw1)) {
        copy_str(s_setup_hint, sizeof(s_setup_hint), "需 12–64 位可打印 ASCII，可含空格");
        s_dirty = true;
        return;
    }
    s_setup_hint[0] = 0;
    s_setup_step = 1;
    s_setup_focus = 0;
    s_dirty = true;
}

static void setup_validate_second(void)
{
    if (strcmp(s_setup_pw1, s_setup_pw2) != 0) {
        secure_zero(s_setup_pw1, sizeof(s_setup_pw1));
        secure_zero(s_setup_pw2, sizeof(s_setup_pw2));
        copy_str(s_setup_hint, sizeof(s_setup_hint), "两次输入不一致，请重新输入");
        s_setup_step = 0;
        s_setup_focus = 0;
        s_dirty = true;
        return;
    }
    s_setup_hint[0] = 0;
    s_setup_step = 2;
    s_setup_warn_sel = 0;
    s_dirty = true;
}

static void do_create_vault(void)
{
    blocking_begin("正在创建保险库", "请稍候");
    vault_err_t err = app_create_vault(s_setup_pw1);
    blocking_end();
    if (err == VAULT_OK) {
        setup_clear();
        secure_zero(s_lock_pw, sizeof(s_lock_pw));
        s_lock_focus = 0;
        app_get_info(&s_info);
        /* 规范 3.2：创建成功后强制回到锁定页，必须用刚设置的主密码解锁一次。 */
        if (s_info.unlocked) {
            app_lock();
        }
        app_get_info(&s_info);
        s_prev_unlocked = false;
        s_tab = TAB_ALL;
        s_all_sel = 0;
        s_all_scroll = 0;
        s_scr = SCR_LOCK;
        s_lock_focus = 0;
        s_dirty = true;
        ui_toast("保险库已创建，请用新主密码解锁");
        return;
    }
    char body[160];
    char code[32];
    if (err == VAULT_ERR_FULL) snprintf(body, sizeof(body), "存储空间不足，未创建。请检查存储后重试。");
    else if (err == VAULT_ERR_INVALID) snprintf(body, sizeof(body), "主密码不符合规则，未创建。");
    else snprintf(body, sizeof(body), "创建失败：%s。未改变现有数据，可重试或返回。", err_text(err));
    err_code_vault(err, code, sizeof(code));
    msg_open_code("创建失败", body, code, "重试", ACT_CREATE_RETRY, "返回", ACT_WELCOME, false);
}

static void do_destroy_vault(void)
{
    blocking_begin("正在清除保险库", "请勿断电");
    vault_err_t err = app_destroy_vault();
    blocking_end();
    app_get_info(&s_info);
    if (err == VAULT_OK && !s_info.vault_exists && !s_info.vault_fault) {
        secure_zero(s_lock_pw, sizeof(s_lock_pw));
        s_prev_unlocked = false;
        setup_clear();
        on_locked();
        ui_toast("已清除保险库，可重新设置主密码");
        s_dirty = true;
        return;
    }
    char body[200];
    char code[32];
    snprintf(body, sizeof(body), "清除未完成：%s。数据未被确认删除，当前仍不可访问，请重试。", err_text(err));
    err_code_vault(err, code, sizeof(code));
    msg_open_code("清除未完成", body, code, "重试", ACT_DESTROY_RETRY, "返回", ACT_LOCK_OR_FAULT, false);
}

static void do_compact(void)
{
    size_t before = vault_capacity_free();
    blocking_begin("正在整理存储", "请勿断电");
    vault_err_t err = vault_compact();
    blocking_end();
    app_get_info(&s_info);
    if (err != VAULT_OK) {
        char body[160];
        char code[32];
        snprintf(body, sizeof(body), "整理存储未完成：%s。现有数据未删除，可稍后重试。", err_text(err));
        err_code_vault(err, code, sizeof(code));
        msg_open_code("整理未完成", body, code, "返回", ACT_STORAGE, NULL, ACT_NONE, false);
        return;
    }
    size_t after = vault_capacity_free();
    char b1[24], b2[24], body[160];
    fmt_size(before, b1, sizeof(b1));
    fmt_size(after, b2, sizeof(b2));
    if (after > before) snprintf(body, sizeof(body), "已回收空间，可用空间由 %s 增至 %s。", b1, b2);
    else snprintf(body, sizeof(body), "未发现可回收空间，当前可用空间 %s。", b2);
    msg_open("整理完成", body, "好", ACT_STORAGE, NULL, ACT_NONE, false);
}

static void do_save_record(void)
{
    vault_record_t rec;
    secure_zero(&rec, sizeof(rec));
    if (s_form.is_edit) rec = s_form.orig;
    if (!s_form.title_locked) copy_str(rec.title, sizeof(rec.title), s_form.title);
    if (!s_form.username_locked) copy_str(rec.username, sizeof(rec.username), s_form.username);
    copy_str(rec.password, sizeof(rec.password), s_form.password);
    if (!s_form.is_edit) {
        rec.favorite = false;
        rec.id[0] = 0;
    }
    uint8_t origin = s_form.origin;
    blocking_begin("正在保存", NULL);
    vault_err_t err = vault_put(&rec);
    blocking_end();
    char new_id[VAULT_ID_MAX + 1];
    copy_str(new_id, sizeof(new_id), rec.id);
    secure_zero(&rec, sizeof(rec));
    if (err != VAULT_OK) {
        secure_zero(new_id, sizeof(new_id));
        char code[32];
        err_code_vault(err, code, sizeof(code));
        if (err == VAULT_ERR_FULL) {
            msg_open_code("保存失败", "存储空间不足，未保存；可备份并清理后重试。表单内容仍保留，可修改后再次保存。", code, "返回表单", ACT_FORM, NULL, ACT_NONE, false);
        } else {
            char body[200];
            snprintf(body, sizeof(body), "保存失败：%s。未保存，现有数据未改变；表单内容仍保留，可重试。", err_text(err));
            msg_open_code("保存失败", body, code, "返回表单", ACT_FORM, NULL, ACT_NONE, false);
        }
        return;
    }
    app_get_info(&s_info);
    if (origin == FORM_FROM_GEN) secure_zero(&s_gen, sizeof(s_gen));
    secure_zero(&s_form, sizeof(s_form));
    s_reveal = false;
    s_prev_unlocked = s_info.unlocked;
    open_detail_by_id(new_id, TAB_ALL, 0);
    secure_zero(new_id, sizeof(new_id));
    if (s_scr == SCR_DETAIL) {
        ui_toast("已保存");
    } else {
        go_home_tab(TAB_ALL, false);
    }
}

static void do_toggle_favorite(void)
{
    if (!s_rec_valid) return;
    bool want = !s_rec.favorite;
    blocking_begin("正在保存收藏", NULL);
    vault_err_t err = vault_set_favorite(s_rec_id, want);
    blocking_end();
    if (err != VAULT_OK) {
        char body[160];
        char code[32];
        snprintf(body, sizeof(body), "无法保存收藏状态：%s。原有状态未改变，请重试。", err_text(err));
        err_code_vault(err, code, sizeof(code));
        msg_open_code("操作失败", body, code, "返回", ACT_DETAIL_ACTIONS, NULL, ACT_NONE, false);
        return;
    }
    s_rec.favorite = want;
    app_get_info(&s_info);
    build_info_lines();
    ui_toast(want ? "已收藏" : "已取消收藏");
    s_dirty = true;
}

static void do_delete_record(void)
{
    if (!s_rec_valid) return;
    char id[VAULT_ID_MAX + 1];
    copy_str(id, sizeof(id), s_rec_id);
    blocking_begin("正在删除", "请稍候");
    vault_err_t err = vault_delete(id);
    blocking_end();
    secure_zero(id, sizeof(id));
    if (err != VAULT_OK) {
        char body[160];
        char code[32];
        snprintf(body, sizeof(body), "删除失败：%s。数据未改变，请重试。", err_text(err));
        err_code_vault(err, code, sizeof(code));
        msg_open_code("删除失败", body, code, "返回", ACT_DETAIL_ACTIONS, NULL, ACT_NONE, false);
        return;
    }
    app_get_info(&s_info);
    close_detail();
    ui_toast("已删除");
    s_dirty = true;
}

/* 菜单“清空凭据”：先显示待删除条数并要求显式确认（默认取消）。 */
static void open_clear_records_confirm(void)
{
    size_t n = vault_count();
    if (n == 0) {
        ui_toast("没有可清空的凭据");
        s_dirty = true;
        return;
    }
    char body[200];
    snprintf(body, sizeof(body),
             "全部 %u 条凭据将被永久删除，\n不可恢复。\n主密码、设置与蓝牙绑定保留。",
             (unsigned)n);
    dlg_open(DLG_CLEAR_RECORDS, "清空凭据？", body, "取消", "清空", true);
}

static void do_clear_records(void)
{
    if (!s_info.unlocked) return;
    blocking_begin("正在清空凭据", "请勿断电");
    vault_err_t err = vault_clear_records();
    blocking_end();
    app_get_info(&s_info);
    if (err != VAULT_OK) {
        char body[200];
        char code[32];
        snprintf(body, sizeof(body),
                 "清空失败：%s。现有凭据未被确认删除，请重试。", err_text(err));
        err_code_vault(err, code, sizeof(code));
        msg_open_code("清空未完成", body, code, "返回", ACT_HOME_MENU, NULL, ACT_NONE, false);
        return;
    }
    s_all_sel = 0;
    s_all_scroll = 0;
    s_fav_sel = 0;
    s_fav_scroll = 0;
    s_query[0] = 0;
    search_free_results();
    s_result_sel = 0;
    s_result_scroll = 0;
    enter_home_all();
    ui_toast("已清空全部凭据");
    s_dirty = true;
}

static void do_change_password(void)
{
    if (s_pw_cur[0] == 0 || s_pw_new[0] == 0) {
        pw_clear_state();
        s_scr = SCR_SET_PW;
        s_pw_step = 0;
        s_pw_focus = 0;
        s_dirty = true;
        return;
    }
    blocking_begin("正在更新主密码", "请勿断电");
    vault_err_t err = app_change_password(s_pw_cur, s_pw_new);
    blocking_end();
    app_get_info(&s_info);
    if (err == VAULT_OK) {
        pw_clear_state();
        msg_open("主密码已更新", "主密码已更新，旧主密码已失效；请使用新的主密码继续使用本机。", "好", ACT_SETTINGS, NULL, ACT_NONE, false);
        return;
    }
    if (err == VAULT_ERR_AUTH) {
        pw_clear_state();
        char code[32];
        err_code_vault(err, code, sizeof(code));
        msg_open_code("解锁失败", "解锁失败，请检查主密码后重试", code, "好", ACT_SET_PW_CURRENT, NULL, ACT_NONE, true);
        return;
    }
    if (err == VAULT_ERR_LOCKED) {
        pw_clear_state();
        char code[32];
        err_code_vault(err, code, sizeof(code));
        msg_open_code("会话已结束", "保险库已锁定，请重新解锁。", code, "好", ACT_LOCK_FIELD, NULL, ACT_NONE, false);
        return;
    }
    if (err == VAULT_ERR_INVALID) {
        pw_clear_state();
        char code[32];
        err_code_vault(err, code, sizeof(code));
        msg_open_code("修改失败", "新主密码不符合规则（12–64 位可打印 ASCII）；未修改，旧主密码仍然有效。", code, "重新输入", ACT_SET_PW_CURRENT, NULL, ACT_NONE, false);
        return;
    }
    char body[200];
    char code[32];
    snprintf(body, sizeof(body), "修改失败：%s。未修改，旧主密码仍然有效。", err_text(err));
    pw_clear_state();
    err_code_vault(err, code, sizeof(code));
    msg_open_code("修改失败", body, code, "返回设置", ACT_SETTINGS, NULL, ACT_NONE, false);
}

static void do_mgmt_start(uint8_t mode)
{
    if (mode == APP_MGMT_SERIAL) blocking_begin("正在开启 PC 管理", "请稍候");
    else blocking_begin("正在开启 Wi-Fi 管理", "请稍候");
    esp_err_t err = app_mgmt_start((app_mgmt_t)mode);
    blocking_end();
    app_get_info(&s_info);
    if (err != ESP_OK) {
        const char *stage = app_mgmt_last_error_stage();
        char code[96];
        snprintf(code, sizeof(code), "错误码: 0x%X\n阶段: %s", (unsigned)err,
                 (stage && stage[0]) ? stage : "未知");
        msg_open_code("开启失败",
                      mode == APP_MGMT_SERIAL ? "PC 管理未开启，请确认已解锁。" : "热点未开启，蓝牙已恢复，可重试。",
                      code, "返回", ACT_MGMT_STATUS, NULL, ACT_NONE, false);
        return;
    }
    s_mgmt_remaining_shown = 0xFFFFFFFFu;
    if (s_info.mgmt_mode == APP_MGMT_SERIAL) {
        s_scr = SCR_MGMT_PC;
    } else if (s_info.mgmt_mode == APP_MGMT_WEB) {
        s_scr = SCR_MGMT_WIFI;
        s_mgmt_wifi_page = 0;
        s_mgmt_wifi_scroll = 0;
    } else {
        go_home_tab(TAB_MENU, false);
    }
    s_dirty = true;
}

static void do_mgmt_stop(void)
{
    blocking_begin("正在关闭管理", NULL);
    esp_err_t err = app_mgmt_stop();
    blocking_end();
    app_get_info(&s_info);
    if (err != ESP_OK || s_info.mgmt_mode != APP_MGMT_NONE) {
        char code[96];
        if (err != ESP_OK) {
            const char *stage = app_mgmt_last_error_stage();
            snprintf(code, sizeof(code), "错误码: 0x%X\n阶段: %s", (unsigned)err,
                     (stage && stage[0]) ? stage : "未知");
        } else {
            snprintf(code, sizeof(code), "状态码: 管理=%u", (unsigned)s_info.mgmt_mode);
        }
        msg_open_code("关闭失败", "管理入口可能仍在运行，请重试；也可长按中键直接锁定。",
                      code, "返回", ACT_MGMT_STATUS, NULL, ACT_NONE, false);
        return;
    }
    go_home_tab(TAB_MENU, false);
    ui_toast("管理入口已关闭");
    s_dirty = true;
}

static void pair_show_result(bool ok, bool connected, ble_pair_result_t reason)
{
    s_btres_ok = ok;
    s_btres_connected = connected;
    if (ok) {
        copy_str(s_btres_title, sizeof(s_btres_title), "配对成功");
        if (connected) copy_str(s_btres_body, sizeof(s_btres_body), "已配对并已连接，可以开始发送。按中键返回蓝牙键盘菜单。");
        else copy_str(s_btres_body, sizeof(s_btres_body), "新绑定已保存并设为当前输出目标，但尚未连接；可在已绑定设备中重试连接。");
    } else if (reason == BLE_PAIR_RESULT_TIMEOUT) {
        copy_str(s_btres_title, sizeof(s_btres_title), "配对超时");
        copy_str(s_btres_body, sizeof(s_btres_body), "配对窗口已关闭，未保存新绑定，已停止广播并尝试恢复原目标连接。");
    } else if (reason == BLE_PAIR_RESULT_CANCELLED) {
        copy_str(s_btres_title, sizeof(s_btres_title), "已取消配对");
        copy_str(s_btres_body, sizeof(s_btres_body), "未保存新绑定，已停止广播并尝试恢复原目标连接。");
    } else {
        copy_str(s_btres_title, sizeof(s_btres_title), "配对失败");
        copy_str(s_btres_body, sizeof(s_btres_body), "配对未完成，未保存新绑定。目标可能不支持带配对码认证的安全配对，请重试或更换设备。");
    }
    s_scr = SCR_BT_RESULT;
    s_dirty = true;
}

static void pair_wait_enter(void)
{
    s_pair_enter_ms = ui_now_ms();
    s_pair_success_ms = 0;
    s_pair_result_ms = 0;
    s_pair_last_result = BLE_PAIR_RESULT_WAITING;
    s_pair_downgrade_shown = false;
    s_pair_last_rem = 0xFFFFFFFFu;
    s_btres_title[0] = 0;
    s_btres_body[0] = 0;
    s_btres_ok = false;
    s_btres_connected = false;
    s_bt_sig = 0;
    ble_hid_get_status(&s_bt);
    s_scr = SCR_BT_PAIR_WAIT;
    s_dirty = true;
}

static void do_pair_start(void)
{
    blocking_begin("正在开始配对", NULL);
    bool ok = ble_hid_pairing_start();
    blocking_end();
    ble_hid_get_status(&s_bt);
    if (!ok) {
        char code[64];
        snprintf(code, sizeof(code), "状态码: R%d S%d P%d X%d", s_bt.ready ? 1 : 0,
                 s_bt.suspended ? 1 : 0, (int)s_bt.send_result, s_bt.pairing_active ? 1 : 0);
        msg_open_code("无法开始配对", "请确认设备已解锁、蓝牙未被管理入口暂停，且当前没有发送操作。",
                      code, "返回", ACT_BT_MENU, NULL, ACT_NONE, false);
        return;
    }
    pair_wait_enter();
}

static void do_forget_target(void)
{
    if (!s_target_cur_valid) {
        bt_refresh_targets();
        s_scr = SCR_BT_TARGETS;
        s_dirty = true;
        return;
    }
    blocking_begin("正在删除绑定", NULL);
    esp_err_t err = ble_hid_forget(s_target_cur.addr, s_target_cur.addr_type);
    blocking_end();
    ble_hid_get_status(&s_bt);
    if (err != ESP_OK) {
        char code[32];
        err_code_esp(err, code, sizeof(code));
        msg_open_code("删除失败", "绑定未删除，请重试。", code, "返回", ACT_BT_TARGET_ACT, NULL, ACT_NONE, false);
        return;
    }
    s_target_cur_valid = false;
    msg_open("已删除绑定", "已从本机删除绑定；请在目标系统也忽略或忘记此设备。", "好", ACT_BT_MENU, NULL, ACT_NONE, false);
}

static void do_set_current(void)
{
    if (!s_target_cur_valid) return;
    blocking_begin("正在切换输出目标", NULL);
    esp_err_t err = ble_hid_set_current(s_target_cur.addr, s_target_cur.addr_type);
    blocking_end();
    ble_hid_get_status(&s_bt);
    if (err != ESP_OK) {
        char code[32];
        err_code_esp(err, code, sizeof(code));
        msg_open_code("切换失败", "无法设为当前输出目标，请重试。", code, "返回", ACT_BT_TARGET_ACT, NULL, ACT_NONE, false);
        return;
    }
    bt_refresh_targets();
    s_scr = SCR_BT_TARGETS;
    ui_toast("已设为当前输出，正在等待设备重连");
    s_dirty = true;
}

static void do_reconnect(void)
{
    if (!s_target_cur_valid) return;
    if (!s_target_cur.current) {
        ui_toast("请先设为当前输出目标");
        return;
    }
    esp_err_t err = ble_hid_reconnect();
    ble_hid_get_status(&s_bt);
    if (err != ESP_OK) {
        char code[32];
        err_code_esp(err, code, sizeof(code));
        msg_open_code("无法重连", "请确认该设备为当前输出目标，且蓝牙未被管理入口暂停。",
                      code, "返回", ACT_BT_TARGET_ACT, NULL, ACT_NONE, false);
        return;
    }
    bt_refresh_targets();
    s_scr = SCR_BT_TARGETS;
    ui_toast("正在等待设备重连");
    s_dirty = true;
}

static void send_confirm_start(void)
{
    const char *un = "";
    const char *pw = "";
    if (s_send_origin == SEND_FROM_GEN) {
        if (!s_gen.result_valid || s_gen.result[0] == 0) {
            msg_open("无法发送", "当前没有可发送的生成密码；未发送任何内容。", "返回", ACT_SEND_ORIGIN, NULL, ACT_NONE, false);
            return;
        }
        pw = s_gen.result;
    } else if (s_rec_valid) {
        un = s_rec.username;
        pw = s_rec.password;
    } else {
        msg_open("无法发送", "记录不可用；未发送任何内容。", "返回", ACT_SEND_ORIGIN, NULL, ACT_NONE, false);
        return;
    }
    esp_err_t err = ble_hid_send_begin((ble_send_action_t)s_send_action, un, pw);
    if (err != ESP_OK) {
        char code[32];
        err_code_esp(err, code, sizeof(code));
        msg_open_code("无法发送", "开始发送失败，未发送任何内容。请确认目标仍已连接且字段可输入。",
                      code, "返回", ACT_SEND_ORIGIN, NULL, ACT_NONE, false);
        return;
    }
    s_send_begin_ms = ui_now_ms();
    s_send_sig = 0;
    s_send_cancel_req = false;
    s_send_cancel_ms = 0;
    s_send_result = BLE_SEND_RESULT_RUNNING;
    s_scr = SCR_SEND_PROGRESS;
    s_dirty = true;
}

static void send_enter_confirm(void)
{
    ble_hid_get_status(&s_bt);
    if (!s_bt.connected) {
        send_start_connect();
        return;
    }
    if (s_bt.target_name[0]) copy_str(s_send_target_name, sizeof(s_send_target_name), s_bt.target_name);
    s_send_confirm_sel = 0;
    s_scr = SCR_SEND_CONFIRM;
    s_dirty = true;
}

static void send_start_connect(void)
{
    ble_hid_get_status(&s_bt);
    if (s_bt.connected) {
        send_enter_confirm();
        return;
    }
    s_send_connect_ms = ui_now_ms();
    s_send_sig = 0;
    s_scr = SCR_SEND_CONNECT;
    s_dirty = true;
    esp_err_t err = ble_hid_reconnect();
    if (err != ESP_OK) {
        char body[200];
        char code[32];
        snprintf(body, sizeof(body), "无法开始连接「%s」；未发送任何内容。", s_send_target_name);
        err_code_esp(err, code, sizeof(code));
        msg_open_code("连接失败", body, code, "重试", ACT_SEND_CONNECT_RETRY, "返回", ACT_SEND_ORIGIN, false);
    }
}

static void send_finish_to_origin(void)
{
    s_send_cancel_req = false;
    s_send_cancel_ms = 0;
    s_scr = SCR_SEND_RESULT;
    s_dirty = true;
}

static void send_precheck(uint8_t action)
{
    ble_hid_get_status(&s_bt);
    const char *un = "";
    const char *pw = "";
    bool from_gen = (s_send_origin == SEND_FROM_GEN);
    bool need_u = (action != BLE_ACTION_PASSWORD);
    bool need_p = (action != BLE_ACTION_USERNAME);
    if (from_gen) {
        if (action != BLE_ACTION_PASSWORD || !s_gen.result_valid || s_gen.result[0] == 0) {
            msg_open("无法发送", "当前没有可发送的生成密码；未发送任何内容。", "返回", ACT_SEND_ORIGIN, NULL, ACT_NONE, false);
            return;
        }
        pw = s_gen.result;
    } else if (s_rec_valid) {
        un = s_rec.username;
        pw = s_rec.password;
    } else {
        msg_open("无法发送", "记录不可用；未发送任何内容。", "返回", ACT_DETAIL_ACTIONS, NULL, ACT_NONE, false);
        return;
    }
    if ((need_u && un[0] == 0) || (need_p && pw[0] == 0)) {
        msg_open("无法发送", "所需字段为空；未发送任何内容。", "返回", ACT_SEND_ORIGIN, NULL, ACT_NONE, false);
        return;
    }
    if ((need_u && !ui_text_ok(un)) || (need_p && !ui_text_ok(pw))) {
        msg_open("无法发送", "字段包含当前键盘布局无法输入的字符；未发送任何内容。", "返回", ACT_SEND_ORIGIN, NULL, ACT_NONE, false);
        return;
    }
    if (!s_bt.ready) {
        msg_open("无法发送", "蓝牙键盘尚未就绪；未发送任何内容。请稍后重试或重启设备。", "返回", ACT_SEND_ORIGIN, NULL, ACT_NONE, false);
        return;
    }
    if (s_bt.suspended) {
        msg_open("无法发送", "蓝牙已被管理入口暂停；未发送任何内容。", "返回", ACT_SEND_ORIGIN, NULL, ACT_NONE, false);
        return;
    }
    if (!s_bt.has_target) {
        msg_open("无法发送", "尚未选择蓝牙键盘目标；未发送任何内容。", "去蓝牙设置", ACT_BT_MENU, "返回", ACT_SEND_ORIGIN, false);
        return;
    }
    copy_str(s_send_target_name, sizeof(s_send_target_name), s_bt.target_name[0] ? s_bt.target_name : "未命名设备");
    /* 所有校验通过后才记录本次动作；对话框/错误路径不得污染已确认的动作。 */
    s_send_action = action;
    if (s_bt.connected) {
        send_enter_confirm();
    } else {
        send_start_connect();
    }
}


/* =========================================================================
 * 追加部分：蓝牙目标缓存、各屏绘制、按键处理、轮询与任务入口
 * ========================================================================= */

/* ------------------------------ 蓝牙目标缓存 ------------------------------ */
static int s_bt_menu_sel = 0;

static void bt_refresh_targets(void)
{
    memset(s_targets, 0, sizeof(s_targets));
    size_t n = ble_hid_list_targets(s_targets, BLE_TARGETS_MAX);
    if (n > BLE_TARGETS_MAX) n = BLE_TARGETS_MAX;
    s_target_count = (int)n;
    if (s_target_count <= 0) {
        s_targets_sel = 0;
        s_targets_scroll = 0;
        s_target_cur_valid = false;
        secure_zero(&s_target_cur, sizeof(s_target_cur));
        return;
    }
    s_targets_sel = clamp_i(s_targets_sel, 0, s_target_count - 1);
    list_scroll_adjust(s_targets_sel, &s_targets_scroll, s_target_count, LIST_ROWS);
    if (s_target_cur_valid) {
        bool found = false;
        for (int i = 0; i < s_target_count; i++) {
            if (memcmp(s_targets[i].addr, s_target_cur.addr, BLE_TARGET_ADDR_LEN) == 0 &&
                s_targets[i].addr_type == s_target_cur.addr_type) {
                s_target_cur = s_targets[i];
                found = true;
                break;
            }
        }
        if (!found) {
            secure_zero(&s_target_cur, sizeof(s_target_cur));
            s_target_cur_valid = false;
        }
    }
}

static void open_reset_intro(uint8_t source)
{
    s_clear_source = source;
    s_reset_sel = 0;
    s_scr = SCR_RESET_INTRO;
    s_dirty = true;
}

/* 对话框取消/长按：降级配对取消需要通知认证栈，重置最终确认需回来源页。 */
static void dlg_cancel(void)
{
    uint8_t kind = s_dlg;
    if (kind == DLG_PAIR_DOWNGRADE) {
        dlg_close();
        ble_hid_pairing_cancel();
        return;
    }
    if (kind == DLG_RESET_FINAL) {
        reset_flow_cancel_to_source();
        return;
    }
    dlg_close();
}

/* 密码掩码（空格用 □ 区分）；超长时只保留末尾 max_chars 个字符并在前加省略号。 */
static void mask_build(const char *src, char *out, size_t out_size, int max_chars)
{
    size_t n = strlen(src);
    size_t start = 0;
    if (max_chars > 0 && (int)n > max_chars) start = n - (size_t)max_chars;
    size_t o = 0;
    if (start > 0 && o + 4 < out_size) {
        memcpy(out + o, "…", 3);
        o += 3;
    }
    for (size_t i = start; i < n && o + 4 < out_size; i++) {
        const char *rep = (src[i] == ' ') ? "□" : "•";
        size_t rl = strlen(rep);
        memcpy(out + o, rep, rl);
        o += rl;
    }
    out[o] = 0;
}

/* ------------------------------ 各屏绘制（160x80） ------------------------------ */
#define INFO_ROWS 3
#define FORM_ROWS 3
#define GEN_ROWS 4

static size_t utf8_step(unsigned char c)
{
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

/* 左对齐显示文本尾部：内容超出宽度时丢弃开头并加省略号，便于输入框显示光标附近内容。 */
static void txt_tail_fit(int x, int y, int max_w, const char *t, const gfx_font_t *f, gfx_color_t c)
{
    if (!t || !t[0]) return;
    if (gfx_text_width(f, t) <= max_w) {
        txt(x, y, t, f, c);
        return;
    }
    int ew = gfx_text_width(f, "…");
    size_t len = strlen(t), off = 0;
    while (off < len) {
        size_t step = utf8_step((unsigned char)t[off]);
        if (off + step > len) break;
        off += step;
        if ((int)gfx_text_width(f, t + off) <= max_w - ew) break;
    }
    char out[VAULT_TITLE_MAX * 4 + 16];
    size_t o = 0;
    memcpy(out + o, "…", 3);
    o += 3;
    size_t rest = strlen(t + off);
    if (rest > sizeof(out) - o - 1) rest = sizeof(out) - o - 1;
    memcpy(out + o, t + off, rest);
    out[o + rest] = 0;
    txt(x, y, out, f, c);
}

static const char *layout_display_name(void)
{
    const char *id = app_keyboard_layout_id();
    if (id && strcmp(id, "US") == 0) return "English (US)";
    return (id && id[0]) ? id : "English (US)";
}

static const char *send_action_name(uint8_t action)
{
    switch (action) {
    case BLE_ACTION_PASSWORD: return "发送密码";
    case BLE_ACTION_USERNAME: return "发送账号";
    case BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER: return "发送账号 + Tab + 密码 + Enter";
    default: return "发送";
    }
}

static const char *bt_target_status(const ble_status_t *st)
{
    if (st->suspended) return "已暂停";
    if (!st->has_target) return "未选择目标";
    if (st->connected) return "已连接";
    return "未连接";
}

static void draw_welcome(void)
{
    draw_header("密码管理器", NULL);
    txt_center(80, 21, "欢迎使用", F12, COL_TEXT);
    txt_center(80, 35, "本机尚无保险库", F10, COL_MUTED);
    txt_center(80, 49, "按中键设置主密码", F9, COL_ACCENT);
    draw_footer("中键 开始");
}

static void draw_fault(void)
{
    draw_header("保险库错误", NULL);
    txt_center(80, 16, "保险库无法打开", F11, COL_WARN);
    static const char *items[2] = { "重试", "清除保险库" };
    for (int i = 0; i < 2; i++) {
        int y = 31 + i * 15;
        bool sel = (s_fault_sel == i);
        draw_selection_row(8, y, 144, 14, sel);
        if (!sel) fb_round(8, y, 144, 14, 3, COL_PANEL);
        txt_center(80, y + 2, items[i], F10, (i == 1 && sel) ? COL_DANGER : (sel ? COL_TEXT : COL_MUTED));
    }
    draw_footer("↑↓选择 中键执行 数据不自动清除");
}

static void draw_lock(void)
{
    draw_header("密码管理器", NULL);
    const int fy = 18;
    fb_round(4, fy, 152, 17, 3, COL_PANEL);
    if (s_lock_focus == 0) draw_selection_row(4, fy, 152, 17, true);
    if (s_lock_pw[0] == 0) {
        txt(9, fy + 4, "按中键输入主密码", F9, COL_MUTED);
    } else {
        char disp[VAULT_PASSWORD_MAX_LEN * 4 + 16];
        mask_build(s_lock_pw, disp, sizeof(disp), 24);
        txt_fit(9, fy + 2, 144, disp, F11, COL_TEXT);
    }
    fb_round(36, 39, 88, 14, 3, s_lock_focus == 1 ? COL_ACCENT : COL_PANEL_HI);
    txt_center(80, 41, "解锁", F9, s_lock_focus == 1 ? COL_TEXT : COL_MUTED);
    uint32_t wait = app_unlock_wait_remaining_s();
    if (wait > 0) {
        char w[48];
        snprintf(w, sizeof(w), "请等待 %u 秒后再试", (unsigned)wait);
        txt_center(80, 54, w, F9, COL_WARN);
    }
    draw_footer("↑↓选择 中键输入/解锁");
}

static void draw_setup(void)
{
    draw_header("设置主密码", NULL);
    if (s_setup_step == 2) {
        txt_center(80, 17, "不可恢复警告", F11, COL_WARN);
        ui_lines_t L;
        memset(&L, 0, sizeof(L));
        lines_wrap(&L, "忘记主密码将无法找回数据；没有恢复码或后门。清空设备只能重新开始，备份同样需要正确的主密码。", F9, 150, LINE_VALUE);
        int y = 32;
        for (int i = 0; i < L.n && i < 3; i++) {
            txt_fit(4, y, 152, L.v[i].text, F9, COL_TEXT);
            y += 11;
        }
        lines_free(&L);
        const char *lbl[2] = { "返回修改", "确认创建" };
        draw_buttons(lbl, 2, s_setup_warn_sel, FOOT_Y, true);
        return;
    }
    txt_center(80, 16, s_setup_step == 0 ? "第 1 步：输入主密码" : "第 2 步：再次输入主密码", F10, COL_TEXT);
    const int fy = 30;
    fb_round(4, fy, 152, 16, 3, COL_PANEL);
    if (s_setup_focus == 0) draw_selection_row(4, fy, 152, 16, true);
    const char *pw = (s_setup_step == 0) ? s_setup_pw1 : s_setup_pw2;
    if (pw[0] == 0) {
        txt(9, fy + 3, "按中键输入主密码", F9, COL_MUTED);
    } else {
        char disp[VAULT_PASSWORD_MAX_LEN * 4 + 16];
        mask_build(pw, disp, sizeof(disp), 24);
        txt_fit(9, fy + 1, 144, disp, F11, COL_TEXT);
    }
    if (s_setup_hint[0]) {
        txt_fit(4, 50, 152, s_setup_hint, F9, COL_WARN);
    } else {
        txt_center(80, 50, "12–64 位可打印 ASCII，可含空格", F9, COL_MUTED);
    }
    const char *lbl[2] = { "下一步", "取消" };
    draw_buttons(lbl, 2, s_setup_focus - 1, FOOT_Y, false);
}

static void draw_list_tab(bool all)
{
    int count = all ? (int)vault_count() : home_fav_count();
    int sel = all ? s_all_sel : s_fav_sel;
    int scroll = all ? s_all_scroll : s_fav_scroll;
    if (count <= 0) {
        if (all) {
            txt_center(80, 30, "还没有凭据", F11, COL_TEXT);
            txt_center(80, 46, "按中键新建", F9, COL_ACCENT);
        } else {
            txt_center(80, 30, "还没有收藏", F11, COL_TEXT);
            txt_center(80, 46, "在凭据操作页收藏", F9, COL_MUTED);
        }
        return;
    }
    for (int r = 0; r < LIST_ROWS; r++) {
        int pos = scroll + r;
        if (pos >= count) break;
        int y = LIST_Y + r * LIST_ROW_H;
        bool selected = (pos == sel);
        fb_round(3, y, 154, LIST_ROW_H - 2, 3, selected ? COL_SELECT : COL_PANEL);
        if (selected) fb_fill(3, y + 2, 2, LIST_ROW_H - 6, COL_ACCENT);
        vault_index_t idx;
        size_t vi = 0;
        bool ok;
        if (all) ok = (vault_index_get((size_t)pos, &idx) == VAULT_OK);
        else ok = fav_vault_index_at(pos, &vi, &idx);
        if (!ok) continue;
        if (idx.corrupt) {
            txt(9, y + 1, "记录损坏", F10, COL_WARN);
            txt_fit(9, y + 13, 138, "无法打开、发送或编辑", F9, COL_MUTED);
            continue;
        }
        vault_record_t *rec = (vault_record_t *)malloc(sizeof(*rec));
        const char *title = "（无标题）";
        const char *user = NULL;
        if (rec && vault_read_at(all ? (size_t)pos : vi, rec) == VAULT_OK) {
            if (rec->title[0]) title = rec->title;
            user = rec->username;
        }
        int tw = idx.favorite ? 122 : 138;
        txt_fit(9, y + 1, tw, title, F10, COL_TEXT);
        if (idx.favorite) txt_right(153, y + 2, "★", F9, COL_WARN);
        if (user && user[0]) txt_fit(9, y + 13, 138, user, F9, COL_MUTED);
        else txt(9, y + 13, "无账号", F9, COL_DIM);
        if (rec) {
            secure_zero(rec, sizeof(*rec));
            free(rec);
        }
    }
    draw_scrollbar(157, LIST_Y, LIST_ROWS * LIST_ROW_H - 2, scroll, count, LIST_ROWS, COL_ACCENT);
}

static void draw_search_tab(void)
{
    fb_round(3, 15, 154, 13, 3, COL_PANEL);
    if (s_result_sel == 0) draw_selection_row(3, 15, 154, 13, true);
    txt(7, 16, "搜索", F9, COL_ACCENT);
    if (s_query[0]) txt_fit(34, 15, 118, s_query, F10, COL_TEXT);
    else txt(34, 16, "按中键输入", F9, COL_DIM);
    if (!s_query[0]) {
        txt_center(80, 34, "输入关键字搜索", F9, COL_MUTED);
        txt_center(80, 48, "标题/账号/网址/标签", F9, COL_DIM);
        return;
    }
    if (s_result_sel == 1) draw_selection_row(3, 28, 154, 11, true);
    txt(7, 28, "清空", F9, s_result_sel == 1 ? COL_TEXT : COL_ACCENT);
    if (s_result_count <= 0) {
        txt_center(80, 45, "没有匹配的凭据", F9, COL_MUTED);
        return;
    }
    for (int r = 0; r < SEARCH_ROWS; r++) {
        int pos = s_result_scroll + r;
        if (pos >= s_result_count) break;
        int y = 39 + r * 12;
        bool selected = (s_result_sel == 2 + pos);
        if (selected) {
            fb_round(3, y, 154, 12, 2, COL_SELECT);
            fb_fill(3, y + 2, 2, 8, COL_ACCENT);
        }
        vault_record_t *rec = (vault_record_t *)malloc(sizeof(*rec));
        const char *title = "（无标题）";
        bool corrupt = false;
        if (rec) {
            vault_err_t e = vault_get(s_results[pos], rec);
            if (e == VAULT_OK) {
                if (rec->title[0]) title = rec->title;
            } else if (e == VAULT_ERR_CORRUPT) {
                corrupt = true;
                title = "记录损坏";
            } else {
                title = "（无法读取）";
            }
        } else {
            title = "（内存不足）";
        }
        txt_fit(8, y, 144, title, F10, corrupt ? COL_WARN : COL_TEXT);
        if (rec) {
            secure_zero(rec, sizeof(*rec));
            free(rec);
        }
    }
}

static const char *const s_menu_items[] = {
    "新建凭据", "密码生成器", "蓝牙键盘", "管理入口", "设置", "清空凭据", "清除保险库", "锁定",
};
#define MENU_ITEM_COUNT ((int)(sizeof(s_menu_items) / sizeof(s_menu_items[0])))

static void draw_menu_tab(void)
{
    for (int r = 0; r < MENU_ROWS; r++) {
        int pos = s_menu_scroll + r;
        if (pos >= MENU_ITEM_COUNT) break;
        int y = MENU_Y + r * MENU_ROW_H;
        bool sel = (pos == s_menu_sel);
        fb_round(3, y, 154, MENU_ROW_H - 2, 3, sel ? COL_SELECT : COL_PANEL);
        if (sel) fb_fill(3, y + 2, 2, MENU_ROW_H - 6, COL_ACCENT);
        gfx_color_t c = sel ? COL_TEXT : COL_MUTED;
        if (pos == 5 || pos == 6) c = sel ? COL_DANGER : COL_MUTED; /* 清空凭据/清除保险库使用警示色 */
        txt(10, y + 1, s_menu_items[pos], F10, c);
    }
    draw_scrollbar(157, MENU_Y, MENU_ROWS * MENU_ROW_H - 2, s_menu_scroll, MENU_ITEM_COUNT, MENU_ROWS, COL_ACCENT);
}

static void draw_home(void)
{
    draw_tab_bar();
    if (s_tab == TAB_ALL) {
        draw_list_tab(true);
        draw_footer("←→标签 ↑↓选择 中键打开 长按锁定");
    } else if (s_tab == TAB_FAV) {
        draw_list_tab(false);
        draw_footer("←→标签 ↑↓选择 中键打开 长按锁定");
    } else if (s_tab == TAB_SEARCH) {
        draw_search_tab();
        draw_footer("←→标签 ↑↓选择 中键输入 长按锁定");
    } else {
        draw_menu_tab();
        draw_footer("←→标签 ↑↓选择 中键执行 长按锁定");
    }
}

/* ------------------------------ 详情 ------------------------------ */
static int info_max_top(void)
{
    int m = s_info_lines.n - INFO_ROWS;
    return m > 0 ? m : 0;
}

static bool detail_action_disabled(int i)
{
    bool p = s_rec.password[0] != 0;
    bool u = s_rec.username[0] != 0;
    switch (i) {
    case 0: case 3: return !p;
    case 1: return !u;
    case 2: return !(p && u);
    default: return false;
    }
}

static const char *detail_action_label(int i)
{
    switch (i) {
    case 0: return "发送密码";
    case 1: return "发送账号";
    case 2: return "发送账号+Tab+密码+Enter";
    case 3: return s_reveal ? "隐藏密码" : "显示密码";
    case 4: return "编辑";
    case 5: return s_rec.favorite ? "取消收藏" : "收藏";
    case 6: return "删除凭据";
    default: return "";
    }
}

static void draw_detail(void)
{
    draw_header(s_detail_sub == 0 ? "凭据信息" : "凭据操作", "←→切换");
    if (s_detail_sub == 0) {
        if (s_info_lines.n == 0) {
            txt_center(80, 34, "没有可显示的信息", F9, COL_MUTED);
        }
        for (int r = 0; r < INFO_ROWS; r++) {
            int i = s_info_top + r;
            if (i >= s_info_lines.n) break;
            int y = BODY_Y + r * 14;
            ui_line_t *ln = &s_info_lines.v[i];
            if (ln->label[0]) txt(4, y + 2, ln->label, F9, COL_ACCENT);
            const gfx_font_t *f = line_font(ln->style);
            gfx_color_t c = (ln->style == LINE_EMPTY) ? COL_DIM : COL_TEXT;
            txt_fit(INFO_VAL_X, y + 1, INFO_VAL_W, ln->text, f, c);
        }
        draw_scrollbar(157, BODY_Y, INFO_ROWS * 14, s_info_top, s_info_lines.n, INFO_ROWS, COL_ACCENT);
        if (s_reveal) draw_footer("密码显示中，按任意键隐藏");
        else draw_footer("←→切页 ↑↓滚动 长按返回");
    } else {
        for (int r = 0; r < ACTION_ROWS; r++) {
            int i = s_act_scroll + r;
            if (i >= 7) break;
            int y = BODY_Y + r * 12;
            bool sel = (i == s_act_sel);
            bool dis = detail_action_disabled(i);
            if (sel) {
                fb_round(3, y, 154, 12, 2, COL_SELECT);
                fb_fill(3, y + 2, 2, 8, COL_ACCENT);
            }
            gfx_color_t c = sel ? (dis ? COL_MUTED : COL_TEXT) : (dis ? COL_DIM : COL_MUTED);
            if (sel && i == 6) c = COL_DANGER;
            txt_fit(8, y, 146, detail_action_label(i), F10, c);
        }
        draw_scrollbar(157, BODY_Y, ACTION_ROWS * 12, s_act_scroll, 7, ACTION_ROWS, COL_ACCENT);
        draw_footer("←→切页 ↑↓选择 中键 长按返回");
    }
}

/* ------------------------------ 凭据表单 ------------------------------ */
#define FORM_ROW_H 15
#define FORM_VAL_X 42
#define FORM_VAL_W (SCR_W - 6 - FORM_VAL_X)

static int form_item_count(void)
{
    return 9;
}

static int form_item_h(int i)
{
    (void)i;
    return FORM_ROW_H;
}

static int form_item_y(int i, int scroll)
{
    int y = 16;
    for (int k = scroll; k < i; k++) y += form_item_h(k);
    return y;
}

static void form_scroll_fix(void)
{
    int cnt = form_item_count();
    s_form.sel = clamp_i(s_form.sel, 0, cnt - 1);
    int max_scroll = cnt - FORM_ROWS;
    if (max_scroll < 0) max_scroll = 0;
    if (s_form.scroll > max_scroll) s_form.scroll = max_scroll;
    if (s_form.scroll < 0) s_form.scroll = 0;
    if (s_form.sel < s_form.scroll) s_form.scroll = s_form.sel;
    if (s_form.sel >= s_form.scroll + FORM_ROWS) s_form.scroll = s_form.sel - FORM_ROWS + 1;
}

static bool form_field_locked(int i)
{
    if (i == 0) return s_form.title_locked;
    if (i == 1) return s_form.username_locked;
    return false;
}

static const char *form_footer_hint(void)
{
    if (s_form.sel >= 6) return "只读：请在 PC / 网页编辑";
    if (form_field_locked(s_form.sel)) return "非 ASCII 字段仅 PC / 网页可编辑";
    return "↑↓选择 中键编辑/执行 长按返回";
}

static void draw_form(void)
{
    draw_header(s_form.is_edit ? "编辑凭据" : "新建凭据", NULL);
    int cnt = form_item_count();
    for (int i = s_form.scroll; i < cnt && i < s_form.scroll + FORM_ROWS; i++) {
        int y = form_item_y(i, s_form.scroll);
        int h = form_item_h(i);
        if (y + h > BODY_BOTTOM + 1) break;
        bool sel = (i == s_form.sel);
        if (sel) draw_selection_row(3, y, 154, h - 2, true);
        else fb_round(3, y, 154, h - 2, 2, COL_PANEL);
        if (i < 3) {
            static const char *labels[3] = { "标题", "账号", "密码" };
            bool locked = form_field_locked(i);
            txt(6, y + 3, labels[i], F9, locked ? COL_WARN : COL_ACCENT);
            if (locked) {
                txt_fit(FORM_VAL_X, y + 3, FORM_VAL_W, "仅PC/网页可编辑", F9, COL_WARN);
            } else if (i == 0) {
                if (s_form.title[0]) txt_fit(FORM_VAL_X, y + 1, FORM_VAL_W, s_form.title, F10, COL_TEXT);
                else txt(FORM_VAL_X, y + 3, "（必填）", F9, COL_DIM);
            } else if (i == 1) {
                if (s_form.username[0]) txt_fit(FORM_VAL_X, y + 1, FORM_VAL_W, s_form.username, F10, COL_TEXT);
                else txt(FORM_VAL_X, y + 3, "（空）", F9, COL_DIM);
            } else {
                if (s_form.password[0]) txt(FORM_VAL_X, y + 2, "••••••••", F10, COL_TEXT);
                else txt(FORM_VAL_X, y + 3, "（空）", F9, COL_DIM);
            }
        } else if (i < 6) {
            static const char *actions[3] = { "生成密码…", "保存", "取消" };
            gfx_color_t c = (i == 5 && sel) ? COL_DANGER : COL_TEXT;
            txt(10, y + 1, actions[i - 3], F10, c);
        } else {
            static const char *labels[3] = { "网址", "分类标签", "备注" };
            const char *val = (i == 6) ? s_form.orig.url : (i == 7 ? s_form.orig.tags : s_form.orig.notes);
            txt(6, y + 3, labels[i - 6], F9, COL_MUTED);
            if (val[0]) txt_fit(FORM_VAL_X, y + 1, FORM_VAL_W, val, F10, COL_MUTED);
            else txt(FORM_VAL_X, y + 3, "（空）", F9, COL_DIM);
        }
    }
    draw_scrollbar(157, 16, FORM_ROWS * FORM_ROW_H - 2, s_form.scroll, cnt, FORM_ROWS, COL_ACCENT);
    draw_footer(form_footer_hint());
}

/* ============================== 160x80 绘制（二）：生成器/键盘/蓝牙/发送/管理/设置 ============================== */
static void txt_center_fit(int cx, int y, int max_w, const char *t, const gfx_font_t *f, gfx_color_t c)
{
    if (!t) return;
    int w = gfx_text_width(f, t);
    if (w <= max_w) {
        txt_center(cx, y, t, f, c);
    } else {
        txt_fit(cx - max_w / 2, y, max_w, t, f, c);
    }
}

/* ------------------------------ 生成器 ------------------------------ */
static int gen_item_count(void)
{
    return s_gen.origin == GEN_FROM_FORM ? 9 : 10;
}

static void gen_scroll_fix(void)
{
    int cnt = gen_item_count();
    s_gen.sel = clamp_i(s_gen.sel, 0, cnt - 1);
    if (s_gen.sel < s_gen.scroll) s_gen.scroll = s_gen.sel;
    if (s_gen.sel >= s_gen.scroll + GEN_ROWS) s_gen.scroll = s_gen.sel - GEN_ROWS + 1;
    int max_scroll = cnt - GEN_ROWS;
    if (max_scroll < 0) max_scroll = 0;
    if (s_gen.scroll > max_scroll) s_gen.scroll = max_scroll;
    if (s_gen.scroll < 0) s_gen.scroll = 0;
}

static const char *gen_action_label(int i, int cnt)
{
    /* 末三项固定为动作：独立入口（10 项）为 发送密码/保存为新凭据/返回；表单入口（9 项）为 使用此密码/返回。 */
    if (s_gen.origin == GEN_FROM_FORM) {
        if (i == cnt - 2) return "使用此密码";
        if (i == cnt - 1) return "返回";
    } else {
        if (i == cnt - 3) return "发送密码…";
        if (i == cnt - 2) return "保存为新凭据";
        if (i == cnt - 1) return "返回";
    }
    return "";
}

static void draw_generator(void)
{
    draw_header("密码生成器", "←→ 调整");
    int cnt = gen_item_count();
    for (int r = 0; r < GEN_ROWS; r++) {
        int i = s_gen.scroll + r;
        if (i >= cnt) break;
        int y = 16 + r * 12;
        bool sel = (i == s_gen.sel);
        fb_round(3, y, 154, 12, 2, sel ? COL_SELECT : COL_PANEL);
        if (sel) fb_fill(3, y + 2, 2, 8, COL_ACCENT);
        if (i == 0) {
            char v[16];
            snprintf(v, sizeof(v), "%d", s_gen.len);
            txt(8, y + 1, "长度", F9, COL_ACCENT);
            txt(38, y, v, F10, COL_TEXT);
            txt_right(153, y + 1, "←→", F9, COL_MUTED);
        } else if (i >= 1 && i <= 4) {
            /* 不用静态指针表，直接按项取值，避免不必要的静态重定位 */
            const char *nm = "大写字母";
            bool on = s_gen.upper;
            if (i == 2) { nm = "小写字母"; on = s_gen.lower; }
            else if (i == 3) { nm = "数字"; on = s_gen.digits; }
            else if (i == 4) { nm = "符号"; on = s_gen.symbols; }
            txt(8, y + 1, nm, F9, sel ? COL_TEXT : COL_MUTED);
            txt_right(153, y + 1, on ? "开" : "关", F9, on ? COL_OK : COL_DIM);
        } else if (i == 5) {
            txt(8, y + 1, "结果", F9, COL_ACCENT);
            if (s_gen.result_valid && s_gen.result[0]) {
                if (s_gen.revealed) {
                    txt_fit(40, y, 78, s_gen.result, F10, COL_WARN);
                } else {
                    txt_fit(40, y, 78, "••••••••", F10, COL_TEXT);
                }
            } else {
                txt(40, y + 1, "（空）", F9, COL_DIM);
            }
            txt_right(153, y + 1, s_gen.revealed ? "隐藏" : "显示", F9, COL_MUTED);
        } else if (i == 6) {
            txt(10, y + 1, "重新生成", F9, sel ? COL_TEXT : COL_MUTED);
        } else {
            txt(10, y + 1, gen_action_label(i, cnt), F9, sel ? COL_TEXT : COL_MUTED);
        }
    }
    draw_scrollbar(157, 16, GEN_ROWS * 12 - 2, s_gen.scroll, cnt, GEN_ROWS, COL_ACCENT);
    draw_footer("↑↓选择 ←→调整 中键执行 长按返回");
}

/* ------------------------------ 屏幕键盘 ------------------------------ */
#ifndef KB_ROWS
#define KB_ROWS 5
#endif

static const char *kb_page_name(int page)
{
    return page == 0 ? "字母" : (page == 1 ? "符号" : "符号2");
}

static const char *kb_cell_text(const kb_cell_t *c, char *tmp, size_t n)
{
    switch (c->kind) {
    case KBK_CHAR: {
        char ch = c->ch;
        if (s_kb.shift && ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        tmp[0] = ch;
        tmp[1] = 0;
        return tmp;
    }
    case KBK_CASE:
        return s_kb.shift ? "小写" : "大写";
    case KBK_REVEAL:
        return s_kb.revealed ? "隐藏" : "显示";
    default:
        return c->label ? c->label : "";
    }
}

static void draw_keyboard(void)
{
    draw_header(s_kb.title[0] ? s_kb.title : "输入", kb_page_name(s_kb.page));
    /* 输入预览：单行；超宽时保留尾部并加省略号；末尾画光标块 */
    if (s_kb.len <= 0) {
        txt(5, 15, "输入…", F9, COL_DIM);
    } else {
        char disp[VAULT_TITLE_MAX * 4 + 32];
        kb_build_display(disp, sizeof(disp));
        gfx_color_t c = s_kb.revealed ? COL_WARN : COL_TEXT;
        int w = gfx_text_width(F9, disp);
        if (w <= 146) {
            txt(5, 15, disp, F9, c);
            int cx = 5 + w + 1;
            if (cx > 155) cx = 155;
            fb_fill(cx, 17, 2, 9, COL_ACCENT);
        } else {
            txt_tail_fit(5, 15, 146, disp, F9, c);
            fb_fill(155, 17, 2, 9, COL_ACCENT);
        }
    }
    for (int row = 0; row < KB_ROWS; row++) {
        int count = 0;
        const kb_cell_t *cells = kb_row_cells(s_kb.page, row, &count);
        if (!cells || count <= 0) continue;
        int y = KB_Y + row * KB_ROW_H;
        int slot = 0;
        for (int c = 0; c < count; c++) {
            int span = cells[c].span > 0 ? cells[c].span : 1;
            int w = span * KB_CELL_W - KB_GAP;
            int x = KB_X + slot * KB_CELL_W;
            slot += span;
            bool sel = (s_kb.row == row && s_kb.cell == c);
            bool fn = (row >= 3) || cells[c].kind != KBK_CHAR;
            gfx_color_t bg = sel ? COL_ACCENT : (fn ? COL_PANEL_HI : COL_PANEL);
            fb_round(x, y, w, KB_KEY_H, 2, bg);
            char tmp[4];
            const char *lbl = kb_cell_text(&cells[c], tmp, sizeof(tmp));
            int ty = y - 2;
            txt_center(x + w / 2, ty, lbl, F9, sel ? COL_TEXT : COL_TEXT);
        }
    }
    /* 键盘页无页脚：临时提示条覆盖在输入预览行上，不遮挡按键。 */
    if (s_toast[0] && ui_now_ms() < s_toast_until) {
        fb_fill(0, 15, SCR_W, 11, COL_ACCENT_DK);
        txt_fit(5, 15, SCR_W - 10, s_toast, F9, COL_TEXT);
    }
}

/* ------------------------------ 蓝牙键盘 ------------------------------ */
static void fmt_bd_addr(const uint8_t *a, char *out, size_t n)
{
    snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static void draw_bt_menu(void)
{
    draw_header("蓝牙键盘", bt_target_status(&s_bt));
    const char *name = s_bt.target_name[0] ? s_bt.target_name : "（未选择目标）";
    txt(4, 15, "当前", F9, COL_ACCENT);
    txt_fit(32, 15, 90, name, F10, s_bt.has_target ? COL_TEXT : COL_DIM);
    const char *st = s_bt.connected ? "已连接" : (s_bt.suspended ? "已暂停" : (s_bt.has_target ? "未连接" : ""));
    if (st[0]) txt_right(156, 15, st, F9, s_bt.connected ? COL_OK : COL_MUTED);
    static const char *items[3] = { "配对新设备", "已绑定设备", "返回" };
    for (int i = 0; i < 3; i++) {
        int y = 28 + i * 12;
        bool sel = (s_bt_menu_sel == i);
        fb_round(3, y, 154, 12, 2, sel ? COL_SELECT : COL_PANEL);
        if (sel) fb_fill(3, y + 2, 2, 8, COL_ACCENT);
        txt(10, y, items[i], F10, sel ? COL_TEXT : COL_MUTED);
    }
    draw_footer("↑↓选择 中键执行 长按返回");
}

static void draw_bt_targets(void)
{
    draw_header("已绑定设备", "中键 操作");
    if (s_target_count <= 0) {
        txt_center(80, 26, "还没有已绑定设备", F11, COL_TEXT);
        txt_center(80, 44, "中键 配对新设备", F9, COL_ACCENT);
        draw_footer("中键配对 长按返回");
        return;
    }
    for (int r = 0; r < LIST_ROWS; r++) {
        int pos = s_targets_scroll + r;
        if (pos >= s_target_count) break;
        int y = LIST_Y + r * LIST_ROW_H;
        bool sel = (pos == s_targets_sel);
        fb_round(3, y, 154, LIST_ROW_H - 2, 3, sel ? COL_SELECT : COL_PANEL);
        if (sel) fb_fill(3, y + 2, 2, LIST_ROW_H - 6, COL_ACCENT);
        const ble_target_info_t *t = &s_targets[pos];
        txt_fit(9, y + 1, t->current ? 122 : 132, t->name[0] ? t->name : "未命名设备", F10, COL_TEXT);
        if (t->current) txt_right(153, y + 1, "当前", F9, COL_ACCENT);
        char addr[24];
        fmt_bd_addr(t->addr, addr, sizeof(addr));
        txt(9, y + 13, addr, F9, COL_MUTED);
        const char *st = t->connected ? "已连接" : "未连接";
        txt_right(153, y + 13, st, F9, t->connected ? COL_OK : COL_MUTED);
    }
    draw_scrollbar(157, LIST_Y, LIST_ROWS * LIST_ROW_H - 2, s_targets_scroll, s_target_count, LIST_ROWS, COL_ACCENT);
    draw_footer("↑↓选择 中键操作 长按返回");
}

static void draw_bt_target_act(void)
{
    draw_header("设备操作", s_bt.connected ? "已连接" : "未连接");
    txt(4, 15, "目标", F9, COL_ACCENT);
    txt_fit(32, 15, 122, s_target_cur_valid ? (s_target_cur.name[0] ? s_target_cur.name : "未命名设备") : "－", F10, COL_TEXT);
    static const char *items[3] = { "设为当前输出并连接", "重新连接", "删除绑定" };
    for (int i = 0; i < 3; i++) {
        int y = 26 + i * 12;
        bool sel = (s_target_act_sel == i);
        fb_round(3, y, 154, 12, 2, sel ? COL_SELECT : COL_PANEL);
        if (sel) fb_fill(3, y + 2, 2, 8, COL_ACCENT);
        gfx_color_t c = sel ? ((i == 2) ? COL_DANGER : COL_TEXT) : COL_MUTED;
        txt(10, y, items[i], F10, c);
    }
    draw_footer("↑↓选择 中键执行 长按返回");
}

static void draw_pair_wait(void)
{
    uint32_t rem = s_bt.pair_remaining_s;
    draw_header("配对新设备", "中键 取消");
    txt_center(80, 17, "请在目标设备输入以下配对码", F9, COL_MUTED);
    if (s_bt.pairing_code[0]) {
        char code[16];
        const char *src = s_bt.pairing_code;
        size_t n = strlen(src);
        if (n >= 6) snprintf(code, sizeof(code), "%.3s %.3s", src, src + 3);
        else snprintf(code, sizeof(code), "%s", src);
        txt_center(80, 30, code, F12, COL_ACCENT);
    } else {
        txt_center(80, 32, "等待配对码…", F10, COL_MUTED);
    }
    char line[48];
    snprintf(line, sizeof(line), "剩余 %u 秒", (unsigned)rem);
    txt_center(80, 50, line, F10, rem <= 10u ? COL_WARN : COL_TEXT);
    draw_footer("中键 取消配对");
}

static void draw_bt_result(void)
{
    draw_header("配对结果", NULL);
    txt_center(80, 17, s_btres_title, F11, s_btres_ok ? COL_OK : COL_WARN);
    ui_lines_t L;
    memset(&L, 0, sizeof(L));
    lines_wrap(&L, s_btres_body, F9, SCR_W - 10, LINE_VALUE);
    int ty = 32;
    for (int i = 0; i < L.n && i < 3; i++) {
        txt_center(80, ty, L.v[i].text, F9, COL_TEXT);
        ty += 11;
    }
    lines_free(&L);
    draw_footer("中键 返回蓝牙菜单");
}

/* ------------------------------ 发送流程 ------------------------------ */
static void draw_send_connect(void)
{
    draw_header("连接键盘", "中键 取消");
    char b[120];
    snprintf(b, sizeof(b), "正在连接「%s」…", s_send_target_name);
    ui_lines_t L;
    memset(&L, 0, sizeof(L));
    lines_wrap(&L, b, F10, SCR_W - 10, LINE_VALUE);
    int ty = 19;
    for (int i = 0; i < L.n && i < 2; i++) {
        txt_fit(5, ty, SCR_W - 10, L.v[i].text, F10, COL_TEXT);
        ty += 14;
    }
    lines_free(&L);
    txt_center(80, 49, "尚未发送任何内容", F9, COL_MUTED);
    draw_footer("中键 取消并返回");
}

static void draw_send_confirm(void)
{
    draw_header("确认发送", layout_display_name());
    txt_fit(4, 16, SCR_W - 8, send_action_name(s_send_action), F9, COL_ACCENT);
    char b[100];
    snprintf(b, sizeof(b), "目标：%s", s_send_target_name);
    txt_fit(4, 27, SCR_W - 8, b, F9, COL_TEXT);
    txt_fit(4, 39, SCR_W - 8, "光标放目标输入框，系统布局一致，", F9, COL_MUTED);
    txt_fit(4, 50, SCR_W - 8, "并使用英文输入法。", F9, COL_MUTED);
    const char *lbl[2] = { "取消", "开始发送" };
    draw_buttons(lbl, 2, s_send_confirm_sel, FOOT_Y, false);
}

static void draw_send_progress(void)
{
    draw_header("正在发送…", NULL);
    txt_center(80, 17, send_action_name(s_send_action), F9, COL_TEXT);
    if (s_send_target_name[0]) txt_center_fit(80, 29, SCR_W - 16, s_send_target_name, F9, COL_MUTED);
    fb_round(20, 42, 120, 5, 2, COL_PANEL_HI);
    int total = s_bt.send_total;
    int step = s_bt.send_step;
    if (total <= 0) total = 1;
    step = clamp_i(step, 0, total);
    int w = 120 * step / total;
    if (w < 2 && step > 0) w = 2;
    if (w > 120) w = 120;
    if (w > 0) fb_round(20, 42, w, 5, 2, COL_ACCENT);
    char b[40];
    if (s_bt.send_total > 0) snprintf(b, sizeof(b), "进度 %d/%d", step, total);
    else snprintf(b, sizeof(b), "请稍候");
    txt_center(80, 50, b, F9, COL_MUTED);
    draw_footer(s_send_cancel_req ? "正在取消…" : "中键 取消发送");
}

static void draw_send_result(void)
{
    draw_header("发送结果", NULL);
    const char *title = "发送失败";
    gfx_color_t tc = COL_WARN;
    if (s_send_result == BLE_SEND_RESULT_DONE) {
        title = "发送完成";
        tc = COL_OK;
    } else if (s_send_result == BLE_SEND_RESULT_CANCELLED) {
        title = "已取消发送";
    }
    txt_center(80, 17, title, F11, tc);
    char b[160];
    if (s_send_result == BLE_SEND_RESULT_DONE) {
        snprintf(b, sizeof(b), "已发送到「%s」；返回后密码保持隐藏。", s_send_target_name);
    } else {
        snprintf(b, sizeof(b), "目标设备可能已输入部分内容，请手动检查并清除；不会自动重发。");
    }
    ui_lines_t L;
    memset(&L, 0, sizeof(L));
    lines_wrap(&L, b, F9, SCR_W - 10, LINE_VALUE);
    int ty = 32;
    for (int i = 0; i < L.n && i < 3; i++) {
        txt_center(80, ty, L.v[i].text, F9, COL_TEXT);
        ty += 11;
    }
    lines_free(&L);
    draw_footer("中键 返回");
}

/* ------------------------------ 管理入口 ------------------------------ */
static const char *mgmt_restart_note(void)
{
    return "管理入口开启时将断开当前 HID 连接，并暂停蓝牙配对与发送。";
}

static void draw_mgmt_entry(void)
{
    draw_header("管理入口", NULL);
    static const char *items[3] = { "PC 管理（USB 串口）", "Wi-Fi 管理（无线热点）", "返回" };
    for (int i = 0; i < 3; i++) {
        int y = 16 + i * 12;
        bool sel = (s_mgmt_entry_sel == i);
        fb_round(3, y, 154, 12, 2, sel ? COL_SELECT : COL_PANEL);
        if (sel) fb_fill(3, y + 2, 2, 8, COL_ACCENT);
        txt(10, y, items[i], F10, sel ? COL_TEXT : COL_MUTED);
    }
    txt_center(80, 53, "进入将暂停蓝牙 HID 连接", F9, COL_WARN);
    draw_footer("↑↓选择 中键执行 长按返回");
}

static void draw_mgmt_pc(void)
{
    draw_header("PC 管理已开启", NULL);
    txt_center(80, 23, "请在 PC 工具管理", F11, COL_TEXT);
    txt_center(80, 44, "中键 关闭 PC 管理（需确认）", F9, COL_MUTED);
    draw_footer("长按中键 锁定并结束管理");
}

static void mgmt_wifi_lines(ui_lines_t *L)
{
    char rem[40];
    snprintf(rem, sizeof(rem), "%u 秒", (unsigned)s_info.idle_remaining_s);
    info_add(L, "SSID", s_info.ap_ssid[0] ? s_info.ap_ssid : "（无）", LINE_VALUE);
    info_add(L, "口令", s_info.ap_wpa[0] ? s_info.ap_wpa : "（无）", LINE_VALUE);
    info_add(L, "地址", s_info.ap_ip[0] ? s_info.ap_ip : "（无）", LINE_VALUE);
    info_add(L, "剩余", rem, LINE_VALUE);
}

static void draw_mgmt_wifi(void)
{
    draw_header("Wi-Fi 管理", s_mgmt_wifi_page == 0 ? "←→ 1/2" : "←→ 2/2");
    if (s_mgmt_wifi_page == 0) {
        ui_lines_t L;
        memset(&L, 0, sizeof(L));
        mgmt_wifi_lines(&L);
        for (int r = 0; r < INFO_ROWS; r++) {
            int i = s_mgmt_wifi_scroll + r;
            if (i >= L.n) break;
            int y = 16 + r * 14;
            ui_line_t *ln = &L.v[i];
            if (ln->label[0]) txt(4, y + 2, ln->label, F9, COL_ACCENT);
            const gfx_font_t *f = line_font(ln->style);
            gfx_color_t c = (ln->style == LINE_EMPTY) ? COL_DIM : COL_TEXT;
            txt_fit(INFO_VAL_X, y + 1, INFO_VAL_W, ln->text, f, c);
        }
        draw_scrollbar(157, 16, INFO_ROWS * 14 - 2, s_mgmt_wifi_scroll, L.n, INFO_ROWS, COL_ACCENT);
        lines_free(&L);
        draw_footer("↑↓滚动 ←→切页 长按锁定");
    } else {
        txt_center(80, 19, "关闭 Wi-Fi 管理", F11, COL_WARN);
        txt_center(80, 40, "中键确认关闭管理入口", F9, COL_MUTED);
        draw_footer("←→切页 中键确认 长按锁定");
    }
}

/* ------------------------------ 设置 ------------------------------ */
static const char *const s_set_items[] = { "自动锁定", "键盘布局", "修改主密码", "整理存储", "关于" };
#define SET_ITEM_COUNT 5
#define SET_VISIBLE_ROWS 4

static void draw_settings(void)
{
    draw_header("设置", NULL);
    for (int r = 0; r < SET_VISIBLE_ROWS; r++) {
        int pos = s_set_scroll + r;
        if (pos >= SET_ITEM_COUNT) break;
        int y = 15 + r * 12;
        bool sel = (pos == s_set_sel);
        fb_round(3, y, 154, 12, 2, sel ? COL_SELECT : COL_PANEL);
        if (sel) fb_fill(3, y + 2, 2, 8, COL_ACCENT);
        txt(10, y, s_set_items[pos], F10, sel ? COL_TEXT : COL_MUTED);
        char val[24];
        val[0] = 0;
        if (pos == 0) {
            snprintf(val, sizeof(val), "%u 秒", (unsigned)s_info.lock_timeout_s);
        } else if (pos == 1) {
            snprintf(val, sizeof(val), "%s", layout_display_name());
        }
        if (val[0]) txt_right(153, y + 1, val, F9, COL_ACCENT);
    }
    draw_scrollbar(157, 15, SET_VISIBLE_ROWS * 12 - 1, s_set_scroll, SET_ITEM_COUNT, SET_VISIBLE_ROWS, COL_ACCENT);
    draw_footer("↑↓选择 中键进入 长按返回");
}

static void draw_set_autolock(void)
{
    draw_header("自动锁定", "中键生效");
    int scroll = s_autolock_sel - (SET_VISIBLE_ROWS - 1);
    if (scroll > AUTOLOCK_OPT_COUNT - SET_VISIBLE_ROWS) scroll = AUTOLOCK_OPT_COUNT - SET_VISIBLE_ROWS;
    if (scroll < 0) scroll = 0;
    for (int r = 0; r < SET_VISIBLE_ROWS; r++) {
        int pos = scroll + r;
        if (pos >= AUTOLOCK_OPT_COUNT) break;
        int y = 15 + r * 12;
        bool sel = (pos == s_autolock_sel);
        fb_round(3, y, 154, 12, 2, sel ? COL_SELECT : COL_PANEL);
        if (sel) fb_fill(3, y + 2, 2, 8, COL_ACCENT);
        char t[24];
        snprintf(t, sizeof(t), "%u 秒", (unsigned)s_autolock_opts[pos]);
        txt(10, y + 1, t, F10, sel ? COL_TEXT : COL_MUTED);
        if (s_autolock_opts[pos] == s_info.lock_timeout_s) txt_right(153, y + 1, "当前", F9, COL_ACCENT);
    }
    draw_footer("↑↓选择 中键生效 长按返回");
}

static void draw_set_layout(void)
{
    draw_header("键盘布局", NULL);
    txt_center(80, 21, layout_display_name(), F12, COL_ACCENT);
    txt_center(80, 41, "目标系统需使用相同布局", F9, COL_MUTED);
    draw_footer("中键 切换 长按返回");
}

static void draw_set_pw(void)
{
    draw_header("修改主密码", NULL);
    if (s_pw_step == 3) {
        txt_center(80, 16, "不可恢复警告", F11, COL_WARN);
        ui_lines_t L;
        memset(&L, 0, sizeof(L));
        lines_wrap(&L, "修改后旧主密码立即失效；忘记新主密码将无法恢复数据。请先确认新主密码已妥善记住。", F9, SCR_W - 10, LINE_VALUE);
        int y = 30;
        for (int i = 0; i < L.n && i < 3; i++) {
            txt_fit(5, y, SCR_W - 10, L.v[i].text, F9, COL_TEXT);
            y += 11;
        }
        lines_free(&L);
        const char *lbl[2] = { "返回修改", "确认修改" };
        draw_buttons(lbl, 2, s_pw_warn_sel, FOOT_Y, true);
        return;
    }
    static const char *step_titles[3] = { "第 1 步：验证当前主密码", "第 2 步：输入新主密码", "第 3 步：再次输入新主密码" };
    txt_center(80, 15, step_titles[clamp_i(s_pw_step, 0, 2)], F9, COL_TEXT);
    const int fy = 29;
    fb_round(4, fy, 152, 16, 3, COL_PANEL);
    if (s_pw_focus == 0) draw_selection_row(4, fy, 152, 16, true);
    const char *pw = s_pw_step == 0 ? s_pw_cur : (s_pw_step == 1 ? s_pw_new : s_pw_conf);
    if (pw[0] == 0) {
        txt(9, fy + 3, "按中键输入", F9, COL_MUTED);
    } else {
        char disp[VAULT_PASSWORD_MAX_LEN * 4 + 16];
        mask_build(pw, disp, sizeof(disp), 24);
        txt_fit(9, fy + 1, 144, disp, F11, COL_TEXT);
    }
    if (s_pw_hint[0]) txt_fit(4, 50, SCR_W - 8, s_pw_hint, F9, COL_WARN);
    else txt_center(80, 50, "12–64 位可打印 ASCII，可含空格", F9, COL_MUTED);
    const char *lbl[2] = { "下一步", "取消" };
    draw_buttons(lbl, 2, s_pw_focus - 1, FOOT_Y, false);
}

static void draw_set_storage(void)
{
    draw_header("存储", NULL);
    char used[24], avail[24], total[24];
    size_t tu = s_info.capacity_used, tt = s_info.capacity_total;
    fmt_size(tu, used, sizeof(used));
    fmt_size(tt > tu ? tt - tu : 0, avail, sizeof(avail));
    fmt_size(tt, total, sizeof(total));
    char cnt[32];
    snprintf(cnt, sizeof(cnt), "%u 条", (unsigned)s_info.record_count);
    static const char *labels[4] = { "已用", "可用", "总容量", "有效条数" };
    const char *vals[4] = { used, avail, total, cnt };
    for (int i = 0; i < 4; i++) {
        int y = 15 + i * 11;
        txt(4, y + 1, labels[i], F9, COL_ACCENT);
        txt(46, y, vals[i], F10, COL_TEXT);
    }
    draw_footer("中键 整理存储 长按返回");
}

static void draw_about(void)
{
    draw_header("关于", NULL);
    static const char *labels[3] = { "固件版本", "设备短标识", "键盘布局" };
    char vals[3][32];
    snprintf(vals[0], sizeof(vals[0]), "%s", s_info.fw_version[0] ? s_info.fw_version : APP_FW_VERSION);
    snprintf(vals[1], sizeof(vals[1]), "%s", s_info.device_id[0] ? s_info.device_id : "－");
    snprintf(vals[2], sizeof(vals[2]), "%s", layout_display_name());
    for (int i = 0; i < 3; i++) {
        int y = 17 + i * 14;
        txt(4, y + 2, labels[i], F9, COL_ACCENT);
        txt(56, y, vals[i], F10, COL_TEXT);
    }
    draw_footer("长按中键 返回");
}

static void draw_reset_intro(void)
{
    draw_header("清除保险库", NULL);
    ui_lines_t L;
    memset(&L, 0, sizeof(L));
    lines_wrap(&L, "继续将永久删除本机保险库和全部凭据，且无法恢复。请确认仍需清除。", F9, SCR_W - 10, LINE_VALUE);
    int y = 15;
    for (int i = 0; i < L.n && i < 3; i++) {
        txt_fit(5, y, SCR_W - 10, L.v[i].text, F9, COL_TEXT);
        y += 11;
    }
    lines_free(&L);
    const char *lbl[2] = { "返回", "继续清除" };
    draw_buttons(lbl, 2, s_reset_sel, FOOT_Y, true);
}

/* ------------------------------ 总绘制入口 ------------------------------ */
static void draw_screen(void)
{
    fb_fill(0, 0, SCR_W, SCR_H, COL_BG);
    switch (s_scr) {
    case SCR_WELCOME: draw_welcome(); break;
    case SCR_FAULT: draw_fault(); break;
    case SCR_LOCK: draw_lock(); break;
    case SCR_SETUP: draw_setup(); break;
    case SCR_HOME: draw_home(); break;
    case SCR_DETAIL: draw_detail(); break;
    case SCR_FORM: draw_form(); break;
    case SCR_GENERATOR: draw_generator(); break;
    case SCR_KEYBOARD: draw_keyboard(); break;
    case SCR_BT_MENU: draw_bt_menu(); break;
    case SCR_BT_TARGETS: draw_bt_targets(); break;
    case SCR_BT_TARGET_ACT: draw_bt_target_act(); break;
    case SCR_BT_PAIR_WAIT: draw_pair_wait(); break;
    case SCR_BT_RESULT: draw_bt_result(); break;
    case SCR_SEND_CONNECT: draw_send_connect(); break;
    case SCR_SEND_CONFIRM: draw_send_confirm(); break;
    case SCR_SEND_PROGRESS: draw_send_progress(); break;
    case SCR_SEND_RESULT: draw_send_result(); break;
    case SCR_MGMT_ENTRY: draw_mgmt_entry(); break;
    case SCR_MGMT_PC: draw_mgmt_pc(); break;
    case SCR_MGMT_WIFI: draw_mgmt_wifi(); break;
    case SCR_SETTINGS: draw_settings(); break;
    case SCR_SET_AUTOLOCK: draw_set_autolock(); break;
    case SCR_SET_LAYOUT: draw_set_layout(); break;
    case SCR_SET_PW: draw_set_pw(); break;
    case SCR_SET_STORAGE: draw_set_storage(); break;
    case SCR_ABOUT: draw_about(); break;
    case SCR_RESET_INTRO: draw_reset_intro(); break;
    case SCR_MSG: draw_msg(); break;
    case SCR_BOOT:
    default:
        txt_center(80, 33, "正在启动…", F11, COL_MUTED);
        break;
    }
    if (s_dlg != DLG_NONE && s_scr != SCR_MSG) draw_dialog();
}

/* ============================== 按键处理、轮询与 UI 任务 ============================== */
static uint64_t s_pair_cancel_ms = 0;
static uint32_t s_lock_wait_shown = 0xFFFFFFFFu;

static void home_search_move(int d)
{
    int total = s_query[0] ? (2 + s_result_count) : 1;
    int ns = cycle_i(s_result_sel, d, total);
    if (ns == s_result_sel) return;
    s_result_sel = ns;
    if (ns >= 2) {
        int pos = ns - 2;
        if (pos < s_result_scroll) s_result_scroll = pos;
        if (pos >= s_result_scroll + SEARCH_ROWS) s_result_scroll = pos - SEARCH_ROWS + 1;
        int max_scroll = s_result_count - SEARCH_ROWS;
        if (max_scroll < 0) max_scroll = 0;
        if (s_result_scroll > max_scroll) s_result_scroll = max_scroll;
        if (s_result_scroll < 0) s_result_scroll = 0;
    }
    s_dirty = true;
}

static void handle_home_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        lock_now();
        return;
    }
    if (ev->key == KEY_LEFT && ev->type != KEY_EV_LONG) {
        go_home_tab((uint8_t)cycle_i((int)s_tab, -1, (int)TAB_COUNT), false);
        return;
    }
    if (ev->key == KEY_RIGHT && ev->type != KEY_EV_LONG) {
        go_home_tab((uint8_t)cycle_i((int)s_tab, 1, (int)TAB_COUNT), false);
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int d = (ev->key == KEY_DOWN) ? 1 : -1;
        switch (s_tab) {
        case TAB_ALL: {
            int cnt = (int)vault_count();
            if (cnt <= 0) return;
            int ns = cycle_i(s_all_sel, d, cnt);
            if (ns != s_all_sel) {
                s_all_sel = ns;
                list_scroll_adjust(s_all_sel, &s_all_scroll, cnt, LIST_ROWS);
                s_dirty = true;
            }
            break;
        }
        case TAB_FAV: {
            int cnt = home_fav_count();
            if (cnt <= 0) return;
            int ns = cycle_i(s_fav_sel, d, cnt);
            if (ns != s_fav_sel) {
                s_fav_sel = ns;
                list_scroll_adjust(s_fav_sel, &s_fav_scroll, cnt, LIST_ROWS);
                s_dirty = true;
            }
            break;
        }
        case TAB_SEARCH:
            home_search_move(d);
            break;
        case TAB_MENU: {
            int ns = cycle_i(s_menu_sel, d, MENU_ITEM_COUNT);
            if (ns != s_menu_sel) {
                s_menu_sel = ns;
                list_scroll_adjust(s_menu_sel, &s_menu_scroll, MENU_ITEM_COUNT, MENU_ROWS);
                s_dirty = true;
            }
            break;
        }
        default:
            break;
        }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        switch (s_tab) {
        case TAB_ALL: {
            int cnt = (int)vault_count();
            if (cnt <= 0) {
                form_open_new(FORM_FROM_ALL_EMPTY);
            } else {
                open_detail_by_index((size_t)clamp_i(s_all_sel, 0, cnt - 1), TAB_ALL, 0);
            }
            break;
        }
        case TAB_FAV: {
            int cnt = home_fav_count();
            if (cnt <= 0) {
                ui_toast("可在凭据操作页收藏");
                break;
            }
            size_t vi = 0;
            vault_index_t idx;
            if (fav_vault_index_at(clamp_i(s_fav_sel, 0, cnt - 1), &vi, &idx)) {
                open_detail_by_index(vi, TAB_FAV, 0);
            }
            break;
        }
        case TAB_SEARCH: {
            if (s_result_sel == 0) {
                kb_open(KB_SEARCH, SCR_HOME, "搜索", 64, false, false, s_query);
                s_dirty = true;
            } else if (s_result_sel == 1) {
                s_query[0] = 0;
                search_free_results();
                s_result_sel = 0;
                s_result_scroll = 0;
                s_dirty = true;
            } else {
                int pos = clamp_i(s_result_sel - 2, 0, s_result_count - 1);
                if (s_results && pos >= 0 && pos < s_result_count) {
                    open_detail_by_id(s_results[pos], TAB_SEARCH, pos);
                }
            }
            break;
        }
        case TAB_MENU:
            switch (s_menu_sel) {
            case 0: form_open_new(FORM_FROM_MENU); break;
            case 1: gen_open(GEN_FROM_MENU); break;
            case 2: bt_enter_menu(); break;
            case 3: s_mgmt_entry_sel = 0; s_scr = SCR_MGMT_ENTRY; s_dirty = true; break;
            case 4: s_set_sel = 0; s_set_scroll = 0; s_scr = SCR_SETTINGS; s_dirty = true; break;
            case 5: open_clear_records_confirm(); break;
            case 6: open_reset_intro(CLEAR_SRC_MENU); break;
            case 7: lock_now(); break;
            default: break;
            }
            break;
        default:
            break;
        }
    }
}

/* ------------------------------ 详情 ------------------------------ */
static void detail_hide_reveal(void)
{
    s_reveal = false;
    s_reveal_ms = 0;
    build_info_lines();
    if (s_info_pw_line > info_max_top()) s_info_pw_line = info_max_top();
    if (s_info_pw_line < 0) s_info_pw_line = 0;
    s_dirty = true;
}

static void do_detail_action(int i)
{
    if (!s_rec_valid) { close_detail(); return; }
    switch (i) {
    case 0:
        if (detail_action_disabled(0)) { ui_toast("密码为空，无法发送"); break; }
        s_send_origin = SEND_FROM_DETAIL;
        send_precheck(BLE_ACTION_PASSWORD);
        break;
    case 1:
        if (detail_action_disabled(1)) { ui_toast("账号为空，无法发送"); break; }
        s_send_origin = SEND_FROM_DETAIL;
        send_precheck(BLE_ACTION_USERNAME);
        break;
    case 2:
        if (detail_action_disabled(2)) { ui_toast("账号或密码为空，无法发送"); break; }
        s_send_origin = SEND_FROM_DETAIL;
        send_precheck(BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER);
        break;
    case 3:
        if (s_rec.password[0] == 0) { ui_toast("密码为空"); break; }
        s_reveal = true;
        s_reveal_ms = ui_now_ms();
        s_detail_sub = 0;
        build_info_lines();
        s_info_pw_line = clamp_i(s_info_pw_line, 0, info_max_top());
        s_info_top = s_info_pw_line;
        s_dirty = true;
        break;
    case 4:
        form_open_edit(FORM_FROM_DETAIL);
        break;
    case 5:
        do_toggle_favorite();
        break;
    case 6:
        dlg_open(DLG_DELETE_RECORD, "删除凭据？", "删除后不可恢复；该凭据将从本机保险库中移除。", "取消", "删除", true);
        break;
    default:
        break;
    }
}

static void handle_detail_key(const key_event_t *ev)
{
    if (s_reveal) {
        detail_hide_reveal();
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        close_detail();
        return;
    }
    if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        s_detail_sub = (uint8_t)(s_detail_sub == 0 ? 1 : 0);
        if (s_detail_sub == 1) {
            s_act_sel = clamp_i(s_act_sel, 0, 6);
            list_scroll_adjust(s_act_sel, &s_act_scroll, 7, ACTION_ROWS);
        }
        s_dirty = true;
        return;
    }
    if (s_detail_sub == 0) {
        if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
            int mt = info_max_top();
            int nt = clamp_i(s_info_top + ((ev->key == KEY_DOWN) ? 1 : -1), 0, mt);
            if (nt != s_info_top) { s_info_top = nt; s_dirty = true; }
        }
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int ns = cycle_i(s_act_sel, (ev->key == KEY_DOWN) ? 1 : -1, 7);
        if (ns != s_act_sel) {
            s_act_sel = ns;
            list_scroll_adjust(s_act_sel, &s_act_scroll, 7, ACTION_ROWS);
            s_dirty = true;
        }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        do_detail_action(s_act_sel);
    }
}

/* ------------------------------ 表单 ------------------------------ */
static void handle_form_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        form_leave();
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int cnt = form_item_count();
        int ns = cycle_i(s_form.sel, (ev->key == KEY_DOWN) ? 1 : -1, cnt);
        if (ns != s_form.sel) {
            s_form.sel = ns;
            form_scroll_fix();
            s_dirty = true;
        }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        switch (s_form.sel) {
        case 0:
            if (s_form.title_locked) { ui_toast("标题含非 ASCII 字符，仅 PC / 网页可编辑"); break; }
            kb_open(KB_TITLE, SCR_FORM, "编辑标题", VAULT_TITLE_MAX, false, false, s_form.title);
            s_dirty = true;
            break;
        case 1:
            if (s_form.username_locked) { ui_toast("账号含非 ASCII 字符，仅 PC / 网页可编辑"); break; }
            kb_open(KB_USERNAME, SCR_FORM, "编辑账号", VAULT_USERNAME_MAX, false, false, s_form.username);
            s_dirty = true;
            break;
        case 2:
            kb_open(KB_PASSWORD, SCR_FORM, "编辑密码", VAULT_PASSWORD_MAX_LEN, true, true, s_form.password);
            s_dirty = true;
            break;
        case 3:
            gen_open(GEN_FROM_FORM);
            break;
        case 4:
            if (!s_form.title_locked && title_is_blank(s_form.title)) { ui_toast("标题不能为空"); break; }
            do_save_record();
            break;
        case 5:
            form_leave();
            break;
        default:
            ui_toast("请在 PC / 网页编辑此字段");
            break;
        }
    }
}

/* ------------------------------ 生成器 ------------------------------ */
static void gen_toggle_class(int idx)
{
    bool *f[4] = { &s_gen.upper, &s_gen.lower, &s_gen.digits, &s_gen.symbols };
    bool *p = f[idx];
    if (*p) {
        int on = (s_gen.upper ? 1 : 0) + (s_gen.lower ? 1 : 0) + (s_gen.digits ? 1 : 0) + (s_gen.symbols ? 1 : 0);
        if (on <= 1) { ui_toast("至少保留一类字符"); return; }
        *p = false;
    } else {
        *p = true;
    }
    gen_reroll();
    s_dirty = true;
}

static void handle_gen_key(const key_event_t *ev)
{
    if (s_gen.revealed) {
        s_gen.revealed = false;
        s_gen.reveal_ms = 0;
        s_dirty = true;
        return;
    }
    int cnt = gen_item_count();
    s_gen.sel = clamp_i(s_gen.sel, 0, cnt - 1);
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        gen_leave();
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int ns = cycle_i(s_gen.sel, (ev->key == KEY_DOWN) ? 1 : -1, cnt);
        if (ns != s_gen.sel) {
            s_gen.sel = ns;
            gen_scroll_fix();
            s_dirty = true;
        }
        return;
    }
    int d = 0;
    if (ev->key == KEY_LEFT) d = -1;
    else if (ev->key == KEY_RIGHT) d = 1;
    bool center = (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT);
    if (center) {
        int i = s_gen.sel;
        if (i >= 1 && i <= 4) { gen_toggle_class(i - 1); return; }
        if (i == 5) {
            if (!s_gen.result_valid) return;
            s_gen.revealed = !s_gen.revealed;
            s_gen.reveal_ms = s_gen.revealed ? ui_now_ms() : 0;
            s_dirty = true;
            return;
        }
        if (i == 6) { gen_reroll(); return; }
        if (i == cnt - 1) { gen_leave(); return; }
        if (s_gen.origin == GEN_FROM_FORM) {
            if (i == cnt - 2) {
                if (!s_gen.result_valid) { ui_toast("还没有生成结果"); return; }
                copy_str(s_form.password, sizeof(s_form.password), s_gen.result);
                gen_leave();
            }
            return;
        }
        if (i == cnt - 3) {
            if (!s_gen.result_valid) { ui_toast("还没有生成结果"); return; }
            s_send_origin = SEND_FROM_GEN;
            send_precheck(BLE_ACTION_PASSWORD);
        } else if (i == cnt - 2) {
            if (!s_gen.result_valid) { ui_toast("还没有生成结果"); return; }
            form_open_new(FORM_FROM_GEN);
            copy_str(s_form.password, sizeof(s_form.password), s_gen.result);
            s_form.sel = 0;
            s_dirty = true;
        }
        return;
    }
    if (d == 0) return;
    int i = s_gen.sel;
    if (i == 0) {
        int nl = clamp_i(s_gen.len + d, GEN_MIN_LEN, GEN_MAX_LEN);
        if (nl != s_gen.len) {
            s_gen.len = nl;
            gen_reroll();
        }
        s_dirty = true;
        return;
    }
    if (i >= 1 && i <= 4) { gen_toggle_class(i - 1); return; }
    if (i == 5) {
        if (!s_gen.result_valid) return;
        if (d > 0) {
            s_gen.revealed = true;
            s_gen.reveal_ms = ui_now_ms();
        } else {
            s_gen.revealed = false;
            s_gen.reveal_ms = 0;
        }
        s_dirty = true;
        return;
    }
}

/* ------------------------------ 屏幕键盘 ------------------------------ */
static void kb_clamp_cell(void)
{
    int count = 0;
    kb_row_cells(s_kb.page, s_kb.row, &count);
    if (count < 1) count = 1;
    s_kb.cell = clamp_i(s_kb.cell, 0, count - 1);
}

static void handle_kb_key(const key_event_t *ev)
{
    if (s_kb.revealed) {
        s_kb.revealed = false;
        s_kb.reveal_ms = 0;
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        uint8_t prev = s_kb.prev_scr;
        kb_close();
        s_scr = prev;
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int nr = cycle_i(s_kb.row, (ev->key == KEY_DOWN) ? 1 : -1, KB_ROWS);
        if (nr != s_kb.row) {
            s_kb.row = nr;
            kb_clamp_cell();
            s_dirty = true;
        }
        return;
    }
    if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        int count = 0;
        kb_row_cells(s_kb.page, s_kb.row, &count);
        if (count <= 0) return;
        /* 左右移动按当前行键数循环：首列再按左键到末列，末列再按右键回首列。 */
        int cur = clamp_i(s_kb.cell, 0, count - 1);
        int step = (ev->key == KEY_RIGHT) ? 1 : -1;
        int nc = (cur + step + count) % count;
        if (nc != s_kb.cell) {
            s_kb.cell = nc;
            s_dirty = true;
        }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        int count = 0;
        const kb_cell_t *cells = kb_row_cells(s_kb.page, s_kb.row, &count);
        if (!cells || count <= 0) return;
        int col = clamp_i(s_kb.cell, 0, count - 1);
        const kb_cell_t *c = &cells[col];
        switch (c->kind) {
        case KBK_CHAR: {
            char ch = c->ch;
            if (s_kb.shift && ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
            kb_append(ch);
            if (s_kb.shift) s_kb.shift = false;
            s_dirty = true;
            break;
        }
        case KBK_DEL:
            kb_backspace();
            s_dirty = true;
            break;
        case KBK_SPACE:
            kb_append(' ');
            s_dirty = true;
            break;
        case KBK_CASE:
            s_kb.shift = !s_kb.shift;
            s_dirty = true;
            break;
        case KBK_PAGE:
            s_kb.page = (uint8_t)((s_kb.page + 1) % 3);
            kb_clamp_cell();
            s_dirty = true;
            break;
        case KBK_SYMBOL:
            s_kb.page = (uint8_t)(s_kb.page == 0 ? 1 : 0);
            kb_clamp_cell();
            s_dirty = true;
            break;
        case KBK_REVEAL:
            if (s_kb.has_reveal) {
                s_kb.revealed = !s_kb.revealed;
                s_kb.reveal_ms = s_kb.revealed ? ui_now_ms() : 0;
                s_dirty = true;
            }
            break;
        case KBK_DONE:
            do_kb_commit();
            break;
        case KBK_CANCEL: {
            uint8_t prev = s_kb.prev_scr;
            kb_close();
            s_scr = prev;
            s_dirty = true;
            break;
        }
        default:
            break;
        }
    }
}

/* ------------------------------ 锁定 / 欢迎 / 错误 / 设置主密码 ------------------------------ */
static void handle_lock_key(const key_event_t *ev)
{
    if (ev->key == KEY_UP || ev->key == KEY_DOWN || ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        int nf = cycle_i(s_lock_focus, (ev->key == KEY_DOWN || ev->key == KEY_RIGHT) ? 1 : -1, 2);
        if (nf != s_lock_focus) { s_lock_focus = nf; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (s_lock_focus == 0) {
            kb_open(KB_LOCK, SCR_LOCK, "主密码", VAULT_PASSWORD_MAX_LEN, true, false, s_lock_pw);
            s_dirty = true;
        } else {
            do_unlock();
        }
    }
}

static void handle_fault_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        open_reset_intro(CLEAR_SRC_FAULT);
        return;
    }
    if (ev->type == KEY_EV_LONG) return;
    if (ev->key == KEY_UP || ev->key == KEY_DOWN || ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        int nf = cycle_i(s_fault_sel, (ev->key == KEY_DOWN || ev->key == KEY_RIGHT) ? 1 : -1, 2);
        if (nf != s_fault_sel) { s_fault_sel = nf; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (s_fault_sel == 1) {
            open_reset_intro(CLEAR_SRC_FAULT);
            return;
        }
        if (s_retrying_init) return;
        s_retrying_init = true;
        blocking_begin("正在重新挂载", "请稍候");
        vault_err_t err = app_retry_init();
        app_get_info(&s_info);
        blocking_end();
        s_retrying_init = false;
        if (!s_info.vault_fault) {
            on_locked();
            if (s_info.vault_exists) ui_toast("保险库已恢复，请解锁");
            else ui_toast("未发现保险库，请重新设置");
        } else {
            char body[160];
            char code[32];
            snprintf(body, sizeof(body), "仍无法打开保险库：%s。可重试，或清除保险库后重新开始。", err_text(err));
            err_code_vault(err, code, sizeof(code));
            msg_open_code("重试失败", body, code, "重试", ACT_FAULT, NULL, ACT_NONE, false);
        }
    }
}

static void handle_setup_key(const key_event_t *ev)
{
    if (s_setup_step == 2) {
        if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
            s_setup_step = 1;
            s_setup_focus = 0;
            secure_zero(s_setup_pw2, sizeof(s_setup_pw2));
            s_setup_hint[0] = 0;
            s_dirty = true;
            return;
        }
        if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT ||
            ev->key == KEY_UP || ev->key == KEY_DOWN) {
            int nw = cycle_i(s_setup_warn_sel, (ev->key == KEY_RIGHT || ev->key == KEY_DOWN) ? 1 : -1, 2);
            if (nw != s_setup_warn_sel) { s_setup_warn_sel = nw; s_dirty = true; }
            return;
        }
        if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
            if (s_setup_warn_sel == 0) {
                s_setup_step = 1;
                s_setup_focus = 0;
                secure_zero(s_setup_pw2, sizeof(s_setup_pw2));
                s_setup_hint[0] = 0;
                s_dirty = true;
            } else {
                do_create_vault();
            }
        }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        if (s_setup_step == 1) {
            s_setup_step = 0;
            s_setup_focus = 0;
            secure_zero(s_setup_pw2, sizeof(s_setup_pw2));
            s_setup_hint[0] = 0;
        } else {
            setup_clear();
            s_scr = SCR_WELCOME;
        }
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN || ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        int nf = cycle_i(s_setup_focus, (ev->key == KEY_DOWN || ev->key == KEY_RIGHT) ? 1 : -1, 3);
        if (nf != s_setup_focus) { s_setup_focus = nf; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (s_setup_focus == 0) {
            const char *pw = (s_setup_step == 0) ? s_setup_pw1 : s_setup_pw2;
            kb_open(s_setup_step == 0 ? KB_SETUP1 : KB_SETUP2, SCR_SETUP,
                    s_setup_step == 0 ? "输入主密码" : "再次输入主密码",
                    VAULT_PASSWORD_MAX_LEN, true, false, pw);
            s_dirty = true;
        } else if (s_setup_focus == 1) {
            if (s_setup_step == 0) setup_validate_first();
            else setup_validate_second();
        } else {
            setup_clear();
            s_scr = SCR_WELCOME;
            s_dirty = true;
        }
    }
}

/* ------------------------------ 重置入口（解锁后菜单 / 错误页） ------------------------------ */
static void handle_reset_intro_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        reset_flow_cancel_to_source();
        return;
    }
    if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT || ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int nf = cycle_i(s_reset_sel, (ev->key == KEY_RIGHT || ev->key == KEY_DOWN) ? 1 : -1, 2);
        if (nf != s_reset_sel) { s_reset_sel = nf; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (s_reset_sel == 0) {
            reset_flow_cancel_to_source();
        } else {
            dlg_open(DLG_RESET_WARN, "清除保险库？",
                     "此操作将永久删除本机保险库与所有凭据，且无法恢复。",
                     "取消", "继续清除", true);
        }
    }
}

/* ------------------------------ 蓝牙键盘 ------------------------------ */
static const char DLG_PAIR_INTRO_BODY[] = "配对窗口 120 秒；期间会断开当前连接并开始广播。请确认目标设备由你控制。";

static void open_pair_intro(void)
{
    dlg_open(DLG_PAIR_INTRO, "配对新设备", DLG_PAIR_INTRO_BODY, "取消", "开始配对", false);
}

static void handle_bt_menu_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        go_home_tab(TAB_MENU, false);
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int ns = cycle_i(s_bt_menu_sel, (ev->key == KEY_DOWN) ? 1 : -1, 3);
        if (ns != s_bt_menu_sel) { s_bt_menu_sel = ns; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        switch (s_bt_menu_sel) {
        case 0: open_pair_intro(); break;
        case 1:
            bt_refresh_targets();
            s_targets_sel = 0;
            s_targets_scroll = 0;
            s_scr = SCR_BT_TARGETS;
            s_dirty = true;
            break;
        case 2: go_home_tab(TAB_MENU, false); break;
        default: break;
        }
    }
}

static void handle_bt_targets_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        bt_enter_menu();
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        if (s_target_count <= 0) return;
        int ns = cycle_i(s_targets_sel, (ev->key == KEY_DOWN) ? 1 : -1, s_target_count);
        if (ns != s_targets_sel) {
            s_targets_sel = ns;
            list_scroll_adjust(s_targets_sel, &s_targets_scroll, s_target_count, LIST_ROWS);
            s_dirty = true;
        }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (s_target_count <= 0) {
            open_pair_intro();
            return;
        }
        int pos = clamp_i(s_targets_sel, 0, s_target_count - 1);
        s_target_cur = s_targets[pos];
        s_target_cur_valid = true;
        s_target_act_sel = 0;
        s_scr = SCR_BT_TARGET_ACT;
        s_dirty = true;
    }
}

static void handle_bt_target_act_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        bt_refresh_targets();
        s_scr = SCR_BT_TARGETS;
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int ns = cycle_i(s_target_act_sel, (ev->key == KEY_DOWN) ? 1 : -1, 3);
        if (ns != s_target_act_sel) { s_target_act_sel = ns; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        switch (s_target_act_sel) {
        case 0: do_set_current(); break;
        case 1: do_reconnect(); break;
        case 2:
            dlg_open(DLG_BT_FORGET, "删除绑定？",
                     "删除后本机将忘记该设备；请在目标系统也忽略或忘记它。",
                     "取消", "删除", true);
            break;
        default: break;
        }
    }
}

static void handle_pair_wait_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        s_pair_cancel_ms = ui_now_ms();
        ble_hid_pairing_cancel();
        s_dirty = true;
    }
}

static void handle_bt_result_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER &&
        (ev->type == KEY_EV_SHORT || ev->type == KEY_EV_LONG)) {
        bt_enter_menu();
    }
}

/* ------------------------------ 发送流程 ------------------------------ */
static void handle_send_connect_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        send_return_to_origin();
    }
}

static void handle_send_confirm_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        send_return_to_origin();
        return;
    }
    if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        int ns = cycle_i(s_send_confirm_sel, (ev->key == KEY_RIGHT) ? 1 : -1, 2);
        if (ns != s_send_confirm_sel) { s_send_confirm_sel = ns; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (s_send_confirm_sel == 0) send_return_to_origin();
        else send_confirm_start();
    }
}

static void handle_send_progress_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (!s_send_cancel_req && s_send_result == BLE_SEND_RESULT_RUNNING) {
            s_send_cancel_req = true;
            s_send_cancel_ms = ui_now_ms();
            ble_hid_send_cancel();
            s_dirty = true;
        }
    }
}

static void handle_send_result_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && (ev->type == KEY_EV_SHORT || ev->type == KEY_EV_LONG)) {
        send_return_to_origin();
    }
}

/* ------------------------------ 管理入口 ------------------------------ */
static void handle_mgmt_entry_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        go_home_tab(TAB_MENU, false);
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int ns = cycle_i(s_mgmt_entry_sel, (ev->key == KEY_DOWN) ? 1 : -1, 3);
        if (ns != s_mgmt_entry_sel) { s_mgmt_entry_sel = ns; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        switch (s_mgmt_entry_sel) {
        case 0:
            dlg_open(DLG_MGMT_PC_START, "开启 PC 管理？", mgmt_restart_note(), "取消", "进入", false);
            break;
        case 1:
            dlg_open(DLG_MGMT_WEB_START, "开启 Wi-Fi 管理？", mgmt_restart_note(), "取消", "进入", false);
            break;
        case 2:
            go_home_tab(TAB_MENU, false);
            break;
        default: break;
        }
    }
}

static void handle_mgmt_pc_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        lock_now();
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        dlg_open(DLG_MGMT_PC_CLOSE, "关闭 PC 管理？", "关闭后 PC 工具将无法继续访问管理入口。", "取消", "关闭", true);
    }
}

static void handle_mgmt_wifi_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        lock_now();
        return;
    }
    if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        if (ev->type == KEY_EV_LONG) return;
        s_mgmt_wifi_page = (uint8_t)(s_mgmt_wifi_page == 0 ? 1 : 0);
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        if (s_mgmt_wifi_page != 0) return;
        ui_lines_t L;
        memset(&L, 0, sizeof(L));
        mgmt_wifi_lines(&L);
        int mt = L.n - INFO_ROWS;
        if (mt < 0) mt = 0;
        int ns = clamp_i(s_mgmt_wifi_scroll + ((ev->key == KEY_DOWN) ? 1 : -1), 0, mt);
        lines_free(&L);
        if (ns != s_mgmt_wifi_scroll) { s_mgmt_wifi_scroll = ns; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (s_mgmt_wifi_page == 1) {
            dlg_open(DLG_MGMT_WEB_CLOSE, "关闭 Wi-Fi 管理？", "关闭后无线热点与网页管理入口将停止。", "取消", "关闭", true);
        }
    }
}

/* ------------------------------ 设置 ------------------------------ */
static void handle_settings_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        go_home_tab(TAB_MENU, false);
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int ns = cycle_i(s_set_sel, (ev->key == KEY_DOWN) ? 1 : -1, SET_ITEM_COUNT);
        if (ns != s_set_sel) {
            s_set_sel = ns;
            list_scroll_adjust(s_set_sel, &s_set_scroll, SET_ITEM_COUNT, SET_VISIBLE_ROWS);
            s_dirty = true;
        }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        switch (s_set_sel) {
        case 0: open_autolock(); break;
        case 1: s_layout_sel = 0; s_scr = SCR_SET_LAYOUT; s_dirty = true; break;
        case 2: pw_reset_and_open_current(); break;
        case 3: s_storage_sel = 0; s_scr = SCR_SET_STORAGE; s_dirty = true; break;
        case 4: s_scr = SCR_ABOUT; s_dirty = true; break;
        default: break;
        }
    }
}

static void handle_set_autolock_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        s_scr = SCR_SETTINGS;
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN) {
        int ns = cycle_i(s_autolock_sel, (ev->key == KEY_DOWN) ? 1 : -1, AUTOLOCK_OPT_COUNT);
        if (ns != s_autolock_sel) { s_autolock_sel = ns; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        uint32_t t = s_autolock_opts[clamp_i(s_autolock_sel, 0, AUTOLOCK_OPT_COUNT - 1)];
        esp_err_t err = app_set_lock_timeout_s(t);
        app_get_info(&s_info);
        ui_activity();
        if (err == ESP_OK) {
            ui_toast("自动锁定已设为 %u 秒", (unsigned)t);
        } else {
            ui_toast("设置失败，未更改自动锁定");
        }
        s_scr = SCR_SETTINGS;
        s_dirty = true;
    }
}

static void handle_set_layout_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        s_scr = SCR_SETTINGS;
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        ui_toast("已切换，请确保目标系统布局一致");
    }
}

static void handle_set_pw_key(const key_event_t *ev)
{
    if (s_pw_step == 3) {
        if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
            s_pw_step = 1;
            s_pw_focus = 0;
            secure_zero(s_pw_new, sizeof(s_pw_new));
            secure_zero(s_pw_conf, sizeof(s_pw_conf));
            s_pw_hint[0] = 0;
            s_dirty = true;
            return;
        }
        if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT || ev->key == KEY_UP || ev->key == KEY_DOWN) {
            int nw = cycle_i(s_pw_warn_sel, (ev->key == KEY_RIGHT || ev->key == KEY_DOWN) ? 1 : -1, 2);
            if (nw != s_pw_warn_sel) { s_pw_warn_sel = nw; s_dirty = true; }
            return;
        }
        if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
            if (s_pw_warn_sel == 0) {
                s_pw_step = 1;
                s_pw_focus = 0;
                secure_zero(s_pw_new, sizeof(s_pw_new));
                secure_zero(s_pw_conf, sizeof(s_pw_conf));
                s_pw_hint[0] = 0;
                s_dirty = true;
            } else {
                do_change_password();
            }
        }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        pw_clear_state();
        s_scr = SCR_SETTINGS;
        s_set_sel = 0;
        s_set_scroll = 0;
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_UP || ev->key == KEY_DOWN || ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        int nf = cycle_i(s_pw_focus, (ev->key == KEY_DOWN || ev->key == KEY_RIGHT) ? 1 : -1, 3);
        if (nf != s_pw_focus) { s_pw_focus = nf; s_dirty = true; }
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        if (s_pw_focus == 0) {
            static const uint8_t kbp[3] = { KB_PW_CUR, KB_PW_NEW, KB_PW_CONF };
            static const char *const titles[3] = { "当前主密码", "新主密码", "再次输入新主密码" };
            const char *cur = s_pw_step == 0 ? s_pw_cur : (s_pw_step == 1 ? s_pw_new : s_pw_conf);
            int step = clamp_i(s_pw_step, 0, 2);
            kb_open((kb_purpose_t)kbp[step], SCR_SET_PW, titles[step], VAULT_PASSWORD_MAX_LEN, true, false, cur);
            s_dirty = true;
            return;
        }
        if (s_pw_focus == 2) {
            pw_clear_state();
            s_scr = SCR_SETTINGS;
            s_set_sel = 0;
            s_set_scroll = 0;
            s_dirty = true;
            return;
        }
        if (s_pw_step == 0) {
            if (s_pw_cur[0] == 0) { ui_toast("请先输入当前主密码"); return; }
            blocking_begin("正在验证", "请稍候");
            vault_err_t err = app_verify_password(s_pw_cur);
            blocking_end();
            if (err == VAULT_OK) {
                s_pw_step = 1;
                s_pw_focus = 0;
                s_pw_hint[0] = 0;
                s_dirty = true;
            } else if (err == VAULT_ERR_AUTH) {
                pw_clear_state();
                char code[32];
                err_code_vault(err, code, sizeof(code));
                msg_open_code("解锁失败", "解锁失败，请检查主密码后重试", code, "好", ACT_SET_PW_CURRENT, NULL, ACT_NONE, true);
            } else if (err == VAULT_ERR_LOCKED) {
                pw_clear_state();
                char code[32];
                err_code_vault(err, code, sizeof(code));
                msg_open_code("会话已结束", "保险库已锁定，请重新解锁。", code, "好", ACT_LOCK_FIELD, NULL, ACT_NONE, false);
            } else {
                pw_clear_state();
                char body[160];
                char code[32];
                snprintf(body, sizeof(body), "验证失败：%s。请稍后重试。", err_text(err));
                err_code_vault(err, code, sizeof(code));
                msg_open_code("验证失败", body, code, "好", ACT_SET_PW_CURRENT, NULL, ACT_NONE, false);
            }
        } else if (s_pw_step == 1) {
            if (!vault_password_valid(s_pw_new)) {
                snprintf(s_pw_hint, sizeof(s_pw_hint), "需 12–64 位可打印 ASCII，可含空格");
                s_dirty = true;
                return;
            }
            s_pw_hint[0] = 0;
            s_pw_step = 2;
            s_pw_focus = 0;
            s_dirty = true;
        } else {
            if (strcmp(s_pw_new, s_pw_conf) != 0) {
                secure_zero(s_pw_new, sizeof(s_pw_new));
                secure_zero(s_pw_conf, sizeof(s_pw_conf));
                snprintf(s_pw_hint, sizeof(s_pw_hint), "两次输入不一致，请重新输入");
                s_pw_step = 1;
                s_pw_focus = 0;
                s_dirty = true;
                return;
            }
            s_pw_hint[0] = 0;
            s_pw_step = 3;
            s_pw_warn_sel = 0;
            s_dirty = true;
        }
    }
}

static void handle_set_storage_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        s_scr = SCR_SETTINGS;
        s_dirty = true;
        return;
    }
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) {
        dlg_open(DLG_COMPACT, "整理存储？",
                 "将回收已删除/旧版本占用的空间，当前有效凭据不会删除；请勿断电",
                 "取消", "开始整理", false);
    }
}

static void handle_about_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER && ev->type == KEY_EV_LONG) {
        s_scr = SCR_SETTINGS;
        s_dirty = true;
    }
}

/* ------------------------------ 消息页与对话框 ------------------------------ */
static void handle_msg_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER) {
        if (ev->type == KEY_EV_LONG) {
            int idx = (s_msg_nbtn > 0) ? (s_msg_nbtn - 1) : 0;
            msg_exec(s_msg_act[idx]);
        } else if (ev->type == KEY_EV_SHORT) {
            msg_exec(s_msg_act[clamp_i(s_msg_sel, 0, (s_msg_nbtn > 0 ? s_msg_nbtn - 1 : 0))]);
        }
        return;
    }
    if (ev->type == KEY_EV_LONG) return;
    if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        if (s_msg_nbtn == 2) {
            s_msg_sel = (uint8_t)(s_msg_sel ^ 1);
            s_dirty = true;
        }
    }
}

static void handle_dialog_key(const key_event_t *ev)
{
    if (ev->key == KEY_CENTER) {
        if (ev->type == KEY_EV_LONG) dlg_cancel();
        else if (ev->type == KEY_EV_SHORT) {
            /* 所有确认框的默认项都是保护性按钮（取消/继续编辑）；只有用户主动移到第二项才执行。 */
            if (s_dlg_sel == 0) dlg_cancel();
            else dlg_exec_confirm();
        }
        return;
    }
    if (ev->type == KEY_EV_LONG) return;
    if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
        s_dlg_sel = (uint8_t)(s_dlg_sel ^ 1);
        s_dirty = true;
    }
}

/* ------------------------------ 按键总入口 ------------------------------ */
static void handle_key(const key_event_t *ev)
{
    ui_activity();
    if (ev->key != KEY_CENTER && ev->type == KEY_EV_LONG) return;
    if (s_dlg != DLG_NONE && s_scr != SCR_MSG) {
        handle_dialog_key(ev);
        return;
    }
    switch (s_scr) {
    case SCR_WELCOME:
        if (ev->key == KEY_CENTER && ev->type == KEY_EV_SHORT) setup_enter_step0();
        break;
    case SCR_FAULT:
        handle_fault_key(ev);
        break;
    case SCR_LOCK:
        handle_lock_key(ev);
        break;
    case SCR_SETUP:
        handle_setup_key(ev);
        break;
    case SCR_HOME:
        handle_home_key(ev);
        break;
    case SCR_DETAIL:
        handle_detail_key(ev);
        break;
    case SCR_FORM:
        handle_form_key(ev);
        break;
    case SCR_GENERATOR:
        handle_gen_key(ev);
        break;
    case SCR_KEYBOARD:
        handle_kb_key(ev);
        break;
    case SCR_BT_MENU:
        handle_bt_menu_key(ev);
        break;
    case SCR_BT_TARGETS:
        handle_bt_targets_key(ev);
        break;
    case SCR_BT_TARGET_ACT:
        handle_bt_target_act_key(ev);
        break;
    case SCR_BT_PAIR_WAIT:
        handle_pair_wait_key(ev);
        break;
    case SCR_BT_RESULT:
        handle_bt_result_key(ev);
        break;
    case SCR_SEND_CONNECT:
        handle_send_connect_key(ev);
        break;
    case SCR_SEND_CONFIRM:
        handle_send_confirm_key(ev);
        break;
    case SCR_SEND_PROGRESS:
        handle_send_progress_key(ev);
        break;
    case SCR_SEND_RESULT:
        handle_send_result_key(ev);
        break;
    case SCR_MGMT_ENTRY:
        handle_mgmt_entry_key(ev);
        break;
    case SCR_MGMT_PC:
        handle_mgmt_pc_key(ev);
        break;
    case SCR_MGMT_WIFI:
        handle_mgmt_wifi_key(ev);
        break;
    case SCR_SETTINGS:
        handle_settings_key(ev);
        break;
    case SCR_SET_AUTOLOCK:
        handle_set_autolock_key(ev);
        break;
    case SCR_SET_LAYOUT:
        handle_set_layout_key(ev);
        break;
    case SCR_SET_PW:
        handle_set_pw_key(ev);
        break;
    case SCR_SET_STORAGE:
        handle_set_storage_key(ev);
        break;
    case SCR_ABOUT:
        handle_about_key(ev);
        break;
    case SCR_RESET_INTRO:
        handle_reset_intro_key(ev);
        break;
    case SCR_MSG:
        handle_msg_key(ev);
        break;
    case SCR_BOOT:
    default:
        break;
    }
}

/* ------------------------------ 轮询与超时 ------------------------------ */
static void poll_timers(uint64_t now)
{
    if (s_toast[0] && now >= s_toast_until) {
        s_toast[0] = 0;
        s_dirty = true;
    }
    if (s_reveal && s_scr == SCR_DETAIL && now - s_reveal_ms >= REVEAL_TIMEOUT_MS) {
        s_reveal = false;
        s_reveal_ms = 0;
        build_info_lines();
        s_dirty = true;
    }
    if (s_gen.revealed && now - s_gen.reveal_ms >= REVEAL_TIMEOUT_MS) {
        s_gen.revealed = false;
        s_gen.reveal_ms = 0;
        s_dirty = true;
    }
    if (s_kb.revealed && now - s_kb.reveal_ms >= REVEAL_TIMEOUT_MS) {
        s_kb.revealed = false;
        s_kb.reveal_ms = 0;
        s_dirty = true;
    }
    if (s_scr == SCR_LOCK) {
        uint32_t w = app_unlock_wait_remaining_s();
        if (w != s_lock_wait_shown) { s_lock_wait_shown = w; s_dirty = true; }
    } else {
        s_lock_wait_shown = 0xFFFFFFFFu;
    }
    if (s_scr == SCR_MSG && s_msg_show_wait) {
        uint32_t w = app_unlock_wait_remaining_s();
        if (w != s_msg_wait_shown) { s_msg_wait_shown = w; s_dirty = true; }
    }
    if (s_scr == SCR_MGMT_WIFI && s_mgmt_wifi_page == 0) {
        if (s_info.idle_remaining_s != s_mgmt_remaining_shown) {
            s_mgmt_remaining_shown = s_info.idle_remaining_s;
            s_dirty = true;
        }
    }
    if (s_scr == SCR_BT_PAIR_WAIT) {
        if (s_bt.pair_remaining_s != s_pair_last_rem) {
            s_pair_last_rem = s_bt.pair_remaining_s;
            s_dirty = true;
        }
    }
}

static void poll_bt(void)
{
    ble_hid_get_status(&s_bt);
    uint32_t sig = bt_sig_of(&s_bt);
    if (sig == s_bt_sig) return;
    s_bt_sig = sig;
    switch (s_scr) {
    case SCR_BT_MENU:
    case SCR_BT_TARGET_ACT:
        s_dirty = true;
        break;
    case SCR_BT_TARGETS:
        bt_refresh_targets();
        s_dirty = true;
        break;
    case SCR_SEND_PROGRESS:
        s_dirty = true;
        break;
    default:
        break;
    }
}

static void poll_pair(uint64_t now)
{
    if (s_scr != SCR_BT_PAIR_WAIT) return;
    if (s_pair_cancel_ms != 0 && s_pair_cancel_ms < s_pair_enter_ms) s_pair_cancel_ms = 0;
    if (s_dlg == DLG_NONE && s_bt.pair_downgrade_pending && !s_pair_downgrade_shown) {
        s_pair_downgrade_shown = true;
        dlg_open(DLG_PAIR_DOWNGRADE, "安全提示",
                 "当前配对无法使用配对码确认（Just Works）；继续后附近设备可能冒充此键盘。",
                 "取消", "继续", false);
        return;
    }
    ble_pair_result_t r = s_bt.pair_result;
    if (r == BLE_PAIR_RESULT_SUCCESS) {
        if (s_pair_success_ms == 0) s_pair_success_ms = now;
        if (s_bt.connected || now - s_pair_success_ms >= PAIR_SUCCESS_SETTLE_MS) {
            s_pair_success_ms = 0;
            pair_show_result(true, s_bt.connected, r);
        }
        return;
    }
    if (r == BLE_PAIR_RESULT_TIMEOUT || r == BLE_PAIR_RESULT_CANCELLED || r == BLE_PAIR_RESULT_FAILED) {
        if (r != s_pair_last_result) {
            s_pair_last_result = r;
            s_pair_result_ms = now;
        }
        if (now - s_pair_result_ms >= 250) {
            pair_show_result(false, false, r);
        }
        return;
    }
    if (s_pair_cancel_ms != 0 && now - s_pair_cancel_ms >= 1500) {
        s_pair_cancel_ms = 0;
        pair_show_result(false, false, BLE_PAIR_RESULT_CANCELLED);
        return;
    }
    if (s_pair_enter_ms != 0 && now - s_pair_enter_ms >= (uint64_t)BLE_PAIR_WINDOW_MS + 3000) {
        s_pair_enter_ms = 0;
        pair_show_result(false, false, BLE_PAIR_RESULT_TIMEOUT);
    }
}

static void poll_send(uint64_t now)
{
    if (s_scr == SCR_SEND_CONNECT) {
        if (s_bt.connected) {
            send_enter_confirm();
            return;
        }
        if (s_send_connect_ms != 0 && now - s_send_connect_ms >= CONNECT_TIMEOUT_MS) {
            char body[160];
            snprintf(body, sizeof(body), "无法连接「%s」；未发送任何内容。", s_send_target_name);
            msg_open("连接失败", body, "重试", ACT_SEND_CONNECT_RETRY, "返回", ACT_SEND_ORIGIN, false);
        }
        return;
    }
    if (s_scr == SCR_SEND_PROGRESS) {
        if (s_send_begin_ms != 0 && now - s_send_begin_ms < 100) return;
        uint8_t r = s_bt.send_result;
        if (r == BLE_SEND_RESULT_DONE || r == BLE_SEND_RESULT_CANCELLED || r == BLE_SEND_RESULT_FAILED) {
            s_send_result = r;
            send_finish_to_origin();
            return;
        }
        if (s_send_cancel_req && s_send_cancel_ms != 0 && now - s_send_cancel_ms >= SEND_CANCEL_SETTLE_MS) {
            s_send_result = BLE_SEND_RESULT_CANCELLED;
            send_finish_to_origin();
            return;
        }
        if (s_send_begin_ms != 0 && now - s_send_begin_ms >= 60000) {
            s_send_result = BLE_SEND_RESULT_FAILED;
            send_finish_to_origin();
        }
    }
}

static void poll_state(uint64_t now)
{
    (void)now;
    app_tick();
    app_get_info(&s_info);
    if (s_prev_unlocked && !s_info.unlocked) {
        on_locked();
        return;
    }
    if (s_scr == SCR_MGMT_PC || s_scr == SCR_MGMT_WIFI) {
        if (s_info.mgmt_mode == APP_MGMT_NONE) {
            go_home_tab(TAB_MENU, false);
            ui_toast("管理入口已关闭");
        }
    }
}

static void ui_poll(void)
{
    uint64_t now = ui_now_ms();
    poll_state(now);
    poll_timers(now);
    poll_bt();
    poll_pair(now);
    poll_send(now);
}

static void render_if_dirty(void)
{
    if (!s_dirty) return;
    draw_screen();
    s_dirty = false;
    (void)display_flush(s_fb);
    (void)display_wait_flush(200u);
}

static void ui_task(void *arg)
{
    (void)arg;
    F9 = &ui_font_9r;
    F10 = &ui_font_10r;
    F11 = &ui_font_11b;
    F12 = &ui_font_12b;
    /* 屏幕与按键由 main 在创建 UI 任务前初始化；此处不可重复初始化 SPI2 总线。 */
    app_get_info(&s_info);
    keys_drain();
    s_scr = SCR_BOOT;
    s_prev_unlocked = false;
    on_locked();
    s_prev_unlocked = s_info.unlocked;
    for (;;) {
        ui_poll();
        key_event_t ev;
        while (keys_poll(&ev)) {
            handle_key(&ev);
        }
        render_if_dirty();
        vTaskDelay(pdMS_TO_TICKS(LOOP_PERIOD_MS));
    }
}

void ui_start(void)
{
    if (xTaskCreate(ui_task, "ui", 6144, NULL, 5, NULL) != pdPASS) {
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    vTaskDelete(NULL);
}
