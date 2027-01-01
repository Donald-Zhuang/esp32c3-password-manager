#include "mgmt_serial.h"

#include "mgmt_command.h"
#include "app.h"

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "pm_serial";

#define SERIAL_UART UART_NUM_0
#define SERIAL_BAUD 115200
/* 请求行长上限。合法的 save 记录 JSON 最坏约 4KB，restore_chunk 约 1.2KB；
 * 响应走 cJSON 动态缓冲，不占用本缓冲。6144B 留有余量；仅在串口管理开启时
 * 从堆分配，关闭/锁定时释放，避免常驻占用约 6KB 静态 DRAM。 */
#define SERIAL_LINE_MAX 6144
#define SERIAL_TASK_STACK 12288
#define SERIAL_TASK_PRIO 4
#define SERIAL_STOP_WAIT_MS 2000

/* 方案 A：任务、栈、UART 驱动与行缓冲只在串口管理会话期间存在。 */
static char *s_line;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_exit_sem;
static volatile bool s_stop_requested;

static void serial_write_all(const char *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        int w = uart_write_bytes(SERIAL_UART, data + off, len - off);
        if (w <= 0) {
            break;
        }
        off += (size_t)w;
    }
}

static void handle_line(size_t len)
{
    while (len > 0 && (s_line[len - 1] == '\r' || s_line[len - 1] == '\n')) {
        len--;
    }
    if (len == 0) {
        return;
    }
    bool post_lock = false;
    char *resp = mgmt_command_handle(MGMT_CHANNEL_SERIAL, s_line, len, &post_lock);
    if (resp == NULL) {
        static const char fallback[] = "{\"id\":null,\"ok\":false,\"error\":\"internal\",\"message\":\"内存不足\"}\n";
        serial_write_all(fallback, sizeof(fallback) - 1);
        return;
    }
    size_t rlen = strlen(resp);
    /* 本任务独占管理响应；先完整写入响应再补换行，不修改 cJSON 分配的缓冲区。 */
    serial_write_all(resp, rlen);
    serial_write_all("\n", 1);
    mgmt_command_free(resp);
    if (post_lock) {
        /* 响应已经写入 UART 队列；请求 UI 任务随后锁定并关闭管理入口。 */
        app_request_lock();
    }
}

static void serial_task(void *arg)
{
    (void)arg;
    uint8_t chunk[256];
    size_t line_len = 0;
    bool discarding = false;
    while (!s_stop_requested) {
        int n = uart_read_bytes(SERIAL_UART, chunk, sizeof(chunk), pdMS_TO_TICKS(50));
        if (n <= 0) {
            continue;
        }
        bool active = app_mgmt_active(APP_MGMT_SERIAL);
        for (int i = 0; i < n; ++i) {
            char c = (char)chunk[i];
            if (c == '\n') {
                if (!discarding && active && line_len > 0) {
                    s_line[line_len] = 0;
                    handle_line(line_len);
                }
                discarding = false;
                line_len = 0;
            } else if (!active || discarding) {
                /* 未开启串口管理时丢弃输入；会话开启后也不会把旧半行拼进新请求。 */
                discarding = true;
                line_len = 0;
            } else if (c != '\r') {
                if (line_len >= SERIAL_LINE_MAX) {
                    discarding = true;
                    line_len = 0;
                } else {
                    s_line[line_len++] = c;
                }
            }
        }
    }
    /* 停止流程由 UI 任务发起：本任务交还退出信号后挂起，由 mgmt_serial_stop()
     * 调用 vTaskDelete() 同步释放任务栈，避免空闲任务尚未回收就开启热点。 */
    if (s_exit_sem != NULL) {
        xSemaphoreGive(s_exit_sem);
    }
    vTaskSuspend(NULL);
}

static void serial_release_buffers(void)
{
    if (s_exit_sem != NULL) {
        vSemaphoreDelete(s_exit_sem);
        s_exit_sem = NULL;
    }
    free(s_line);
    s_line = NULL;
    s_task = NULL;
    s_stop_requested = false;
}

esp_err_t mgmt_serial_reap_stopped(void)
{
    if (s_task == NULL || !s_stop_requested || s_exit_sem == NULL) {
        return ESP_OK;
    }
    /* 停止超时后任务可能已交还退出信号并挂起；非阻塞回收，避免 UI 任务等待。 */
    if (xSemaphoreTake(s_exit_sem, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    TaskHandle_t task = s_task;
    s_task = NULL;
    vTaskDelete(task);
    esp_err_t err = uart_driver_delete(SERIAL_UART);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "回收串口任务时卸载 UART0 驱动失败: %s", esp_err_to_name(err));
    }
    serial_release_buffers();
    ESP_LOGI(TAG, "已回收先前停止的串口管理任务与 UART 驱动");
    return err;
}

esp_err_t mgmt_serial_start(void)
{
    if (s_task != NULL) {
        esp_err_t rerr = mgmt_serial_reap_stopped();
        if (rerr != ESP_OK) {
            return rerr;
        }
        if (s_task != NULL) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    s_line = (char *)calloc(1, SERIAL_LINE_MAX + 1);
    if (s_line == NULL) {
        ESP_LOGE(TAG, "分配串口行缓冲失败");
        return ESP_ERR_NO_MEM;
    }
    s_exit_sem = xSemaphoreCreateBinary();
    if (s_exit_sem == NULL) {
        ESP_LOGE(TAG, "创建串口退出信号量失败");
        serial_release_buffers();
        return ESP_ERR_NO_MEM;
    }
    s_stop_requested = false;
    /* RX/TX 环形缓冲各 2048B：任务持续把 RX 搬入行缓冲，TX 由 uart_write_bytes 分块阻塞写入。 */
    esp_err_t err = uart_driver_install(SERIAL_UART, 2048, 2048, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "安装 UART0 驱动失败: %s", esp_err_to_name(err));
        serial_release_buffers();
        return err;
    }
    TaskHandle_t task = NULL;
    BaseType_t ok = xTaskCreate(serial_task, "pm_serial", SERIAL_TASK_STACK, NULL, SERIAL_TASK_PRIO, &task);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "创建串口管理任务失败");
        uart_driver_delete(SERIAL_UART);
        serial_release_buffers();
        return ESP_ERR_NO_MEM;
    }
    s_task = task;
    ESP_LOGI(TAG, "串口管理已启动：UART0 %d bps（关闭或锁定时释放任务与驱动）", SERIAL_BAUD);
    return ESP_OK;
}

esp_err_t mgmt_serial_stop(void)
{
    if (s_task == NULL) {
        /* 启动失败路径不应留下缓冲；这里兜底释放，保证可重试。 */
        serial_release_buffers();
        return ESP_OK;
    }
    if (s_exit_sem == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_stop_requested = true;
    if (xSemaphoreTake(s_exit_sem, pdMS_TO_TICKS(SERIAL_STOP_WAIT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "停止串口管理任务超时：等待 %d ms 未退出", SERIAL_STOP_WAIT_MS);
        return ESP_ERR_TIMEOUT;
    }
    TaskHandle_t task = s_task;
    s_task = NULL;
    vTaskDelete(task);
    esp_err_t err = uart_driver_delete(SERIAL_UART);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "卸载 UART0 驱动失败: %s", esp_err_to_name(err));
    }
    serial_release_buffers();
    ESP_LOGI(TAG, "串口管理已关闭：任务与 UART 驱动已释放");
    return err;
}
