/* BLE HID 键盘模块（NimBLE 外设 + esp_hid 设备端）。
 *
 * 功能：
 *  - HID over GATT 键盘（6KRO 输入报告 8 字节 + 1 字节 LED 输出报告，Report ID 1）；
 *  - 只有 ble_hid_pairing_start() 开启 120 秒配对窗口并停止旧 HID 连接/广播；
 *  - 每次会话用 esp_fill_random 拒绝采样生成 6 位 passkey，经 ble_hid_get_status() 显示给 UI；
 *  - 配对结束门禁：链路已加密、已认证、key_size>=16、非 Just Works；否则断开并删除临时密钥；
 *  - LE Secure Connections + MITM 直接保存；legacy + MITM 需要 UI 调
 *    ble_hid_pairing_confirm_downgrade() 确认后才保存（确认前链路被隔离，不启用 HID）；
 *  - 绑定保存到 NimBLE store（NVS 持久化）与自建 NVS 注册表（最多 8 个目标，含地址/类型/名称/当前目标）；
 *    保存失败不报成功；
 *  - 普通重连广播只对当前目标，不接受新配对、不显示配对码（只对已绑定对端恢复加密）；
 *  - 异步发送任务按 HID 报告（按下→释放，按键间有间隔）逐键发送；取消/锁定/断开立即停止且不重发、不回退；
 *  - 发送缓冲在完成/取消/失败后清零，不打印密码/账号内容。
 *
 * 线程模型：
 *  - NimBLE host 任务只做轻量 GAP 回调：记录事件、注入配对码、返回 REPEAT_PAIRING 结果；
 *  - 所有 NimBLE 广播/断开/删除密钥/存储读取与 NVS 写入都在内部 worker 任务（ble_hid 任务）里执行；
 *  - s（状态）由 s_mu 互斥保护；worker 不持锁调用 NimBLE API，避免与 host 任务互锁。
 *  - esp_hidd 的事件回调在 esp_hidd 内部任务中执行。
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"

#if !defined(CONFIG_BT_ENABLED) || !defined(CONFIG_BT_NIMBLE_ENABLED)
#error "BLE HID 需要 CONFIG_BT_ENABLED=y 与 CONFIG_BT_NIMBLE_ENABLED=y（见 ble/README.md）"
#endif
#if !defined(CONFIG_BT_NIMBLE_HID_SERVICE)
#error "BLE HID 需要 CONFIG_BT_NIMBLE_HID_SERVICE=y（esp_hid 的 NimBLE 传输依赖 GATT HID 服务）"
#endif

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_event.h"
#include "esp_hid_common.h"
#include "esp_hidd.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "nimble/ble.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/ble_hs_adv.h"
#include "host/ble_hs_id.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "services/gap/ble_svc_gap.h"

#include "ble_hid.h"
#include "send_sequence.h"

static const char *TAG = "ble_hid";

/* ============================ 常量 ============================ */
#define BLE_HID_DEVICE_NAME     "ESP-PWM"     /* 广播名/GAP 设备名，简短以适配 31 字节广播 */
#define BLE_HID_MANUFACTURER    "ESP32-C3"
#define BLE_HID_SERIAL          "0001"
#define BLE_HID_VENDOR_ID       0x1209        /* 社区 VID（pid.codes），仅示例值 */
#define BLE_HID_PRODUCT_ID      0x0001
#define BLE_HID_VERSION         0x0100

#define BLE_HID_IN_REPORT_ID    1             /* 报告描述符中的 Report ID */
#define BLE_HID_IN_REPORT_LEN   8             /* modifier + 保留 + 6 键码 */
#define HID_SVC_UUID16          0x1812        /* HID over GATT 服务 UUID */

#define PAIR_WINDOW_MS          BLE_PAIR_WINDOW_MS

#define SEND_PRESS_HOLD_MS      15            /* 按下报告发出后到释放报告的保持时间（ms） */
#define SEND_KEY_GAP_MS         10            /* 释放报告到下一个按下报告之间的间隔（ms） */
#define SEND_MAX_KEYS           264           /* 128 账号 + Tab + 128 密码 + Enter = 258，留余量 */

#define REG_NVS_NAMESPACE       "pm_ble"
#define REG_NVS_KEY             "targets"
#define REG_MAGIC               0x504D4254u   /* "PMBT" */
#define REG_VERSION             1

#define LINK_ROLE_NONE          0
#define LINK_ROLE_RECONNECT     1             /* 普通重连：仅当前目标 */
#define LINK_ROLE_PAIR          2             /* 配对窗口内建立的链路 */

#define F_RESYNC_ADV            (1u << 0)
#define F_TERM_LINK             (1u << 1)
#define F_ENC_EVENT             (1u << 2)
#define F_DOWNGRADE_CONFIRM     (1u << 3)

#define UNPAIR_QUEUE_LEN        4

/* worker 栈：包含 NVS 写入（配对成功/确认降级时）与 esp_hidd 调用 */
#define BLE_HID_WORKER_STACK    6144

/* NimBLE store 初始化函数（IDF 5.4.1 未在公开头文件声明，examples 同样自行声明） */
extern void ble_store_config_init(void);

/* ============================ HID 报告描述符 ============================ */
/* 标准 6KRO 键盘：Report ID 1；输入 8 字节，输出 1 字节（LED）。
 * 输入字段：8 位修饰键 + 1 字节保留 + 6 字节键码数组。
 * 输出字段：5 位 LED（Num/Caps/Scroll/Compose/Kana）+ 3 位补齐。 */
static const uint8_t s_report_descriptor[] = {
    0x05, 0x01,        /* Usage Page (Generic Desktop) */
    0x09, 0x06,        /* Usage (Keyboard) */
    0xA1, 0x01,        /* Collection (Application) */
    0x85, 0x01,        /*   Report ID (1) */
    0x05, 0x07,        /*   Usage Page (Keyboard/Keypad) */
    0x19, 0xE0,        /*   Usage Minimum (Left Control) */
    0x29, 0xE7,        /*   Usage Maximum (Right GUI) */
    0x15, 0x00,        /*   Logical Minimum (0) */
    0x25, 0x01,        /*   Logical Maximum (1) */
    0x75, 0x01,        /*   Report Size (1) */
    0x95, 0x08,        /*   Report Count (8) */
    0x81, 0x02,        /*   Input (Data, Var, Abs)：修饰键 */
    0x95, 0x01,        /*   Report Count (1) */
    0x75, 0x08,        /*   Report Size (8) */
    0x81, 0x01,        /*   Input (Const)：保留字节 */
    0x95, 0x05,        /*   Report Count (5) */
    0x75, 0x01,        /*   Report Size (1) */
    0x05, 0x08,        /*   Usage Page (LEDs) */
    0x19, 0x01,        /*   Usage Minimum (Num Lock) */
    0x29, 0x05,        /*   Usage Maximum (Kana) */
    0x91, 0x02,        /*   Output (Data, Var, Abs)：LED */
    0x95, 0x01,        /*   Report Count (1) */
    0x75, 0x03,        /*   Report Size (3) */
    0x91, 0x01,        /*   Output (Const)：补齐到 1 字节 */
    0x95, 0x06,        /*   Report Count (6) */
    0x75, 0x08,        /*   Report Size (8) */
    0x15, 0x00,        /*   Logical Minimum (0) */
    0x25, 0x65,        /*   Logical Maximum (101) */
    0x05, 0x07,        /*   Usage Page (Keyboard/Keypad) */
    0x19, 0x00,        /*   Usage Minimum (0) */
    0x29, 0x65,        /*   Usage Maximum (101) */
    0x81, 0x00,        /*   Input (Data, Array)：6KRO 键码数组 */
    0xC0               /* End Collection */
};

static esp_hid_raw_report_map_t s_report_maps[] = {
    { .data = s_report_descriptor, .len = (uint16_t)sizeof(s_report_descriptor) },
};

static esp_hid_device_config_t s_hid_config = {
    .vendor_id = BLE_HID_VENDOR_ID,
    .product_id = BLE_HID_PRODUCT_ID,
    .version = BLE_HID_VERSION,
    .device_name = BLE_HID_DEVICE_NAME,
    .manufacturer_name = BLE_HID_MANUFACTURER,
    .serial_number = BLE_HID_SERIAL,
    .report_maps = s_report_maps,
    .report_maps_len = 1,
};

/* ============================ 数据类型与全局状态 ============================ */
typedef struct {
    uint8_t addr[BLE_TARGET_ADDR_LEN];     /* NimBLE 字节序：addr[0] 为最低字节 */
    uint8_t addr_type;                     /* BLE_ADDR_PUBLIC / BLE_ADDR_RANDOM */
    char name[BLE_TARGET_NAME_MAX];        /* 显示名（由地址生成的占位名） */
} target_slot_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    int8_t current;                        /* -1 表示无当前目标 */
    uint8_t reserved;
    target_slot_t slots[BLE_TARGETS_MAX];
} reg_blob_t;

