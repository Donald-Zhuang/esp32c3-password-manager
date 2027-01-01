#pragma once
/* BLE 发送动作的按键序列构造（纯逻辑，可主机单测）。
 * 只负责把账号/密码按 US 布局映射为 HID 键码序列，不访问 BLE 状态。 */
#include <stddef.h>
#include <stdint.h>
#include "ble_hid.h"

typedef enum {
    BLE_SEND_SEQ_OK = 0,
    BLE_SEND_SEQ_INVALID_ARG,
    BLE_SEND_SEQ_INVALID_SIZE,
} ble_send_seq_err_t;

/* 构造动作对应的 (modifier, keycode) 序列，写入 mods/keys 并返回数量。
 * 账号+Tab+密码+Enter 的严格顺序为：账号字符 → Tab(0x2B) → 密码字符 → Enter(0x28)。
 * 失败时 *out_count 置 0。 */
ble_send_seq_err_t ble_send_sequence_build(ble_send_action_t action, const char *username, const char *password,
                                           uint8_t *mods, uint8_t *keys, size_t *out_count, size_t max);