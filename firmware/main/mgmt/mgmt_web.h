#pragma once
#include <stdbool.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
/* 初始化事件循环、SoftAP 网络接口与 Wi-Fi 驱动（尚未启动热点）。 */
esp_err_t mgmt_web_init(void);
/* 启动受控 SoftAP + HTTP 管理服务；token 为 32 位十六进制会话凭据。阻塞直到 AP 启动。 */
esp_err_t mgmt_web_start(const char *ssid, const char *wpa, const char *token);
/* 停止 HTTP 服务并关闭热点；清空会话凭据，等待在途请求结束。 */
void mgmt_web_stop(void);
bool mgmt_web_running(void);
/* 最近一次 mgmt_web_start 失败的阶段名称（短中文，用于屏幕错误码诊断）。 */
const char *mgmt_web_last_error_stage(void);
esp_err_t mgmt_web_last_error(void);
#ifdef __cplusplus
}
#endif
