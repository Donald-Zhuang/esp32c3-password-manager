#pragma once
#include "lvgl.h"

/* Board display adapter for the production LVGL UI. Call after lv_init(). */
lv_display_t *board_display_create(void);