typedef struct {
    target_slot_t slots[BLE_TARGETS_MAX];
    int count;
    int current;
} reg_snapshot_t;

typedef struct {
    /* 持久化注册表（s_mu 保护） */
    target_slot_t targets[BLE_TARGETS_MAX];
    int count;
    int current;

    /* 生命周期 */
    bool ready;                /* 已收到 ESP_HIDD_START 事件（协议栈就绪） */
    bool unlocked;
    bool suspended;

    /* 当前链路（同一时刻最多 1 条连接） */
    bool link_up;
    uint16_t link_handle;
    uint8_t link_role;
    bool link_known;           /* 链路对端已在注册表中（配对窗口内旧目标重连） */
    ble_addr_t link_peer;      /* 对端 identity 地址 */
    bool connected;            /* 已认证且对端为当前目标，HID 可发送 */

    /* 广播 */
    bool adv_running;
    int64_t adv_retry_ms;
    uint8_t adv_retry_count;

    /* 配对窗口 */
    bool pairing_active;
    int64_t pair_deadline_ms;
    uint32_t passkey;
    char pair_code[7];         /* 6 位数字 + NUL；窗口外全零 */
    ble_pair_result_t pair_result;
    bool passkey_done;         /* 本次候选链路已注入配对码（MITM 已发生） */
    bool downgrade_pending;    /* legacy+MITM 链路隔离中，等待用户确认降级 */
    ble_addr_t downgrade_peer;

    /* HID 发送 */
    ble_send_action_t send_action;
    ble_send_result_t send_result;
    uint32_t send_step;        /* 已发送的 HID 报告数（按下+释放） */
    uint32_t send_total;
    uint8_t send_mod[SEND_MAX_KEYS];
    uint8_t send_key[SEND_MAX_KEYS];
    size_t send_key_count;
    size_t send_key_index;
    bool send_key_down;        /* 已发出按下报告、尚未发出释放报告 */
    bool send_release_needed;  /* 取消后补发一个全 0 报告释放按键 */
    int64_t send_next_ms;

    /* worker 待办 */
    uint32_t flags;
    uint8_t term_reason;
    int enc_status;

    /* NimBLE 密钥删除队列（worker 执行 ble_store_util_delete_peer） */
    ble_addr_t unpair_q[UNPAIR_QUEUE_LEN];
    int unpair_count;

    /* 最近一次键盘 LED 输出报告（仅记录，不对外） */
    uint8_t led_state;
} pm_state_t;

static pm_state_t s;
static SemaphoreHandle_t s_mu;
static SemaphoreHandle_t s_wake;
static TaskHandle_t s_task;
static bool s_inited;
static esp_hidd_dev_t *s_hid_dev;
static ble_uuid16_t s_hid_uuid = BLE_UUID16_INIT(HID_SVC_UUID16);

/* 前置声明 */
static int ble_gap_event_cb(struct ble_gap_event *event, void *arg);
static void hidd_event_cb(void *arg, esp_event_base_t base, int32_t id, void *data);
static void ble_worker_task(void *arg);
static void adv_resync(void);
static void send_poll(void);
static void worker_wake(void);

/* ============================ 基础辅助 ============================ */
static int64_t now_ms(void)
{
    return (int64_t)(esp_timer_get_time() / 1000);
}

/* 用 volatile 写零，避免被编译器优化掉；用于密钥/配对码/发送缓冲。 */
static void secure_zero(void *buf, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)buf;
    while (len-- > 0) {
        *p++ = 0;
    }
}

static void state_lock(void) { (void)xSemaphoreTake(s_mu, portMAX_DELAY); }
static void state_unlock(void) { (void)xSemaphoreGive(s_mu); }
static void worker_wake(void) { (void)xSemaphoreGive(s_wake); }

static bool addr_eq(const uint8_t a[BLE_TARGET_ADDR_LEN], const uint8_t b[BLE_TARGET_ADDR_LEN])
{
    return memcmp(a, b, BLE_TARGET_ADDR_LEN) == 0;
}

/* ============================ 目标注册表（NVS 持久化） ============================ */
static void reg_snapshot_locked(reg_snapshot_t *snap)
{
    memcpy(snap->slots, s.targets, sizeof(snap->slots));
    snap->count = s.count;
    snap->current = s.current;
}

static void reg_restore_locked(const reg_snapshot_t *snap)
{
    memcpy(s.targets, snap->slots, sizeof(snap->slots));
    s.count = snap->count;
    s.current = snap->current;
}

/* 返回注册表中与 (addr, type) 匹配的槽位下标，未找到返回 -1。 */
static int reg_find_locked(const uint8_t addr[BLE_TARGET_ADDR_LEN], uint8_t addr_type)
{
    for (int i = 0; i < s.count && i < BLE_TARGETS_MAX; i++) {
        if (s.targets[i].addr_type == addr_type && addr_eq(s.targets[i].addr, addr)) {
            return i;
        }
    }
    return -1;
}

/* 显示名：不保存真实设备名（对端未必可读），用地址低两字节生成可区分的中文占位名。
 * NimBLE 地址字节序 addr[0] 最低有效字节（小端显示），取 val[5]、val[4] 作高位在前展示。 */
static void make_target_name(const ble_addr_t *peer, char out[BLE_TARGET_NAME_MAX])
{
    (void)snprintf(out, BLE_TARGET_NAME_MAX, "蓝牙设备 %02X%02X",
                   (unsigned)peer->val[5], (unsigned)peer->val[4]);
}

/* 读取 NVS 注册表到内存；不存在时初始化为空；损坏/版本不符时告警并忽略旧数据。 */
static void reg_load(void)
{
    reg_blob_t blob;
    size_t len = sizeof(blob);
    nvs_handle_t h;
    esp_err_t err = nvs_open(REG_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "打开绑定注册表 NVS 失败（%s），按空注册表启动", esp_err_to_name(err));
        return;
    }
    err = nvs_get_blob(h, REG_NVS_KEY, &blob, &len);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return;
    }
    if (err != ESP_OK || len != sizeof(blob) || blob.magic != REG_MAGIC || blob.version != REG_VERSION ||
        blob.count > BLE_TARGETS_MAX || blob.current < -1 || (int)blob.current >= (int)blob.count) {
        ESP_LOGW(TAG, "绑定注册表格式不符（%s），忽略旧数据", esp_err_to_name(err));
        return;
    }
    for (int i = 0; i < (int)blob.count; i++) {
        blob.slots[i].name[BLE_TARGET_NAME_MAX - 1] = '\0';
        if (blob.slots[i].name[0] == '\0') {
            ble_addr_t a;
            memset(&a, 0, sizeof(a));
            memcpy(a.val, blob.slots[i].addr, BLE_TARGET_ADDR_LEN);
            a.type = blob.slots[i].addr_type;
            make_target_name(&a, blob.slots[i].name);
        }
    }
    for (int i = 0; i < (int)blob.count; i++) {
        s.targets[i] = blob.slots[i];
    }
    s.count = (int)blob.count;
    s.current = (int)blob.current;
    secure_zero(&blob, sizeof(blob));
}

/* 把内存注册表整份写回 NVS；失败返回错误（调用方负责回滚）。 */
static esp_err_t reg_store_locked(void)
{
    reg_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    blob.magic = REG_MAGIC;
    blob.version = REG_VERSION;
    blob.count = (uint16_t)s.count;
    blob.current = (int8_t)s.current;
    memcpy(blob.slots, s.targets, sizeof(blob.slots));
    nvs_handle_t h;
    esp_err_t err = nvs_open(REG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, REG_NVS_KEY, &blob, sizeof(blob));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    secure_zero(&blob, sizeof(blob));
    return err;
}

/* 新绑定（或更新已有绑定）保存并设为当前目标。满 8 个返回 ESP_ERR_NO_MEM。
 * 保存失败时回滚内存状态，保证不出现“内存里成功、NVS 里没有”的假成功。 */
static esp_err_t reg_add_and_save_locked(const ble_addr_t *peer, const char *name)
{
    int idx = reg_find_locked(peer->val, peer->type);
    if (idx < 0) {
        if (s.count >= BLE_TARGETS_MAX) {
            ESP_LOGW(TAG, "绑定目标已满（最多 %d 个）", BLE_TARGETS_MAX);
            return ESP_ERR_NO_MEM;
        }
        idx = s.count;
    }
    reg_snapshot_t snap;
    reg_snapshot_locked(&snap);
    target_slot_t *slot = &s.targets[idx];
    memset(slot, 0, sizeof(*slot));
    memcpy(slot->addr, peer->val, BLE_TARGET_ADDR_LEN);
    slot->addr_type = peer->type;
    (void)snprintf(slot->name, sizeof(slot->name), "%s", name);
    s.count = (idx == s.count) ? (s.count + 1) : s.count;
    s.current = idx;
    esp_err_t err = reg_store_locked();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "保存绑定到 NVS 失败：%s", esp_err_to_name(err));
        reg_restore_locked(&snap);
        return err;
    }
    return ESP_OK;
}

