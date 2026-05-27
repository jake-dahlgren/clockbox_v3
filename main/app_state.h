// SPDX-License-Identifier: MIT
// Shared runtime state for the clockbox application.

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool wifi_connected;
    bool ntp_synced;
    bool rtc_present;
    bool rtc_updated;
    bool weather_ok;
    bool ota_ready;

    // User-toggled display state
    bool hide_weather;
    bool hide_status_leds;
    uint8_t brightness;       // 1..5
    uint16_t dynamic_color;   // RGB565

    // Latest formatted strings (display module consumes)
    char weather_text[160];
    char time_text[16];
} clockbox_state_t;

// Global app state. Reads of individual fields are intentionally lock-free;
// writers should be the only producer per field.
extern clockbox_state_t g_state;
