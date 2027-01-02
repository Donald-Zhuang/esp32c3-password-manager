/* LVGL display adapter shared by both board profiles. The panel timing,
 * wiring and orientation come from the selected board_config.h; this file
 * only schedules the SPI transfers and swaps pixel bytes when the panel
 * expects big-endian RGB565. */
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

static const char *TAG = "pm_display";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_flush_sem;
/* 双缓冲：一块由 DMA 发送时，LVGL 可在另一块上准备下一批行。 */
static uint16_t s_draw_buf[2][BOARD_PANEL_WIDTH * DRAW_BUF_LINES] __attribute__((aligned(16)));

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t io,
                                          esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx)
{
    (void)io; (void)edata; (void)user_ctx;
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

static void lv_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
#if BOARD_LCD_BIG_ENDIAN
    const uint32_t pixels = (uint32_t)(area->x2 - area->x1 + 1) * (uint32_t)(area->y2 - area->y1 + 1);
    lv_draw_sw_rgb565_swap(px_map, pixels);
#endif
    /* 正常情况下信号量已由等待回调取走；清一次防止异常路径留下旧信号。 */
    (void)xSemaphoreTake(s_flush_sem, 0);
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1,
                                               area->x2 + 1, area->y2 + 1, px_map);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "draw_bitmap 失败: %s", esp_err_to_name(err));
        lv_display_flush_ready(disp);
    }
    /* 不在这里等 DMA：传输完成后由等待回调通知 LVGL。 */
}

/* LVGL 在开始发送下一块前等待上一块完成；这里让出 CPU 而不是忙等。 */
static void lv_flush_wait_cb(lv_display_t *disp)
{
    if (xSemaphoreTake(s_flush_sem, pdMS_TO_TICKS(200)) != pdTRUE) {
        ESP_LOGW(TAG, "等待显示传输超时");
    }
    /* 在任务上下文调用，避免中断里执行位于 Flash 的 LVGL 代码。 */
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
        .max_transfer_sz = sizeof(s_draw_buf[0]),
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
#if BOARD_LCD_BIG_ENDIAN
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
    panel_config.data_endian = LCD_RGB_DATA_ENDIAN_BIG;
#else
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_config.data_endian = LCD_RGB_DATA_ENDIAN_LITTLE;
#endif
    panel_config.bits_per_pixel = 16;
    panel_config.flags.reset_active_high = 0;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_io, &panel_config, &s_panel));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    vTaskDelay(pdMS_TO_TICKS(150));
#if BOARD_LCD_BIG_ENDIAN
    /* Air10X ST7735S 160x80: same sequence as the verified single-board driver. */
    lcd_cmd(0x01, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(150));
    lcd_cmd(0x11, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(255));
    lcd_cmd(0x36, (const uint8_t[]){ BOARD_LCD_MADCTL }, 1);
    lcd_cmd(0xB1, (const uint8_t[]){ 0x01, 0x2C, 0x2D }, 3);
    lcd_cmd(0xB2, (const uint8_t[]){ 0x01, 0x2C, 0x2D }, 3);
    lcd_cmd(0xB3, (const uint8_t[]){ 0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D }, 6);
    lcd_cmd(0xB4, (const uint8_t[]){ 0x07 }, 1);
    lcd_cmd(0xC0, (const uint8_t[]){ 0xA2, 0x02, 0x84 }, 3);
    lcd_cmd(0xC1, (const uint8_t[]){ 0xC5 }, 1);
    lcd_cmd(0xC2, (const uint8_t[]){ 0x0A, 0x00 }, 2);
    lcd_cmd(0xC3, (const uint8_t[]){ 0x8A, 0x2A }, 2);
    lcd_cmd(0xC4, (const uint8_t[]){ 0x8A, 0xEE }, 2);
    lcd_cmd(0xC5, (const uint8_t[]){ 0x0E }, 1);
    lcd_cmd(0x21, NULL, 0);
    lcd_cmd(0x3A, (const uint8_t[]){ 0x05 }, 1);
    lcd_cmd(0xE0, (const uint8_t[]){ 0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D,
                                    0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10 }, 16);
    lcd_cmd(0xE1, (const uint8_t[]){ 0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D,
                                    0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10 }, 16);
    lcd_cmd(0x13, NULL, 0);
    lcd_cmd(0x29, NULL, 0);
#else
    /* ST7789V3 320x172 vendor timing/gamma sequence. */
    lcd_cmd(0x11, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(130));
    lcd_cmd(0x36, (const uint8_t[]){ BOARD_LCD_MADCTL }, 1);
    lcd_cmd(0x3A, (const uint8_t[]){ 0x05 }, 1);
    lcd_cmd(0xB0, (const uint8_t[]){ 0x00, 0xF8 }, 2);
    lcd_cmd(0xB2, (const uint8_t[]){ 0x0C, 0x0C, 0x00, 0x33, 0x33 }, 5);
    lcd_cmd(0xB7, (const uint8_t[]){ 0x35 }, 1);
    lcd_cmd(0xBB, (const uint8_t[]){ 0x35 }, 1);
    lcd_cmd(0xC0, (const uint8_t[]){ 0x2C }, 1);
    lcd_cmd(0xC2, (const uint8_t[]){ 0x01 }, 1);
    lcd_cmd(0xC3, (const uint8_t[]){ 0x13 }, 1);
    lcd_cmd(0xC4, (const uint8_t[]){ 0x20 }, 1);
    lcd_cmd(0xC6, (const uint8_t[]){ 0x0F }, 1);
    lcd_cmd(0xD0, (const uint8_t[]){ 0xA4, 0xA1 }, 2);
    lcd_cmd(0xD6, (const uint8_t[]){ 0xA1 }, 1);
    lcd_cmd(0xE0, (const uint8_t[]){ 0xF0, 0x00, 0x04, 0x04, 0x04, 0x05, 0x29, 0x33,
                                    0x3E, 0x38, 0x12, 0x12, 0x28, 0x30 }, 14);
    lcd_cmd(0xE1, (const uint8_t[]){ 0xF0, 0x07, 0x0A, 0x0D, 0x0B, 0x07, 0x28, 0x33,
                                    0x3E, 0x36, 0x14, 0x14, 0x29, 0x32 }, 14);
    lcd_cmd(0x21, NULL, 0);
    lcd_cmd(0x11, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(130));
    lcd_cmd(0x29, NULL, 0);
#endif
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, BOARD_LCD_X_OFFSET, BOARD_LCD_Y_OFFSET));

    lv_display_t *disp = lv_display_create(BOARD_PANEL_WIDTH, BOARD_PANEL_HEIGHT);
    if (disp == NULL) {
        ESP_LOGE(TAG, "LVGL 显示创建失败");
        abort();
    }
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_draw_buf[0], s_draw_buf[1], sizeof(s_draw_buf[0]), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, lv_flush_cb);
    lv_display_set_flush_wait_cb(disp, lv_flush_wait_cb);
    ESP_LOGI(TAG, "%s: LVGL %dx%d 原生分辨率, 双缓冲局部刷新 %d 行, SPI %dMHz, MADCTL=0x%02X, gap=%d,%d",
             BOARD_NAME, BOARD_PANEL_WIDTH, BOARD_PANEL_HEIGHT, DRAW_BUF_LINES,
             (int)(BOARD_LCD_SPI_HZ / 1000000),
             BOARD_LCD_MADCTL, BOARD_LCD_X_OFFSET, BOARD_LCD_Y_OFFSET);
    return disp;
}
