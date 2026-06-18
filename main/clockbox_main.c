// SPDX-License-Identifier: MIT
//
// Clockbox v3 - ESP-IDF main entry point.
//
// This is the ESP-IDF port of the original Arduino sketch (clockbox_v2.ino).
// Functionality mapping:
//
//   Arduino sketch                          ESP-IDF module
//   --------------                          --------------
//   WiFi.begin/reconnect                    wifi_sta.c
//   configTime + getLocalTime               time_sync.c (SNTP)
//   HTTPClient + ArduinoJson (weather)      weather.c   (esp_http_client + cJSON)
//   pinMode / digitalRead buttons           buttons.c
//   tone(PIEZO, ...)                        piezo.c     (LEDC PWM)
//   Adafruit_Protomatter display            display.c   (STUB - see file)
//   WebServer + Update.h (OTA)              web_ota.c   (esp_http_server + esp_ota_ops)
//   RTCx I2C RTC                            NOT YET PORTED - SNTP-only for now
//

#include "app_state.h"
#include "alarms.h"
#include "board_pins.h"
#include "buttons.h"
#include "display.h"
#include "esp_event.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "geo_ip.h"
#include "nvs_flash.h"
#include "piezo.h"
#include "rtc.h"
#include "settings.h"
#include "time_sync.h"
#include "tz_table.h"
#include "weather.h"
#include "web_ota.h"
#include "wifi_sta.h"

#include <string.h>

static const char *TAG = "main";

clockbox_state_t g_state;

// Push fresh wall time into the RTC after every successful SNTP sync.
static void on_sntp_sync(void)
{
    ext_rtc_write_from_system();
}

// Apply the result of a successful geo-IP lookup according to the
// user's auto_tz / auto_location flags. Returns true if anything in the
// settings blob actually changed.
static bool apply_geo_to_settings(const cb_geo_result_t *g,
                                  bool *out_tz_changed,
                                  bool *out_loc_changed)
{
    *out_tz_changed  = false;
    *out_loc_changed = false;

    clockbox_settings_t *s = settings_get_mut();
    bool dirty = false;

    if (s->auto_tz && g->iana[0]) {
        const cb_tz_entry_t *e = cb_tz_find_by_iana(g->iana);
        if (!e) {
            ESP_LOGW("geo", "IANA zone '%s' not in TZ table; leaving TZ alone",
                     g->iana);
        } else if (strcmp(s->posix_tz, e->posix) != 0 ||
                   strcmp(s->tz_id,    e->id)    != 0) {
            strlcpy(s->posix_tz, e->posix, sizeof(s->posix_tz));
            strlcpy(s->tz_id,    e->id,    sizeof(s->tz_id));
            *out_tz_changed = true;
            dirty = true;
        }
    }

    if (s->auto_location) {
        bool any = false;
        if (g->city[0] && strcmp(s->owm_city, g->city) != 0) {
            strlcpy(s->owm_city, g->city, sizeof(s->owm_city));
            any = true;
        }
        // region/state may be empty for some countries; only overwrite
        // when ipapi returned a value.
        if (g->region[0] && strcmp(s->owm_state, g->region) != 0) {
            strlcpy(s->owm_state, g->region, sizeof(s->owm_state));
            any = true;
        }
        if (g->country[0] && strcmp(s->owm_country, g->country) != 0) {
            strlcpy(s->owm_country, g->country, sizeof(s->owm_country));
            any = true;
        }
        if (g->lat != 0.0 && g->lat != s->owm_lat) {
            s->owm_lat = g->lat;
            any = true;
        }
        if (g->lon != 0.0 && g->lon != s->owm_lon) {
            s->owm_lon = g->lon;
            any = true;
        }
        if (any) {
            *out_loc_changed = true;
            dirty = true;
        }
    }

    if (dirty) settings_mark_dirty();
    return dirty;
}

static void geo_task(void *arg)
{
    (void)arg;
    // Re-poll every 24 hours; ipapi.co free tier is 1000/day so this is
    // trivially safe.
    const TickType_t POLL = pdMS_TO_TICKS(60 * 60 * 1000);
    // Wait for WiFi to be up before the first attempt.
    for (int i = 0; i < 120 && !g_state.wifi_connected; ++i) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    for (;;) {
        const clockbox_settings_t *s = settings_get();
        if (g_state.wifi_connected && (s->auto_tz || s->auto_location)) {
            cb_geo_result_t g;
            if (cb_geo_lookup(&g)) {
                bool tz_changed, loc_changed;
                if (apply_geo_to_settings(&g, &tz_changed, &loc_changed)) {
                    if (tz_changed)  time_sync_reapply_tz();
                    if (loc_changed) weather_update();
                }
            }
        }
        vTaskDelay(POLL);
    }
}

