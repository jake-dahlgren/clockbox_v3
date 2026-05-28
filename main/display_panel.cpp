// SPDX-License-Identifier: MIT
//
// C++ shim over mrcodetastic/ESP32-HUB75-MatrixPanel-DMA. The class lives
// here so its C++ headers don't leak into the rest of the (C) firmware.
// board_pins.h supplies the physical wiring; panel geometry/scan-mode
// lives here.

#include "display_panel.h"

#include "board_pins.h"
#include "ESP32-HUB75-MatrixPanel-I2S-DMA.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <new>

namespace {

constexpr const char *TAG = "panel";

MatrixPanel_I2S_DMA *s_driver = nullptr;
uint16_t s_width = 0;
uint16_t s_height = 0;

}  // namespace

extern "C" bool panel_init(void)
{
    if (s_driver != nullptr) {
        return true;
    }

    HUB75_I2S_CFG::i2s_pins pins = {
        CB_PIN_MATRIX_R1, CB_PIN_MATRIX_G1, CB_PIN_MATRIX_B1,
        CB_PIN_MATRIX_R2, CB_PIN_MATRIX_G2, CB_PIN_MATRIX_B2,
        CB_PIN_MATRIX_A,  CB_PIN_MATRIX_B,  CB_PIN_MATRIX_C, CB_PIN_MATRIX_D,
        -1,  // E pin unused on 1/16-scan 64x32 panel
        CB_PIN_MATRIX_LATCH, CB_PIN_MATRIX_OE, CB_PIN_MATRIX_CLK,
    };

    HUB75_I2S_CFG cfg(
        CB_MATRIX_WIDTH,                     // width
        CB_MATRIX_HEIGHT,                    // height
        1,                                   // chain length
        pins,
        HUB75_I2S_CFG::SHIFTREG,             // generic shift register
        HUB75_I2S_CFG::TYPE138,              // standard A/B/C/D 3-to-8 decoder
        true,                                // double buffer (eliminates
                                             // mid-frame tearing during redraw)
        HUB75_I2S_CFG::HZ_16M,               // I2S clock (bumped from 10M
                                             // for higher refresh headroom)
        2,                                   // latch_blanking: hides shift-
                                             // register settling glitches
                                             // that show as flickering edge
                                             // columns on static glyphs
        false,                               // clkphase: inverted (negative
                                             // edge). The library default of
                                             // true (positive edge) causes
                                             // severe edge-column flicker on
                                             // this panel; this single bit
                                             // was the root cause of all the
                                             // earlier flicker symptoms.
        60,                                 // min_refresh_rate: keep low so
                                             // the driver retains full PWM
                                             // color depth (higher values
                                             // force bit-depth reduction and
                                             // produce visible BCM shimmer)
        8                                    // pixel_color_depth_bits: matches
                                             // the v2 Adafruit_Protomatter
                                             // setting. Default is 8, which
                                             // makes the MSB BCM plane very
                                             // wide and visibly twitches under
                                             // any I2S/bus jitter (worsens
                                             // with per-frame draw load). At
                                             // 6 bits the planes are short
                                             // enough that the artifact is
                                             // not perceivable. 32 levels per
                                             // channel is plenty for clock /
                                             // text use.
    );

    s_driver = new (std::nothrow) MatrixPanel_I2S_DMA(cfg);
    if (s_driver == nullptr) {
        ESP_LOGE(TAG, "alloc MatrixPanel_I2S_DMA failed");
        return false;
    }
    if (!s_driver->begin()) {
        ESP_LOGE(TAG, "MatrixPanel_I2S_DMA::begin() failed");
        delete s_driver;
        s_driver = nullptr;
        return false;
    }
    s_driver->setBrightness8(255);
    s_driver->clearScreen();

    s_width = CB_MATRIX_WIDTH;
    s_height = CB_MATRIX_HEIGHT;
    ESP_LOGI(TAG, "HUB75 panel started: %ux%u", s_width, s_height);
    return true;
}

extern "C" uint16_t panel_width(void)
{
    return s_width;
}

extern "C" uint16_t panel_height(void)
{
    return s_height;
}

extern "C" void panel_clear(void)
{
    if (s_driver) s_driver->clearScreen();
}

extern "C" void panel_set_pixel(int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_driver) return;
    if (x < 0 || y < 0 || x >= (int)s_width || y >= (int)s_height) return;
    s_driver->drawPixelRGB888((int16_t)x, (int16_t)y, r, g, b);
}

extern "C" void panel_fill_rect(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_driver || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w; if (x1 > (int)s_width)  x1 = s_width;
    int y1 = y + h; if (y1 > (int)s_height) y1 = s_height;
    if (x0 >= x1 || y0 >= y1) return;
    s_driver->fillRect((int16_t)x0, (int16_t)y0,
                       (int16_t)(x1 - x0), (int16_t)(y1 - y0),
                       r, g, b);
}

extern "C" void panel_flip(void)
{
    if (s_driver) s_driver->flipDMABuffer();   // no-op in single-buffer mode
}

extern "C" void panel_set_brightness(uint8_t brightness)
{
    if (s_driver) s_driver->setBrightness8(brightness);
}