/* 绑定失效时从注册表移除该对端（尽力保存；保存失败回滚内存以保持与 NVS 一致）。 */
static void reg_remove_peer_locked(const ble_addr_t *peer)
{
    int idx = reg_find_locked(peer->val, peer->type);
    if (idx < 0) {
        return;
    }
    reg_snapshot_t snap;
    reg_snapshot_locked(&snap);
    for (int i = idx; i < s.count - 1; i++) {
        s.targets[i] = s.targets[i + 1];
    }
    memset(&s.targets[s.count - 1], 0, sizeof(s.targets[0]));
    s.count--;
    if (s.current == idx) {
        s.current = -1;
    } else if (s.current > idx) {
        s.current--;
    }
    if (reg_store_locked() != ESP_OK) {
        reg_restore_locked(&snap);
    }
}

/* ============================ 发送缓冲与配对窗口辅助 ============================ */
static void send_clear_locked(void)
{
    secure_zero(s.send_mod, sizeof(s.send_mod));
    secure_zero(s.send_key, sizeof(s.send_key));
    s.send_key_count = 0;
    s.send_key_index = 0;
}

/* 记录待删除密钥的对端（worker 在锁外调 ble_store_util_delete_peer）。队列满时丢弃最旧项。 */
static void queue_unpair_locked(const ble_addr_t *peer)
{
    if (s.unpair_count >= UNPAIR_QUEUE_LEN) {
        for (int i = 0; i < UNPAIR_QUEUE_LEN - 1; i++) {
            s.unpair_q[i] = s.unpair_q[i + 1];
        }
        s.unpair_count = UNPAIR_QUEUE_LEN - 1;
    }
    s.unpair_q[s.unpair_count++] = *peer;
}

/* 关闭配对窗口并记录结果（s_mu 保护）。清配对码与 passkey，保留 pair_result 供 UI 展示。 */
static void pair_close_locked(ble_pair_result_t result)
{
    s.pairing_active = false;
    s.pair_deadline_ms = 0;
    secure_zero(s.pair_code, sizeof(s.pair_code));
    s.passkey = 0;
    s.passkey_done = false;
    s.pair_result = result;
}

/* 取消配对窗口（锁定/暂停/取消/切换目标/忘记当前目标时调用）：清码、结束候选链路并删除临时密钥，
 * 保留已绑定设备的密钥与注册表。 */
static void cancel_pair_locked(void)
{
    if (!s.pairing_active && !s.downgrade_pending) {
        return;
    }
    if (s.link_up && s.link_role == LINK_ROLE_PAIR && !s.connected) {
        if (s.downgrade_pending || s.passkey_done || !s.link_known) {
            queue_unpair_locked(&s.link_peer);
            s.flags |= F_TERM_LINK;
            s.term_reason = BLE_ERR_REM_USER_CONN_TERM;
        }
    }
    s.downgrade_pending = false;
    if (s.pairing_active) {
        pair_close_locked(BLE_PAIR_RESULT_CANCELLED);
    }
}

static void send_fail_locked(void)
{
    s.send_result = BLE_SEND_RESULT_FAILED;
    s.send_key_down = false;
    s.send_release_needed = false;
    send_clear_locked();
}

/* 中止正在进行的发送：结果记为 result；若按键正处于按下状态，按 release_key 决定是否让 worker 补发一次
 * 全 0 报告（取消/锁定/暂停/改目标需要释放，物理断开则没有必要）。发送缓冲立即清零，不回退、不重发。 */
static void send_abort_locked(ble_send_result_t result, bool release_key)
{
    if (s.send_result == BLE_SEND_RESULT_RUNNING) {
        s.send_result = result;
    }
    if (s.send_key_down) {
        s.send_key_down = false;
        s.send_release_needed = release_key;
    }
    send_clear_locked();
}

/* 发送一份 8 字节 6KRO 输入报告：{modifier, 保留, 键码, 0, 0, 0, 0, 0}。不打印内容。 */
static esp_err_t hid_send_report(uint8_t modifier, uint8_t keycode)
{
    esp_hidd_dev_t *dev = s_hid_dev;
    if (dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t report[BLE_HID_IN_REPORT_LEN] = { modifier, 0, keycode, 0, 0, 0, 0, 0 };
    esp_err_t err = esp_hidd_dev_input_set(dev, 0, BLE_HID_IN_REPORT_ID, report, sizeof(report));
    secure_zero(report, sizeof(report));
    return err;
}

/* 读取 NimBLE 存储的对端安全记录：认证标志、密钥长度、是否 LE Secure Connections。
 * 只有 key_size>=16 且经过 MITM 认证（authenticated）的记录才视为有效绑定。 */
static bool peer_sec_valid(const ble_addr_t *peer, bool *out_sc)
{
    struct ble_store_key_sec key;
    struct ble_store_value_sec val;
    memset(&key, 0, sizeof(key));
    memset(&val, 0, sizeof(val));
    key.peer_addr = *peer;
    key.idx = 0;
    if (ble_store_read_peer_sec(&key, &val) != 0) {
        return false;
    }
    if (out_sc != NULL) {
        *out_sc = (val.sc != 0);
    }
    return val.authenticated && val.key_size >= 16;
}

/* ============================ 广播 ============================ */
static void adv_schedule_retry(void)
{
    state_lock();
    if (s.adv_retry_count < 5) {
        s.adv_retry_count++;
        s.adv_retry_ms = now_ms() + 200;
    } else {
        s.adv_retry_ms = 0; /* 连续失败：等下次状态变化（解锁/开启配对等）再试 */
    }
    state_unlock();
}

/* 启动普通广播：只广播设备名/HID 服务 UUID，无配对码；谁能连上由 GAP CONNECT 门禁决定。 */
static void start_advertising(void)
{
    struct ble_hs_adv_fields fields;
    struct ble_gap_adv_params params;
    uint8_t own_addr_type = 0;
    int rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        ESP_LOGW(TAG, "推断本机地址类型失败 rc=%d，稍后重试", rc);
        adv_schedule_retry();
        return;
    }
    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    fields.name = (const uint8_t *)BLE_HID_DEVICE_NAME;
    fields.name_len = (uint8_t)strlen(BLE_HID_DEVICE_NAME);
    fields.name_is_complete = 1;
    fields.uuids16 = &s_hid_uuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;
    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGW(TAG, "设置广播字段失败 rc=%d，稍后重试", rc);
        adv_schedule_retry();
        return;
    }
    memset(&params, 0, sizeof(params));
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_ITVL_MS(30);
    params.itvl_max = BLE_GAP_ADV_ITVL_MS(50);
    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &params, ble_gap_event_cb, NULL);
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        state_lock();
        s.adv_running = true;
        s.adv_retry_ms = 0;
        s.adv_retry_count = 0;
        state_unlock();
        return;
    }
    ESP_LOGW(TAG, "启动广播失败 rc=%d，稍后重试", rc);
    adv_schedule_retry();
}

/* 根据当前状态决定是否应广播：仅当协议栈就绪、已解锁、未暂停、无链路，并且（配对窗口开启 或 有当前目标）。 */
static void adv_resync(void)
{
    bool want;
    bool was_running;
    state_lock();
    want = s.ready && s.unlocked && !s.suspended && !s.link_up &&
           (s.pairing_active || (s.current >= 0 && s.current < s.count));
    was_running = s.adv_running;
    if (!want) {
        s.adv_retry_ms = 0;
        s.adv_retry_count = 0;
        if (was_running) {
            s.adv_running = false;
        }
    }
    bool need_start = want && !s.adv_running;
    state_unlock();
    if (!want) {
        if (was_running) {
            (void)ble_gap_adv_stop();
        }
        return;
    }
    if (need_start) {
        start_advertising();
    }
}

/* ============================ 发送任务（worker 内逐份报告推进） ============================ */
/* 每次调用最多发一份 HID 报告并推进状态；由 worker 按 send_next_ms 调度。
 * 报告序列：按下(modifier,key) -> 保持 SEND_PRESS_HOLD_MS -> 释放(全 0) -> 间隔 SEND_KEY_GAP_MS -> 下一键。
 * NimBLE 调用不持 s_mu，避免与 host 任务互锁；发送返回后重新加锁核对是否期间被取消。 */
