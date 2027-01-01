#pragma once
/* 应用会话、管理入口、自动锁定与设置的协调层。UI 任务每轮调用 app_tick()；
 * app_lock() 只能在 UI 任务调用；其他任务需要锁定时调用 app_request_lock()。 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "core/vault.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_FW_VERSION "0.1.0-m3"

typedef enum {
    APP_MGMT_NONE = 0,
    APP_MGMT_SERIAL,
    APP_MGMT_WEB,
} app_mgmt_t;

typedef struct {
    bool vault_exists;
    bool vault_fault;
    bool unlocked;
    app_mgmt_t mgmt_mode;
    uint32_t lock_timeout_s;
    uint32_t idle_remaining_s;
    size_t record_count;
    size_t capacity_used;
    size_t capacity_total;
    uint32_t unlock_wait_s; /* 解锁/改密失败后的剩余等待秒数 */
    char fw_version[24];
    char device_id[9];      /* 4 位十六进制短后缀 */
    char ap_ssid[33];
    char ap_wpa[33];
    char ap_ip[16];
} app_info_t;

/* main 调用一次：NVS、保险库挂载、设置加载、BLE 与两级管理服务初始化。 */
esp_err_t app_init(void);
void app_get_info(app_info_t *out);
bool app_is_unlocked(void);
app_mgmt_t app_mgmt_mode(void);

/* 首次设置主密码；成功后仍锁定，需再解锁一次。 */
vault_err_t app_create_vault(const char *password);
/* 解锁一次；遵守失败等待；成功恢复 BLE、重置空闲计时。 */
vault_err_t app_unlock(const char *password);
uint32_t app_unlock_wait_remaining_s(void);
/* 验证当前主密码但不修改任何数据；失败同样计入解锁等待节流。 */
vault_err_t app_verify_password(const char *password);
/* UI 设置“修改主密码”：验证当前密码，错误时同样递增等待并返回 AUTH。 */
vault_err_t app_change_password(const char *current, const char *new_password);
/* 板端任意有效按键/导航活动：已解锁时重置空闲计时（发送期间由自动锁定逻辑自行暂停）。 */
void app_notify_activity(void);
/* 错误页“重试”：重新挂载并校验保险库结构；app_get_info 随即可读到最新状态。 */
vault_err_t app_retry_init(void);
/* 板端清除保险库：调用 vault_destroy；成功后同时清除全部蓝牙绑定与设置并回到无库状态。
 * 只能由板端 UI 在两级确认后调用；若当前已开启管理入口会先关闭。 */
vault_err_t app_destroy_vault(void);
/* 打开管理入口（已解锁且当前无管理入口）。网页模式会生成随机会话凭据并暂停 BLE。 */
esp_err_t app_mgmt_start(app_mgmt_t mode);
/* 关闭管理入口（由板端 UI 确认后调用），恢复 BLE。 */
esp_err_t app_mgmt_stop(void);
/* 最近一次 app_mgmt_start/app_mgmt_stop 失败的阶段名称（短中文，用于屏幕诊断）。 */
const char *app_mgmt_last_error_stage(void);

/* UI 任务每轮调用：处理锁请求、发送期间暂停的空闲计时、超时自动锁定。 */
void app_tick(void);
/* 显式立即锁定（仅 UI 任务）；清空密钥、关闭管理入口与热点、断开/取消 BLE。 */
void app_lock(void);
/* 其他任务请求 UI 任务尽快执行 app_lock()（例如备份恢复提交后）。 */
void app_request_lock(void);

bool app_mgmt_active(app_mgmt_t mode);
/* 管理请求的实际活动：仅已解锁且管理入口匹配时重置空闲计时。 */
bool app_touch(void);

uint32_t app_lock_timeout_s(void);
esp_err_t app_set_lock_timeout_s(uint32_t seconds); /* 仅允许 30/60/120/300/600 */
/* 首版只支持 English (US)；返回稳定的内部标识 "US"，UI 显示名由 UI 负责。 */
const char *app_keyboard_layout_id(void);
/* 固件内嵌静态网页资源的访问（mgmt_web 使用）；返回只读数据。 */
const uint8_t *app_web_asset(const char *path, size_t *len, const char **mime);

#ifdef __cplusplus
}
#endif
