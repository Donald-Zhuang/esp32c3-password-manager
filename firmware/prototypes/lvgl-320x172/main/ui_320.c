/* Native 320x172 LVGL visual prototype: lock, list, detail and edit pages.
 * Demo data only. No vault, PC or BLE backend is connected on this build. */
#include "lvgl.h"
#include "ui.h"
#include "fonts.h"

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
#define C_ON_ACC   0x05202B

typedef struct {
    const char *title;
    const char *username;
    const char *password;
    const char *url;
    const char *tag;
    const char *initial;
    uint32_t color;
    bool favorite;
} demo_item_t;

static const demo_item_t s_items[] = {
    { "GitHub 工作账号", "kong.work@example.com", "Demo-Pass-2027!", "github.com", "开发 · 工作", "G", 0x3B82F6, true },
    { "公司 VPN", "vpn.kong", "Demo-Vpn-2027!", "vpn.example.com", "工作", "V", 0x14B8A6, false },
    { "个人邮箱", "kong@example.com", "Demo-Mail-2027!", "mail.example.com", "个人", "M", 0xF59E0B, true },
    { "银行 App", "kong_demo", "Demo-Bank-2027!", "bank.example.com", "金融", "B", 0x8B5CF6, false },
    { "购物网站", "kong.demo", "Demo-Shop-2027!", "shop.example.com", "生活", "S", 0xEC4899, false },
};
#define ITEM_COUNT ((int)(sizeof(s_items) / sizeof(s_items[0])))

static const char *const s_tab_names[3] = { "全部", "收藏", "搜索" };
static const char *const s_edit_labels[4] = { "标题", "账号", "密码", "网址" };

typedef enum { PAGE_LOCK, PAGE_LIST, PAGE_DETAIL, PAGE_EDIT } page_t;

static lv_obj_t *s_screen;
static page_t s_page = PAGE_LOCK;
static int s_tab;
static int s_sel;
static int s_detail_item;
static int s_detail_action;
static int s_edit_field;
static int s_lock_dots = 8;
static bool s_show_password;
static const char *s_toast;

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

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                       uint32_t color, int x, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static lv_obj_t *label_w(lv_obj_t *parent, const char *text, const lv_font_t *font,
                         uint32_t color, int x, int y, int w,
                         lv_text_align_t align, lv_label_long_mode_t mode)
{
    lv_obj_t *l = label(parent, text, font, color, x, y);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_long_mode(l, mode);
    return l;
}

static void center_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_width(l, lv_obj_get_width(parent));
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, 0);
}

static lv_obj_t *pill(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg,
                      uint32_t border, int border_w, const char *text,
                      const lv_font_t *font, uint32_t fg)
{
    lv_obj_t *o = box(parent, x, y, w, h, bg, h / 2, border, border_w);
    center_label(o, text, font, fg);
    return o;
}

static void header_line(lv_obj_t *scr)
{
    box(scr, 0, 33, 320, 1, C_BORDER, 0, 0, 0);
}

static void header_main(lv_obj_t *scr)
{
    lv_obj_t *logo = box(scr, 10, 6, 22, 22, C_ACCENT, 11, 0, 0);
    center_label(logo, "C3", &proto_320_11r, C_ON_ACC);
    label(scr, "密码管理器", &proto_320_16b, C_TEXT, 38, 0);
    label(scr, "ESP32-C3硬件密码管理器", &proto_320_11r, C_MUTED, 38, 19);
    lv_obj_t *st = pill(scr, 254, 7, 56, 20, 0x0F3B33, 0, 0, "已解锁", &proto_320_11r, C_SUCCESS);
    (void)st;
    box(scr, 256, 14, 5, 5, C_SUCCESS, 3, 0, 0);
    header_line(scr);
}

static void header_lock(lv_obj_t *scr)
{
    lv_obj_t *logo = box(scr, 10, 6, 22, 22, C_ACCENT, 11, 0, 0);
    center_label(logo, "C3", &proto_320_11r, C_ON_ACC);
    label(scr, "ESP32-C3硬件密码管理器", &proto_320_11r, C_MUTED, 38, 10);
    pill(scr, 252, 7, 58, 20, C_SURF2, 0, 0, "视觉原型", &proto_320_11r, C_MUTED);
    header_line(scr);
}

