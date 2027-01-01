#pragma once
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
/* 按需安装 UART0 驱动并启动串口管理任务（仅当管理入口为 SERIAL 时才响应命令）。
 * 任务、任务栈、UART 驱动与行缓冲只在会话期间存在，未开启管理时不占用。 */
esp_err_t mgmt_serial_start(void);
/* 停止串口管理任务、释放任务栈/UART 驱动/行缓冲；由 UI 任务在关闭管理或锁定时调用。 */
esp_err_t mgmt_serial_stop(void);
/* 回收先前停止超时、但已自行退出的串口任务；仍运行时返回 ESP_ERR_INVALID_STATE。
 * 由 UI 任务在 app_tick 与下次启动串口管理前调用，避免超时后永久占用栈与驱动。 */
esp_err_t mgmt_serial_reap_stopped(void);
#ifdef __cplusplus
}
#endif
