/* Entry point of the standalone LVGL visual prototype. It draws demo screens
 * only: no vault, PC protocol, BLE HID or Wi-Fi management service is linked.
 * Two board profiles are supported without touching the production firmware. */
#include "board_config.h"
#include "board_display.h"
#include "proto_input.h"
#include "ui.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "lvgl_proto";

static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void app_main(void)
{
    ESP_LOGI(TAG, "LVGL 视觉原型启动，板级: %s", BOARD_NAME);
    lv_init();
    lv_tick_set_cb(tick_cb);
    (void)board_display_create();
    proto_ui_create();
    proto_keys_init(proto_ui_on_key);
    ESP_LOGI(TAG, "界面就绪，中键进入演示；仅展示界面，不连接真实保险库");
    while (1) {
        lv_timer_handler();
        proto_keys_poll();
        /* 系统节拍为 100Hz 时 pdMS_TO_TICKS(5) 为 0，会让主循环空转、饿死 IDLE 并触发看门狗。 */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