// One-shot task that polls periodic work items (weather refresh, etc.)
// so that we don't block app_main forever and can use vTaskDelay cleanly.
static void periodic_task(void *arg)
{
    (void)arg;
    const TickType_t WEATHER_INITIAL_RETRY = pdMS_TO_TICKS(30 * 1000);
    int last_minute = -1;
    int last_ten_minutes = -1;
    TickType_t last_weather_attempt = 0;
    bool weather_attempted = false;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        struct tm tm;
        if (!time_sync_localtime(&tm)) continue;

        if (tm.tm_min != last_minute) {
            last_minute = tm.tm_min;
            // Per-minute work hook (currently nothing - matches v2 minor tasks)
        }

        int ten_minutes = tm.tm_min / 10;
        bool periodic_weather_due = ten_minutes != last_ten_minutes;
        last_ten_minutes = ten_minutes;

        if (!g_state.wifi_connected) continue;

        TickType_t now = xTaskGetTickCount();
        bool initial_weather_due =
            !g_state.weather_ok &&
            (!weather_attempted ||
             (now - last_weather_attempt) >= WEATHER_INITIAL_RETRY);

        // Before the first successful response, retry promptly so a late
        // WiFi connection does not leave the fallback text up until the next
        // ten-minute boundary. After success, retain the normal slow cadence.
        if (initial_weather_due ||
            (g_state.weather_ok && periodic_weather_due)) {
            weather_update();
            last_weather_attempt = xTaskGetTickCount();
            weather_attempted = true;
        }
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "clockbox v3 starting");

    // NVS is required by esp_wifi.
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    // Load persistent settings before anything that reads them (display,
    // time_sync, weather, alarms). settings_apply_to_state() seeds the
    // live g_state fields from the stored blob.
    settings_load();
    settings_apply_to_state();
    settings_start_task();

    // Display before anything else so the user gets visible feedback.
    display_init();
    display_start_task();

    buttons_init();
    bool wifi_debug = buttons_boot_button_pressed();
    if (wifi_debug) {
        ESP_LOGW(TAG, "BUTTON_FOUR held at boot - forcing AP provisioning mode");
    }
    buttons_start_task();

    piezo_init();

    // Apply the POSIX TZ before any time source seeds the clock, so the
    // very first display refresh is already in local time.
    time_sync_apply_tz();

    // RTC (optional). If present and battery-backed, seeds the system
    // clock immediately so the clock face works before/without WiFi.
    ext_rtc_init();
    time_sync_set_callback(on_sntp_sync);

    // WiFi manager: walks saved network slots, falls back to a SoftAP
    // provisioning page when none can be joined. Non-blocking; we wait
    // briefly here so SNTP/weather kick off promptly when STA succeeds.
    wifi_mgr_start(wifi_debug);
    wifi_mgr_wait_connected(wifi_debug ? 0 : 15000);

    // Always start the web server: in STA mode it serves the full SPA at
    // <hostname>.local; in AP-provision mode it serves the lightweight
    // setup page at http://192.168.4.1/.
    web_ota_start();

    // SNTP polling is configured unconditionally; it idles harmlessly
    // when the network is down and will sync as soon as STA comes up
    // (including after a transition out of AP-provisioning mode).
    time_sync_start();

    if (!g_state.wifi_connected) {
        ESP_LOGW(TAG, "no wifi yet - SNTP deferred%s%s",
                 g_state.rtc_present ? " (clock served from RTC)" : "",
                 g_state.wifi_ap_mode ? " (AP provisioning active)" : "");
    }

    // Boot beep mirrors the v2 behavior (longer in debug mode).
    if (wifi_debug) {
        for (int i = 0; i < 3; ++i) { piezo_tone(1000, 150); vTaskDelay(pdMS_TO_TICKS(100)); }
    } else {
        piezo_tone(1000, 100);
    }

    xTaskCreate(periodic_task, "periodic", 4096, NULL, 4, NULL);
    xTaskCreate(geo_task,      "geo",      4096, NULL, 3, NULL);
    alarms_init();
    alarms_start_task();

    ESP_LOGI(TAG, "init done; free heap = %u bytes",
             (unsigned)esp_get_free_heap_size());
}
