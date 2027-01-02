/* Board profile: ESP32-C3 CORE + 1.47" ST7789V3 320x172 module (the other
 * board used by the ESP32-C3 Wi-Fi screen project). */
#pragma once

#define BOARD_ID "esp32c3-core-st7789v3-320x172"
#define BOARD_NAME "ESP32-C3 CORE ST7789V3 320x172"

/* Physical panel, after the vendor landscape setup. */
#define BOARD_PANEL_WIDTH   320
#define BOARD_PANEL_HEIGHT  172

/* Shared UI framebuffer: 160x80, upscaled 2x and centered vertically
 * (160 physical rows + 6 blank rows above and below). */
#define BOARD_UI_WIDTH      160
#define BOARD_UI_HEIGHT      80
#define BOARD_UI_X_OFFSET     0
#define BOARD_UI_Y_OFFSET     6
#define BOARD_UI_SCALE        2

/* SPI2 display wiring (4-wire SPI, backlight tied to 3.3V). */
#define BOARD_LCD_SCLK_GPIO   2
#define BOARD_LCD_MOSI_GPIO   3
#define BOARD_LCD_DC_GPIO     6
#define BOARD_LCD_CS_GPIO     7
#define BOARD_LCD_RST_GPIO   10
#define BOARD_LCD_SPI_MODE    3
/* ST7789V3 写入时钟上限高于 40MHz；板载走线较短，按 40MHz 驱动以缩短整屏传输。 */
#define BOARD_LCD_SPI_HZ      (40 * 1000 * 1000)

/* Vendor ST7789V3 setup; the visible window starts 34 controller rows down. */
#define BOARD_LCD_MADCTL      0x70
#define BOARD_LCD_X_OFFSET    0
#define BOARD_LCD_Y_OFFSET   34
/* ST7789V3 按小端 RGB565 接收，不需要字节交换。 */
#define BOARD_LCD_BIG_ENDIAN  0

/* Five-way switch of the Wi-Fi screen board, active low with pull-ups. */
#define BOARD_KEY_LEFT_GPIO    1
#define BOARD_KEY_RIGHT_GPIO   0
#define BOARD_KEY_UP_GPIO     13
#define BOARD_KEY_DOWN_GPIO   19
#define BOARD_KEY_CENTER_GPIO 18
