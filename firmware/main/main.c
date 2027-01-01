#include "app.h"
#include "drivers/keys.h"
#include "drivers/st7735.h"
#include "ui/ui.h"

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "pm_main";

void app_main(void)
{
    esp_err_t err = app_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "应用初始化失败: %s，2 秒后重启", esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }
    /* 硬件按用户确认的 Air10X 扩展板配置：ST7735S 160x80 + 五向键 map0
     * （与官方 Air10X 示例的方向/偏移一致）。屏幕和按键只在此初始化一次。
     * BLE/串口/Wi-Fi 任务由 app_init 启动。 */
    st7735_init();
    keys_init();
    ui_start();
    /* ui_start 不应返回；若返回则重启以避免停留在无 UI 状态。 */
    ESP_LOGE(TAG, "UI 任务意外退出");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}
