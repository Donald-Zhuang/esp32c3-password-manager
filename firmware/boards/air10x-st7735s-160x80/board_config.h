/* Board profile: ESP32-C3 CORE + Air10X expansion board, 0.96" ST7735S 160x80. */
#pragma once

#define BOARD_ID "air10x-st7735s-160x80"
#define BOARD_NAME "Air10X ST7735S 160x80"

/* Physical panel, after the driver's landscape orientation. */
#define BOARD_PANEL_WIDTH   160
#define BOARD_PANEL_HEIGHT   80

/* Logical UI framebuffer. The current UI layout is drawn for 160x80. */
#define BOARD_UI_WIDTH      160
#define BOARD_UI_HEIGHT      80
#define BOARD_UI_X_OFFSET     0
#define BOARD_UI_Y_OFFSET     0
#define BOARD_UI_SCALE        1

/* SPI2 display wiring. */
#define BOARD_LCD_SCLK_GPIO   2
#define BOARD_LCD_MOSI_GPIO   3
#define BOARD_LCD_DC_GPIO     6
#define BOARD_LCD_CS_GPIO     7
#define BOARD_LCD_RST_GPIO   10
#define BOARD_LCD_SPI_MODE    3
#define BOARD_LCD_SPI_HZ      (20 * 1000 * 1000)

/* Panel setup. BGR is panel order; MADCTL 0x68 keeps the color fix from 2027-01-01. */
#define BOARD_LCD_MADCTL      0x68
#define BOARD_LCD_BGR         1
/* LVGL 输出小端 RGB565，ST7735S 经 ESP LCD 需要大端字节序。 */
#define BOARD_LCD_BIG_ENDIAN  1
#define BOARD_LCD_X_OFFSET    1
#define BOARD_LCD_Y_OFFSET   26

/* Five-way switch, active low with internal pull-ups. */
#define BOARD_KEY_LEFT_GPIO    5
#define BOARD_KEY_RIGHT_GPIO   9
#define BOARD_KEY_UP_GPIO      8
#define BOARD_KEY_DOWN_GPIO   13
#define BOARD_KEY_CENTER_GPIO  4
