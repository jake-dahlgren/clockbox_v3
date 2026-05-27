// SPDX-License-Identifier: MIT
#pragma once

// Configure LEDC channel for the piezo and play a square-wave tone of the
// given frequency for the given duration (blocking).
void piezo_init(void);
void piezo_tone(unsigned freq_hz, unsigned duration_ms);
