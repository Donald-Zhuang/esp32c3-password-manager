#pragma once
/* 管理命令分发：串口与网页共用同一套 JSON 行协议（规格第 5 节）。
 * 本模块不提供解锁、创建库、修改主密码、清除库或开关管理的命令。 */
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MGMT_CHANNEL_SERIAL = 0,
    MGMT_CHANNEL_WEB,
} mgmt_channel_t;

/* 处理一条完整 JSON 请求（line 不以 NUL 结尾也可），返回 malloc 的响应 JSON 字符串。
 * *post_lock 置 true 表示响应发出后必须立即请求设备锁定（成功恢复提交）。
 * 调用者用 mgmt_command_free() 释放响应。 */
char *mgmt_command_handle(mgmt_channel_t channel, const char *line, size_t len, bool *post_lock);
void mgmt_command_free(char *response);

#ifdef __cplusplus
}
#endif
