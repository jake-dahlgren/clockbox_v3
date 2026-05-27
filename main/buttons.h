// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

// Initializes input pins for the three user buttons.
void buttons_init(void);

// Returns the raw, debounced state of BUTTON_FOUR (used at boot to enter
// "wait for WiFi" debug mode). True = pressed.
bool buttons_boot_button_pressed(void);

// Start a background polling task that updates g_state based on edge presses:
//   BUTTON_FOUR  -> cycle brightness 5..1
//   BUTTON_THREE -> toggle hide_status_leds
//   BUTTON_TWO   -> toggle hide_weather
void buttons_start_task(void);
