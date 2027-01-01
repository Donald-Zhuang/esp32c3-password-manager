#include "board_display.h"
#include "board_config.h"

#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "src/draw/sw/lv_draw_sw.h"

#include <stdlib.h>

#define DRAW_BUF_LINES 16

static const char *TAG = "proto_display";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_flush_sem;
static uint16_t s_draw_buf[BOARD_WIDTH * DRAW_BUF_LINES];

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t io,
                                          esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx)
{
    (void)io;
    (void)edata;
    (void)user_ctx;
    BaseType_t woken = pdFALSE;
    if (s_flush_sem != NULL) {
        xSemaphoreGiveFromISR(s_flush_sem, &woken);
    }
    return woken == pdTRUE;
}

static void lcd_cmd(uint8_t cmd, const uint8_t *data, size_t len)
{
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(s_io, cmd, data, len));
}

/* LVGL 9 renders RGB565 in native little-endian order. Panels that expect
 * big-endian pixels are swapped in place before the SPI transfer. The flush
 * is synchronous for this prototype: the render task waits for the SPI
 * completion semaphore, then releases the buffer back to LVGL. */
static void lv_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
#if BOARD_LCD_BIG_ENDIAN
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);
    lv_draw_sw_rgb565_swap(px_map, (uint32_t)w * (uint32_t)h);
#endif
    xSemaphoreTake(s_flush_sem, 0);
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1,
                                               area->x2 + 1, area->y2 + 1, px_map);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "draw_bitmap 失败: %s", esp_err_to_name(err));
        lv_display_flush_ready(disp);
        return;
    }
    if (xSemaphoreTake(s_flush_sem, pdMS_TO_TICKS(200)) != pdTRUE) {
        ESP_LOGW(TAG, "等待显示传输超时");
    }
    lv_display_flush_ready(disp);
}
lv_display_t *board_display_create(void)
{
    s_flush_sem = xSemaphoreCreateBinary();
    if (s_flush_sem == NULL) {
        ESP_LOGE(TAG, "无法创建显示刷新信号量");
        abort();
    }

    spi_bus_config_t bus_config = {
        .sclk_io_num = BOARD_LCD_SCLK_GPIO,
        .mosi_io_num = BOARD_LCD_MOSI_GPIO,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = sizeof(s_draw_buf),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = BOARD_LCD_CS_GPIO,
        .dc_gpio_num = BOARD_LCD_DC_GPIO,
        .spi_mode = BOARD_LCD_SPI_MODE,
        .pclk_hz = BOARD_LCD_SPI_HZ,
        .trans_queue_depth = 10,
        .on_color_trans_done = on_color_trans_done,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST,
                                             &io_config, &s_io));

    esp_lcd_panel_dev_config_t panel_config = {0};
    panel_config.reset_gpio_num = BOARD_LCD_RST_GPIO;
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_config.data_endian = LCD_RGB_DATA_ENDIAN_LITTLE;
    panel_config.bits_per_pixel = 16;
    panel_config.flags.reset_active_high = 0;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_io, &panel_config, &s_panel));

    /* Same vendor timing and gamma/power sequence as the Air10X and
     * multi-board ST7789V3 drivers, verified with the 1.47" 172x320 glass. */
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    vTaskDelay(pdMS_TO_TICKS(150));
    lcd_cmd(0x11, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(130));
    lcd_cmd(0x36, (const uint8_t[]){ BOARD_LCD_MADCTL }, 1);
    lcd_cmd(0x3A, (const uint8_t[]){ 0x05 }, 1);
    lcd_cmd(0xB0, (const uint8_t[]){ 0x00, 0xF8 }, 2);
    static const uint8_t b2[] = { 0x0C, 0x0C, 0x00, 0x33, 0x33 };
    static const uint8_t d0[] = { 0xA4, 0xA1 };
    static const uint8_t e0[] = {
        0xF0, 0x00, 0x04, 0x04, 0x04, 0x05, 0x29, 0x33,
        0x3E, 0x38, 0x12, 0x12, 0x28, 0x30,
    };
    static const uint8_t e1[] = {
        0xF0, 0x07, 0x0A, 0x0D, 0x0B, 0x07, 0x28, 0x33,
        0x3E, 0x36, 0x14, 0x14, 0x29, 0x32,
    };
    lcd_cmd(0xB2, b2, sizeof(b2));
    lcd_cmd(0xB7, (const uint8_t[]){ 0x35 }, 1);
    lcd_cmd(0xBB, (const uint8_t[]){ 0x35 }, 1);
    lcd_cmd(0xC0, (const uint8_t[]){ 0x2C }, 1);
    lcd_cmd(0xC2, (const uint8_t[]){ 0x01 }, 1);
    lcd_cmd(0xC3, (const uint8_t[]){ 0x13 }, 1);
    lcd_cmd(0xC4, (const uint8_t[]){ 0x20 }, 1);
    lcd_cmd(0xC6, (const uint8_t[]){ 0x0F }, 1);
    lcd_cmd(0xD0, d0, sizeof(d0));
    lcd_cmd(0xD6, (const uint8_t[]){ 0xA1 }, 1);
    lcd_cmd(0xE0, e0, sizeof(e0));
    lcd_cmd(0xE1, e1, sizeof(e1));
    lcd_cmd(0x21, NULL, 0);
    lcd_cmd(0x11, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(130));
    lcd_cmd(0x29, NULL, 0);
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, BOARD_LCD_X_OFFSET, BOARD_LCD_Y_OFFSET));

    lv_display_t *disp = lv_display_create(BOARD_WIDTH, BOARD_HEIGHT);
    if (disp == NULL) {
        ESP_LOGE(TAG, "LVGL 显示创建失败");
        abort();
    }
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_draw_buf, NULL, sizeof(s_draw_buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, lv_flush_cb);
    ESP_LOGI(TAG, "%s: LVGL %dx%d 原生分辨率, 局部刷新 %d 行, MADCTL=0x%02X, gap=%d,%d",
             BOARD_NAME, BOARD_WIDTH, BOARD_HEIGHT, DRAW_BUF_LINES,
             BOARD_LCD_MADCTL, BOARD_LCD_X_OFFSET, BOARD_LCD_Y_OFFSET);
    return disp;
}
