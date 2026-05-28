// SPDX-License-Identifier: MIT
// Shared runtime state for the clockbox application.

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    CB_DISPLAY_TIME_WEATHER = 0, // time + scrolling weather (default)
    CB_DISPLAY_TIME_ONLY    = 1, // time only, centered
    CB_DISPLAY_TIME_DATE    = 2, // time + static date below
} display_mode_t;

typedef struct {
    bool wifi_connected;
    bool wifi_ap_mode;        // true while SoftAP provisioning is active
    bool ntp_synced;
    bool rtc_present;
    bool rtc_updated;
    bool weather_ok;
    bool ota_ready;

    // SSID currently associated in STA mode (empty when not connected).
    char wifi_active_ssid[33];

    // User-toggled display state
    display_mode_t display_mode;
    bool hide_status_leds;
    uint8_t brightness;       // 1..5
    uint16_t dynamic_color;   // RGB565

    // Alarm overlay state: when alarm_active is true the display module
    // scrolls alarm_message in place of the normal layout, and any button
    // press dismisses (without triggering its normal handler).
    bool alarm_active;
    char alarm_message[80];

    // Latest formatted strings (display module consumes)
    char weather_text[160];
    char time_text[16];
} clockbox_state_t;

// Global app state. Reads of individual fields are intentionally lock-free;
// writers should be the only producer per field.
extern clockbox_state_t g_state;
