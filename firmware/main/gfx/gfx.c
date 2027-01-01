#include "gfx.h"

#include <math.h>
#include <string.h>

#define PI_F 3.14159265358979323846f

static inline float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline int clampi(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

uint16_t gfx_mix(gfx_color_t background, gfx_color_t foreground, uint8_t alpha)
{
    if (alpha == 0) return background;
    if (alpha == 255) return foreground;
    int br = (background >> 11) & 0x1F;
    int bg = (background >> 5) & 0x3F;
    int bb = background & 0x1F;
    int fr = (foreground >> 11) & 0x1F;
    int fg = (foreground >> 5) & 0x3F;
    int fb = foreground & 0x1F;
    int r = (br * 255 + (fr - br) * alpha + 127) / 255;
    int g = (bg * 255 + (fg - bg) * alpha + 127) / 255;
    int b = (bb * 255 + (fb - bb) * alpha + 127) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

gfx_color_t gfx_scale_color(gfx_color_t color, float brightness)
{
    brightness = clampf(brightness, 0.0f, 1.0f);
    int r = (int)(((color >> 11) & 0x1F) * brightness + 0.5f);
    int g = (int)(((color >> 5) & 0x3F) * brightness + 0.5f);
    int b = (int)((color & 0x1F) * brightness + 0.5f);
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void gfx_clear(uint16_t *fb, gfx_color_t color)
{
    for (int i = 0; i < GFX_WIDTH * GFX_HEIGHT; ++i) fb[i] = color;
}

void gfx_blend_pixel(uint16_t *fb, int x, int y, gfx_color_t color, uint8_t alpha)
{
    if (x < 0 || x >= GFX_WIDTH || y < 0 || y >= GFX_HEIGHT || alpha == 0) return;
    uint16_t *p = &fb[y * GFX_WIDTH + x];
    *p = gfx_mix(*p, color, alpha);
}

void gfx_fill_rect(uint16_t *fb, int x, int y, int w, int h, gfx_color_t color)
{
    int x0 = clampi(x, 0, GFX_WIDTH);
    int y0 = clampi(y, 0, GFX_HEIGHT);
    int x1 = clampi(x + w, 0, GFX_WIDTH);
    int y1 = clampi(y + h, 0, GFX_HEIGHT);
    for (int yy = y0; yy < y1; ++yy) {
        uint16_t *row = &fb[yy * GFX_WIDTH];
        for (int xx = x0; xx < x1; ++xx) row[xx] = color;
    }
}

void gfx_fill_round_rect(uint16_t *fb, float x, float y, float w, float h, float radius, gfx_color_t color)
{
    float half_w = w * 0.5f;
    float half_h = h * 0.5f;
    float cx = x + half_w;
    float cy = y + half_h;
    float r = fminf(radius, fminf(half_w, half_h));
    int x0 = clampi((int)floorf(x) - 1, 0, GFX_WIDTH);
    int x1 = clampi((int)ceilf(x + w) + 1, 0, GFX_WIDTH);
    int y0 = clampi((int)floorf(y) - 1, 0, GFX_HEIGHT);
    int y1 = clampi((int)ceilf(y + h) + 1, 0, GFX_HEIGHT);
    for (int yy = y0; yy < y1; ++yy) {
        for (int xx = x0; xx < x1; ++xx) {
            float px = (float)xx + 0.5f;
            float py = (float)yy + 0.5f;
            float qx = fabsf(px - cx) - half_w + r;
            float qy = fabsf(py - cy) - half_h + r;
            float ax = fmaxf(qx, 0.0f);
            float ay = fmaxf(qy, 0.0f);
            float dist = fminf(fmaxf(qx, qy), 0.0f) + sqrtf(ax * ax + ay * ay) - r;
            float coverage = clampf(0.5f - dist, 0.0f, 1.0f);
            if (coverage > 0.0f) gfx_blend_pixel(fb, xx, yy, color, (uint8_t)(coverage * 255.0f));
        }
    }
}

void gfx_fill_circle(uint16_t *fb, float cx, float cy, float radius, gfx_color_t color, uint8_t alpha)
{
    int x0 = clampi((int)floorf(cx - radius) - 1, 0, GFX_WIDTH);
    int x1 = clampi((int)ceilf(cx + radius) + 1, 0, GFX_WIDTH);
    int y0 = clampi((int)floorf(cy - radius) - 1, 0, GFX_HEIGHT);
    int y1 = clampi((int)ceilf(cy + radius) + 1, 0, GFX_HEIGHT);
    for (int yy = y0; yy < y1; ++yy) {
        for (int xx = x0; xx < x1; ++xx) {
            float dx = (float)xx + 0.5f - cx;
            float dy = (float)yy + 0.5f - cy;
            float dist = sqrtf(dx * dx + dy * dy);
            float coverage = clampf(radius + 0.5f - dist, 0.0f, 1.0f);
            if (coverage > 0.0f) {
                int a = (int)(coverage * (float)alpha + 0.5f);
                gfx_blend_pixel(fb, xx, yy, color, (uint8_t)clampi(a, 0, 255));
            }
        }
    }
}

/* Angles: 0 = right, 90 = up, 180 = left, 270 = down (standard maths).
 * The sweep runs counter-clockwise from start_deg to end_deg; no wrap-around. */
void gfx_arc(uint16_t *fb, float cx, float cy, float radius, float thickness,
             float start_deg, float end_deg, gfx_color_t color, uint8_t alpha)
{
    float outer = radius + thickness * 0.5f + 1.0f;
    int x0 = clampi((int)floorf(cx - outer), 0, GFX_WIDTH);
    int x1 = clampi((int)ceilf(cx + outer) + 1, 0, GFX_WIDTH);
    int y0 = clampi((int)floorf(cy - outer), 0, GFX_HEIGHT);
    int y1 = clampi((int)ceilf(cy + outer) + 1, 0, GFX_HEIGHT);
    float half_t = thickness * 0.5f;
    for (int yy = y0; yy < y1; ++yy) {
        for (int xx = x0; xx < x1; ++xx) {
            float dx = (float)xx + 0.5f - cx;
            float dy = (float)yy + 0.5f - cy;
            float d = sqrtf(dx * dx + dy * dy);
            float radial = fabsf(d - radius) - half_t;
            float ang = atan2f(-dy, dx) * (180.0f / PI_F);
            if (ang < 0.0f) ang += 360.0f;
            float t0 = (ang - start_deg) * (PI_F / 180.0f) * d;
            float t1 = (end_deg - ang) * (PI_F / 180.0f) * d;
            float sd = fmaxf(radial, fmaxf(-t0, -t1));
            float coverage = clampf(0.5f - sd, 0.0f, 1.0f);
            if (coverage > 0.0f) {
                int a = (int)(coverage * (float)alpha + 0.5f);
                gfx_blend_pixel(fb, xx, yy, color, (uint8_t)clampi(a, 0, 255));
            }
        }
    }
}

static uint32_t utf8_next(const char **cursor)
{
    const unsigned char *s = (const unsigned char *)(*cursor);
    uint32_t cp;
    int len;
    if (s[0] < 0x80) { cp = s[0]; len = 1; }
    else if ((s[0] & 0xE0) == 0xC0 && s[1]) { cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F); len = 2; }
    else if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2]) { cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F); len = 3; }
    else if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) { cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F); len = 4; }
    else { cp = 0xFFFD; len = 1; }
    *cursor += len;
    return cp;
}