static void send_poll(void)
{
    int64_t now = now_ms();
    bool is_press = false, is_release = false, do_release_needed = false;
    uint8_t mod = 0, key = 0;

    state_lock();
    if (s.send_result == BLE_SEND_RESULT_RUNNING &&
        !(s.connected && s.link_up && s.ready && s.unlocked && !s.suspended)) {
        /* 链路/门禁已不可用：直接失败，不补发、不回退 */
        send_fail_locked();
    }
    if (s.send_release_needed) {
        if (s.connected && s.link_up) {
            s.send_release_needed = false;
            do_release_needed = true;
        } else {
            s.send_release_needed = false;
        }
        state_unlock();
        if (do_release_needed) {
            /* 仅补发一次全 0 报告释放可能仍按下的键；结果不重试、不改变 send_result */
            (void)hid_send_report(0, 0);
        }
        return;
    }
    if (s.send_result != BLE_SEND_RESULT_RUNNING || now < s.send_next_ms) {
        state_unlock();
        return;
    }
    if (s.send_key_down) {
        is_release = true;
    } else if (s.send_key_index >= s.send_key_count) {
        /* 所有按键均已按下并释放（防御性分支） */
        s.send_key_down = false;
        s.send_result = BLE_SEND_RESULT_DONE;
        send_clear_locked();
        state_unlock();
        return;
    } else {
        is_press = true;
        mod = s.send_mod[s.send_key_index];
        key = s.send_key[s.send_key_index];
    }
    state_unlock();

    esp_err_t err = hid_send_report(mod, key);

    state_lock();
    if (is_press) {
        if (err == ESP_OK) {
            if (s.send_result == BLE_SEND_RESULT_RUNNING) {
                s.send_key_down = true;
                s.send_step++;
                s.send_next_ms = now_ms() + SEND_PRESS_HOLD_MS;
            } else if (s.connected && s.link_up) {
                /* 发送期间被取消/锁定/暂停/改目标：报告已发出，补发释放报告，不回退不重发按键 */
                s.send_release_needed = true;
            }
        } else if (s.send_result == BLE_SEND_RESULT_RUNNING) {
            ESP_LOGW(TAG, "HID 按下报告发送失败（%s）", esp_err_to_name(err));
            send_fail_locked();
        }
    } else if (is_release) {
        s.send_key_down = false;
        if (err == ESP_OK) {
            if (s.send_result == BLE_SEND_RESULT_RUNNING) {
                s.send_step++;
                s.send_key_index++;
                s.send_next_ms = now_ms() + SEND_KEY_GAP_MS;
                if (s.send_key_index >= s.send_key_count) {
                    s.send_result = BLE_SEND_RESULT_DONE;
                    send_clear_locked();
                }
            }
        } else if (s.send_result == BLE_SEND_RESULT_RUNNING) {
            ESP_LOGW(TAG, "HID 释放报告发送失败（%s）", esp_err_to_name(err));
            send_fail_locked();
        }
    }
    state_unlock();
}

/* ============================ 安全事件处理（worker 内，锁外调 NimBLE） ============================ */
/* 处理 ENC_CHANGE 结果（消费 F_ENC_EVENT）。
 *  - status != 0：重连失败只断开保绑定；配对候选失败则删除临时密钥并视情况结束窗口。
 *  - status == 0：核对链路已加密/已认证/已绑定/key_size>=16，并读 NimBLE 存储记录；
 *    普通重连要求对端是当前目标；配对窗口内已知目标用旧密钥自动加密则断开（窗口继续）；
 *    新配对候选必须走过显示 passkey 的 MITM 流程；SC 直接保存，legacy 隔离等待 UI 确认。 */
static void worker_handle_enc_event(void)
{
    bool has = false;
    int status = 0;
    state_lock();
    if (s.flags & F_ENC_EVENT) {
        s.flags &= ~F_ENC_EVENT;
        has = true;
        status = s.enc_status;
    }
    if (!has || !s.link_up) {
        state_unlock();
        return;
    }
    uint16_t handle = s.link_handle;
    uint8_t role = s.link_role;
    bool known = s.link_known;
    ble_addr_t peer = s.link_peer;
    bool pkd = s.passkey_done;
    state_unlock();

    if (status != 0) {
        state_lock();
        if (s.link_up && s.link_handle == handle) {
            if (role == LINK_ROLE_RECONNECT || (known && !pkd && !s.downgrade_pending)) {
                /* 重连/旧目标自动加密失败：只断开，保留绑定与（若有）配对窗口 */
                s.connected = false;
                s.flags |= F_TERM_LINK;
                s.term_reason = BLE_ERR_AUTH_FAIL;
            } else {
                /* 配对候选失败：删除其临时密钥并结束窗口（FAILED） */
                queue_unpair_locked(&s.link_peer);
                if (s.link_known) {
                    reg_remove_peer_locked(&s.link_peer);
                }
                s.downgrade_pending = false;
                s.connected = false;
                if (s.pairing_active) {
                    pair_close_locked(BLE_PAIR_RESULT_FAILED);
                }
                s.flags |= F_TERM_LINK;
                s.term_reason = BLE_ERR_AUTH_FAIL;
            }
        }
        state_unlock();
        return;
    }

    /* 链路已加密：读取连接描述符与存储的安全记录（锁外调用 NimBLE） */
    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(handle, &desc) != 0) {
        state_lock();
        if (s.link_up && s.link_handle == handle) {
            s.connected = false;
            s.flags |= F_TERM_LINK;
            s.term_reason = BLE_ERR_AUTH_FAIL;
        }
        state_unlock();
        return;
    }
    bool link_ok = desc.sec_state.encrypted && desc.sec_state.authenticated && desc.sec_state.bonded &&
                   desc.sec_state.key_size >= 16;
    bool sc = false;
    bool stored_ok = peer_sec_valid(&peer, &sc);
    int64_t now = now_ms();

    state_lock();
    if (!(s.link_up && s.link_handle == handle)) {
        state_unlock();
        return;
    }
    bool pairing_now = s.pairing_active;
    bool win = pairing_now && s.unlocked && !s.suspended && s.ready && now < s.pair_deadline_ms;
    bool pkd_now = s.passkey_done;
    if (s.downgrade_pending) {
        /* 隔离等待确认期间不应再有加密事件；忽略并保持隔离 */
        state_unlock();
        return;
    }
    int cur = (s.current >= 0 && s.current < s.count) ? s.current : -1;
    bool is_cur = cur >= 0 && s.targets[cur].addr_type == peer.type && addr_eq(s.targets[cur].addr, peer.val);

    if (role == LINK_ROLE_RECONNECT || (known && !pkd_now)) {
        if (role == LINK_ROLE_PAIR && known && !pkd_now && win) {
            /* 配对窗口内旧主机自动用已存 LTK 重连：不占用新配对窗口，断开但保留其密钥与绑定，窗口继续等待 */
            state_unlock();
            (void)ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
            return;
        }
        if (is_cur && link_ok && stored_ok && s.ready && s.unlocked && !s.suspended) {
            s.connected = true;
            s.link_role = LINK_ROLE_RECONNECT;
            state_unlock();
            return;
        }
        s.connected = false;
        s.flags |= F_TERM_LINK;
        s.term_reason = BLE_ERR_AUTH_FAIL;
        state_unlock();
        return;
    }

    /* 新配对候选：未知对端，或已知对端走了新的显示 passkey 流程 */
    if (!win) {
        /* 窗口已关（超时/取消/锁定/暂停）：拒绝并删除密钥 */
        queue_unpair_locked(&peer);
        if (s.link_known) {
            reg_remove_peer_locked(&peer);
        }
        s.downgrade_pending = false;
        s.connected = false;
        if (s.pairing_active) {
            pair_close_locked(BLE_PAIR_RESULT_FAILED);
        }
        s.flags |= F_TERM_LINK;
        s.term_reason = BLE_ERR_AUTH_FAIL;
        state_unlock();
        return;
    }
    if (!pkd_now || !link_ok || !stored_ok) {
        /* 未走配对码（Just Works / 无 MITM）、链路未加密/未认证/未绑定/key_size<16、或存储记录无效：拒绝 */
        ESP_LOGW(TAG, "拒绝配对：MITM=%s 已加密=%d 已认证=%d 已绑定=%d key_size=%u",
                 pkd_now ? "是" : "否", (int)desc.sec_state.encrypted, (int)desc.sec_state.authenticated,
                 (int)desc.sec_state.bonded, (unsigned)desc.sec_state.key_size);
        queue_unpair_locked(&peer);
        if (s.link_known) {
            reg_remove_peer_locked(&peer);
        }
        s.downgrade_pending = false;
        s.connected = false;
        pair_close_locked(BLE_PAIR_RESULT_FAILED);
        s.flags |= F_TERM_LINK;
        s.term_reason = BLE_ERR_AUTH_FAIL;
        state_unlock();
        return;
    }
    if (!sc) {
        /* legacy + MITM + key_size>=16：链路暂隔离，不保存、不启用 HID，等待 UI 确认降级 */
        s.downgrade_pending = true;
        s.downgrade_peer = peer;
        s.connected = false;
        state_unlock();
        return;
    }
    {
        /* LE Secure Connections + MITM：保存绑定并设为当前目标；保存失败不报成功 */
        char name[BLE_TARGET_NAME_MAX];
        make_target_name(&peer, name);
        esp_err_t err = reg_add_and_save_locked(&peer, name);
        if (err == ESP_OK) {
            s.connected = true;
            s.link_role = LINK_ROLE_RECONNECT;
            s.downgrade_pending = false;
            pair_close_locked(BLE_PAIR_RESULT_SUCCESS);
        } else {
            ESP_LOGW(TAG, "绑定保存失败（%s），不报告配对成功", esp_err_to_name(err));
            queue_unpair_locked(&peer);
            s.connected = false;
            s.downgrade_pending = false;
            pair_close_locked(BLE_PAIR_RESULT_FAILED);
            s.flags |= F_TERM_LINK;
            s.term_reason = BLE_ERR_AUTH_FAIL;
        }
    }
    state_unlock();
}

