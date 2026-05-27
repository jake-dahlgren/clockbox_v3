// SPDX-License-Identifier: MIT

#include "gfx_text.h"

#include "display_panel.h"

static inline void split_565(uint16_t c, uint8_t *r, uint8_t *g, uint8_t *b)
{
    // Expand 5/6/5 back to 8 bits per channel. Replicate the high bits
    // into the low bits so 0x1F -> 0xFF and 0x00 -> 0x00.
    uint8_t r5 = (c >> 11) & 0x1F;
    uint8_t g6 = (c >> 5)  & 0x3F;
    uint8_t b5 =  c        & 0x1F;
    *r = (r5 << 3) | (r5 >> 2);
    *g = (g6 << 2) | (g6 >> 4);
    *b = (b5 << 3) | (b5 >> 2);
}

int gfx_draw_char(const GFXfont *font, int x, int y, char ch, uint16_t color565)
{
    if (!font || ch < (char)font->first || ch > (char)font->last) {
        return 0;
    }

    const GFXglyph *g = &font->glyph[(uint8_t)ch - font->first];
    const uint8_t *bitmap = font->bitmap + g->bitmapOffset;

    uint8_t r, gg, b;
    split_565(color565, &r, &gg, &b);

    uint8_t bits = 0;
    uint8_t bit_cnt = 0;
    for (uint8_t yy = 0; yy < g->height; yy++) {
        for (uint8_t xx = 0; xx < g->width; xx++) {
            if (bit_cnt == 0) {
                bits = *bitmap++;
                bit_cnt = 8;
            }
            if (bits & 0x80) {
                panel_set_pixel(x + g->xOffset + xx,
                                y + g->yOffset + yy,
                                r, gg, b);
            }
            bits <<= 1;
            bit_cnt--;
        }
    }
    return g->xAdvance;
}

int gfx_draw_string(const GFXfont *font, int x, int y,
                    const char *s, uint16_t color565)
{
    int start_x = x;
    if (!font || !s) return 0;
    while (*s) {
        x += gfx_draw_char(font, x, y, *s++, color565);
    }
    return x - start_x;
}

int gfx_text_width(const GFXfont *font, const char *s)
{
    int w = 0;
    if (!font || !s) return 0;
    while (*s) {
        char c = *s++;
        if (c >= (char)font->first && c <= (char)font->last) {
            w += font->glyph[(uint8_t)c - font->first].xAdvance;
        }
    }
    return w;
}
