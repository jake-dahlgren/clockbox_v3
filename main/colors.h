// SPDX-License-Identifier: MIT
//
// 5/6/5 color palette matching clockbox_v2 exactly. Values are encoded
// the same way Adafruit_GFX did: ((R & 0xF8) << 8) | ((G & 0xFC) << 3) |
// (B >> 3). gfx_text.c splits the result back into 8-bit channels and
// hands them to panel_set_pixel().

#pragma once

#include <stdint.h>

#define RGB565(r, g, b) \
    ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

// Time (green family)
#define TIME_COLOR       RGB565(0x00, 0xFF, 0x00)
#define TIME_COLOR_MED   RGB565(0x00, 0x8F, 0x00)
#define TIME_COLOR_LOW   RGB565(0x00, 0x5F, 0x00)
#define TIME_COLOR_DIM   RGB565(0x00, 0x0F, 0x00)

// Weather (blue family)
#define WEATHER_COLOR      RGB565(0x00, 0x00, 0xFF)
#define WEATHER_COLOR_MED  RGB565(0x00, 0x00, 0x8F)
#define WEATHER_COLOR_LOW  RGB565(0x00, 0x00, 0x5F)
#define WEATHER_COLOR_DIM  RGB565(0x00, 0x00, 0x0F)

// Status pixels
#define STATUS_COLOR_G   RGB565(0x00, 0x0F, 0x00)
#define STATUS_COLOR_R   RGB565(0x0F, 0x00, 0x00)
