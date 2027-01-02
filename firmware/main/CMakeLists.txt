idf_component_register(
    SRCS
        "main.c"
        "app.c"
        "${PM_BOARD_DIR}/display.c"
        "drivers/keys.c"
        "ui_lvgl/ui_lvgl.c"
        ${PM_UI_FONTS}
        "core/vault.c"
        "ble/ble_hid.c"
        "ble/us_keyboard.c"
        "ble/send_sequence.c"
        "mgmt/serial.c"
        "mgmt/web.c"
        "mgmt/command.c"
    INCLUDE_DIRS
        "."
        "${PM_BOARD_DIR}"
        "drivers"
        "ui_lvgl"
        "core"
        "ble"
        "mgmt"
    REQUIRES
        esp_driver_spi
        esp_driver_gpio
        esp_driver_uart
        esp_lcd
        esp_timer
        esp_wifi
        esp_netif
        esp_event
        nvs_flash
        bt
        esp_hid
        esp_http_server
        mbedtls
        json
        lwip
        esp_rom
        app_update
        lvgl__lvgl
    EMBED_FILES
        "web/index.html"
        "web/app.js"
        "web/style.css"
)

# lv_font_conv emits '#include "lvgl/lvgl.h"'. The ESP-IDF component is
# named lvgl__lvgl, and this macro switches the generated fonts to "lvgl.h".
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)

# Field copies in the UI are deliberately bounded by the destination buffer:
# long names and notes are clipped to the single-line display, never stored
# into the vault from the label. The truncation warnings add no finding here.
set_source_files_properties(ui_lvgl/ui_lvgl.c PROPERTIES COMPILE_OPTIONS "-Wno-format-truncation")