/* 处理 UI 对 legacy 降级的确认（消费 F_DOWNGRADE_CONFIRM）。复核安全状态后才保存绑定。 */
static void worker_handle_confirm(void)
{
    state_lock();
    if (!(s.flags & F_DOWNGRADE_CONFIRM)) {
        state_unlock();
        return;
    }
    s.flags &= ~F_DOWNGRADE_CONFIRM;
    bool ok = s.ready && s.unlocked && !s.suspended && s.pairing_active && s.downgrade_pending &&
              !s.connected && s.link_up && s.link_role == LINK_ROLE_PAIR && now_ms() < s.pair_deadline_ms;
    ble_addr_t peer = s.downgrade_peer;
    uint16_t handle = s.link_handle;
    state_unlock();
    if (!ok) {
        /* 窗口已超时/取消/锁定/暂停：由对应逻辑清理，不保存 */
        return;
    }

    struct ble_gap_conn_desc desc;
    bool link_ok = (ble_gap_conn_find(handle, &desc) == 0) && desc.sec_state.encrypted &&
                   desc.sec_state.authenticated && desc.sec_state.bonded && desc.sec_state.key_size >= 16;
    bool sc = false;
    bool stored_ok = peer_sec_valid(&peer, &sc);

    state_lock();
    if (!(s.link_up && s.link_handle == handle && s.ready && s.unlocked && !s.suspended && s.pairing_active &&
          s.downgrade_pending && s.link_role == LINK_ROLE_PAIR && !s.connected && now_ms() < s.pair_deadline_ms)) {
        state_unlock();
        return;
    }
    if (!(link_ok && stored_ok && !sc)) {
        ESP_LOGW(TAG, "降级确认复核失败，放弃保存");
        s.downgrade_pending = false;
        s.connected = false;
        queue_unpair_locked(&peer);
        if (s.link_known) {
            reg_remove_peer_locked(&peer);
        }
        pair_close_locked(BLE_PAIR_RESULT_FAILED);
        s.flags |= F_TERM_LINK;
        s.term_reason = BLE_ERR_AUTH_FAIL;
        state_unlock();
        return;
    }
    char name[BLE_TARGET_NAME_MAX];
    make_target_name(&peer, name);
    esp_err_t err = reg_add_and_save_locked(&peer, name);
    if (err == ESP_OK) {
        s.downgrade_pending = false;
        s.connected = true;
        s.link_role = LINK_ROLE_RECONNECT;
        pair_close_locked(BLE_PAIR_RESULT_SUCCESS);
    } else {
        ESP_LOGW(TAG, "降级确认后保存绑定失败（%s），不报告配对成功", esp_err_to_name(err));
        s.downgrade_pending = false;
        s.connected = false;
        queue_unpair_locked(&peer);
        if (s.link_known) {
            reg_remove_peer_locked(&peer);
        }
        pair_close_locked(BLE_PAIR_RESULT_FAILED);
        s.flags |= F_TERM_LINK;
        s.term_reason = BLE_ERR_AUTH_FAIL;
    }
    state_unlock();
}

/* 配对窗口超时：结束窗口，断开未认证的候选链路并删除临时密钥，恢复普通重连广播。 */
static void worker_pair_timeout_check(void)
{
    state_lock();
    if (s.pairing_active && now_ms() >= s.pair_deadline_ms) {
        if (s.link_up && s.link_role == LINK_ROLE_PAIR && !s.connected) {
            if (s.downgrade_pending || s.passkey_done || !s.link_known) {
                queue_unpair_locked(&s.link_peer);
                if (s.link_known) {
                    reg_remove_peer_locked(&s.link_peer);
                }
            }
            s.flags |= F_TERM_LINK;
            s.term_reason = BLE_ERR_REM_USER_CONN_TERM;
        }
        s.downgrade_pending = false;
        pair_close_locked(BLE_PAIR_RESULT_TIMEOUT);
        s.flags |= F_RESYNC_ADV;
    }
    state_unlock();
}

/* 计算 worker 需要等待的时长（调用者持有 s_mu）。 */
static TickType_t compute_wait_locked(void)
{
    if (s.flags != 0 || s.unpair_count > 0 || s.send_release_needed) {
        return 0;
    }
    int64_t now = now_ms();
    int64_t wait_ms = -1;
    if (s.pairing_active) {
        wait_ms = s.pair_deadline_ms - now;
    }
    if (s.send_result == BLE_SEND_RESULT_RUNNING) {
        int64_t d = s.send_next_ms - now;
        if (d < 0) {
            d = 0;
        }
        if (wait_ms < 0 || d < wait_ms) {
            wait_ms = d;
        }
    }
    if (s.adv_retry_ms != 0) {
        int64_t d = s.adv_retry_ms - now;
        if (d < 0) {
            d = 0;
        }
        if (wait_ms < 0 || d < wait_ms) {
            wait_ms = d;
        }
    }
    if (wait_ms < 0) {
        return portMAX_DELAY;
    }
    if (wait_ms > 60000) {
        wait_ms = 60000; /* 兜底：至少每 60 秒轮询一次 */
    }
    return pdMS_TO_TICKS((uint32_t)wait_ms);
}

