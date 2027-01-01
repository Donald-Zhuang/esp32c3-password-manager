#pragma once
/* BLE HID 键盘（NimBLE 外设）接口。所有状态由内部任务/互斥保护。
 * 安全：LE Secure Connections + MITM Passkey Entry，拒绝未认证/Just Works 连接；
 * 只在 ble_hid_pairing_start() 后 120 秒内允许新配对，配对码每次随机会话生成。 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BLE_PAIR_WINDOW_MS 120000
#define BLE_TARGET_NAME_MAX 40
#define BLE_TARGET_ADDR_LEN 6
#define BLE_TARGETS_MAX 8

typedef enum {
    BLE_PAIR_RESULT_NONE = 0,  /* 从未开始或已清除 */
    BLE_PAIR_RESULT_WAITING,   /* 正在显示配对码并等待目标 */
    BLE_PAIR_RESULT_SUCCESS,   /* 配对并保存成功（随后可能仍未连接） */
    BLE_PAIR_RESULT_TIMEOUT,
    BLE_PAIR_RESULT_CANCELLED,
    BLE_PAIR_RESULT_FAILED,    /* 包括目标只支持 Just Works/认证失败/绑定保存失败 */
} ble_pair_result_t;

typedef enum {
    BLE_SEND_RESULT_NONE = 0,
    BLE_SEND_RESULT_RUNNING,
    BLE_SEND_RESULT_DONE,
    BLE_SEND_RESULT_CANCELLED,
    BLE_SEND_RESULT_FAILED,
} ble_send_result_t;

typedef enum {
    BLE_ACTION_PASSWORD = 0,                    /* 仅密码字符 */
    BLE_ACTION_USERNAME,                        /* 仅账号字符 */
    BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER,     /* 账号 + Tab + 密码 + Enter */
} ble_send_action_t;

typedef struct {
    uint8_t addr[BLE_TARGET_ADDR_LEN];
    uint8_t addr_type;
    char name[BLE_TARGET_NAME_MAX];
    bool current;
    bool connected;
} ble_target_info_t;

typedef struct {
    bool ready;             /* 协议栈/控制器初始化成功 */
    bool suspended;         /* 因锁定/管理而暂停 */
    bool has_target;
    bool advertising;
    bool connected;         /* 当前目标已认证连接并已启用 HID 输出 */
    char target_name[BLE_TARGET_NAME_MAX];
    uint8_t target_addr[BLE_TARGET_ADDR_LEN];
    uint8_t target_addr_type;
    bool pairing_active;    /* 配对窗口开启中 */
    char pairing_code[7];   /* 6 位数字 + NUL，仅配对窗口内有效，其余时间全零 */
    uint32_t pair_remaining_s;
    ble_pair_result_t pair_result;
    bool pair_downgrade_pending; /* 仅当 pair_result=WAITING 时有效：对端只支持 legacy 配对，等待用户确认降级 */
    ble_send_action_t send_action;
    ble_send_result_t send_result;
    uint32_t send_step;     /* 已发送报告数 */
    uint32_t send_total;
} ble_status_t;

/* 初始化 NimBLE、HID 服务和 NVS 注册表；不开始广播。 */
esp_err_t ble_hid_init(void);
/* 解锁后调用：若存在当前目标则允许其重连（不开放新配对）；无目标则保持空闲。 */
void ble_hid_on_unlock(void);
/* 锁定调用：断开连接、停止广播、取消配对与发送、清除配对码；保留绑定。 */
void ble_hid_on_lock(void);
/* 管理入口开启时调用。disconnect=true 用于网页管理；false 可保留已有连接但不接受发送/配对。 */
void ble_hid_pause(bool disconnect);
/* 管理入口关闭且已解锁时调用：恢复当前目标的连接广告；不恢复配对窗口。 */
void ble_hid_resume_from_management(void);

/* 开始 120 秒配对窗口：需已解锁、未暂停、当前无发送；会停止当前目标的 HID 连接与普通广播。 */
bool ble_hid_pairing_start(void);
void ble_hid_pairing_cancel(void);
/* 确认接受 legacy（非 LE Secure Connections）配对降级：仅当 pair_result=WAITING 且
 * pair_downgrade_pending=true、窗口未超时/未取消/未锁定/未暂停时有效（返回 ESP_OK）。
 * 确认前不保存目标、不启用 HID 输出；实际保存结果由后续 get_status() 的
 * pair_downgrade_pending=false 与 pair_result（SUCCESS/FAILED）反映。取消/超时/锁定/暂停
 * 会清除该标志并删除临时密钥。 */
esp_err_t ble_hid_pairing_confirm_downgrade(void);
/* 发送前检查目标/布局/字段；成功复制数据到内部缓冲区并启动。空字段返回 ESP_ERR_INVALID_ARG。 */
esp_err_t ble_hid_send_begin(ble_send_action_t action, const char *username, const char *password);
void ble_hid_send_cancel(void);

size_t ble_hid_list_targets(ble_target_info_t *out, size_t max);
/* 将已绑定设备设为当前目标；会断开其他目标的连接并开启等待重连广告。 */
esp_err_t ble_hid_set_current(const uint8_t addr[BLE_TARGET_ADDR_LEN], uint8_t addr_type);
/* 触发等待当前目标重连（广播可连接、不可新配对）。 */
esp_err_t ble_hid_reconnect(void);
/* 删除绑定并清除 NimBLE 密钥；若删除的是当前目标则断开并清空当前目标。 */
esp_err_t ble_hid_forget(const uint8_t addr[BLE_TARGET_ADDR_LEN], uint8_t addr_type);

void ble_hid_get_status(ble_status_t *out);

#ifdef __cplusplus
}
#endif