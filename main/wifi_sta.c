// SPDX-License-Identifier: MIT
//
// Multi-network WiFi manager + SoftAP provisioning fallback.
//
// State machine (single background task):
//
//   INIT -> STA_TRYING -> (success) -> STA_CONNECTED
//                      \> (all slots failed) -> AP_PROVISION
//
//   STA_CONNECTED: driver auto-reconnects. On STA_DISCONNECTED we retry
//                  the same slot a few times, then walk the rest of the
//                  list, then drop to AP_PROVISION.
//
//   AP_PROVISION: WIFI_MODE_APSTA, open AP on channel 1. Every
//                 AP_RESCAN_PERIOD_MS we scan in the background; if any
//                 known SSID appears we tear down the AP and reconnect.
//
// wifi_mgr_notify_changed() (called from /api/wifi POST) interrupts the
// current state by signaling the task: in AP_PROVISION it triggers an
// immediate STA attempt; in STA_CONNECTED it is a no-op (driver keeps
// the live association regardless of slot edits unless the user
// explicitly forgot the active slot, which we handle on the next
// disconnect).

#include "wifi_sta.h"

#include <string.h>

#include "app_state.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "settings.h"

static const char *TAG = "wifi";

#define WIFI_CONNECTED_BIT  BIT0
#define WIFI_FAIL_BIT       BIT1
#define WIFI_NOTIFY_BIT     BIT2
#define WIFI_STARTED_BIT    BIT3

#define STA_TRY_TIMEOUT_MS      15000
#define AP_RESCAN_PERIOD_MS     60000
#define STA_RETRY_BEFORE_NEXT   3

static EventGroupHandle_t s_events;
static esp_netif_t       *s_sta_netif;
static esp_netif_t       *s_ap_netif;
static bool               s_task_started;
static bool               s_force_ap_initial;

// True while the manager task is mid-connect on a specific slot. Lets
// us route STA_DISCONNECTED into the right place (per-attempt failure vs
// post-association drop).
static volatile bool s_connect_in_progress;
static volatile int  s_disconnect_reason;

static void on_wifi_event(void *arg, esp_event_base_t base,
                          int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        xEventGroupSetBits(s_events, WIFI_STARTED_BIT);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *evt = (wifi_event_sta_disconnected_t *)data;
        s_disconnect_reason = evt->reason;
        g_state.wifi_connected = false;
        g_state.wifi_active_ssid[0] = '\0';
        if (s_connect_in_progress) {
            xEventGroupSetBits(s_events, WIFI_FAIL_BIT);
        } else {
            // Mid-session drop: kick the driver to try the same AP again.
            // The manager task is still in "connected" mode and will fall
            // through to the slot walker only if reconnect keeps failing.
            ESP_LOGW(TAG, "disconnected (reason=%u) - retrying", evt->reason);
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *evt = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got ip: " IPSTR, IP2STR(&evt->ip_info.ip));
        g_state.wifi_connected = true;
        xEventGroupSetBits(s_events, WIFI_CONNECTED_BIT);
    }
}

// ---------------------------------------------------------------------------
// One-shot helpers
// ---------------------------------------------------------------------------

// Configure STA for the given slot and block up to STA_TRY_TIMEOUT_MS for
// an IP. Returns true on success.
static bool try_connect_slot(const cb_wifi_net_t *n)
{
    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid,     n->ssid,     sizeof(wc.sta.ssid)     - 1);
    strncpy((char *)wc.sta.password, n->password, sizeof(wc.sta.password) - 1);
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable    = true;
    wc.sta.pmf_cfg.required   = false;
    wc.sta.sae_pwe_h2e        = WPA3_SAE_PWE_BOTH;
    wc.sta.failure_retry_cnt  = 0;  // we drive retries from the task

    if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) return false;

    xEventGroupClearBits(s_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    s_connect_in_progress = true;
    s_disconnect_reason = 0;
    ESP_LOGI(TAG, "trying SSID \"%s\"", n->ssid);
    esp_wifi_connect();

    EventBits_t bits = xEventGroupWaitBits(
        s_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
        pdFALSE, pdFALSE, pdMS_TO_TICKS(STA_TRY_TIMEOUT_MS));

    s_connect_in_progress = false;

    if (bits & WIFI_CONNECTED_BIT) {
        strlcpy(g_state.wifi_active_ssid, n->ssid,
                sizeof(g_state.wifi_active_ssid));
        return true;
    }
    if (bits & WIFI_FAIL_BIT) {
        ESP_LOGW(TAG, "SSID \"%s\" failed (reason=%d)",
                 n->ssid, s_disconnect_reason);
    } else {
        ESP_LOGW(TAG, "SSID \"%s\" timed out", n->ssid);
        esp_wifi_disconnect();
    }
    return false;
}

