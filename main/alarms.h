// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_state.h"

// Initialize the alarms subsystem. Safe to call before settings_load(),
// but the firing logic only matches against the in-RAM settings blob, so
// call this after settings_load() in practice.
void alarms_init(void);

// Start the background polling task (~1 Hz). Idempotent.
void alarms_start_task(void);

// Dismiss the currently-firing alarm, silencing the piezo and clearing
// the on-screen overlay. Safe to call when no alarm is active (no-op).
void alarms_dismiss(void);
