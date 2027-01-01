/* BLE 发送动作的按键序列构造：账号 + Tab + 密码 + Enter 必须按实际输入顺序排列。 */
#include "send_sequence.h"

#include <string.h>

#include "us_keyboard.h"

static ble_send_seq_err_t append_text(const char *text, uint8_t *mods, uint8_t *keys, size_t *n, size_t max)
{
    size_t len = strlen(text);
    if (*n > max || len > max - *n) {
        return BLE_SEND_SEQ_INVALID_SIZE;
    }
    for (size_t i = 0; i < len; i++) {
        us_key_usage_t u;
        if (!us_keyboard_map_ascii((uint8_t)text[i], &u)) {
            return BLE_SEND_SEQ_INVALID_ARG;
        }
        mods[*n] = u.modifier;
        keys[*n] = u.keycode;
        (*n)++;
    }
    return BLE_SEND_SEQ_OK;
}

static ble_send_seq_err_t append_key(uint8_t keycode, uint8_t *mods, uint8_t *keys, size_t *n, size_t max)
{
    if (*n >= max) {
        return BLE_SEND_SEQ_INVALID_SIZE;
    }
    mods[*n] = 0;
    keys[*n] = keycode;
    (*n)++;
    return BLE_SEND_SEQ_OK;
}

ble_send_seq_err_t ble_send_sequence_build(ble_send_action_t action, const char *username, const char *password,
                                           uint8_t *mods, uint8_t *keys, size_t *out_count, size_t max)
{
    if (out_count == NULL) {
        return BLE_SEND_SEQ_INVALID_ARG;
    }
    *out_count = 0;
    if (mods == NULL || keys == NULL || max == 0) {
        return BLE_SEND_SEQ_INVALID_ARG;
    }

    bool need_user = false;
    bool need_pass = false;
    bool need_tab_enter = false;
    switch (action) {
    case BLE_ACTION_PASSWORD:
        need_pass = true;
        break;
    case BLE_ACTION_USERNAME:
        need_user = true;
        break;
    case BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER:
        need_user = true;
        need_pass = true;
        need_tab_enter = true;
        break;
    default:
        return BLE_SEND_SEQ_INVALID_ARG;
    }
    if (need_user && (username == NULL || username[0] == '\0')) {
        return BLE_SEND_SEQ_INVALID_ARG;
    }
    if (need_pass && (password == NULL || password[0] == '\0')) {
        return BLE_SEND_SEQ_INVALID_ARG;
    }

    size_t n = 0;
    ble_send_seq_err_t err = BLE_SEND_SEQ_OK;
    if (err == BLE_SEND_SEQ_OK && need_user) {
        err = append_text(username, mods, keys, &n, max);
    }
    /* Tab 必须在密码之前：把焦点从账号栏移到密码栏。 */
    if (err == BLE_SEND_SEQ_OK && need_tab_enter) {
        err = append_key(US_KEYBOARD_KEY_TAB, mods, keys, &n, max);
    }
    if (err == BLE_SEND_SEQ_OK && need_pass) {
        err = append_text(password, mods, keys, &n, max);
    }
    /* Enter 在密码之后提交表单。 */
    if (err == BLE_SEND_SEQ_OK && need_tab_enter) {
        err = append_key(US_KEYBOARD_KEY_ENTER, mods, keys, &n, max);
    }
    if (err != BLE_SEND_SEQ_OK) {
        *out_count = 0;
        return err;
    }
    if (n == 0) {
        return BLE_SEND_SEQ_INVALID_SIZE;
    }
    *out_count = n;
    return BLE_SEND_SEQ_OK;
}