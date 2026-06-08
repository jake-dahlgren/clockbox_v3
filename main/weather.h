// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Fetch current weather from OpenWeatherMap; on success, formats a scroll
// string into `g_state.weather_text` and sets `g_state.weather_ok = true`.
// Returns true on successful fetch + parse.
bool weather_update(void);

// Re-render the scroll string from the most recently fetched OWM response
// using the current settings_get()->weather_fields mask. No-op (returns
// false) until at least one successful weather_update() has occurred.
// Safe to call from any task; uses a small internal mutex.
bool weather_render(void);

// UI-facing catalog of selectable scroll fields. The web layer enumerates
// this to build the Weather tab without hardcoding the list client-side.
typedef struct {
    uint8_t     bit;        // matches cb_wx_bit_t value in settings.h
    const char *id;         // stable short id (uppercase, never changes)
    const char *label;      // user-facing label
} weather_field_info_t;

size_t                       weather_field_catalog_len(void);
const weather_field_info_t  *weather_field_catalog_get(size_t idx);
