// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <time.h>

// Apply the POSIX TZ from settings (falls back to CONFIG_CLOCKBOX_POSIX_TZ
// when the settings blob has not been populated). Safe to call before any
// time source is available, so that an RTC-seeded clock is also
// interpreted in local time.
void time_sync_apply_tz(void);

// Re-read TZ from settings and apply it. Used when the web UI updates the
// timezone setting at runtime.
void time_sync_reapply_tz(void);

// Callback invoked after each successful SNTP sync. The RTC module
// registers one of these to write fresh wall time back to hardware.
typedef void (*time_sync_cb_t)(void);
void time_sync_set_callback(time_sync_cb_t cb);

// Configure and start SNTP. Idempotent.
void time_sync_start(void);

// True once at least one successful SNTP sync has occurred.
bool time_sync_ready(void);

// Fill `out` with localtime. Returns false if the system clock has not
// been set from any source yet.
bool time_sync_localtime(struct tm *out);