/* ============================ GAP 回调（NimBLE host 任务，轻量：只记状态/注入配对码/异步唤醒 worker） ============================ */
static int ble_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        int st = event->connect.status;
        if (st != 0) {
            state_lock();
            s.adv_running = false;
            s.flags |= F_RESYNC_ADV;
            state_unlock();
            worker_wake();
            return 0;
        }
        uint16_t handle = event->connect.conn_handle;
        struct ble_gap_conn_desc desc;
        bool allow = false;
        uint8_t role = LINK_ROLE_NONE;
        bool known = false;
        if (ble_gap_conn_find(handle, &desc) == 0) {
            state_lock();
            s.adv_running = false;
            s.flags |= F_RESYNC_ADV;
            if (s.ready && s.unlocked && !s.suspended && !s.link_up && !s.downgrade_pending) {
                int idx = reg_find_locked(desc.peer_id_addr.val, desc.peer_id_addr.type);
                if (s.pairing_active) {
                    /* 配对窗口内接受任意对端进入候选链路；是否真的通过 MITM 由 ENC_CHANGE 后核对 */
                    allow = true;
                    role = LINK_ROLE_PAIR;
                    known = idx >= 0;
                } else if (idx >= 0 && idx == s.current) {
                    /* 普通重连：只接受当前目标的已绑定设备 */
                    allow = true;
                    role = LINK_ROLE_RECONNECT;
                    known = true;
                }
            }
            if (allow) {
                s.link_up = true;
                s.link_handle = handle;
                s.link_role = role;
                s.link_known = known;
                s.link_peer = desc.peer_id_addr;
                s.passkey_done = false;
                s.connected = false;
            }
            state_unlock();
        } else {
            state_lock();
            s.adv_running = false;
            s.flags |= F_RESYNC_ADV;
            state_unlock();
        }
        worker_wake();
        if (!allow) {
            (void)ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        /* 作为从设备（外围）向中央发起安全请求/配对 */
        int irc = ble_gap_security_initiate(handle);
        if (irc != 0 && irc != BLE_HS_EALREADY) {
            state_lock();
            if (s.link_up && s.link_handle == handle) {
                s.flags |= F_TERM_LINK;
                s.term_reason = BLE_ERR_AUTH_FAIL;
            }
            state_unlock();
            worker_wake();
        }
        return 0;
    }
    case BLE_GAP_EVENT_DISCONNECT: {
        uint16_t handle = event->disconnect.conn.conn_handle;
        state_lock();
        if (s.link_up && s.link_handle == handle) {
            bool was_connected = s.connected;
            bool was_downgrade = s.downgrade_pending;
            bool was_passkey = s.passkey_done;
            bool was_known = s.link_known;
            uint8_t was_role = s.link_role;
            ble_addr_t peer = s.link_peer;
            s.link_up = false;
            s.link_role = LINK_ROLE_NONE;
            s.link_handle = BLE_HS_CONN_HANDLE_NONE;
            s.connected = false;
            s.adv_running = false;
            s.passkey_done = false;
            if (was_connected) {
                /* 已启用的 HID 连接断开：发送中止为 FAILED，不补发、不回退 */
                if (s.send_result == BLE_SEND_RESULT_RUNNING) {
                    send_abort_locked(BLE_SEND_RESULT_FAILED, false);
                }
            } else if (was_downgrade) {
                /* 降级等待期间断开：配对失败并删除临时密钥 */
                s.downgrade_pending = false;
                if (s.pairing_active) {
                    pair_close_locked(BLE_PAIR_RESULT_FAILED);
                }
                queue_unpair_locked(&peer);
                if (was_known) {
                    reg_remove_peer_locked(&peer);
                }
            } else if (was_role == LINK_ROLE_PAIR && (!was_known || was_passkey)) {
                /* 新候选或已走配对码的链路断开：删除其临时/更新中的密钥；窗口保持 WAITING 允许重试。
                 * 已知目标自动用旧 LTK 恢复加密中断开时不删其原有密钥。 */
                queue_unpair_locked(&peer);
                if (was_known) {
                    reg_remove_peer_locked(&peer);
                }
            }
            s.flags |= F_RESYNC_ADV;
        }
        state_unlock();
        worker_wake();
        return 0;
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
        uint16_t handle = event->enc_change.conn_handle;
        state_lock();
        if (s.link_up && s.link_handle == handle) {
            s.enc_status = event->enc_change.status;
            s.flags |= F_ENC_EVENT;
        }
        state_unlock();
        worker_wake();
        return 0;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        uint16_t handle = event->passkey.conn_handle;
        uint8_t action = event->passkey.params.action;
        bool link_mine = false;
        bool inject = false;
        uint32_t passkey = 0;
        state_lock();
        link_mine = s.link_up && s.link_handle == handle;
        if (link_mine && action == BLE_SM_IOACT_DISP && s.ready && s.unlocked && !s.suspended &&
            s.link_role == LINK_ROLE_PAIR && s.pairing_active && !s.downgrade_pending && !s.connected &&
            !s.passkey_done && now_ms() < s.pair_deadline_ms) {
            passkey = s.passkey;
            s.passkey_done = true; /* 先标记，防止重复注入/重入 */
            inject = true;
        }
        state_unlock();
        if (inject) {
            struct ble_sm_io io;
            memset(&io, 0, sizeof(io));
            io.action = BLE_SM_IOACT_DISP;
            io.passkey = passkey;
            int rc = ble_sm_inject_io(handle, &io);
            secure_zero(&io, sizeof(io));
            if (rc != 0) {
                state_lock();
                if (s.link_up && s.link_handle == handle) {
                    s.passkey_done = false;
                    s.flags |= F_TERM_LINK;
                    s.term_reason = BLE_ERR_AUTH_FAIL;
                }
                state_unlock();
                (void)ble_gap_terminate(handle, BLE_ERR_AUTH_FAIL);
                worker_wake();
            }
        } else if (link_mine) {
            /* 非本模块允许的配对动作（Just Works/数值比较/输入 passkey/窗口已关）：终止链路 */
            (void)ble_gap_terminate(handle, BLE_ERR_AUTH_FAIL);
        }
        return 0;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc desc;
        uint16_t handle = event->repeat_pairing.conn_handle;
        if (ble_gap_conn_find(handle, &desc) != 0) {
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        bool allow = false;
        state_lock();
        if (s.link_up && s.link_handle == handle && s.ready && s.unlocked && !s.suspended &&
            s.link_role == LINK_ROLE_PAIR && s.pairing_active && !s.downgrade_pending && !s.passkey_done &&
            !s.connected && reg_find_locked(desc.peer_id_addr.val, desc.peer_id_addr.type) < 0) {
            s.passkey_done = false;
            allow = true;
        }
        state_unlock();
        if (!allow) {
            return BLE_GAP_REPEAT_PAIRING_IGNORE; /* 已绑定设备不走新配对：忽略并继续用已有密钥 */
        }
        if (ble_store_util_delete_peer(&desc.peer_id_addr) == 0) {
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    }
    case BLE_GAP_EVENT_IDENTITY_RESOLVED: {
        uint16_t handle = event->identity_resolved.conn_handle;
        state_lock();
        if (s.link_up && s.link_handle == handle) {
            s.link_peer = event->identity_resolved.peer_id_addr;
        }
        state_unlock();
        return 0;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE: {
        state_lock();
        s.adv_running = false;
        s.flags |= F_RESYNC_ADV;
        state_unlock();
        worker_wake();
        return 0;
    }
    default:
        break;
    }
    return 0;
}

/* ============================ esp_hidd 事件回调（esp_hidd 内部任务） ============================ */
static void hidd_event_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    switch (id) {
    case ESP_HIDD_START_EVENT:
        /* 协议栈/服务就绪（esp_hidd 在 NimBLE 同步后发出），此后才允许广播与配对 */
        state_lock();
        s.ready = true;
        s.flags |= F_RESYNC_ADV;
        state_unlock();
        worker_wake();
        break;
    case ESP_HIDD_OUTPUT_EVENT: {
        esp_hidd_event_data_t *d = (esp_hidd_event_data_t *)data;
        if (d != NULL && d->output.data != NULL && d->output.length >= 1) {
            /* 仅记录 LED 状态（Num/Caps/Scroll 等），不改变字符映射（只支持 US 布局，不实现布局切换） */
            state_lock();
            s.led_state = d->output.data[0];
            state_unlock();
        }
        break;
    }
    case ESP_HIDD_STOP_EVENT:
        state_lock();
        s.ready = false;
        s.connected = false;
        s.adv_running = false;
        s.link_up = false;
        s.link_role = LINK_ROLE_NONE;
        s.link_handle = BLE_HS_CONN_HANDLE_NONE;
        s.passkey_done = false;
        s.downgrade_pending = false;
        s.adv_retry_ms = 0;
        s.adv_retry_count = 0;
        if (s.send_result == BLE_SEND_RESULT_RUNNING) {
            send_abort_locked(BLE_SEND_RESULT_FAILED, false);
        }
        s.flags |= F_RESYNC_ADV;
        state_unlock();
        worker_wake();
        break;
    case ESP_HIDD_CONNECT_EVENT:
    case ESP_HIDD_DISCONNECT_EVENT:
    default:
        /* 连接/断开以 GAP 回调为准（此处 CONNECT 只代表链路建立，尚未认证）；忽略 */
        break;
    }
}

/* ============================ 任务 ============================ */
static void ble_host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* 处理 worker 内一个周期的全部事件（不持锁调用本函数） */
static void worker_process_once(void)
{
    for (;;) {
        bool do_term = false;
        uint16_t term_handle = 0;
        uint8_t term_reason = 0;
        ble_addr_t unpair_list[UNPAIR_QUEUE_LEN];
        int unpair_n = 0;
        bool do_adv = false;

        state_lock();
        if (s.adv_retry_ms != 0 && now_ms() >= s.adv_retry_ms) {
            s.adv_retry_ms = 0;
            s.flags |= F_RESYNC_ADV;
        }
        if (s.flags & F_TERM_LINK) {
            s.flags &= ~F_TERM_LINK;
            if (s.link_up) {
                do_term = true;
                term_handle = s.link_handle;
                term_reason = s.term_reason != 0 ? s.term_reason : (uint8_t)BLE_ERR_REM_USER_CONN_TERM;
            }
            s.term_reason = 0;
        }
        if (s.unpair_count > 0) {
            unpair_n = s.unpair_count;
            memcpy(unpair_list, s.unpair_q, sizeof(ble_addr_t) * (size_t)unpair_n);
            s.unpair_count = 0;
        }
        if (s.flags & F_RESYNC_ADV) {
            s.flags &= ~F_RESYNC_ADV;
            do_adv = true;
        }
        state_unlock();

        if (do_adv) {
            adv_resync();
        }
        if (do_term) {
            int rc = ble_gap_terminate(term_handle, term_reason);
            if (rc != 0 && rc != BLE_HS_ENOTCONN && rc != BLE_HS_EALREADY) {
                ESP_LOGW(TAG, "终止链路失败 rc=%d", rc);
            }
        }
        for (int i = 0; i < unpair_n; i++) {
            /* 删除 NimBLE 存储中的对端密钥（PEER_SEC/OUR_SEC/CCCD/EAD）；无记录返回错误可忽略 */
            int rc = ble_store_util_delete_peer(&unpair_list[i]);
            if (rc != 0 && rc != BLE_HS_ENOENT) {
                ESP_LOGW(TAG, "删除对端密钥失败 rc=%d", rc);
            }
        }
        worker_handle_enc_event();
        worker_handle_confirm();
        worker_pair_timeout_check();

        /* 处理事件后状态可能变化（加密失败关闭窗口、超时恢复广播等）：再检查一次广播需求 */
        state_lock();
        do_adv = false;
        if (s.flags & F_RESYNC_ADV) {
            s.flags &= ~F_RESYNC_ADV;
            do_adv = true;
        }
        if (s.adv_retry_ms != 0 && now_ms() >= s.adv_retry_ms) {
            s.adv_retry_ms = 0;
            do_adv = true;
        }
        state_unlock();
        if (do_adv) {
            adv_resync();
        }
        send_poll();

        state_lock();
        TickType_t wait = compute_wait_locked();
        state_unlock();
        if (wait == 0) {
            continue; /* 仍有待办：立即进入下一周期 */
        }
        if (xSemaphoreTake(s_wake, wait) == pdTRUE) {
            continue;
        }
        /* 超时：进入下一周期检查配对超时、发送下一份报告、广播重试等 */
    }
}

