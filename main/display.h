// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Display driver wrapper.
//
// NOTE: The HUB75 panel driver itself is intentionally STUBBED in this first
// pass. The clockbox_v2 firmware drove the panel with Adafruit_Protomatter,
// which is Arduino-only. For ESP-IDF the planned path is the
// `esp32_hub75_mb` managed component (a port of the popular
// ESP32-HUB75-MatrixPanel-I2S-DMA library). Adding it requires editing
// `main/idf_component.yml` and re-implementing the calls below against its
// C API.
//
// Until that lands, this module just logs what the display *would* render
// once per refresh, so the rest of the app can be brought up and validated.

void display_init(void);

// Called from the render task once per frame. Reads g_state and pushes a
// new frame to the panel (currently: emits a periodic ESP_LOG line).
void display_render(void);

// Start a FreeRTOS task that calls display_render() at ~33 Hz.
void display_start_task(void);
