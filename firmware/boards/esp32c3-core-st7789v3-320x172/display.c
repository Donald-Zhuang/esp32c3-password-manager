/* ST7789V3 display adapter for the ESP32-C3 CORE + 1.47" 320x172 board.
 *
 * The shared UI renders a 160x80 RGB565 framebuffer. This board scales it
 * 2x with nearest-neighbor sampling, centers the 320x160 result in the
 * 320x172 visible window (6 blank rows above and below) and sends the result
 * in 16-row stripes. Two reasons for stripes: a full 320x172 framebuffer
 * costs 110 KB of scarce DRAM, and the stripe buffer is only 10 KB. */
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

#define STRIP_ROWS 16

_Static_assert(BOARD_UI_X_OFFSET >= 0 && BOARD_UI_Y_OFFSET >= 0,
              "UI offsets must be non-negative");
_Static_assert(BOARD_UI_X_OFFSET + BOARD_UI_WIDTH * BOARD_UI_SCALE <= BOARD_PANEL_WIDTH,
              "scaled UI is wider than the panel");
_Static_assert(BOARD_UI_Y_OFFSET + BOARD_UI_HEIGHT * BOARD_UI_SCALE <= BOARD_PANEL_HEIGHT,
              "scaled UI is taller than the panel");

static const char *TAG = "board";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_flush_sem;
static uint16_t s_strip[BOARD_PANEL_WIDTH * STRIP_ROWS];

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
        .max_transfer_sz = sizeof(s_strip),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = BOARD_LCD_CS_GPIO,
        .dc_gpio_num = BOARD_LCD_DC_GPIO,
        /* Match the vendor hardware-SPI demo: mode 3, about 20 MHz.
         * 40 MHz over dupont leads is marginal on this glass. */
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
    /* ESP32-C3 is little-endian and this ST7789V3 glass accepts RGB565 in
     * that order (RAMCTRL 0xB0 = 0x00,0xF8), so no byte swapping is needed. */
    panel_config.data_endian = LCD_RGB_DATA_ENDIAN_LITTLE;
    panel_config.bits_per_pixel = 16;
    panel_config.flags.reset_active_high = 0;
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_io, &panel_config, &s_panel));

    /* Vendor reset/init timing: 150 ms after RESET rises before Sleep Out. */
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    vTaskDelay(pdMS_TO_TICKS(150));
    lcd_cmd(0x11, NULL, 0);              /* Sleep Out */
    vTaskDelay(pdMS_TO_TICKS(130));
    lcd_cmd(0x36, (const uint8_t[]){ BOARD_LCD_MADCTL }, 1);
    lcd_cmd(0x3A, (const uint8_t[]){ 0x05 }, 1);   /* 16-bit RGB565 */
    lcd_cmd(0xB0, (const uint8_t[]){ 0x00, 0xF8 }, 2); /* little-endian pixel DMA */

    /* Vendor ST7789V3 gamma/power sequence for the 1.47" 172x320 IPS glass. */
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

    lcd_cmd(0x21, NULL, 0);              /* INVON */
    lcd_cmd(0x11, NULL, 0);              /* Sleep Out, as in the vendor demo */
    vTaskDelay(pdMS_TO_TICKS(130));
    lcd_cmd(0x29, NULL, 0);              /* Display On */

    /* 172x320 glass: the visible 320x172 landscape window starts 34 rows
     * into the controller RAM, matching the vendor C51 (USE_HORIZONTAL=2). */
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, BOARD_LCD_X_OFFSET, BOARD_LCD_Y_OFFSET));
    ESP_LOGI(TAG, "%s 已初始化（ST7789V3 %dx%d 横屏, SPI2 20MHz mode3, MADCTL=0x%02X, gap=%d,%d；UI %dx%d 放大 %dx，上下留边 %d 行）",
             BOARD_NAME, BOARD_PANEL_WIDTH, BOARD_PANEL_HEIGHT, BOARD_LCD_MADCTL,
             BOARD_LCD_X_OFFSET, BOARD_LCD_Y_OFFSET, BOARD_UI_WIDTH, BOARD_UI_HEIGHT,
             BOARD_UI_SCALE, BOARD_UI_Y_OFFSET);
}

static void build_strip(const uint16_t *framebuffer, int y0, int rows)
{
    /* The blank rows use the UI's top-left color so they blend into the
     * header background instead of forming a visible black frame. */
    const uint16_t border = framebuffer[0];
    for (int r = 0; r < rows; ++r) {
        const int py = y0 + r;
        uint16_t *dst = &s_strip[(size_t)r * BOARD_PANEL_WIDTH];
        const int rel_y = py - BOARD_UI_Y_OFFSET;
        if (rel_y < 0 || rel_y >= BOARD_UI_HEIGHT * BOARD_UI_SCALE) {
            for (int x = 0; x < BOARD_PANEL_WIDTH; ++x) {
                dst[x] = border;
            }
            continue;
        }
        const uint16_t *src = framebuffer + (size_t)(rel_y / BOARD_UI_SCALE) * BOARD_UI_WIDTH;
        for (int x = 0; x < BOARD_PANEL_WIDTH; ++x) {
            const int rel_x = x - BOARD_UI_X_OFFSET;
            if (rel_x < 0 || rel_x >= BOARD_UI_WIDTH * BOARD_UI_SCALE) {
                dst[x] = border;
            } else {
                dst[x] = src[rel_x / BOARD_UI_SCALE];
            }
        }
    }
}

esp_err_t display_flush(uint16_t *framebuffer)
{
    if (framebuffer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int y0 = 0; y0 < BOARD_PANEL_HEIGHT; y0 += STRIP_ROWS) {
        const int rows = (BOARD_PANEL_HEIGHT - y0 < STRIP_ROWS) ? (BOARD_PANEL_HEIGHT - y0) : STRIP_ROWS;
        build_strip(framebuffer, y0, rows);
        xSemaphoreTake(s_flush_sem, 0);
        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, y0,
                                                    BOARD_PANEL_WIDTH, y0 + rows, s_strip);
        if (err != ESP_OK) {
            return err;
        }
        /* The stripe buffer is reused by the next iteration, so wait here
         * for every stripe except the last. The last completion is left for
         * display_wait_flush(), matching the common async API contract. */
        if (y0 + rows < BOARD_PANEL_HEIGHT && !display_wait_flush(200)) {
            return ESP_ERR_TIMEOUT;
        }
    }
    return ESP_OK;
}

bool display_wait_flush(uint32_t timeout_ms)
{
    return xSemaphoreTake(s_flush_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
