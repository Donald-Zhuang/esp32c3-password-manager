#pragma once

#include <stdint.h>
#include <stdbool.h>

/** Tiny framebuffer toolkit. Rendering targets the logical UI framebuffer
 * declared by the selected board profile (BOARD_UI_WIDTH x BOARD_UI_HEIGHT).
 * Display scaling/letterboxing is the board display adapter's job. */
#include "board_config.h"
#define GFX_WIDTH BOARD_UI_WIDTH
#define GFX_HEIGHT BOARD_UI_HEIGHT
_Static_assert(GFX_WIDTH == 160 && GFX_HEIGHT == 80,
               "current UI layout is drawn for a 160x80 logical framebuffer");

#define GFX_RGB565(r, g, b) \
    ((uint16_t)((((uint16_t)(r) & 0xF8u) << 8) | (((uint16_t)(g) & 0xFCu) << 3) | ((uint16_t)(b) >> 3)))

typedef uint16_t gfx_color_t;

typedef struct {
    uint16_t codepoint;  /* BMP codepoint; tables are sorted for binary search */
    uint16_t advance_q4; /* glyph advance in 1/16 px */
    uint32_t bitmap_offset;
    uint8_t width;
    uint8_t height;
    int8_t x_offset; /* relative to pen, left edge */
    int8_t y_offset; /* relative to baseline, top edge */
} gfx_glyph_t;

_Static_assert(sizeof(gfx_glyph_t) == 12, "gfx_glyph_t must stay 12 bytes");

/* Glyph bitmaps are 4-bit grayscale: two pixels per byte, high nibble first.
 * Each glyph starts on a byte boundary; an odd trailing pixel uses the low nibble. */
typedef struct {
    uint8_t ascender;
    uint8_t descender;
    uint8_t line_height;
    uint8_t reserved;
    uint16_t glyph_count;
    const gfx_glyph_t *glyphs;
    const uint8_t *bitmap;
} gfx_font_t;

typedef enum {
    GFX_ALIGN_LEFT = 0,
    GFX_ALIGN_CENTER,
    GFX_ALIGN_RIGHT,
} gfx_align_t;

uint16_t gfx_mix(gfx_color_t background, gfx_color_t foreground, uint8_t alpha);
gfx_color_t gfx_scale_color(gfx_color_t color, float brightness);

void gfx_clear(uint16_t *fb, gfx_color_t color);
void gfx_blend_pixel(uint16_t *fb, int x, int y, gfx_color_t color, uint8_t alpha);
void gfx_fill_rect(uint16_t *fb, int x, int y, int w, int h, gfx_color_t color);
void gfx_fill_round_rect(uint16_t *fb, float x, float y, float w, float h, float radius, gfx_color_t color);
void gfx_fill_circle(uint16_t *fb, float cx, float cy, float radius, gfx_color_t color, uint8_t alpha);
void gfx_arc(uint16_t *fb, float cx, float cy, float radius, float thickness,
             float start_deg, float end_deg, gfx_color_t color, uint8_t alpha);

int gfx_text_width(const gfx_font_t *font, const char *text);
void gfx_text(uint16_t *fb, int x, int y_top, const char *text, const gfx_font_t *font, gfx_color_t color);
void gfx_text_aligned(uint16_t *fb, int x, int y_top, const char *text, const gfx_font_t *font,
                      gfx_color_t color, gfx_align_t align);
void gfx_text_fit(uint16_t *fb, int x, int y_top, int max_width, const char *text,
                  const gfx_font_t *font, gfx_color_t color);
