// SPDX-License-Identifier: MIT
#include "settings.h"

#include <string.h>

#include "app_state.h"
#include "esp_crc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "settings";

#define NVS_NAMESPACE  "cbox"
#define NVS_BLOB_KEY   "cfg"
#define DEBOUNCE_MS    5000

static clockbox_settings_t s_cfg;
static clockbox_settings_t s_last_written;
static bool                s_last_written_valid = false;
static SemaphoreHandle_t   s_lock;
static volatile int64_t    s_dirty_at_us = 0;   // 0 = clean
static bool                s_task_started = false;

static uint32_t compute_crc(const clockbox_settings_t *c)
{
    // CRC32 over all bytes except the trailing crc32 field itself.
    size_t n = offsetof(clockbox_settings_t, crc32);
    return esp_crc32_le(0, (const uint8_t *)c, n);
}

static void seed_defaults(clockbox_settings_t *c)
{
    memset(c, 0, sizeof(*c));
    c->magic   = CB_SETTINGS_MAGIC;
    c->version = CB_SETTINGS_VERSION;
    c->size    = sizeof(*c);

    c->brightness       = 5;
    c->display_mode     = CB_DISPLAY_TIME_WEATHER;
    c->hide_status_leds = 0;
    c->dynamic_color    = 0x0119;    // RGB565 ~ deep purple (matches v2)
    c->active_preset    = -1;

    // Seed location/TZ from Kconfig. CLOCKBOX_OWM_LOCATION is "City,ST,US"
    // historically; split out city+state if comma-separated, else dump whole
    // string into city.
    const char *loc = CONFIG_CLOCKBOX_OWM_LOCATION;
    const char *comma = strchr(loc, ',');
    if (comma) {
        size_t city_len = (size_t)(comma - loc);
        if (city_len >= sizeof(c->owm_city)) city_len = sizeof(c->owm_city) - 1;
        memcpy(c->owm_city, loc, city_len);
        c->owm_city[city_len] = '\0';
        // After the first comma, take up to next comma as state.
        const char *st = comma + 1;
        const char *comma2 = strchr(st, ',');
        size_t st_len = comma2 ? (size_t)(comma2 - st) : strlen(st);
        if (st_len >= sizeof(c->owm_state)) st_len = sizeof(c->owm_state) - 1;
        memcpy(c->owm_state, st, st_len);
        c->owm_state[st_len] = '\0';
    } else {
        strlcpy(c->owm_city, loc, sizeof(c->owm_city));
        strlcpy(c->owm_state, "", sizeof(c->owm_state));
    }

    strlcpy(c->posix_tz, CONFIG_CLOCKBOX_POSIX_TZ, sizeof(c->posix_tz));
    strlcpy(c->tz_id, "Default", sizeof(c->tz_id));

    // v3: hostname + OWM API key are now persisted; seed from Kconfig so
    // a freshly-flashed device behaves the same as before.
    strlcpy(c->hostname,    CONFIG_CLOCKBOX_HOSTNAME,    sizeof(c->hostname));
    strlcpy(c->owm_api_key, CONFIG_CLOCKBOX_OWM_API_KEY, sizeof(c->owm_api_key));

    // v4: configurable weather scroll fields; default mask matches the
    // pre-configurable behavior (temp, description, feels-like, wind).
    c->weather_fields = CB_WX_DEFAULT_FIELDS;

    // v5: auto-config defaults. TZ auto-detect is on by default so a
    // freshly-flashed device picks the right zone without menuconfig;
    // location auto-detect is OFF by default until the user opts in
    // (it overwrites city/state). Country defaults to US to preserve
    // the v4 behavior of the OWM URL.
    c->auto_tz       = 1;
    c->auto_location = 0;
    strlcpy(c->owm_country, "US", sizeof(c->owm_country));
    c->owm_lat = 0.0;
    c->owm_lon = 0.0;

    // Seed WiFi slot 0 from compile-time Kconfig so the device can join the
    // user's network on first flash without needing the on-device setup
    // page. Empty SSID -> no seed (device will boot straight to AP-mode
    // provisioning).
    const char *kc_ssid = CONFIG_CLOCKBOX_WIFI_SSID;
    if (kc_ssid && kc_ssid[0]) {
        strlcpy(c->wifi_nets[0].ssid,     kc_ssid,
                sizeof(c->wifi_nets[0].ssid));
        strlcpy(c->wifi_nets[0].password, CONFIG_CLOCKBOX_WIFI_PASSWORD,
                sizeof(c->wifi_nets[0].password));
        c->wifi_nets[0].in_use = 1;
    }

    // All alarms disabled, presets blank.
}

