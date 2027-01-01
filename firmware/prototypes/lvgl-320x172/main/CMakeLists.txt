set(UI_SRC "ui_320.c")
if(PM_BOARD MATCHES "160x80")
    set(UI_SRC "ui_160.c")
endif()

idf_component_register(
    SRCS
        "main.c"
        "keys.c"
        ${UI_SRC}
        "${PM_BOARD_DIR}/display.c"
        "fonts/proto_320_22b.c"
        "fonts/proto_320_16b.c"
        "fonts/proto_320_13r.c"
        "fonts/proto_320_11r.c"
        "fonts/proto_160_13b.c"
        "fonts/proto_160_10r.c"
        "fonts/proto_160_9r.c"
    INCLUDE_DIRS
        "."
        "${PM_BOARD_DIR}"
    REQUIRES
        esp_timer
        esp_lcd
        driver
        lvgl__lvgl
)

# lv_font_conv 默认生成 "lvgl/lvgl.h" 的相对包含；ESP-IDF 组件名是
# lvgl__lvgl，因此用 LVGL 生成的宏切换到 "lvgl.h"。
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
