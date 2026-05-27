// SPDX-License-Identifier: MIT
#pragma once
#include "esp_err.h"

// Brings up the HTTP server hosting:
//   GET  /              - login page
//   GET  /serverIndex   - firmware upload page (HTTP Basic auth)
//   POST /update        - firmware upload (esp_ota_*)
//   GET  /colorPicker   - color picker that updates g_state.dynamic_color
//
// Also starts mDNS so the device is reachable at `<HOSTNAME>.local`.
esp_err_t web_ota_start(void);
