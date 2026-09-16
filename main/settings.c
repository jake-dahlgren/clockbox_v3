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
#include "mbedtls/sha256.h"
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

static void mark_dirty_now(void)
{
    int64_t now = esp_timer_get_time();
    s_dirty_at_us = (now != 0) ? now : 1;
}

static bool stored_blob_header_crc_ok(const uint8_t *buf, size_t sz,
                                      uint16_t *stored_ver)
{
    if (sz < offsetof(clockbox_settings_t, size) + sizeof(uint16_t) ||
        sz < sizeof(uint32_t)) {
        return false;
    }

    uint32_t magic, stored_crc;
    uint16_t ver, stored_sz;
    memcpy(&magic,      buf + offsetof(clockbox_settings_t, magic),   sizeof(magic));
    memcpy(&ver,        buf + offsetof(clockbox_settings_t, version), sizeof(ver));
    memcpy(&stored_sz,  buf + offsetof(clockbox_settings_t, size),    sizeof(stored_sz));
    memcpy(&stored_crc, buf + (sz - sizeof(stored_crc)),              sizeof(stored_crc));

    uint32_t calc_crc = esp_crc32_le(0, buf, sz - sizeof(uint32_t));
    if (magic != CB_SETTINGS_MAGIC || stored_sz != sz || stored_crc != calc_crc) {
        return false;
    }

    if (stored_ver) *stored_ver = ver;
    return true;
}

static void hash_web_auth_password(const char *password,
                                   uint8_t out[CB_WEB_AUTH_SHA256_LEN])
{
    memset(out, 0, CB_WEB_AUTH_SHA256_LEN);
    if (!password) password = "";
    (void)mbedtls_sha256((const unsigned char *)password, strlen(password),
                         out, 0);
}

static void seed_web_auth_defaults(clockbox_settings_t *c)
{
    c->web_auth_required = 0;
    strlcpy(c->web_auth_username, CONFIG_CLOCKBOX_OTA_USERNAME,
            sizeof(c->web_auth_username));
    hash_web_auth_password(CONFIG_CLOCKBOX_OTA_PASSWORD,
                           c->web_auth_password_sha256);
    memset(c->_pad4, 0, sizeof(c->_pad4));
    c->web_auth_remember_seconds = CB_WEB_AUTH_REMEMBER_DEFAULT_SECONDS;
}

static bool web_auth_fields_are_empty(const clockbox_settings_t *c)
{
    if (c->web_auth_required || c->web_auth_username[0]) return false;
    for (size_t i = 0; i < sizeof(c->web_auth_password_sha256); ++i) {
        if (c->web_auth_password_sha256[i] != 0) return false;
    }
    return true;
}

static bool migrate_v5_or_v6_to_current(const uint8_t *buf, size_t sz,
                                        uint16_t stored_ver)
{
    const size_t v5_size =
        offsetof(clockbox_settings_t, web_auth_required) + sizeof(uint32_t);
    const size_t v6_size =
        offsetof(clockbox_settings_t, web_auth_remember_seconds) + sizeof(uint32_t);

    memset(&s_cfg, 0, sizeof(s_cfg));

    if (stored_ver == 5 && sz == v5_size) {
        memcpy(&s_cfg, buf, offsetof(clockbox_settings_t, web_auth_required));
        seed_web_auth_defaults(&s_cfg);
    } else if ((stored_ver == 5 || stored_ver == 6) && sz == v6_size) {
        // v6 ends where v7's remember duration begins. Also accept
        // development blobs written with the v6 layout but a v5 version.
        memcpy(&s_cfg, buf,
               offsetof(clockbox_settings_t, web_auth_remember_seconds));
        if (web_auth_fields_are_empty(&s_cfg)) {
            seed_web_auth_defaults(&s_cfg);
        } else {
            s_cfg.web_auth_remember_seconds =
                CB_WEB_AUTH_REMEMBER_DEFAULT_SECONDS;
        }
    } else {
        ESP_LOGW(TAG, "unsupported settings v%u size (%u, expected %u or %u)",
                 stored_ver, (unsigned)sz, (unsigned)v5_size,
                 (unsigned)v6_size);
        return false;
    }

    s_cfg.magic   = CB_SETTINGS_MAGIC;
    s_cfg.version = CB_SETTINGS_VERSION;
    s_cfg.size    = sizeof(s_cfg);
    mark_dirty_now();
    ESP_LOGI(TAG, "migrated settings v%u -> v%u", stored_ver,
             CB_SETTINGS_VERSION);
    return true;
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

    // v6: optional settings-page auth is off by default, but the credential
    // pair is pre-seeded from the existing OTA Kconfig defaults. OTA always
    // requires this pair. v7 adds the default remembered-device duration.
    seed_web_auth_defaults(c);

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

    // Read whatever is on disk into a staging buffer big enough for the
    // current layout. The blob is read with the actual stored size so the
    // v5 migration can validate the previous supported struct length.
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

    // Earliest supported stored layout is v5. Migrations from v4 and earlier
    // were intentionally removed once all known devices had reached v5+.
    uint16_t stored_ver = 0;
    if (err == ESP_OK && stored_blob_header_crc_ok(buf, sz, &stored_ver)) {
        if ((stored_ver == 5 || stored_ver == 6) &&
            migrate_v5_or_v6_to_current(buf, sz, stored_ver)) {
            return;
        }

        if (stored_ver < CB_SETTINGS_EARLIEST_SUPPORTED_VERSION) {
            ESP_LOGW(TAG, "settings v%u is no longer supported; earliest supported is v%u",
                     stored_ver, CB_SETTINGS_EARLIEST_SUPPORTED_VERSION);
        } else {
            ESP_LOGW(TAG, "unsupported settings version v%u", stored_ver);
        }
    }

    ESP_LOGW(TAG, "stored settings invalid (err=%s sz=%u); seeding defaults",
             esp_err_to_name(err), (unsigned)sz);
    seed_defaults(&s_cfg);
    // Force a write on next debounce so the blob is initialized.
    mark_dirty_now();
}

const clockbox_settings_t *settings_get(void)      { return &s_cfg; }
clockbox_settings_t       *settings_get_mut(void)  { return &s_cfg; }

void settings_mark_dirty(void)
{
    mark_dirty_now();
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
