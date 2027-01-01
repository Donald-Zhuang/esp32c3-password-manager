/* ST7735S display adapter for the Air10X expansion board (160x80, no scaling).
 *
 * The controller is an ST7735S; esp_lcd_new_panel_st7789() is used only as a
 * RAMWR/window helper. All controller setup below is ST7735S-specific and was
 * verified on the Air10X board, including INVON and MADCTL=0x68 (BGR). */
#include "drivers/display.h"

#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdlib.h>

_Static_assert(BOARD_UI_WIDTH == BOARD_PANEL_WIDTH && BOARD_UI_HEIGHT == BOARD_PANEL_HEIGHT,
              "Air10X display does not scale");
_Static_assert(BOARD_UI_SCALE == 1 && BOARD_UI_X_OFFSET == 0 && BOARD_UI_Y_OFFSET == 0,
              "Air10X UI fills the panel 1:1");

static const char *TAG = "board";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_flush_sem;

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t io,
                                          esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx)
{
    (void)io;
    (void)edata;
    (void)user_ctx;
    BaseType_t higher_priority_task_woken = pdFALSE;
    if (s_flush_sem != NULL) {
        xSemaphoreGiveFromISR(s_flush_sem, &higher_priority_task_woken);
    }
    return higher_priority_task_woken == pdTRUE;
}

static void lcd_cmd(uint8_t cmd, const uint8_t *data, size_t len)
{
    ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(s_io, cmd, data, len));
}

void display_init(void)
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
        .max_transfer_sz = BOARD_PANEL_WIDTH * BOARD_PANEL_HEIGHT * sizeof(uint16_t),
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
#if BOARD_LCD_BGR
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
#else
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
#endif
    panel_config.data_endian = LCD_RGB_DATA_ENDIAN_BIG;
    panel_config.bits_per_pixel = 16;
    panel_config.flags.reset_active_high = 0;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_io, &panel_config, &s_panel));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    vTaskDelay(pdMS_TO_TICKS(150));

    lcd_cmd(0x01, NULL, 0); /* SWRESET */
    vTaskDelay(pdMS_TO_TICKS(150));
    lcd_cmd(0x11, NULL, 0); /* SLPOUT */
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
    /* 实机确认：Air10X 玻璃需反显；BGR 顺序由 MADCTL bit3 修正。 */
    lcd_cmd(0x21, NULL, 0); /* INVON */
    lcd_cmd(0x3A, (const uint8_t[]){ 0x05 }, 1); /* 16-bit RGB565 */
    lcd_cmd(0xE0, (const uint8_t[]){ 0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D,
                                    0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10 }, 16);
    lcd_cmd(0xE1, (const uint8_t[]){ 0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D,
                                    0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10 }, 16);
    lcd_cmd(0x13, NULL, 0); /* NORON */
    lcd_cmd(0x29, NULL, 0); /* DISPON */

    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, BOARD_LCD_X_OFFSET, BOARD_LCD_Y_OFFSET));
    ESP_LOGI(TAG, "%s 已初始化（ST7735S %dx%d 横屏, SPI2 20MHz mode3, MADCTL=0x%02X, gap=%d,%d）",
             BOARD_NAME, BOARD_PANEL_WIDTH, BOARD_PANEL_HEIGHT, BOARD_LCD_MADCTL,
             BOARD_LCD_X_OFFSET, BOARD_LCD_Y_OFFSET);
}

esp_err_t display_flush(uint16_t *framebuffer)
{
    if (framebuffer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* ST7735S expects big-endian RGB565. Swap the logical frame in place to
     * avoid a second 25.6 KB buffer; the caller redraws every pixel later. */
    const size_t n = (size_t)BOARD_UI_WIDTH * BOARD_UI_HEIGHT;
    for (size_t i = 0; i < n; ++i) {
        uint16_t v = framebuffer[i];
        framebuffer[i] = (uint16_t)((v >> 8) | (v << 8));
    }
    xSemaphoreTake(s_flush_sem, 0);
    return esp_lcd_panel_draw_bitmap(s_panel, 0, 0, BOARD_PANEL_WIDTH, BOARD_PANEL_HEIGHT, framebuffer);
}

bool display_wait_flush(uint32_t timeout_ms)
{
    return xSemaphoreTake(s_flush_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
