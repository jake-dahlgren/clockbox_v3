// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

// Multi-network WiFi manager.
//
// Iterates over the saved network slots in settings.wifi_nets[], trying
// each in slot order. If none can be joined within their per-slot
// timeout, the device falls back to a SoftAP "provisioning" mode that
// broadcasts the configured CONFIG_CLOCKBOX_AP_SSID as an open network,
// lets the user enter credentials through the web UI, and periodically
// rescans for known SSIDs so it can transition back to STA without a
// reboot.

// Start the WiFi manager task. Non-blocking. Idempotent.
// If force_ap is true, skip the initial STA attempt and go straight to
// AP provisioning mode (used when the boot button is held).
void wifi_mgr_start(bool force_ap);

// Block up to timeout_ms for STA association (got IP). Returns true if
// connected, false on timeout. Safe to call from app_main for boot
// ordering of SNTP / weather; the manager keeps running either way.
bool wifi_mgr_wait_connected(uint32_t timeout_ms);

// Re-evaluate the saved network list (call after /api/wifi POST).
void wifi_mgr_notify_changed(void);

typedef struct {
    char    ssid[33];
    int8_t  rssi;
    uint8_t authmode;
} wifi_mgr_scan_entry_t;

// One-shot scan. Pass max=0 to just trigger and discard results. Blocks
// for the duration of the scan (~2-3 s).
esp_err_t wifi_mgr_scan(wifi_mgr_scan_entry_t *out, size_t max,
                        size_t *out_count);
