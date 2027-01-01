#include "keys.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdlib.h>

static const char *TAG = "keys";

#define KEY_QUEUE_LEN 32
#define KEY_DEBOUNCE_MS 20
#define KEY_REPEAT_DELAY_MS 500
#define KEY_REPEAT_PERIOD_MS 120
#define KEY_LONG_MS 700

/* LEFT RIGHT UP DOWN CENTER; every button switches its GPIO to GND.
 * 实物证据：COM5 上旧固件启动日志打印 LEFT=5 RIGHT=9 UP=8 DOWN=13 CENTER=4
 * （2672 屏幕扩展板的五向开关走线）。旧 README 中的 {1,0,13,19,18} 是另一套接线；
 * 如更换硬件，可用编译宏 PM_KEYS_MAP_LEGACY=1 切回旧映射做实验。 */
#if defined(PM_KEYS_MAP_LEGACY) && PM_KEYS_MAP_LEGACY
static const int s_pins[] = {1, 0, 13, 19, 18};
#else
static const int s_pins[] = {5, 9, 8, 13, 4};
#endif
static QueueHandle_t s_queue;

static void emit_event(key_id_t key, key_event_type_t type)
{
    key_event_t ev = {.key = key, .type = type};
    if (s_queue != NULL) {
        (void)xQueueSend(s_queue, &ev, 0);
    }
}

static void keys_task(void *arg)
{
    (void)arg;
    bool raw[5] = {0};
    bool stable[5] = {0};
    TickType_t changed[5] = {0};
    TickType_t press_at[5] = {0};
    TickType_t last_repeat[5] = {0};
    bool long_sent[5] = {0};

    for (;;) {
        TickType_t now = xTaskGetTickCount();
        for (int i = 0; i < 5; ++i) {
            bool level = gpio_get_level((gpio_num_t)s_pins[i]) == 0;
            if (level != raw[i]) {
                raw[i] = level;
                changed[i] = now;
            }
            if (raw[i] != stable[i] && (now - changed[i]) >= pdMS_TO_TICKS(KEY_DEBOUNCE_MS)) {
                stable[i] = raw[i];
                if (stable[i]) {
                    press_at[i] = now;
                    last_repeat[i] = now;
                    long_sent[i] = false;
                    if (i != KEY_CENTER) {
                        emit_event((key_id_t)i, KEY_EV_SHORT);
                    }
                } else if (i == KEY_CENTER && !long_sent[i]) {
                    emit_event(KEY_CENTER, KEY_EV_SHORT);
                }
            }

            if (stable[i]) {
                TickType_t held = now - press_at[i];
                if (i == KEY_CENTER) {
                    if (!long_sent[i] && held >= pdMS_TO_TICKS(KEY_LONG_MS)) {
                        long_sent[i] = true;
                        emit_event(KEY_CENTER, KEY_EV_LONG);
                    }
                } else if (held >= pdMS_TO_TICKS(KEY_REPEAT_DELAY_MS) &&
                           (now - last_repeat[i]) >= pdMS_TO_TICKS(KEY_REPEAT_PERIOD_MS)) {
                    last_repeat[i] = now;
                    emit_event((key_id_t)i, KEY_EV_REPEAT);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void keys_init(void)
{
    if (s_queue == NULL) {
        s_queue = xQueueCreate(KEY_QUEUE_LEN, sizeof(key_event_t));
        if (s_queue == NULL) {
            ESP_LOGE(TAG, "无法创建按键事件队列");
            abort();
        }
    }

    uint64_t mask = 0;
    for (int i = 0; i < 5; ++i) {
        mask |= (1ULL << s_pins[i]);
    }
    gpio_config_t cfg = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    ESP_LOGI(TAG, "5 向键已初始化（上拉，低电平有效）：LEFT=%d RIGHT=%d UP=%d DOWN=%d CENTER=%d",
             s_pins[KEY_LEFT], s_pins[KEY_RIGHT], s_pins[KEY_UP], s_pins[KEY_DOWN], s_pins[KEY_CENTER]);

    BaseType_t ok = xTaskCreate(keys_task, "keys", 3072, NULL, 5, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "创建按键扫描任务失败");
        abort();
    }
}

bool keys_poll(key_event_t *out)
{
    if (out == NULL || s_queue == NULL) {
        return false;
    }
    return xQueueReceive(s_queue, out, 0) == pdTRUE;
}

void keys_inject(key_id_t key, key_event_type_t type)
{
    emit_event(key, type);
}
