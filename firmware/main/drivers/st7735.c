/* ST7735S display driver for the Air10X expansion board 0.96" 160x80 panel.
 *
 * The panel is a plain ST7735S (not the 1.47" ST7789V3 of the old project).
 * Initialization uses the 18-command sequence captured from the earlier
 * working ST7735S firmware log (SWRESET, SLPOUT, B1-B4, C0-C5, INVOFF, COLMOD,
 * E0/E1 gamma, NORON, DISPON). Geometry follows the official LuatOS Air10X
 * demo: w=160, h=80, direction=2 (landscape), xoffset=1, yoffset=26.
 *
 * esp_lcd_new_panel_st7789() is used only as a RAMWR/window helper: it issues
 * CASET/RASET/RAMWR for draw_bitmap(). Its own init sequence is never called;
 * all controller setup below is ST7735S-specific. No ST7789-only register is
 * used. This keeps the flush/DMA path identical to the proven board code. */
#include "st7735.h"

#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdlib.h>

#define LCD_SCLK_GPIO  2
#define LCD_MOSI_GPIO  3
#define LCD_DC_GPIO    6
#define LCD_CS_GPIO    7
#define LCD_RST_GPIO  10

/* ST7735S landscape: MX|MV plus BGR panel order (bit3=1). The BGR bit only
 * swaps red and blue in the panel; it does not change scan direction or layout. */
#define ST7735_MADCTL_LANDSCAPE 0x68
#define ST7735_XOFFSET 1
#define ST7735_YOFFSET 26

static const char *TAG = "st7735";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_flush_sem;
/* No separate transmit buffer: st7735_flush() byte-swaps the caller's frame
 * buffer in place. Keeping the frame buffer as the only 25.6 KB copy saves
 * DRAM, which is scarce once Wi-Fi + BLE + HTTP server stacks are active.
 * Callers must wait for st7735_wait_flush() before redrawing. */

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

void st7735_init(void)
{
    s_flush_sem = xSemaphoreCreateBinary();
    if (s_flush_sem == NULL) {
        ESP_LOGE(TAG, "无法创建显示刷新信号量");
        abort();
    }

    spi_bus_config_t bus_config = {
        .sclk_io_num = LCD_SCLK_GPIO,
        .mosi_io_num = LCD_MOSI_GPIO,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ST7735_WIDTH * ST7735_HEIGHT * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = LCD_CS_GPIO,
        .dc_gpio_num = LCD_DC_GPIO,
        /* Mode 3 was used by the proven ESP32-C3 board builds. 20 MHz keeps
         * signal integrity over dupont leads; the panel only needs 25.6 KB
         * per frame, so 20 MHz still gives ~10 ms full-frame transfers. */
        .spi_mode = 3,
        .pclk_hz = 20 * 1000 * 1000,
        .trans_queue_depth = 10,
        .on_color_trans_done = on_color_trans_done,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST,
                                            &io_config, &s_io));

    esp_lcd_panel_dev_config_t panel_config = {0};
    panel_config.reset_gpio_num = LCD_RST_GPIO;
    /* The Air10X panel is BGR-ordered. The custom init below sets BGR via
     * MADCTL=0x68; keep this field consistent for the panel driver handle. */
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
    panel_config.data_endian = LCD_RGB_DATA_ENDIAN_BIG;
    panel_config.bits_per_pixel = 16;
    panel_config.flags.reset_active_high = 0;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_io, &panel_config, &s_panel));

    /* Hardware reset: ST7735S needs >= 10 us after RESX high before commands;
     * use 150 ms total settle like the old working firmware. */
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    vTaskDelay(pdMS_TO_TICKS(150));

    lcd_cmd(0x01, NULL, 0); /* SWRESET */
    vTaskDelay(pdMS_TO_TICKS(150));
    lcd_cmd(0x11, NULL, 0); /* SLPOUT */
    vTaskDelay(pdMS_TO_TICKS(255));

    lcd_cmd(0x36, (const uint8_t[]){ ST7735_MADCTL_LANDSCAPE }, 1);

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
    /* Air10X 扩展板实机照片（2026-12-31）显示：此前 INVOFF 让设计中的深色主题
     * 显示成亮底蓝字，面板实际需要反显。只开 INVON 时暗色底和亮色文字恢复，
     * 但蓝色强调变成橙色（2027-01-01 实机反馈）；MADCTL 改为 0x68 补上 BGR
     * 位后，反显与红蓝顺序同时正确。 */
    lcd_cmd(0x21, NULL, 0); /* INVON */
    lcd_cmd(0x3A, (const uint8_t[]){ 0x05 }, 1); /* 16-bit RGB565 */
    lcd_cmd(0xE0, (const uint8_t[]){ 0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D,
                                    0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10 }, 16);
    lcd_cmd(0xE1, (const uint8_t[]){ 0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D,
                                    0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10 }, 16);
    lcd_cmd(0x13, NULL, 0); /* NORON */
    lcd_cmd(0x29, NULL, 0); /* DISPON */

    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, ST7735_XOFFSET, ST7735_YOFFSET));
    ESP_LOGI(TAG, "ST7735S 屏已初始化（160x80 横屏, SPI2 20MHz mode3, MADCTL=0x%02X, gap=%d,%d）",
             ST7735_MADCTL_LANDSCAPE, ST7735_XOFFSET, ST7735_YOFFSET);
}

esp_err_t st7735_flush(uint16_t *framebuffer)
{
    if (framebuffer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t n = (size_t)ST7735_WIDTH * ST7735_HEIGHT;
    for (size_t i = 0; i < n; ++i) {
        uint16_t v = framebuffer[i];
        framebuffer[i] = (uint16_t)((v >> 8) | (v << 8));
    }
    /* Drain a stale completion from a previous frame before starting a new one. */
    xSemaphoreTake(s_flush_sem, 0);
    return esp_lcd_panel_draw_bitmap(s_panel, 0, 0, ST7735_WIDTH, ST7735_HEIGHT, framebuffer);
}

bool st7735_wait_flush(uint32_t timeout_ms)
{
    return xSemaphoreTake(s_flush_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