// Walk all in_use slots once in slot order. Returns true if any joined.
static bool try_all_slots(void)
{
    const clockbox_settings_t *c = settings_get();
    for (int i = 0; i < CB_NUM_WIFI; ++i) {
        const cb_wifi_net_t *n = &c->wifi_nets[i];
        if (!n->in_use || !n->ssid[0]) continue;
        if (try_connect_slot(n)) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// AP mode
// ---------------------------------------------------------------------------

static void enter_ap_mode(void)
{
    ESP_LOGW(TAG, "entering AP provisioning mode (SSID \"%s\")",
             CONFIG_CLOCKBOX_AP_SSID);

    // Make sure STA is stopped from any prior associated state, then
    // switch the radio to APSTA so we can keep scanning for known SSIDs
    // while the AP is up.
    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));

    if (!s_ap_netif) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
    }

    wifi_config_t ap = { 0 };
    strlcpy((char *)ap.ap.ssid, CONFIG_CLOCKBOX_AP_SSID, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = strlen(CONFIG_CLOCKBOX_AP_SSID);
    ap.ap.channel = 1;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    ap.ap.max_connection = 4;
    ap.ap.beacon_interval = 100;

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    g_state.wifi_ap_mode = true;
    g_state.wifi_active_ssid[0] = '\0';
}

static void leave_ap_mode(void)
{
    ESP_LOGI(TAG, "leaving AP mode");
    g_state.wifi_ap_mode = false;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
}

