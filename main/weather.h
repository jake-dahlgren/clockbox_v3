// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

// Fetch current weather from OpenWeatherMap; on success, formats a scroll
// string into `g_state.weather_text` and sets `g_state.weather_ok = true`.
// Returns true on successful fetch + parse.
bool weather_update(void);