// ---------------------------------------------------------------------------
// Manual bit-bang HUB75 driver - sanity test only.
//
// Bypasses esp-hub75 entirely and drives every pin via the GPIO peripheral
// using the protocol literally documented for this panel:
//   for each row r in 0..15:
//     for each col c in 0..63:
//       set R1,G1,B1,R2,G2,B2 to desired color
//       CLK high; CLK low
//     OE high
//     write r to A/B/C/D
//     LAT high; LAT low
//     OE low
//     small on-time
//
// Note: per panel docs on this board, GREEN and BLUE are swapped on the
// physical connector. We honor that here so the "red" / "green" / "blue"
// labels in the pattern names produce the colors a user would expect to see.
// ---------------------------------------------------------------------------

namespace {

constexpr int kRows = 16;     // 32-row panel scanned 1/16, two halves at once
constexpr int kCols = 64;

inline void pin_out(int pin)
{
    gpio_reset_pin((gpio_num_t)pin);
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_OUTPUT);
    gpio_set_drive_capability((gpio_num_t)pin, GPIO_DRIVE_CAP_3);
}

inline void w(int pin, int level)
{
    gpio_set_level((gpio_num_t)pin, level);
}

// board_pins.h already accounts for the physical G/B swap on this panel
// (the CB_PIN_MATRIX_G* / B* macros are mapped to the right pins), so we
// drive them with their logical names here.
inline void set_color_top(int r, int g, int b)
{
    w(CB_PIN_MATRIX_R1, r);
    w(CB_PIN_MATRIX_G1, g);
    w(CB_PIN_MATRIX_B1, b);
}
inline void set_color_bot(int r, int g, int b)
{
    w(CB_PIN_MATRIX_R2, r);
    w(CB_PIN_MATRIX_G2, g);
    w(CB_PIN_MATRIX_B2, b);
}

inline void clk_pulse()
{
    w(CB_PIN_MATRIX_CLK, 1);
    w(CB_PIN_MATRIX_CLK, 0);
}

inline void set_row(int row)
{
    w(CB_PIN_MATRIX_A, (row >> 0) & 1);
    w(CB_PIN_MATRIX_B, (row >> 1) & 1);
    w(CB_PIN_MATRIX_C, (row >> 2) & 1);
    w(CB_PIN_MATRIX_D, (row >> 3) & 1);
}

void manual_setup_pins()
{
    pin_out(CB_PIN_MATRIX_R1);
    pin_out(CB_PIN_MATRIX_G1);
    pin_out(CB_PIN_MATRIX_B1);
    pin_out(CB_PIN_MATRIX_R2);
    pin_out(CB_PIN_MATRIX_G2);
    pin_out(CB_PIN_MATRIX_B2);
    pin_out(CB_PIN_MATRIX_A);
    pin_out(CB_PIN_MATRIX_B);
    pin_out(CB_PIN_MATRIX_C);
    pin_out(CB_PIN_MATRIX_D);
    pin_out(CB_PIN_MATRIX_CLK);
    pin_out(CB_PIN_MATRIX_LATCH);
    pin_out(CB_PIN_MATRIX_OE);

    // Safe idle state: OE high (panel blanked), LAT/CLK low.
    w(CB_PIN_MATRIX_OE, 1);
    w(CB_PIN_MATRIX_LATCH, 0);
    w(CB_PIN_MATRIX_CLK, 0);
}

// Pattern returns desired (r,g,b) for a given (col, half) where
// half=0 -> top  (rows 0..15)
// half=1 -> bottom (rows 16..31)
inline void pattern_color(int pattern, int col, int half,
                          int *r, int *g, int *b)
{
    switch (pattern) {
        case 0:  // solid white everywhere
            *r = 1; *g = 1; *b = 1;
            return;
        case 1:  // red on top half, blue on bottom half
            if (half == 0) { *r = 1; *g = 0; *b = 0; }
            else           { *r = 0; *g = 0; *b = 1; }
            return;
        case 2:  // vertical R/G/B bars
        default: {
            int p = (col / (kCols / 3)) % 3;
            *r = (p == 0); *g = (p == 1); *b = (p == 2);
            return;
        }
    }
}

}  // namespace

extern "C" void panel_manual_test(uint32_t duration_ms, int pattern)
{
    ESP_LOGW(TAG, "manual bit-bang test: pattern=%d duration=%u ms",
             pattern, (unsigned)duration_ms);

    manual_setup_pins();

    const int64_t end_us = esp_timer_get_time() + (int64_t)duration_ms * 1000;
    uint32_t frames = 0;

    while (esp_timer_get_time() < end_us) {
        for (int row = 0; row < kRows; ++row) {
            // Shift in 64 pixels for this row pair.
            for (int col = 0; col < kCols; ++col) {
                int r_t, g_t, b_t, r_b, g_b, b_b;
                pattern_color(pattern, col, 0, &r_t, &g_t, &b_t);
                pattern_color(pattern, col, 1, &r_b, &g_b, &b_b);
                set_color_top(r_t, g_t, b_t);
                set_color_bot(r_b, g_b, b_b);
                clk_pulse();
            }

            // Blank, change row address, latch, re-enable.
            w(CB_PIN_MATRIX_OE, 1);
            set_row(row);
            w(CB_PIN_MATRIX_LATCH, 1);
            w(CB_PIN_MATRIX_LATCH, 0);
            w(CB_PIN_MATRIX_OE, 0);

            // On-time. Larger -> brighter but lower refresh.
            esp_rom_delay_us(80);
        }
        ++frames;

        // Yield once per frame so the watchdog stays happy.
        vTaskDelay(1);
    }

    // Leave panel blanked when we exit.
    w(CB_PIN_MATRIX_OE, 1);
    ESP_LOGW(TAG, "manual bit-bang test done: %u frames", (unsigned)frames);
}
