/* LVGL display boundary shared by the prototype board profiles. */
#pragma once

#include "lvgl.h"

/* Initialise the panel and SPI bus, bind a partial draw buffer to LVGL and
 * start the first refresh. Call lv_init() before calling this. */
lv_display_t *board_display_create(void);
