/* Five-way key events consumed by the LVGL prototype screens. */
#pragma once

typedef enum {
    PROTO_KEY_LEFT = 0,
    PROTO_KEY_RIGHT,
    PROTO_KEY_UP,
    PROTO_KEY_DOWN,
    PROTO_KEY_CENTER,
    PROTO_KEY_COUNT
} proto_key_t;

typedef enum {
    PROTO_KEY_PRESS = 0, /* debounced press */
    PROTO_KEY_REPEAT,    /* held direction key */
    PROTO_KEY_LONG       /* held past 700 ms */
} proto_key_event_t;

typedef void (*proto_key_cb_t)(proto_key_t key, proto_key_event_t event);

void proto_keys_init(proto_key_cb_t cb);
void proto_keys_poll(void);