void settings_load(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open failed (%s); using defaults",
                 esp_err_to_name(err));
        seed_defaults(&s_cfg);
        return;
    }

    // Read whatever is on disk into a small staging buffer big enough for
    // either v1 or v2. The blob is read with the actual stored size, so
    // nvs_get_blob fails-loud if we under-allocate; v2 is the larger of
    // the two so sizing for v2 is sufficient.
    uint8_t buf[sizeof(clockbox_settings_t)];
    memset(buf, 0, sizeof(buf));
    size_t sz = sizeof(buf);
    err = nvs_get_blob(h, NVS_BLOB_KEY, buf, &sz);
    nvs_close(h);

    // Fast path: blob is current version and passes CRC -> use as-is.
    clockbox_settings_t *tmp = (clockbox_settings_t *)buf;
    bool ok_cur = (err == ESP_OK)
              && (sz == sizeof(*tmp))
              && (tmp->magic == CB_SETTINGS_MAGIC)
              && (tmp->version == CB_SETTINGS_VERSION)
              && (tmp->size == sizeof(*tmp))
              && (tmp->crc32 == compute_crc(tmp));
    if (ok_cur) {
        memcpy(&s_cfg, tmp, sizeof(s_cfg));
        memcpy(&s_last_written, tmp, sizeof(s_last_written));
        s_last_written_valid = true;
        ESP_LOGI(TAG, "settings loaded (v%u)", s_cfg.version);
        return;
    }

    // v4 migration: blob ends at weather_fields+crc32 (i.e. exactly the
    // tail size_t difference between v4 and v5). Validate the v4 CRC,
    // copy the v4 prefix (everything up to and including weather_fields)
    // verbatim, and seed the new v5 fields.
    {
        const size_t v4_size =
            offsetof(clockbox_settings_t, auto_tz) + sizeof(s_cfg.crc32);
        if (err == ESP_OK && sz == v4_size) {
            uint16_t stored_ver, stored_sz;
            uint32_t stored_magic, stored_crc;
            memcpy(&stored_magic, buf + offsetof(clockbox_settings_t, magic),   sizeof(stored_magic));
            memcpy(&stored_ver,   buf + offsetof(clockbox_settings_t, version), sizeof(stored_ver));
            memcpy(&stored_sz,    buf + offsetof(clockbox_settings_t, size),    sizeof(stored_sz));
            memcpy(&stored_crc,   buf + (v4_size - sizeof(uint32_t)),           sizeof(stored_crc));
            uint32_t calc_crc = esp_crc32_le(0, buf, v4_size - sizeof(uint32_t));
            if (stored_magic == CB_SETTINGS_MAGIC && stored_ver == 4 &&
                stored_sz == v4_size && stored_crc == calc_crc) {
                memset(&s_cfg, 0, sizeof(s_cfg));
                // Copy up to (but not including) auto_tz; this includes
                // the v4 trailing weather_fields field.
                memcpy(&s_cfg, buf, offsetof(clockbox_settings_t, auto_tz));
                s_cfg.auto_tz       = 1;
                s_cfg.auto_location = 0;
                strlcpy(s_cfg.owm_country, "US", sizeof(s_cfg.owm_country));
                s_cfg.owm_lat = 0.0;
                s_cfg.owm_lon = 0.0;
                s_cfg.magic   = CB_SETTINGS_MAGIC;
                s_cfg.version = CB_SETTINGS_VERSION;
                s_cfg.size    = sizeof(s_cfg);
                s_dirty_at_us = esp_timer_get_time();
                ESP_LOGI(TAG, "migrated settings v4 -> v5");
                return;
            }
        }
    }

    // v3 migration: blob is exactly one trailing uint32_t (weather_fields)
    // shorter than the v4 layout. Validate the v3 CRC, copy the prefix
    // verbatim, and seed weather_fields from the default mask so behavior
    // is byte-identical to the pre-configurable scroll.
    {
        const size_t v3_size =
            offsetof(clockbox_settings_t, weather_fields) + sizeof(s_cfg.crc32);
        if (err == ESP_OK && sz == v3_size) {
            uint16_t stored_ver, stored_sz;
            uint32_t stored_magic, stored_crc;
            memcpy(&stored_magic, buf + offsetof(clockbox_settings_t, magic),   sizeof(stored_magic));
            memcpy(&stored_ver,   buf + offsetof(clockbox_settings_t, version), sizeof(stored_ver));
            memcpy(&stored_sz,    buf + offsetof(clockbox_settings_t, size),    sizeof(stored_sz));
            memcpy(&stored_crc,   buf + (v3_size - sizeof(uint32_t)),           sizeof(stored_crc));
            uint32_t calc_crc = esp_crc32_le(0, buf, v3_size - sizeof(uint32_t));
            if (stored_magic == CB_SETTINGS_MAGIC && stored_ver == 3 &&
                stored_sz == v3_size && stored_crc == calc_crc) {
                memset(&s_cfg, 0, sizeof(s_cfg));
                // Copy everything up to (but not including) weather_fields.
                // _pad2 stays zeroed exactly as on disk.
                memcpy(&s_cfg, buf, offsetof(clockbox_settings_t, weather_fields));
                s_cfg.weather_fields = CB_WX_DEFAULT_FIELDS;
                // v5 tail.
                s_cfg.auto_tz       = 1;
                s_cfg.auto_location = 0;
                strlcpy(s_cfg.owm_country, "US", sizeof(s_cfg.owm_country));
                s_cfg.owm_lat = 0.0;
                s_cfg.owm_lon = 0.0;
                s_cfg.magic   = CB_SETTINGS_MAGIC;
                s_cfg.version = CB_SETTINGS_VERSION;
                s_cfg.size    = sizeof(s_cfg);
                s_dirty_at_us = esp_timer_get_time();
                ESP_LOGI(TAG, "migrated settings v3 -> v5 (alarms/presets/wifi/api-key preserved)");
                return;
            }
        }
    }

    // v2 migration: blob is smaller than v3 because it lacks the trailing
    // hostname/owm_api_key fields. Compute the v2 logical size as
    // offsetof(hostname) + sizeof(crc32) and validate using the v2 CRC
    // (which only covered bytes up to its own trailing crc32).
    {
        const size_t v2_size =
            offsetof(clockbox_settings_t, hostname) + sizeof(s_cfg.crc32);
        if (err == ESP_OK && sz == v2_size) {
            uint16_t stored_ver, stored_sz;
            uint32_t stored_magic, stored_crc;
            memcpy(&stored_magic, buf + offsetof(clockbox_settings_t, magic),   sizeof(stored_magic));
            memcpy(&stored_ver,   buf + offsetof(clockbox_settings_t, version), sizeof(stored_ver));
            memcpy(&stored_sz,    buf + offsetof(clockbox_settings_t, size),    sizeof(stored_sz));
            memcpy(&stored_crc,   buf + (v2_size - sizeof(uint32_t)),           sizeof(stored_crc));
            uint32_t calc_crc = esp_crc32_le(0, buf, v2_size - sizeof(uint32_t));
            if (stored_magic == CB_SETTINGS_MAGIC && stored_ver == 2 &&
                stored_sz == v2_size && stored_crc == calc_crc) {
                memset(&s_cfg, 0, sizeof(s_cfg));
                // Copy the v2 prefix (everything up to but not including the
                // newly-added hostname field) verbatim.
                memcpy(&s_cfg, buf, offsetof(clockbox_settings_t, hostname));
                // Seed new v3 fields from Kconfig defaults.
                strlcpy(s_cfg.hostname,    CONFIG_CLOCKBOX_HOSTNAME,
                        sizeof(s_cfg.hostname));
                strlcpy(s_cfg.owm_api_key, CONFIG_CLOCKBOX_OWM_API_KEY,
                        sizeof(s_cfg.owm_api_key));
                s_cfg.weather_fields = CB_WX_DEFAULT_FIELDS;
                s_cfg.auto_tz       = 1;
                s_cfg.auto_location = 0;
                strlcpy(s_cfg.owm_country, "US", sizeof(s_cfg.owm_country));
                s_cfg.owm_lat = 0.0;
                s_cfg.owm_lon = 0.0;
                s_cfg.magic   = CB_SETTINGS_MAGIC;
                s_cfg.version = CB_SETTINGS_VERSION;
                s_cfg.size    = sizeof(s_cfg);
                s_dirty_at_us = esp_timer_get_time();
                ESP_LOGI(TAG, "migrated settings v2 -> v5 (alarms/presets/wifi preserved)");
                return;
            }
        }
    }

    // v1 migration: stored blob is smaller (no wifi_nets, no hostname,
    // no api_key), version is 1, and its CRC32 is computed over
    // (sz - 4) bytes. Preserve user data (alarms, presets, location,
    // color, etc.), seed wifi slot 0 + hostname + api_key from Kconfig,
    // then schedule a rewrite as v3.
    const size_t v1_size =
        offsetof(clockbox_settings_t, wifi_nets) + sizeof(s_cfg.crc32);
    if (err == ESP_OK && sz == v1_size) {
        uint16_t stored_ver, stored_sz;
        uint32_t stored_magic, stored_crc;
        memcpy(&stored_magic, buf + offsetof(clockbox_settings_t, magic),   sizeof(stored_magic));
        memcpy(&stored_ver,   buf + offsetof(clockbox_settings_t, version), sizeof(stored_ver));
        memcpy(&stored_sz,    buf + offsetof(clockbox_settings_t, size),    sizeof(stored_sz));
        memcpy(&stored_crc,   buf + (v1_size - sizeof(uint32_t)),           sizeof(stored_crc));
        uint32_t calc_crc = esp_crc32_le(0, buf, v1_size - sizeof(uint32_t));

        if (stored_magic == CB_SETTINGS_MAGIC && stored_ver == 1 &&
            stored_sz == v1_size && stored_crc == calc_crc) {
            // Copy the prefix (everything up to and including presets) from
            // the v1 blob, then fill in the v3 tail.
            const size_t prefix = offsetof(clockbox_settings_t, wifi_nets);
            memset(&s_cfg, 0, sizeof(s_cfg));
            memcpy(&s_cfg, buf, prefix);
            // Seed wifi_nets[0] from Kconfig (same logic as seed_defaults()).
            const char *kc_ssid = CONFIG_CLOCKBOX_WIFI_SSID;
            if (kc_ssid && kc_ssid[0]) {
                strlcpy(s_cfg.wifi_nets[0].ssid, kc_ssid,
                        sizeof(s_cfg.wifi_nets[0].ssid));
                strlcpy(s_cfg.wifi_nets[0].password, CONFIG_CLOCKBOX_WIFI_PASSWORD,
                        sizeof(s_cfg.wifi_nets[0].password));
                s_cfg.wifi_nets[0].in_use = 1;
            }
            strlcpy(s_cfg.hostname,    CONFIG_CLOCKBOX_HOSTNAME,
                    sizeof(s_cfg.hostname));
            strlcpy(s_cfg.owm_api_key, CONFIG_CLOCKBOX_OWM_API_KEY,
                    sizeof(s_cfg.owm_api_key));
            s_cfg.weather_fields = CB_WX_DEFAULT_FIELDS;
            s_cfg.auto_tz       = 1;
            s_cfg.auto_location = 0;
            strlcpy(s_cfg.owm_country, "US", sizeof(s_cfg.owm_country));
            s_cfg.owm_lat = 0.0;
            s_cfg.owm_lon = 0.0;
            s_cfg.magic   = CB_SETTINGS_MAGIC;
            s_cfg.version = CB_SETTINGS_VERSION;
            s_cfg.size    = sizeof(s_cfg);
            // Force flush -> blob becomes v4 on disk on next debounce tick.
            s_dirty_at_us = esp_timer_get_time();
            ESP_LOGI(TAG, "migrated settings v1 -> v5 (alarms/presets preserved)");
            return;
        }
    }

    ESP_LOGW(TAG, "stored settings invalid (err=%s sz=%u); seeding defaults",
             esp_err_to_name(err), (unsigned)sz);
    seed_defaults(&s_cfg);
    // Force a write on next debounce so the blob is initialized.
    s_dirty_at_us = esp_timer_get_time();
}