// Scan from APSTA and return true if any of our saved in_use SSIDs is
// currently visible. We don't try to associate here; the caller does.
static bool any_known_ssid_visible(void)
{
    const clockbox_settings_t *c = settings_get();

    wifi_scan_config_t sc = { 0 };
    sc.show_hidden = false;
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return false;

    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    if (n == 0) return false;
    if (n > 32) n = 32;
    wifi_ap_record_t recs[32];
    esp_wifi_scan_get_ap_records(&n, recs);

    for (uint16_t i = 0; i < n; ++i) {
        for (int s = 0; s < CB_NUM_WIFI; ++s) {
            const cb_wifi_net_t *cf = &c->wifi_nets[s];
            if (!cf->in_use || !cf->ssid[0]) continue;
            if (strncmp((const char *)recs[i].ssid, cf->ssid,
                        sizeof(recs[i].ssid)) == 0) {
                return true;
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Manager task
// ---------------------------------------------------------------------------

static void manager_task(void *arg)
{
    (void)arg;

    // Wait briefly for the driver to fully start the STA interface so
    // the first esp_wifi_connect() isn't ignored.
    xEventGroupWaitBits(s_events, WIFI_STARTED_BIT,
                        pdFALSE, pdFALSE, pdMS_TO_TICKS(2000));

    // Initial bring-up: either jump straight to AP (boot-button held) or
    // attempt the saved slot list once. If both fail, fall through into
    // AP mode on the first iteration of the main loop.
    if (s_force_ap_initial) {
        enter_ap_mode();
    } else {
        (void)try_all_slots();
    }

    for (;;) {
        if (g_state.wifi_connected) {
            // STA happy. Block until either a real disconnect or a
            // settings-change notification. NOTE: do NOT call
            // try_all_slots() while connected -- esp_wifi_connect() on
            // the active SSID silently no-ops, and the 15s wait-then-
            // disconnect path in try_connect_slot() would tear down the
            // live association we just made.
            xEventGroupWaitBits(s_events, WIFI_NOTIFY_BIT,
                                pdTRUE, pdFALSE, pdMS_TO_TICKS(5000));
            if (!g_state.wifi_connected) {
                ESP_LOGW(TAG, "connection lost - re-walking slot list");
                if (!try_all_slots()) {
                    enter_ap_mode();
                }
            }
            continue;
        }

        if (g_state.wifi_ap_mode) {
            // AP_PROVISION: wait for a save notification or the rescan
            // period. On notification (or known SSID visible), attempt
            // STA. On success, drop the AP; on failure, stay in AP.
            EventBits_t bits = xEventGroupWaitBits(
                s_events, WIFI_NOTIFY_BIT,
                pdTRUE, pdFALSE, pdMS_TO_TICKS(AP_RESCAN_PERIOD_MS));

            bool try_now = (bits & WIFI_NOTIFY_BIT) || any_known_ssid_visible();
            if (!try_now) continue;

            ESP_LOGI(TAG, "attempting STA from AP mode");
            if (try_all_slots()) {
                leave_ap_mode();
                // Fall through to the next iteration; wifi_connected is
                // now true so we'll enter the connected-wait branch.
            } else {
                ESP_LOGW(TAG, "STA attempt from AP mode failed; staying in AP");
            }
            continue;
        }

        // Neither connected nor in AP: walk the slot list once more, and
        // if nothing works fall back to AP.
        if (!try_all_slots()) {
            enter_ap_mode();
        }
    }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void wifi_mgr_start(bool force_ap)
{
    if (s_task_started) return;
    s_task_started = true;

    s_events = xEventGroupCreate();
    s_force_ap_initial = force_ap;

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_sta_netif, settings_effective_hostname());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &on_wifi_event, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &on_wifi_event, NULL, NULL));

    // We must start in APSTA up front when force_ap, otherwise STA.
    if (force_ap) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    } else {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    (void)esp_wifi_set_ps(WIFI_PS_NONE);

    xTaskCreate(manager_task, "wifi_mgr", 4096, NULL, 5, NULL);
}

bool wifi_mgr_wait_connected(uint32_t timeout_ms)
{
    if (!s_events) return false;
    EventBits_t bits = xEventGroupWaitBits(
        s_events, WIFI_CONNECTED_BIT,
        pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    return (bits & WIFI_CONNECTED_BIT) != 0;
}

void wifi_mgr_notify_changed(void)
{
    if (s_events) xEventGroupSetBits(s_events, WIFI_NOTIFY_BIT);
}

esp_err_t wifi_mgr_scan(wifi_mgr_scan_entry_t *out, size_t max,
                        size_t *out_count)
{
    if (out_count) *out_count = 0;

    wifi_scan_config_t sc = { 0 };
    sc.show_hidden = false;
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK) return err;

    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    if (n == 0 || max == 0 || !out) return ESP_OK;

    if (n > 32) n = 32;
    wifi_ap_record_t recs[32];
    esp_wifi_scan_get_ap_records(&n, recs);

    size_t w = 0;
    for (uint16_t i = 0; i < n && w < max; ++i) {
        // Dedupe by SSID (keep strongest RSSI; records are RSSI-sorted).
        bool dup = false;
        for (size_t j = 0; j < w; ++j) {
            if (strncmp(out[j].ssid, (const char *)recs[i].ssid,
                        sizeof(out[j].ssid)) == 0) { dup = true; break; }
        }
        if (dup) continue;
        if (recs[i].ssid[0] == 0) continue;
        strlcpy(out[w].ssid, (const char *)recs[i].ssid, sizeof(out[w].ssid));
        out[w].rssi = recs[i].rssi;
        out[w].authmode = (uint8_t)recs[i].authmode;
        w++;
    }
    if (out_count) *out_count = w;
    return ESP_OK;
}