static void ble_worker_task(void *arg)
{
    (void)arg;
    worker_process_once();
}

/* ============================ 公共 API ============================ */
#define PASSKEY_RANGE 1000000u /* 000000..999999 六位数字 */

/* 拒绝采样生成均匀分布的 6 位 passkey，避免 2^32 取模偏差。 */
static bool draw_passkey(uint32_t *out)
{
    const uint32_t range = PASSKEY_RANGE;
    const uint32_t threshold = (uint32_t)(0x100000000ULL % (uint64_t)range);
    for (int i = 0; i < 64; i++) {
        uint32_t r = 0;
        esp_fill_random(&r, sizeof(r));
        if (r < threshold) {
            continue; /* 落在偏置区间，丢弃重抽 */
        }
        *out = r % range;
        return true;
    }
    return false;
}

esp_err_t ble_hid_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    if (s_mu == NULL) {
        s_mu = xSemaphoreCreateMutex();
    }
    if (s_wake == NULL) {
        s_wake = xSemaphoreCreateBinary();
    }
    if (s_mu == NULL || s_wake == NULL) {
        ESP_LOGE(TAG, "创建互斥量/信号量失败");
        return ESP_ERR_NO_MEM;
    }

    state_lock();
    memset(&s, 0, sizeof(s));
    s.current = -1;
    s.link_handle = BLE_HS_CONN_HANDLE_NONE;
    s.passkey = 0;
    s.pair_result = BLE_PAIR_RESULT_NONE;
    s.send_action = BLE_ACTION_PASSWORD;
    s.send_result = BLE_SEND_RESULT_NONE;
    state_unlock();
    reg_load();

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NimBLE 控制器/协议栈初始化失败：%s", esp_err_to_name(err));
        return err;
    }

    /* GAP 设备名与外观（键盘）；ble_svc_gap_init 由 NimBLE 在 host 启动时完成 */
    (void)ble_svc_gap_device_name_set(BLE_HID_DEVICE_NAME);
    (void)ble_svc_gap_device_appearance_set(ESP_HID_APPEARANCE_KEYBOARD);

    /* 注册 HID over GATT 服务/报告；esp_hidd 会在 NimBLE 同步后通过回调通知 START */
    err = esp_hidd_dev_init(&s_hid_config, ESP_HID_TRANSPORT_BLE, hidd_event_cb, &s_hid_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hidd_dev_init 失败：%s", esp_err_to_name(err));
        return err;
    }

    /* 安全配置：LE Secure Connections + MITM + 静态随机地址的 DisplayOnly I/O（只显示本机生成的 passkey）。
     * sm_sc_only=0：允许 legacy 对端进入配对流程，但完成后由 worker 隔离并要求 UI 确认降级。
     * 密钥分发：双方都要求 ENC + ID（LTK/IRK，用于恢复加密与身份解析）。 */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_oob_data_flag = 0;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_sc_only = 0;
    ble_hs_cfg.sm_keypress = 0;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    /* NimBLE store：默认配置回调 + 存储满时按示例策略回退；NVS 持久化由 CONFIG_BT_NIMBLE_NVS_PERSIST 开启 */
    ble_store_config_init();
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    if (xTaskCreate(ble_worker_task, "ble_hid", BLE_HID_WORKER_STACK, NULL, 5, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "创建 ble_hid 任务失败");
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    err = esp_nimble_enable(ble_host_task);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动 NimBLE host 任务失败：%s", esp_err_to_name(err));
        return err;
    }

    s_inited = true;
    ESP_LOGI(TAG, "BLE HID 初始化完成（设备名 %s，已保存 %d 个绑定目标）", BLE_HID_DEVICE_NAME, s.count);
    return ESP_OK;
}

void ble_hid_on_unlock(void)
{
    if (s_mu == NULL) {
        return;
    }
    state_lock();
    s.unlocked = true;
    if (!s.pairing_active && s.pair_result != BLE_PAIR_RESULT_NONE) {
        s.pair_result = BLE_PAIR_RESULT_NONE; /* 新的解锁会话：清除上次配对结果 */
    }
    s.flags |= F_RESYNC_ADV;
    state_unlock();
    worker_wake();
}

void ble_hid_on_lock(void)
{
    if (s_mu == NULL) {
        return;
    }
    state_lock();
    s.unlocked = false;
    cancel_pair_locked(); /* 清配对码、取消窗口、候选链路待断开并删除临时密钥 */
    if (s.send_result == BLE_SEND_RESULT_RUNNING) {
        send_abort_locked(BLE_SEND_RESULT_CANCELLED, false); /* 链路即将断开：不补发、不回退 */
    }
    if (s.link_up) {
        s.flags |= F_TERM_LINK;
        s.term_reason = (uint8_t)BLE_ERR_REM_USER_CONN_TERM;
    }
    s.flags |= F_RESYNC_ADV;
    state_unlock();
    worker_wake();
}

void ble_hid_pause(bool disconnect)
{
    if (s_mu == NULL) {
        return;
    }
    state_lock();
    s.suspended = true;
    cancel_pair_locked();
    if (s.send_result == BLE_SEND_RESULT_RUNNING) {
        /* 暂停时中止发送；若已发出按下报告则允许 worker 补发一次全 0 释放报告（链路仍在时） */
        send_abort_locked(BLE_SEND_RESULT_CANCELLED, true);
    }
    if (disconnect) {
        if (s.link_up) {
            s.flags |= F_TERM_LINK;
            s.term_reason = (uint8_t)BLE_ERR_REM_USER_CONN_TERM;
        }
    }
    s.flags |= F_RESYNC_ADV;
    state_unlock();
    worker_wake();
}

void ble_hid_resume_from_management(void)
{
    if (s_mu == NULL) {
        return;
    }
    state_lock();
    if (!s.suspended) {
        state_unlock();
        return;
    }
    s.suspended = false;
    s.flags |= F_RESYNC_ADV;
    state_unlock();
    worker_wake();
}

bool ble_hid_pairing_start(void)
{
    if (s_mu == NULL || !s_inited) {
        return false;
    }
    uint32_t passkey = 0;
    if (!draw_passkey(&passkey)) {
        ESP_LOGE(TAG, "生成配对码失败（随机源异常）");
        return false;
    }
    char code[7];
    (void)snprintf(code, sizeof(code), "%06" PRIu32, passkey);

    state_lock();
    bool ok = s.ready && s.unlocked && !s.suspended && !s.pairing_active && !s.downgrade_pending &&
              s.send_result != BLE_SEND_RESULT_RUNNING;
    if (ok) {
        s.passkey = passkey;
        s.passkey_done = false;
        secure_zero(s.pair_code, sizeof(s.pair_code));
        memcpy(s.pair_code, code, sizeof(code));
        s.pair_deadline_ms = now_ms() + PAIR_WINDOW_MS;
        s.pairing_active = true;
        s.pair_result = BLE_PAIR_RESULT_WAITING;
        /* 停止旧 HID 连接与普通广播，改为只用于配对的广播（由 worker 在断开完成后启动） */
        if (s.link_up) {
            s.flags |= F_TERM_LINK;
            s.term_reason = (uint8_t)BLE_ERR_REM_USER_CONN_TERM;
        }
        s.flags |= F_RESYNC_ADV;
    }
    state_unlock();
    secure_zero(code, sizeof(code));
    secure_zero(&passkey, sizeof(passkey));
    if (ok) {
        worker_wake();
    }
    return ok;
}

void ble_hid_pairing_cancel(void)
{
    if (s_mu == NULL) {
        return;
    }
    state_lock();
    if (s.pairing_active || s.downgrade_pending) {
        cancel_pair_locked();
        s.flags |= F_RESYNC_ADV;
        state_unlock();
        worker_wake();
        return;
    }
    state_unlock();
}

