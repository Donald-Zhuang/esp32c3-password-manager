/* Board profile: ESP32-C3 CORE + Air10X expansion board, 0.96" ST7735S 160x80. */
#pragma once

#define BOARD_NAME "Air10X ST7735S 160x80"
#define BOARD_ID   "st7735s-160x80"
#define BOARD_WIDTH  160
#define BOARD_HEIGHT 80

#define BOARD_LCD_SCLK_GPIO  2
#define BOARD_LCD_MOSI_GPIO  3
#define BOARD_LCD_DC_GPIO    6
#define BOARD_LCD_CS_GPIO    7
#define BOARD_LCD_RST_GPIO  10
#define BOARD_LCD_SPI_MODE   3
#define BOARD_LCD_SPI_HZ     (20 * 1000 * 1000)
#define BOARD_LCD_MADCTL     0x68
#define BOARD_LCD_X_OFFSET   1
#define BOARD_LCD_Y_OFFSET  26
#define BOARD_LCD_BGR        1
#define BOARD_LCD_BIG_ENDIAN 1

#define BOARD_KEY_LEFT_GPIO    5
#define BOARD_KEY_RIGHT_GPIO   9
#define BOARD_KEY_UP_GPIO      8
#define BOARD_KEY_DOWN_GPIO   13
#define BOARD_KEY_CENTER_GPIO  4
