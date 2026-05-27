// SPDX-License-Identifier: MIT
//
// Minimal text renderer for Adafruit-GFX (.h) fonts. Draws individual
// glyphs as 1bpp bitmaps via panel_set_pixel(). Color is RGB565; we
// split back into 8-bit channels for the underlying HUB75 driver.

#pragma once

#include <stdint.h>
#include "gfx_font.h"

#ifdef __cplusplus
extern "C" {
#endif

// Draw a single character. Cursor convention matches Adafruit_GFX:
// (x, y) is the baseline of the character cell. Returns the xAdvance
// (number of pixels the cursor should move right).
int gfx_draw_char(const GFXfont *font, int x, int y, char ch, uint16_t color565);

// Draw a null-terminated string at baseline (x, y). Returns total
// advance in pixels.
int gfx_draw_string(const GFXfont *font, int x, int y,
                    const char *s, uint16_t color565);

// Total xAdvance of `s` rendered with `font`, in pixels. Does not draw.
int gfx_text_width(const GFXfont *font, const char *s);

#ifdef __cplusplus
}
#endif
