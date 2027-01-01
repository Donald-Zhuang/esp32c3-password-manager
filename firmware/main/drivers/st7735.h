#pragma once

/* Air10X expansion board 0.96" ST7735S 160x80 display (landscape) on the
 * ESP32-C3 CORE board. Wiring follows the verified Air10X setup:
 * SCLK=GPIO2, MOSI=GPIO3, DC=GPIO6, CS=GPIO7, RST=GPIO10, BLK=3.3V.
 * This replaces the 1.47" ST7789V3 320x172 configuration of the old project. */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define ST7735_WIDTH  160
#define ST7735_HEIGHT 80

/* Initialize SPI2 + panel and leave the display on. Aborts on init failure. */
void st7735_init(void);

/* Queue the full RGB565 frame for async DMA. The driver byte-swaps the
 * non-const framebuffer IN PLACE into ST7735S wire order (big-endian), so the
 * caller must redraw the whole frame and must call st7735_wait_flush() before
 * touching the buffer again. The UI redraws every pixel via its background
 * fill, so in-place swapping needs no extra 25.6 KB transmit buffer. */
esp_err_t st7735_flush(uint16_t *framebuffer);

/* Wait for the DMA completion callback. Returns false on timeout. */
bool st7735_wait_flush(uint32_t timeout_ms);
