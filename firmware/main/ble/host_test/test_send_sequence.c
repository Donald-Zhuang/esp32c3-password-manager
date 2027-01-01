#include "send_sequence.h"
#include "us_keyboard.h"
/* freestanding host test: no stdio; exit code = number of failures */

static int same_seq(const uint8_t *mods, const uint8_t *keys, size_t n, const uint8_t *exp_mods, const uint8_t *exp_keys, size_t exp_n)
{
    if (n != exp_n) return 0;
    for (size_t i = 0; i < n; i++) {
        if (mods[i] != exp_mods[i] || keys[i] != exp_keys[i]) return 0;
    }
    return 1;
}

int main(void)
{
    int fail = 0;
    uint8_t mods[16];
    uint8_t keys[16];
    size_t n = 99;
    ble_send_seq_err_t e;

    /* 账号 + Tab + 密码 + Enter：Tab 必须位于账号与密码之间，Enter 在最后。 */
    {
        const uint8_t em[] = { 0, 0, 0, US_KEYBOARD_MOD_LSHIFT, 0, 0, 0 };
        const uint8_t ek[] = { 0x04, 0x05, US_KEYBOARD_KEY_TAB, 0x06, 0x07, 0x1E, US_KEYBOARD_KEY_ENTER };
        e = ble_send_sequence_build(BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER, "ab", "Cd1", mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_OK || !same_seq(mods, keys, n, em, ek, 7)) fail++;
        /* 显式核对：Tab 紧跟在账号之后，且不是最后一个键。 */
        if (n != 7 || keys[2] != US_KEYBOARD_KEY_TAB || keys[1] == US_KEYBOARD_KEY_TAB || keys[3] == US_KEYBOARD_KEY_TAB) fail++;
    }
    /* 只有密码。 */
    {
        const uint8_t em[] = { US_KEYBOARD_MOD_LSHIFT, 0, 0 };
        const uint8_t ek[] = { 0x04, 0x05, 0x1E };
        e = ble_send_sequence_build(BLE_ACTION_PASSWORD, "ignored", "Ab1", mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_OK || !same_seq(mods, keys, n, em, ek, 3)) fail++;
    }
    /* 只有账号。 */
    {
        const uint8_t em[] = { 0, US_KEYBOARD_MOD_LSHIFT };
        const uint8_t ek[] = { 0x04, 0x05 };
        e = ble_send_sequence_build(BLE_ACTION_USERNAME, "aB", "ignored", mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_OK || !same_seq(mods, keys, n, em, ek, 2)) fail++;
    }
    /* 长度刚好与不足一字节。 */
    {
        e = ble_send_sequence_build(BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER, "ab", "Cd1", mods, keys, &n, 7);
        if (e != BLE_SEND_SEQ_OK || n != 7) fail++;
        n = 99;
        e = ble_send_sequence_build(BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER, "ab", "Cd1", mods, keys, &n, 6);
        if (e != BLE_SEND_SEQ_INVALID_SIZE || n != 0) fail++;
    }
    /* 非法参数与空字段。 */
    {
        e = ble_send_sequence_build((ble_send_action_t)99, "a", "b", mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_INVALID_ARG) fail++;
        e = ble_send_sequence_build(BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER, "", "b", mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_INVALID_ARG) fail++;
        e = ble_send_sequence_build(BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER, "a", "", mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_INVALID_ARG) fail++;
        e = ble_send_sequence_build(BLE_ACTION_PASSWORD, NULL, "b", mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_OK || n != 1) fail++;
        e = ble_send_sequence_build(BLE_ACTION_USERNAME, NULL, "b", mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_INVALID_ARG) fail++;
        e = ble_send_sequence_build(BLE_ACTION_USERNAME, "a\x01", NULL, mods, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_INVALID_ARG) fail++;
        e = ble_send_sequence_build(BLE_ACTION_PASSWORD, NULL, "b", NULL, keys, &n, sizeof(keys));
        if (e != BLE_SEND_SEQ_INVALID_ARG) fail++;
        e = ble_send_sequence_build(BLE_ACTION_PASSWORD, NULL, "b", mods, keys, NULL, sizeof(keys));
        if (e != BLE_SEND_SEQ_INVALID_ARG) fail++;
    }
    return fail;
}