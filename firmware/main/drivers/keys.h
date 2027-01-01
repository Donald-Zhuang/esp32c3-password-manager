#pragma once

#include <stdbool.h>
#include "freertos/FreeRTOS.h"

/* Five-way navigation keys on the expansion board (active low, internal pull-up). */
typedef enum {
    KEY_LEFT = 0,
    KEY_RIGHT,
    KEY_UP,
    KEY_DOWN,
    KEY_CENTER,
} key_id_t;

typedef enum {
    KEY_EV_SHORT = 0, /* normal click / immediate press for direction keys */
    KEY_EV_LONG,      /* CENTER held for >= 700 ms */
    KEY_EV_REPEAT,    /* direction key held: repeat while navigating */
} key_event_type_t;

typedef struct {
    key_id_t key;
    key_event_type_t type;
} key_event_t;

/* Configure the five GPIOs and start the scanner task. Call after nvs init. */
void keys_init(void);

/* Non-blocking: pop one debounced event from the key queue. */
bool keys_poll(key_event_t *out);

/* Diagnostics: enqueue a synthetic key event (used by the @@KEY serial test hook). */
void keys_inject(key_id_t key, key_event_type_t type);
