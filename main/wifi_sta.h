// SPDX-License-Identifier: MIT
#pragma once
#include "esp_err.h"

// Start station-mode WiFi using configured SSID/password and block (with
// timeout) until either the connect succeeds or the timeout elapses.
// Driver continues to auto-reconnect after this returns.
esp_err_t wifi_sta_start(uint32_t connect_timeout_ms);
