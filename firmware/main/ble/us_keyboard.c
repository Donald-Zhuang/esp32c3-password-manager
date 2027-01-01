/* US 布局键盘扫描码映射实现（USB HID Usage Page 0x07）。
 * 覆盖全部可打印 ASCII 0x20..0x7E，shfit 仅在需要时置位，其余字符不置修饰键。 */
#include "us_keyboard.h"

#include <stddef.h>

/* 数字行（无 Shift 时 1..9,0 的键码） */
static const uint8_t s_number_row[10] = {
    0x27, /* 0 */
    0x1E, /* 1 */
    0x1F, /* 2 */
    0x20, /* 3 */
    0x21, /* 4 */
    0x22, /* 5 */
    0x23, /* 6 */
    0x24, /* 7 */
    0x25, /* 8 */
    0x26, /* 9 */
};

/* 未 Shift 的符号 -> (键码, 是否需要 Shift) */
struct sym_map {
    uint8_t ch;
    uint8_t key;
    uint8_t shift;
};

/* Shift + 数字行：! @ # $ % ^ & * ( ) */
static const struct sym_map s_shifted_digits[10] = {
    { '!', 0x1E, 1 }, { '@', 0x1F, 1 }, { '#', 0x20, 1 }, { '$', 0x21, 1 },
    { '%', 0x22, 1 }, { '^', 0x23, 1 }, { '&', 0x24, 1 }, { '*', 0x25, 1 },
    { '(', 0x26, 1 }, { ')', 0x27, 1 },
};

/* 其余可打印符号（不含字母数字）：US 布局 */
static const struct sym_map s_symbols[] = {
    { ' ',  0x2C, 0 }, /* Space */
    { '-',  0x2D, 0 }, { '_',  0x2D, 1 },
    { '=',  0x2E, 0 }, { '+',  0x2E, 1 },
    { '[',  0x2F, 0 }, { '{',  0x2F, 1 },
    { ']',  0x30, 0 }, { '}',  0x30, 1 },
    { '\\', 0x31, 0 }, { '|',  0x31, 1 },
    { ';',  0x33, 0 }, { ':',  0x33, 1 },
    { '\'',  0x34, 0 }, { '"',  0x34, 1 },
    { '`',  0x35, 0 }, { '~',  0x35, 1 },
    { ',',  0x36, 0 }, { '<',  0x36, 1 },
    { '.',  0x37, 0 }, { '>',  0x37, 1 },
    { '/',  0x38, 0 }, { '?',  0x38, 1 },
};

bool us_keyboard_map_ascii(uint8_t c, us_key_usage_t *out)
{
    us_key_usage_t result = { 0, 0 };
    bool ok = false;

    if (c < 0x20 || c > 0x7E) {
        /* 非可打印 ASCII：不可映射 */
    } else if (c >= 'a' && c <= 'z') {
        /* a..z -> 0x04..0x1D（小写无 Shift） */
        result.keycode = (uint8_t)(0x04 + (c - 'a'));
        ok = true;
    } else if (c >= 'A' && c <= 'Z') {
        /* A..Z -> 0x04..0x1D + LShift */
        result.modifier = US_KEYBOARD_MOD_LSHIFT;
        result.keycode = (uint8_t)(0x04 + (c - 'A'));
        ok = true;
    } else if (c >= '0' && c <= '9') {
        result.keycode = s_number_row[c - '0'];
        ok = true;
    } else {
        for (size_t i = 0; i < sizeof(s_shifted_digits) / sizeof(s_shifted_digits[0]); i++) {
            if (s_shifted_digits[i].ch == c) {
                result.keycode = s_shifted_digits[i].key;
                if (s_shifted_digits[i].shift) result.modifier = US_KEYBOARD_MOD_LSHIFT;
                ok = true;
                break;
            }
        }
        if (!ok) {
            for (size_t i = 0; i < sizeof(s_symbols) / sizeof(s_symbols[0]); i++) {
                if (s_symbols[i].ch == c) {
                    result.keycode = s_symbols[i].key;
                    if (s_symbols[i].shift) result.modifier = US_KEYBOARD_MOD_LSHIFT;
                    ok = true;
                    break;
                }
            }
        }
    }

    if (out != NULL) {
        if (ok) {
            *out = result;
        } else {
            out->modifier = 0;
            out->keycode = 0;
        }
    }
    return ok;
}