static void header_sub(lv_obj_t *scr, const char *title)
{
    label(scr, "<", &proto_320_16b, C_ACCENT, 10, 5);
    label(scr, title, &proto_320_16b, C_TEXT, 28, 5);
    pill(scr, 240, 7, 70, 20, C_SURF2, 0, 0, "视觉原型", &proto_320_11r, C_MUTED);
    header_line(scr);
}

static int tab_count(int tab)
{
    if (tab == 0) return ITEM_COUNT;
    if (tab == 1) return 2;
    return 1;
}

static int tab_item(int tab, int pos)
{
    if (tab == 0) return pos;
    if (tab == 1) return pos == 0 ? 0 : 2;
    return 0;
}

static void footer(lv_obj_t *scr, const char *hint)
{
    label_w(scr, s_toast != NULL ? s_toast : hint, &proto_320_11r,
            s_toast != NULL ? C_ACCENT : C_DIM, 10, 158, 300,
            LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_CLIP);
}

static void avatar(lv_obj_t *parent, int x, int y, int size, uint32_t color,
                   const char *initial, const lv_font_t *font, uint32_t fg)
{
    lv_obj_t *a = box(parent, x, y, size, size, color, size / 3, 0, 0);
    center_label(a, initial, font, fg);
}

static void build_lock(lv_obj_t *scr)
{
    header_lock(scr);
    lv_obj_t *icon = box(scr, 139, 35, 42, 42, C_SURF2, 21, C_ACCENT, 1);
    center_label(icon, "密", &proto_320_22b, C_ACCENT);
    label_w(scr, "输入主密码", &proto_320_22b, C_TEXT, 0, 79, 320,
            LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_CLIP);
    const int n = s_lock_dots;
    const int total = n * 10 - 5;
    const int start = (320 - total) / 2;
    for (int i = 0; i < n; ++i) {
        box(scr, start + i * 10, 112, 5, 5, C_ACCENT, 3, 0, 0);
    }
    label_w(scr, "演示界面 · 不校验真实主密码", &proto_320_11r, C_MUTED, 0, 135, 320,
            LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_CLIP);
    footer(scr, "中键 解锁   左右 调整位数");
}

