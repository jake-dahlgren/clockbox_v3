// SPDX-License-Identifier: MIT
//
// Plain-C wrapper around the C++ esphome/esp-hub75 driver so the rest of
// clockbox_v3 can stay in C. All functions are no-ops if panel_init() has
// not been called (or failed).

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Initialize the HUB75 driver. Returns true on success. Safe to call once.
bool panel_init(void);

// Width/height in pixels (post-init, accounting for rotation if ever set).
uint16_t panel_width(void);
uint16_t panel_height(void);

// Clear back buffer (or visible buffer if single-buffered).
void panel_clear(void);

// Single-pixel write. Bounds-checked.
void panel_set_pixel(int x, int y, uint8_t r, uint8_t g, uint8_t b);

// Solid rectangle fill. Bounds-clipped.
void panel_fill_rect(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b);

// Present back buffer. No-op in single-buffer mode (kept for symmetry).
void panel_flip(void);

// Global brightness, 0-255 (driver-side OE timing).
void panel_set_brightness(uint8_t brightness);

// ---- Manual bit-bang sanity test ----------------------------------------
// Bypasses the esp-hub75 driver entirely and drives the HUB75 pins as
// plain GPIOs using the documented protocol:
//   * clock 64 pixels of color data per row (RGB top + RGB bottom),
//   * OE HIGH, set A/B/C/D, LATCH HIGH/LOW, OE LOW, hold briefly.
// Runs continuously for `duration_ms`. Patterns:
//   0 = solid white (all channels on)
//   1 = solid red top, blue bottom (validates row halves + a vs b channels)
//   2 = vertical color bars (R, G, B repeating across columns)
// Returns after the duration elapses. Pins are left as plain GPIO outputs.
void panel_manual_test(uint32_t duration_ms, int pattern);

#ifdef __cplusplus
}
#endif
