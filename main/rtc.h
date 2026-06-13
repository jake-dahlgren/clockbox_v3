// SPDX-License-Identifier: MIT
// External I2C real-time clock backup (DS3231 or PCF85263A).
//
// On boot we autoprobe both common addresses; if a chip is found, the
// system clock is seeded from it so the clock face is usable before SNTP
// (or with no WiFi at all). After every successful SNTP sync the RTC is
// re-written so the battery-backed time stays fresh.

#pragma once

#include <stdbool.h>
#include <time.h>

// Autoprobe the I2C bus for a supported RTC chip. If found, the system
// time is set from the RTC (provided the RTC's value looks plausible).
// Returns true if a chip was detected.
//
// Sets g_state.rtc_present.
bool ext_rtc_init(void);

// Write the current system time to the RTC. Used after each SNTP sync
// so that the battery-backed clock stays accurate.
//
// Sets g_state.rtc_updated on success.
bool ext_rtc_write_from_system(void);

// Read the RTC into `out` (UTC, struct tm). Returns false if no chip is
// present or the I2C transfer fails.
bool ext_rtc_read(struct tm *out);
