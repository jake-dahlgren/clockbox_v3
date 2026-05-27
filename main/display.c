// SPDX-License-Identifier: MIT
//
// HUB75 panel render loop. Mirrors clockbox_v2's frame layout:
//   * FreeSansBold12pt7b time string, baseline at y=16 (or y=24 when
//     weather is hidden, matching v2 exactly even though it looks odd).
//   * FreeSans9pt7b_mod weather scroll along y=29, scrolling left 1 px
//     per frame. Wraparound uses real glyph width (gfx_text_width), not
//     v2's strlen*10 approximation.
//   * Status pixels in the leftmost column (rows 0..4): wifi, weather,
//     ntp, rtc, ota.
//   * Time color follows g_state.brightness (1..5); level 5 uses
//     g_state.dynamic_color (live-updated via OTA color picker).
//   * Panel brightness (OE timing) tracks g_state.brightness too, mapped
//     across 50..255 so the lowest tier is still readable.

#include "display.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "app_state.h"
#include "board_pins.h"
#include "colors.h"
#include "display_panel.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gfx_text.h"
#include "time_sync.h"

#include "fonts/FreeSans9pt7b_mod.h"
#include "fonts/FreeSansBold12pt7b.h"

static const char *TAG = "display";

// Pixels-per-second for the weather scroll. v2 advanced 1 px / ~33 ms
// frame, i.e. ~30 px/s; keep that visual speed but derive position
// from elapsed wall time so frame-time jitter does not translate into
// motion jitter on the panel.
#define SCROLL_SPEED_PX_PER_S  30

static bool s_panel_ready = false;
static uint8_t s_last_brightness = 0;
static int64_t s_scroll_t0_us = 0;     // when the current scroll began
static int     s_scroll_start_x = 0;   // x where it began

static const uint8_t kBrightnessMap[6] = { 50, 50, 100, 150, 200, 255 };

static void format_time(char *out, size_t n, const struct tm *tm)
{
    strftime(out, n, "%I:%M", tm);
    if (out[0] == '0') out[0] = ' ';
}

static uint16_t time_color_for(uint8_t bright)
{
    switch (bright) {
        case 1: return TIME_COLOR_DIM;
        case 2: return TIME_COLOR_LOW;
        case 3: return TIME_COLOR_MED;
        case 4: return TIME_COLOR;
        case 5: return g_state.dynamic_color;
        default: return TIME_COLOR;
    }
}

static uint16_t weather_color_for(uint8_t bright)
{
    switch (bright) {
        case 1: return WEATHER_COLOR_DIM;
        case 2: return WEATHER_COLOR_LOW;
        case 3: return WEATHER_COLOR_MED;
        case 4: return WEATHER_COLOR;
        case 5: return g_state.dynamic_color;
        default: return WEATHER_COLOR;
    }
}

void display_init(void)
{
    g_state.brightness = 5;
    g_state.hide_weather = false;
    g_state.hide_status_leds = false;
    // Default dynamic color: deep purple (matches v2 default 0x100119).
    g_state.dynamic_color = RGB565(0x10, 0x01, 0x19);
    strcpy(g_state.weather_text, "Weather Report - look out window.");
    strcpy(g_state.time_text, "--:--");

    // Brief manual bit-bang sanity blink confirms the panel is alive
    // before handing off to the I2S driver.
    //ESP_LOGW(TAG, "manual HUB75 sanity blink");
    //panel_manual_test(1500, 2);  // R/G/B bars

    s_panel_ready = panel_init();
    if (!s_panel_ready) {
        ESP_LOGE(TAG, "HUB75 panel init failed - running headless");
        return;
    }

    panel_clear();
    panel_set_brightness(kBrightnessMap[g_state.brightness]);
    s_last_brightness = g_state.brightness;
    s_scroll_start_x = CB_MATRIX_WIDTH - 2;
    s_scroll_t0_us = esp_timer_get_time();
    panel_flip();
    ESP_LOGI(TAG, "panel ready: %ux%u", panel_width(), panel_height());
}

void display_render(void)
{
    struct tm tm;
    if (time_sync_localtime(&tm)) {
        format_time(g_state.time_text, sizeof(g_state.time_text), &tm);
    }

    if (!s_panel_ready) {
        static int divider = 0;
        if (++divider >= 33) {
            divider = 0;
            ESP_LOGI(TAG, "headless frame time=%s wx=%s",
                     g_state.time_text, g_state.weather_text);
        }
        return;
    }

    uint8_t b = g_state.brightness;
    if (b > 5) b = 5;
    if (b != s_last_brightness) {
        panel_set_brightness(kBrightnessMap[b]);
        s_last_brightness = b;
    }

    panel_clear();

    // ---- Time (FreeSansBold12pt7b) -------------------------------------
    int time_y = g_state.hide_weather ? 24 : 16;
    gfx_draw_string(&FreeSansBold12pt7b, 1, time_y,
                    g_state.time_text, time_color_for(b));

    // ---- Weather scroll (FreeSans9pt7b_mod) ----------------------------
    if (!g_state.hide_weather) {
        int64_t now_us = esp_timer_get_time();
        int dx = (int)(((now_us - s_scroll_t0_us) *
                        SCROLL_SPEED_PX_PER_S) / 1000000);
        int scroll_x = s_scroll_start_x - dx;
        gfx_draw_string(&FreeSans9pt7b, scroll_x, 29,
                        g_state.weather_text, weather_color_for(b));
        int width_px = gfx_text_width(&FreeSans9pt7b, g_state.weather_text);
        if (scroll_x + width_px < 0) {
            s_scroll_start_x = CB_MATRIX_WIDTH - 2;
            s_scroll_t0_us = now_us;
        }
    } else {
        // While hidden, reset baseline so the message starts off-screen
        // when the user toggles weather back on.
        s_scroll_start_x = CB_MATRIX_WIDTH - 2;
        s_scroll_t0_us = esp_timer_get_time();
    }

    // ---- Status pixels --------------------------------------------------
    if (!g_state.hide_status_leds) {
        const struct {
            int row;
            bool ok;
        } leds[5] = {
            { 0, g_state.wifi_connected },
            { 1, g_state.weather_ok },
            { 2, g_state.ntp_synced },
            { 3, g_state.rtc_present },
            { 4, g_state.ota_ready },
        };
        for (int i = 0; i < 5; i++) {
            uint8_t r = leds[i].ok ? 0x00 : 0x78;
            uint8_t g = leds[i].ok ? 0x78 : 0x00;
            panel_set_pixel(0, leds[i].row, r, g, 0);
        }
    }

    panel_flip();
}

static void task(void *arg)
{
    (void)arg;
    // ~30 Hz redraw. With time-based scroll the rate only affects
    // smoothness, not speed. Going much higher means we clear+repaint
    // the back buffer more often than the panel can scan it out, which
    // raises the chance the DMA engine catches a half-updated frame
    // and shows up as edge-column shimmer on static glyphs.
    const TickType_t period = pdMS_TO_TICKS(33);
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        display_render();
        vTaskDelayUntil(&last, period);
    }
}

void display_start_task(void)
{
    // Pin to core 1 (APP_CPU) and bump priority so the WiFi/lwIP IRQs
    // on core 0 cannot starve the per-frame redraw. The mrcodetastic
    // I2S DMA refresh itself runs hands-off in hardware; what we are
    // protecting is the back-buffer fill + flipDMABuffer() cadence.
    xTaskCreatePinnedToCore(task, "display", 4096, NULL,
                            10, NULL, 1 /* APP_CPU */);
}