const clockbox_settings_t *settings_get(void)      { return &s_cfg; }
clockbox_settings_t       *settings_get_mut(void)  { return &s_cfg; }

void settings_mark_dirty(void)
{
    s_dirty_at_us = esp_timer_get_time();
}

void settings_apply_to_state(void)
{
    g_state.brightness       = s_cfg.brightness ? s_cfg.brightness : 5;
    g_state.display_mode     = (display_mode_t)s_cfg.display_mode;
    g_state.hide_status_leds = s_cfg.hide_status_leds != 0;
    g_state.dynamic_color    = s_cfg.dynamic_color;
}

static void flush_to_nvs(void)
{
    s_cfg.magic   = CB_SETTINGS_MAGIC;
    s_cfg.version = CB_SETTINGS_VERSION;
    s_cfg.size    = sizeof(s_cfg);
    s_cfg.crc32   = compute_crc(&s_cfg);

    if (s_last_written_valid &&
        memcmp(&s_cfg, &s_last_written, sizeof(s_cfg)) == 0) {
        return;  // no-op write avoided
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_blob(h, NVS_BLOB_KEY, &s_cfg, sizeof(s_cfg));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs write: %s", esp_err_to_name(err));
        return;
    }
    memcpy(&s_last_written, &s_cfg, sizeof(s_last_written));
    s_last_written_valid = true;
    ESP_LOGI(TAG, "settings saved (%u bytes)", (unsigned)sizeof(s_cfg));
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        int64_t when = s_dirty_at_us;
        if (when == 0) continue;
        int64_t now = esp_timer_get_time();
        if ((now - when) < (int64_t)DEBOUNCE_MS * 1000) continue;
        // Clear before writing so a change during the write isn't missed.
        s_dirty_at_us = 0;
        flush_to_nvs();
    }
}

void settings_start_task(void)
{
    if (s_task_started) return;
    s_task_started = true;
    xTaskCreate(task, "settings", 4096, NULL, 3, NULL);
}

const char *settings_effective_hostname(void)
{
    if (s_cfg.hostname[0]) return s_cfg.hostname;
    return CONFIG_CLOCKBOX_HOSTNAME;
}

const char *settings_effective_owm_api_key(void)
{
    if (s_cfg.owm_api_key[0]) return s_cfg.owm_api_key;
    return CONFIG_CLOCKBOX_OWM_API_KEY;
}

void settings_factory_reset(void)
{
    ESP_LOGW(TAG, "factory reset: erasing NVS and rebooting");
    // Erase our namespace; if that fails fall back to a full NVS erase.
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    } else {
        nvs_flash_erase();
    }
    // Give the log a moment to drain, then reboot.
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}