static void build_list(lv_obj_t *scr)
{
    header_main(scr);
    for (int t = 0; t < 3; ++t) {
        const bool active = (t == s_tab);
        pill(scr, 10 + t * 62, 38, 58, 22, active ? C_ACCENT : C_SURF2,
             active ? 0 : C_BORDER, active ? 0 : 1, s_tab_names[t],
             &proto_320_11r, active ? C_ON_ACC : C_MUTED);
    }
    const int count = tab_count(s_tab);
    if (s_sel >= count) s_sel = count - 1;
    if (s_tab == 2) {
        label_w(scr, "筛选: git", &proto_320_11r, C_MUTED, 226, 43, 84,
                LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_CLIP);
    } else {
        char count_text[16];
        lv_snprintf(count_text, sizeof(count_text), "%d 项", count);
        label_w(scr, count_text, &proto_320_11r, C_MUTED, 226, 43, 84,
                LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_CLIP);
    }
    int first = 0;
    if (s_sel >= 3) first = s_sel - 2;
    const int rows = count - first;
    const int visible = rows > 3 ? 3 : rows;
    for (int r = 0; r < visible; ++r) {
        const int pos = first + r;
        const int idx = tab_item(s_tab, pos);
        const demo_item_t *it = &s_items[idx];
        const bool selected = (pos == s_sel);
        const int y = 64 + r * 31;
        box(scr, 10, y, 300, 28, selected ? C_FOCUS : C_SURF, 8,
            selected ? C_ACCENT : C_BORDER, 1);
        if (selected) {
            box(scr, 15, y + 5, 3, 18, C_ACCENT, 2, 0, 0);
        }
        avatar(scr, 22, y + 4, 20, it->color, it->initial, &proto_320_13r, 0xFFFFFF);
        label_w(scr, it->title, &proto_320_13r, C_TEXT, 50, y + 6, 108,
                LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
        label_w(scr, it->username, &proto_320_11r, C_MUTED, 164, y + 7, 112,
                LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_DOT);
        label(scr, "›", &proto_320_13r, C_DIM, 284, y + 5);
    }
    footer(scr, "上下 选择   左右 分类   中键 查看   长按 锁定");
}

static void build_detail(lv_obj_t *scr)
{
    header_sub(scr, "凭据详情");
    const demo_item_t *it = &s_items[s_detail_item];
    lv_obj_t *card = box(scr, 10, 39, 96, 100, C_SURF, 10, C_BORDER, 1);
    avatar(card, 32, 10, 32, it->color, it->initial, &proto_320_16b, 0xFFFFFF);
    label_w(card, it->title, &proto_320_13r, C_TEXT, 6, 48, 84,
            LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_WRAP);
    label_w(card, it->tag, &proto_320_11r, C_ACCENT, 6, 82, 84,
            LV_TEXT_ALIGN_CENTER, LV_LABEL_LONG_DOT);

    label_w(scr, "账号", &proto_320_11r, C_DIM, 116, 37, 194,
            LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_CLIP);
    label_w(scr, it->username, &proto_320_13r, C_TEXT, 116, 51, 194,
            LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
    label_w(scr, "密码", &proto_320_11r, C_DIM, 116, 68, 130,
            LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_CLIP);
    label_w(scr, s_show_password ? it->password : "••••••••••••", &proto_320_13r,
            C_TEXT, 116, 82, 132, LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
    pill(scr, 256, 79, 54, 20, C_SURF2, C_BORDER, 1,
         s_show_password ? "隐藏" : "显示", &proto_320_11r, C_ACCENT);
    label_w(scr, "网址", &proto_320_11r, C_DIM, 116, 100, 194,
            LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_CLIP);
    label_w(scr, it->url, &proto_320_13r, C_TEXT, 116, 114, 194,
            LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);

    static const char *const action_labels[3] = { "显示密码", "编辑", "发送" };
    const int ax[3] = { 116, 182, 244 };
    const int aw[3] = { 62, 58, 58 };
    for (int a = 0; a < 3; ++a) {
        const bool active = (a == s_detail_action);
        const char *txt = action_labels[a];
        if (a == 0 && s_show_password) txt = "隐藏密码";
        pill(scr, ax[a], 132, aw[a], 22, active ? C_ACCENT : C_SURF2,
             active ? 0 : C_BORDER, active ? 0 : 1, txt, &proto_320_11r,
             active ? C_ON_ACC : C_MUTED);
    }
    footer(scr, "左右 选择操作   中键 确认   长按 返回");
}

static void build_edit(lv_obj_t *scr)
{
    header_sub(scr, "编辑凭据");
    const demo_item_t *it = &s_items[s_detail_item];
    const char *values[4] = { it->title, it->username, "••••••••••••", it->url };
    for (int i = 0; i < 4; ++i) {
        const int y = 38 + i * 22;
        const bool focused = (i == s_edit_field);
        label(scr, s_edit_labels[i], &proto_320_11r, focused ? C_ACCENT : C_DIM, 10, y + 5);
        box(scr, 58, y, 252, 20, focused ? C_FOCUS : C_SURF, 5,
            focused ? C_ACCENT : C_BORDER, 1);
        label_w(scr, values[i], &proto_320_13r, C_TEXT, 66, y + 3, 236,
                LV_TEXT_ALIGN_LEFT, LV_LABEL_LONG_DOT);
    }
    pill(scr, 200, 133, 50, 21, C_SURF2, C_BORDER, 1, "取消", &proto_320_11r, C_MUTED);
    pill(scr, 254, 133, 56, 21, C_ACCENT, 0, 0, "保存", &proto_320_11r, C_ON_ACC);
    footer(scr, "上下 切换字段   中键 保存   长按 取消");
}

static void rebuild(void)
{
    lv_obj_t *old = s_screen;
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(C_BG_TOP), 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    s_screen = scr;
    switch (s_page) {
        case PAGE_LOCK: build_lock(scr); break;
        case PAGE_LIST: build_list(scr); break;
        case PAGE_DETAIL: build_detail(scr); break;
        case PAGE_EDIT: build_edit(scr); break;
    }
    lv_screen_load(scr);
    if (old != NULL) {
        lv_obj_delete(old);
    }
}

void proto_ui_create(void)
{
    s_page = PAGE_LOCK;
    s_tab = 0;
    s_sel = 0;
    s_detail_item = 0;
    s_detail_action = 0;
    s_edit_field = 0;
    s_lock_dots = 8;
    s_show_password = false;
    s_toast = NULL;
    rebuild();
}

void proto_ui_on_key(proto_key_t key, proto_key_event_t event)
{
    if (event == PROTO_KEY_LONG && key != PROTO_KEY_CENTER) return;
    bool dirty = false;
    s_toast = NULL;
    switch (s_page) {
        case PAGE_LOCK:
            if (key == PROTO_KEY_CENTER && event == PROTO_KEY_PRESS) {
                s_page = PAGE_LIST; s_tab = 0; s_sel = 0; dirty = true;
            } else if (key == PROTO_KEY_LEFT) {
                s_lock_dots = (s_lock_dots > 6) ? s_lock_dots - 1 : 12; dirty = true;
            } else if (key == PROTO_KEY_RIGHT) {
                s_lock_dots = (s_lock_dots < 12) ? s_lock_dots + 1 : 6; dirty = true;
            }
            break;
        case PAGE_LIST: {
            const int count = tab_count(s_tab);
            if (event == PROTO_KEY_LONG && key == PROTO_KEY_CENTER) {
                s_page = PAGE_LOCK; dirty = true;
            } else if (event == PROTO_KEY_PRESS && key == PROTO_KEY_CENTER) {
                s_detail_item = tab_item(s_tab, s_sel);
                s_page = PAGE_DETAIL; s_detail_action = 0; s_show_password = false; dirty = true;
            } else if (key == PROTO_KEY_LEFT || key == PROTO_KEY_RIGHT) {
                s_tab = (s_tab + (key == PROTO_KEY_RIGHT ? 1 : 2)) % 3;
                s_sel = 0; dirty = true;
            } else if ((key == PROTO_KEY_UP || key == PROTO_KEY_DOWN) && count > 1) {
                s_sel = (s_sel + (key == PROTO_KEY_UP ? count - 1 : 1)) % count; dirty = true;
            }
            break;
        }
        case PAGE_DETAIL:
            if (event == PROTO_KEY_LONG && key == PROTO_KEY_CENTER) {
                s_page = PAGE_LIST; dirty = true;
            } else if (key == PROTO_KEY_LEFT || key == PROTO_KEY_RIGHT) {
                s_detail_action = (s_detail_action + (key == PROTO_KEY_RIGHT ? 1 : 2)) % 3; dirty = true;
            } else if (key == PROTO_KEY_CENTER && event == PROTO_KEY_PRESS) {
                if (s_detail_action == 0) {
                    s_show_password = !s_show_password; dirty = true;
                } else if (s_detail_action == 1) {
                    s_page = PAGE_EDIT; s_edit_field = 0; dirty = true;
                } else {
                    s_toast = "原型未接入蓝牙发送"; dirty = true;
                }
            }
            break;
        case PAGE_EDIT:
            if (event == PROTO_KEY_LONG && key == PROTO_KEY_CENTER) {
                s_page = PAGE_DETAIL; s_detail_action = 0; s_toast = "已取消编辑（演示）"; dirty = true;
            } else if (event == PROTO_KEY_PRESS && key == PROTO_KEY_CENTER) {
                s_page = PAGE_DETAIL; s_detail_action = 0; s_toast = "原型演示：保存未写入数据"; dirty = true;
            } else if (key == PROTO_KEY_UP || key == PROTO_KEY_DOWN) {
                s_edit_field = (s_edit_field + (key == PROTO_KEY_UP ? 3 : 1)) % 4; dirty = true;
            }
            break;
    }
    if (dirty) {
        rebuild();
    }
}
