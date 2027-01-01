/* Polling five-way key scanner for the LVGL prototype. Active-low buttons
 * with internal pull-ups; 20 ms debounce, 500 ms repeat delay, 120 ms repeat
 * period and 700 ms long-press threshold, matching the production UI. */
#include "proto_input.h"
#include "board_config.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"

#include <stdbool.h>
#include <stdint.h>

#define KEY_DEBOUNCE_MS 20
#define KEY_LONG_MS     700
#define KEY_REPEAT_DELAY_MS 500
#define KEY_REPEAT_PERIOD_MS 120

typedef struct {
    int gpio;
    bool raw_pressed;
    uint32_t raw_since_ms;
    bool pressed;
    uint32_t pressed_at_ms;
    uint32_t next_repeat_ms;
    bool long_fired;
} key_state_t;

static key_state_t s_keys[PROTO_KEY_COUNT] = {
    { .gpio = BOARD_KEY_LEFT_GPIO },
    { .gpio = BOARD_KEY_RIGHT_GPIO },
    { .gpio = BOARD_KEY_UP_GPIO },
    { .gpio = BOARD_KEY_DOWN_GPIO },
    { .gpio = BOARD_KEY_CENTER_GPIO },
};
static proto_key_cb_t s_cb;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void proto_keys_init(proto_key_cb_t cb)
{
    s_cb = cb;
    uint64_t pin_mask = 0;
    for (int i = 0; i < PROTO_KEY_COUNT; ++i) {
        pin_mask |= (1ULL << s_keys[i].gpio);
    }
    gpio_config_t cfg = {
        .pin_bit_mask = pin_mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    const uint32_t now = now_ms();
    for (int i = 0; i < PROTO_KEY_COUNT; ++i) {
        s_keys[i].raw_pressed = gpio_get_level(s_keys[i].gpio) == 0;
        s_keys[i].raw_since_ms = now;
        s_keys[i].pressed = s_keys[i].raw_pressed;
        s_keys[i].pressed_at_ms = now;
        s_keys[i].next_repeat_ms = now + KEY_REPEAT_DELAY_MS;
        s_keys[i].long_fired = false;
    }
    ESP_LOGI("proto_keys", "五向键: 左=%d 右=%d 上=%d 下=%d 中=%d",
             BOARD_KEY_LEFT_GPIO, BOARD_KEY_RIGHT_GPIO, BOARD_KEY_UP_GPIO,
             BOARD_KEY_DOWN_GPIO, BOARD_KEY_CENTER_GPIO);
}

void proto_keys_poll(void)
{
    const uint32_t now = now_ms();
    for (int i = 0; i < PROTO_KEY_COUNT; ++i) {
        key_state_t *k = &s_keys[i];
        const bool raw = gpio_get_level(k->gpio) == 0;
        if (raw != k->raw_pressed) {
            k->raw_pressed = raw;
            k->raw_since_ms = now;
        }
        if (now - k->raw_since_ms < KEY_DEBOUNCE_MS) {
            continue;
        }
        if (raw && !k->pressed) {
            k->pressed = true;
            k->pressed_at_ms = now;
            k->next_repeat_ms = now + KEY_REPEAT_DELAY_MS;
            k->long_fired = false;
            if (s_cb != NULL) {
                s_cb((proto_key_t)i, PROTO_KEY_PRESS);
            }
        } else if (!raw && k->pressed) {
            k->pressed = false;
        } else if (raw && k->pressed && !k->long_fired) {
            if (now - k->pressed_at_ms >= KEY_LONG_MS) {
                k->long_fired = true;
                if (s_cb != NULL) {
                    s_cb((proto_key_t)i, PROTO_KEY_LONG);
                }
            } else if (now >= k->next_repeat_ms && i != PROTO_KEY_CENTER) {
                k->next_repeat_ms = now + KEY_REPEAT_PERIOD_MS;
                if (s_cb != NULL) {
                    s_cb((proto_key_t)i, PROTO_KEY_REPEAT);
                }
            }
        }
    }
}
