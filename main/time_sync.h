// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <time.h>

// Configure SNTP with the project's GMT/DST offsets and start syncing.
void time_sync_start(void);

// True once at least one successful sync has occurred.
bool time_sync_ready(void);

// Fill `out` with localtime. Returns false if no time is available.
bool time_sync_localtime(struct tm *out);
