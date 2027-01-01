#pragma once
/* US 布局键盘扫描码映射（USB HID Usage Page 0x07，6KRO 键盘报告）。
 *
 * 只支持美国（US）布局：每个可打印 ASCII 字符（0x20..0x7E）映射为一对
 * (modifier, keycode)；不提供布局切换。Tab/Enter 等控制键单独定义。
 * 密码管理器输入账号/密码只需要可打印 ASCII，非 ASCII/控制字符一律拒绝。 */
#include <stdbool.h>
#include <stdint.h>

/* 修饰键位（HID 键盘输入报告第 0 字节） */
#define US_KEYBOARD_MOD_LCTRL  0x01
#define US_KEYBOARD_MOD_LSHIFT 0x02
#define US_KEYBOARD_MOD_LALT   0x04
#define US_KEYBOARD_MOD_LGUI   0x08
#define US_KEYBOARD_MOD_RCTRL  0x10
#define US_KEYBOARD_MOD_RSHIFT 0x20
#define US_KEYBOARD_MOD_RALT   0x40
#define US_KEYBOARD_MOD_RGUI   0x80

/* 常用非字符按键的 HID 用法（Usage Page 0x07） */
#define US_KEYBOARD_KEY_ENTER  0x28 /* Enter */
#define US_KEYBOARD_KEY_ESC    0x29 /* Escape */
#define US_KEYBOARD_KEY_TAB    0x2B /* Tab */
#define US_KEYBOARD_KEY_SPACE  0x2C /* Space（0x20 字符使用） */
#define US_KEYBOARD_KEY_BSPACE 0x2A /* Backspace */

/** 一个按键的 HID 用法组合：按下该键时需要同时按住的修饰键与键码。 */
typedef struct {
    uint8_t modifier; /* US_KEYBOARD_MOD_* 位掩码 */
    uint8_t keycode;  /* HID 键盘页 usage id */
} us_key_usage_t;

/**
 * 把可打印 ASCII 字符映射为 US 布局按键。
 *
 * @param c    字符（0x20..0x7E 以外的值直接失败）
 * @param out  映射结果（失败时清零）；可为 NULL 表示只校验
 * @return true 映射成功；false 表示不可映射（调用方应返回 ESP_ERR_INVALID_ARG）
 */
bool us_keyboard_map_ascii(uint8_t c, us_key_usage_t *out);