static const gfx_glyph_t *find_glyph(const gfx_font_t *font, uint32_t cp)
{
    /* Font tables cover the BMP; non-BMP input falls back to a visible '?'. */
    uint32_t target = (cp <= 0xFFFFu) ? cp : (uint32_t)'?';
    int lo = 0, hi = (int)font->glyph_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t glyph_cp = font->glyphs[mid].codepoint;
        if (glyph_cp == target) return &font->glyphs[mid];
        if (glyph_cp < target) lo = mid + 1; else hi = mid - 1;
    }
    /* Fall back to a visible question mark when a glyph was not generated. */
    target = (uint32_t)'?';
    lo = 0; hi = (int)font->glyph_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t glyph_cp = font->glyphs[mid].codepoint;
        if (glyph_cp == target) return &font->glyphs[mid];
        if (glyph_cp < target) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

int gfx_text_width(const gfx_font_t *font, const char *text)
{
    int32_t q4 = 0;
    const char *p = text;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        const gfx_glyph_t *g = find_glyph(font, cp);
        if (g) q4 += g->advance_q4;
    }
    return (int)((q4 + 8) >> 4);
}

void gfx_text(uint16_t *fb, int x, int y_top, const char *text, const gfx_font_t *font, gfx_color_t color)
{
    int32_t pen_q4 = x * 16;
    int baseline = y_top + font->ascender;
    const char *p = text;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        const gfx_glyph_t *g = find_glyph(font, cp);
        if (!g) continue;
        if (g->width && g->height) {
            int gx = (int)((pen_q4 + 8) >> 4) + g->x_offset;
            int gy = baseline + g->y_offset;
            const uint8_t *src = font->bitmap + g->bitmap_offset;
            for (int row = 0; row < g->height; ++row) {
                int yy = gy + row;
                if (yy < 0 || yy >= GFX_HEIGHT) continue;
                int row_start = row * g->width;
                for (int col = 0; col < g->width; ++col) {
                    int pixel = row_start + col;
                    uint8_t nibble = (uint8_t)((src[pixel >> 1] >> ((pixel & 1) ? 0 : 4)) & 0x0Fu);
                    if (nibble) {
                        uint8_t alpha = (uint8_t)((nibble << 4) | nibble);
                        gfx_blend_pixel(fb, gx + col, yy, color, alpha);
                    }
                }
            }
        }
        pen_q4 += g->advance_q4;
    }
}

void gfx_text_aligned(uint16_t *fb, int x, int y_top, const char *text, const gfx_font_t *font,
                      gfx_color_t color, gfx_align_t align)
{
    int w = gfx_text_width(font, text);
    if (align == GFX_ALIGN_RIGHT) x -= w;
    else if (align == GFX_ALIGN_CENTER) x -= w / 2;
    gfx_text(fb, x, y_top, text, font, color);
}

void gfx_text_fit(uint16_t *fb, int x, int y_top, int max_width, const char *text,
                  const gfx_font_t *font, gfx_color_t color)
{
    int full = gfx_text_width(font, text);
    if (full <= max_width) { gfx_text(fb, x, y_top, text, font, color); return; }
    static const char ellipsis[] = "\xE2\x80\xA6"; /* U+2026 */
    int ell_w = gfx_text_width(font, ellipsis);
    char buf[192];
    size_t used = 0;
    int32_t q4 = 0;
    const char *p = text;
    while (*p) {
        const char *ch_start = p;
        uint32_t cp = utf8_next(&p);
        const gfx_glyph_t *g = find_glyph(font, cp);
        int32_t add = g ? g->advance_q4 : 0;
        int candidate = (int)((q4 + add + 8) >> 4) + ell_w;
        if (candidate > max_width) break;
        size_t n = (size_t)(p - ch_start);
        if (used + n + (sizeof(ellipsis) - 1) + 1 >= sizeof(buf)) break;
        memcpy(buf + used, ch_start, n);
        used += n;
        q4 += add;
    }
    memcpy(buf + used, ellipsis, sizeof(ellipsis));
    gfx_text(fb, x, y_top, buf, font, color);
}
