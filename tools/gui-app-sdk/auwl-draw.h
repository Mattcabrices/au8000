/*
 * auwl-draw.h — header-only drawing helpers for AU8000 GUI apps (no Wayland
 * dependency; usable by any code that owns a 32-bit framebuffer).
 *
 * Provenance: fill_rect/text_w/draw_text from tools/tvui-prototype.c (sha256
 * ebda4405c7cabc1472765df60e4b27f1172c2a218d12a27c074b385edb403f1b), changed
 * to take an explicit framebuffer (width/height/stride) instead of the fixed
 * 1920x1080 globals and to clip on every edge with overflow-safe arithmetic.
 * Glyphs: font8x8_basic.h (Public Domain; Daniel Hepper, based on Marcel
 * Sondaar / IBM public-domain VGA fonts), at tools/font8x8_basic.h; compile
 * with -I<repo>/tools. Bit 0 of each row byte is the leftmost pixel.
 * font8x8_basic.h DEFINES a non-static array: include auwl-draw.h in exactly
 * one translation unit per program (or wrap the font in your own TU).
 *
 * Bytes >= 128 are skipped (blank cell, cursor still advances), as in the
 * prototype. Callers that want a visible substitute should map them first.
 */
#ifndef AUWL_DRAW_H
#define AUWL_DRAW_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "auwl-fb.h"
#include "font8x8_basic.h"

/* AU8000 launcher palette (tools/tvui-prototype.c C_* values). */
#define AUWL_C_BG         0xFF101418u
#define AUWL_C_PANEL      0xFF1E2833u
#define AUWL_C_PANEL_EDGE 0xFF304052u
#define AUWL_C_FOCUS      0xFFF5A623u
#define AUWL_C_TEXT       0xFFE6EDF3u
#define AUWL_C_DIM        0xFF8B949Eu
#define AUWL_C_ON_FOCUS   0xFF101418u

static inline void auwl_fill(const struct auwl_fb *fb, int x, int y, int w, int h, uint32_t c)
{
    long x0 = x, y0 = y, x1 = (long)x + w, y1 = (long)y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > fb->width) x1 = fb->width;
    if (y1 > fb->height) y1 = fb->height;
    for (long row = y0; row < y1; row++) {
        uint32_t *p = fb->px + (size_t)row * (size_t)fb->stride;
        for (long col = x0; col < x1; col++)
            p[col] = c;
    }
}

static inline int auwl_text_w(const char *s, int scale)
{
    return (int)strlen(s) * 8 * scale;
}

/* Draw at most n bytes of s (stops at NUL). Returns the x after the last cell. */
static inline int auwl_text_n(const struct auwl_fb *fb, int x, int y, int scale, const char *s, size_t n, uint32_t c)
{
    if (scale < 1) scale = 1;
    for (size_t i = 0; i < n && s[i]; i++, x += 8 * scale) {
        unsigned char ch = (unsigned char)s[i];
        if (ch >= 128 || x >= fb->width || y >= fb->height)
            continue;
        if ((long)x + 8L * scale <= 0 || (long)y + 8L * scale <= 0)
            continue;
        const char *g = font8x8_basic[ch];
        for (int row = 0; row < 8; row++)
            for (int col = 0; col < 8; col++)
                if (g[row] & (1 << col))
                    auwl_fill(fb, x + col * scale, y + row * scale, scale, scale, c);
    }
    return x;
}

static inline int auwl_text(const struct auwl_fb *fb, int x, int y, int scale, const char *s, uint32_t c)
{
    return auwl_text_n(fb, x, y, scale, s, (size_t)-1, c);
}

#endif
