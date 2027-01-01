#pragma once

/* Board-independent display API. The concrete controller setup and flush
 * mapping live in firmware/boards/<PM_BOARD>/display.c; board geometry and
 * pins come from that folder's board_config.h. */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "board_config.h"

/* Initialize SPI2 + the selected panel and leave it on. Aborts on failure. */
void display_init(void);

/* Submit the logical BOARD_UI_WIDTH x BOARD_UI_HEIGHT RGB565 framebuffer.
 * A board may consume the frame immediately or queue its final transfer
 * asynchronously; callers must call display_wait_flush() before redrawing.
 * The Air10X adapter byte-swaps this buffer in place (big-endian panel); the
 * ST7789V3 adapter only reads it. */
esp_err_t display_flush(uint16_t *framebuffer);

/* Wait for the final transfer started by display_flush(). False on timeout. */
bool display_wait_flush(uint32_t timeout_ms);