esp_err_t ble_hid_pairing_confirm_downgrade(void)
{
    if (s_mu == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    state_lock();
    bool ok = s.ready && s.unlocked && !s.suspended && s.pairing_active && s.downgrade_pending &&
              now_ms() < s.pair_deadline_ms && s.link_up && s.link_role == LINK_ROLE_PAIR && !s.connected;
    if (ok) {
        s.flags |= F_DOWNGRADE_CONFIRM;
    }
    state_unlock();
    if (!ok) {
        return ESP_ERR_INVALID_STATE;
    }
    worker_wake();
    return ESP_OK;
}

esp_err_t ble_hid_send_begin(ble_send_action_t action, const char *username, const char *password)
{
    if (s_mu == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t mods[SEND_MAX_KEYS];
    uint8_t keys[SEND_MAX_KEYS];
    size_t n = 0;
    /* 顺序由 send_sequence 统一构造：账号 → Tab → 密码 → Enter（修复此前 Tab/Enter 被追加在密码之后）。 */
    ble_send_seq_err_t seq_err = ble_send_sequence_build(action, username, password, mods, keys, &n, SEND_MAX_KEYS);
    if (seq_err != BLE_SEND_SEQ_OK) {
        secure_zero(mods, sizeof(mods));
        secure_zero(keys, sizeof(keys));
        return (seq_err == BLE_SEND_SEQ_INVALID_SIZE) ? ESP_ERR_INVALID_SIZE : ESP_ERR_INVALID_ARG;
    }

    state_lock();
    bool ok = s.ready && s.unlocked && !s.suspended && !s.pairing_active && !s.downgrade_pending &&
              s.connected && s.link_up && s.send_result != BLE_SEND_RESULT_RUNNING &&
              s.current >= 0 && s.current < s.count;
    if (ok) {
        send_clear_locked();
        memcpy(s.send_mod, mods, n);
        memcpy(s.send_key, keys, n);
        s.send_key_count = n;
        s.send_key_index = 0;
        s.send_key_down = false;
        s.send_action = action;
        s.send_result = BLE_SEND_RESULT_RUNNING;
        s.send_step = 0;
        s.send_total = (uint32_t)(n * 2); /* 每键：按下报告 + 释放报告 */
        s.send_next_ms = now_ms();
    }
    state_unlock();
    secure_zero(mods, sizeof(mods));
    secure_zero(keys, sizeof(keys));
    if (!ok) {
        return ESP_ERR_INVALID_STATE;
    }
    worker_wake();
    return ESP_OK;
}

void ble_hid_send_cancel(void)
{
    if (s_mu == NULL) {
        return;
    }
    state_lock();
    bool wake = false;
    if (s.send_result == BLE_SEND_RESULT_RUNNING) {
        send_abort_locked(BLE_SEND_RESULT_CANCELLED, true); /* 立即停止后续报告；已按下则补发释放，不重发已发按键 */
        wake = true;
    }
    state_unlock();
    if (wake) {
        worker_wake();
    }
}

size_t ble_hid_list_targets(ble_target_info_t *out, size_t max)
{
    if (out == NULL || max == 0 || s_mu == NULL) {
        return 0;
    }
    state_lock();
    size_t n = 0;
    int cnt = s.count < BLE_TARGETS_MAX ? s.count : BLE_TARGETS_MAX;
    for (int i = 0; i < cnt && n < max; i++) {
        memset(&out[n], 0, sizeof(out[n]));
        memcpy(out[n].addr, s.targets[i].addr, BLE_TARGET_ADDR_LEN);
        out[n].addr_type = s.targets[i].addr_type;
        (void)snprintf(out[n].name, sizeof(out[n].name), "%s", s.targets[i].name);
        out[n].current = (i == s.current);
        out[n].connected = (i == s.current) && s.connected && s.link_up;
        n++;
    }
    state_unlock();
    return n;
}

esp_err_t ble_hid_set_current(const uint8_t addr[BLE_TARGET_ADDR_LEN], uint8_t addr_type)
{
    if (addr == NULL || s_mu == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    state_lock();
    int idx = reg_find_locked(addr, addr_type);
    if (idx < 0) {
        state_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    if (idx == s.current) {
        state_unlock();
        return ESP_OK;
    }
    reg_snapshot_t snap;
    reg_snapshot_locked(&snap);
    s.current = idx;
    esp_err_t err = reg_store_locked();
    if (err != ESP_OK) {
        reg_restore_locked(&snap); /* 持久化失败：保持原当前目标 */
        state_unlock();
        return err;
    }
    /* 切换当前目标：取消配对窗口、中止发送，断开旧目标连接（除非链路已是新目标的已认证连接） */
    cancel_pair_locked();
    if (s.send_result == BLE_SEND_RESULT_RUNNING) {
        send_abort_locked(BLE_SEND_RESULT_CANCELLED, true);
    }
    bool keep_link = s.connected && s.link_up && s.link_role == LINK_ROLE_RECONNECT &&
                     s.link_peer.type == addr_type && addr_eq(s.link_peer.val, addr);
    if (s.link_up && !keep_link) {
        s.flags |= F_TERM_LINK;
        s.term_reason = (uint8_t)BLE_ERR_REM_USER_CONN_TERM;
    }
    s.flags |= F_RESYNC_ADV;
    state_unlock();
    worker_wake();
    return ESP_OK;
}

esp_err_t ble_hid_reconnect(void)
{
    if (s_mu == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    state_lock();
    if (!(s.ready && s.unlocked && !s.suspended && s.current >= 0 && s.current < s.count)) {
        state_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (s.connected && s.link_up) {
        state_unlock();
        return ESP_OK;
    }
    cancel_pair_locked();
    if (s.send_result == BLE_SEND_RESULT_RUNNING) {
        send_abort_locked(BLE_SEND_RESULT_CANCELLED, true);
    }
    if (s.link_up) {
        s.flags |= F_TERM_LINK;
        s.term_reason = (uint8_t)BLE_ERR_REM_USER_CONN_TERM;
    }
    s.flags |= F_RESYNC_ADV;
    state_unlock();
    worker_wake();
    return ESP_OK;
}

esp_err_t ble_hid_forget(const uint8_t addr[BLE_TARGET_ADDR_LEN], uint8_t addr_type)
{
    if (addr == NULL || s_mu == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    state_lock();
    int idx = reg_find_locked(addr, addr_type);
    if (idx < 0) {
        state_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    reg_snapshot_t snap;
    reg_snapshot_locked(&snap);
    for (int i = idx; i < s.count - 1; i++) {
        s.targets[i] = s.targets[i + 1];
    }
    memset(&s.targets[s.count - 1], 0, sizeof(s.targets[0]));
    s.count--;
    if (s.current == idx) {
        s.current = -1;
    } else if (s.current > idx) {
        s.current--;
    }
    esp_err_t err = reg_store_locked();
    if (err != ESP_OK) {
        reg_restore_locked(&snap); /* 持久化失败：保留原绑定与当前目标 */
        state_unlock();
        return err;
    }
    ble_addr_t peer;
    memset(&peer, 0, sizeof(peer));
    memcpy(peer.val, addr, BLE_TARGET_ADDR_LEN);
    peer.type = addr_type;
    queue_unpair_locked(&peer); /* 删除 NimBLE 密钥（worker 在锁外执行） */
    if (s.link_up && s.link_peer.type == addr_type && addr_eq(s.link_peer.val, addr)) {
        if (s.pairing_active || s.downgrade_pending) {
            cancel_pair_locked();
        }
        if (s.send_result == BLE_SEND_RESULT_RUNNING) {
            send_abort_locked(BLE_SEND_RESULT_CANCELLED, true);
        }
        s.flags |= F_TERM_LINK;
        s.term_reason = (uint8_t)BLE_ERR_REM_USER_CONN_TERM;
    }
    s.flags |= F_RESYNC_ADV;
    state_unlock();
    worker_wake();
    return ESP_OK;
}

void ble_hid_get_status(ble_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (s_mu == NULL) {
        out->send_action = BLE_ACTION_PASSWORD;
        return;
    }
    int64_t now = now_ms();
    state_lock();
    out->ready = s.ready;
    out->suspended = (!s.unlocked) || s.suspended;
    out->has_target = (s.current >= 0 && s.current < s.count);
    out->advertising = s.adv_running;
    out->connected = s.connected && s.link_up;
    if (out->has_target) {
        const target_slot_t *t = &s.targets[s.current];
        memcpy(out->target_addr, t->addr, BLE_TARGET_ADDR_LEN);
        out->target_addr_type = t->addr_type;
        (void)snprintf(out->target_name, sizeof(out->target_name), "%s", t->name);
    }
    out->pairing_active = s.pairing_active;
    if (s.pairing_active) {
        memcpy(out->pairing_code, s.pair_code, sizeof(out->pairing_code));
        int64_t rem = s.pair_deadline_ms - now;
        out->pair_remaining_s = rem > 0 ? (uint32_t)((rem + 999) / 1000) : 0;
    } else {
        /* 窗口外不显示配对码 */
        memset(out->pairing_code, 0, sizeof(out->pairing_code));
        out->pair_remaining_s = 0;
    }
    out->pair_result = s.pair_result;
    out->pair_downgrade_pending = s.downgrade_pending && s.pairing_active;
    out->send_action = s.send_action;
    out->send_result = s.send_result;
    out->send_step = s.send_step;
    out->send_total = s.send_total;
    state_unlock();
}
