#include "app.h"
#include "drivers/keys.h"
#include "ui_lvgl/board_display.h"
#include "ui_lvgl/ui_lvgl.h"
#include "lvgl.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "pm_main";

static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void app_main(void)
{
    esp_err_t err = app_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "应用初始化失败: %s，2 秒后重启", esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }
    lv_init();
    lv_tick_set_cb(tick_cb);
    (void)board_display_create();
    keys_init();
    ui_lvgl_start();
    ESP_LOGE(TAG, "UI 任务意外退出");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}
