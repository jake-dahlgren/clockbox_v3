// SPDX-License-Identifier: MIT
//
// Adafruit-GFX-compatible font structures. These match the layout of
// Adafruit_GFX.h's GFXglyph / GFXfont exactly so that the standard
// `FreeSans*` font headers compile unmodified (we just substitute this
// header for `<Adafruit_GFX.h>` and the empty PROGMEM below).

#pragma once

#include <stdint.h>

#ifndef PROGMEM
#define PROGMEM
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t bitmapOffset;  // offset into GFXfont->bitmap
    uint8_t  width;         // bitmap dimensions in pixels
    uint8_t  height;
    uint8_t  xAdvance;      // distance to advance cursor (x axis)
    int8_t   xOffset;       // dist from cursor pos to UL corner
    int8_t   yOffset;
} GFXglyph;

typedef struct {
    uint8_t  *bitmap;       // glyph bitmaps, concatenated
    GFXglyph *glyph;        // glyph array
    uint16_t  first;        // ASCII extents (first char)
    uint16_t  last;         // ASCII extents (last char)
    uint8_t   yAdvance;     // newline distance (y axis)
} GFXfont;

#ifdef __cplusplus
}
#endif
