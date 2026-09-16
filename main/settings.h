// SPDX-License-Identifier: MIT
//
// Persistent settings store. A single versioned blob is kept in NVS
// namespace "cbox" under key "cfg". Writes are debounced: callers mark
// settings dirty after mutating fields, and a low-priority task flushes
// to flash 5 seconds after the last change (and only if the bytes
// actually differ from what is already on disk) to limit flash wear.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_state.h"

#define CB_SETTINGS_MAGIC      0x4342424F  // 'OBBC' little-endian -> "CBBO"
#define CB_SETTINGS_VERSION    7
#define CB_SETTINGS_EARLIEST_SUPPORTED_VERSION 5
#define CB_NUM_ALARMS          7
#define CB_NUM_PRESETS         4
#define CB_NUM_WIFI            4
#define CB_ALARM_MSG_LEN       65   // 64 chars + NUL
#define CB_PRESET_NAME_LEN     16
#define CB_OWM_CITY_LEN        48
#define CB_OWM_STATE_LEN       8
#define CB_OWM_COUNTRY_LEN     4    // ISO 3166-1 alpha-2 + NUL (with pad)
#define CB_TZ_ID_LEN           32
#define CB_POSIX_TZ_LEN        48
#define CB_WIFI_SSID_LEN       33   // 32 chars + NUL (802.11 max)
#define CB_WIFI_PASS_LEN       65   // 64 chars + NUL (WPA2-PSK max)
#define CB_HOSTNAME_LEN        33   // 32 chars + NUL (DNS label max)
#define CB_OWM_API_KEY_LEN     48   // OWM keys are 32 hex chars; round up
#define CB_WEB_AUTH_USER_LEN   33   // 32 chars + NUL
#define CB_WEB_AUTH_PASS_MAX   64   // not persisted; only the SHA-256 is stored
#define CB_WEB_AUTH_SHA256_LEN 32
#define CB_WEB_AUTH_REMEMBER_DEFAULT_SECONDS 7776000u  // 90 days
#define CB_WEB_AUTH_REMEMBER_MAX_SECONDS    31536000u  // 1 year

// Bit positions for the configurable weather scroll fields. Values are
// PERSISTED in the settings blob (weather_fields bitmask) and must remain
// stable across firmware versions. Append new entries; never renumber or
// reuse a removed bit.
typedef enum {
    CB_WX_BIT_TEMP        = 0,
    CB_WX_BIT_DESCRIPTION = 1,
    CB_WX_BIT_FEELS_LIKE  = 2,
    CB_WX_BIT_TEMP_MIN    = 3,
    CB_WX_BIT_TEMP_MAX    = 4,
    CB_WX_BIT_HUMIDITY    = 5,
    CB_WX_BIT_PRESSURE    = 6,
    CB_WX_BIT_VISIBILITY  = 7,
    CB_WX_BIT_WIND        = 8,
    CB_WX_BIT_WIND_GUST   = 9,
    CB_WX_BIT_CLOUDS      = 10,
    CB_WX_BIT_RAIN_1H     = 11,
    CB_WX_BIT_SNOW_1H     = 12,
    CB_WX_BIT_SUNRISE     = 13,
    CB_WX_BIT_SUNSET      = 14,
    CB_WX_BIT_CITY_NAME   = 15,
} cb_wx_bit_t;

// Default scroll content matches the pre-configurable behavior
// (temperature, description, feels-like, wind).
#define CB_WX_DEFAULT_FIELDS  ( (1u << CB_WX_BIT_TEMP)        \
                              | (1u << CB_WX_BIT_DESCRIPTION) \
                              | (1u << CB_WX_BIT_FEELS_LIKE)  \
                              | (1u << CB_WX_BIT_WIND))

typedef struct {
    uint8_t enabled;          // 0/1
    uint8_t hour;             // 0..23
    uint8_t minute;           // 0..59
    uint8_t days_mask;        // bit0=Sun .. bit6=Sat
    char    message[CB_ALARM_MSG_LEN];
    uint8_t _pad[3];
} cb_alarm_t;

typedef struct {
    char     name[CB_PRESET_NAME_LEN];
    uint16_t color;           // RGB565
    uint8_t  display_mode;    // display_mode_t
    uint8_t  hide_status_leds;
    uint8_t  brightness;      // 1..5; 0 == "don't touch"
    uint8_t  _pad[3];
} cb_preset_t;

typedef struct {
    char    ssid    [CB_WIFI_SSID_LEN];
    char    password[CB_WIFI_PASS_LEN];
    uint8_t in_use;           // 0/1 - slot is configured and should be tried
    uint8_t _pad[3];
} cb_wifi_net_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;            // sizeof(this struct) for sanity

    uint8_t  brightness;      // 1..5
    uint8_t  display_mode;    // display_mode_t
    uint8_t  hide_status_leds;
    uint8_t  _pad0;
    uint16_t dynamic_color;   // RGB565
    int8_t   active_preset;   // -1 = none, else 0..3
    uint8_t  _pad1;

    char     owm_city [CB_OWM_CITY_LEN];
    char     owm_state[CB_OWM_STATE_LEN];
    char     tz_id    [CB_TZ_ID_LEN];   // human label, e.g. "US/Central"
    char     posix_tz [CB_POSIX_TZ_LEN];

    cb_alarm_t  alarms [CB_NUM_ALARMS];
    cb_preset_t presets[CB_NUM_PRESETS];

    // Added in v2. This is layout history only; migrations from settings
    // v4 and earlier are no longer supported. Earliest supported version: v5.
    cb_wifi_net_t wifi_nets[CB_NUM_WIFI];

    // Added in v3. Devices at v4 and earlier must be upgraded through an
    // older firmware before installing builds that only support v5+.
    char     hostname   [CB_HOSTNAME_LEN];
    char     owm_api_key[CB_OWM_API_KEY_LEN];
    uint8_t  _pad2[3];         // align weather_fields/crc32 to 4 bytes

    // Added in v4. Bitmask of cb_wx_bit_t fields included in the scrolling
    // weather text.
    uint32_t weather_fields;

    // Added in v5. Auto-configuration via IP geolocation (ipapi.co).
    //   auto_tz=1 (default): the periodic geo-IP lookup picks a POSIX TZ
    //     and overwrites posix_tz/tz_id. UI disables the TZ dropdown.
    //   auto_location=1: the periodic lookup overwrites
    //     owm_city/owm_state/owm_country and owm_lat/owm_lon, and the
    //     weather fetch uses lat/lon. Default off.
    //   owm_country: ISO 3166-1 alpha-2 used in the q=City,ST,XX OWM URL
    //     when not querying by lat/lon. Seeded to "US" for backward
    //     compatibility with the v4 behavior.
    //   owm_lat / owm_lon: decimal degrees of the auto-detected location;
    //     zero means "not yet detected".
    uint8_t  auto_tz;
    uint8_t  auto_location;
    char     owm_country[CB_OWM_COUNTRY_LEN];   // 4 bytes; total 6 -> +2 pad
    uint8_t  _pad3[2];
    double   owm_lat;
    double   owm_lon;

    // Added in v6. Optional authentication for STA-mode settings access.
    // OTA endpoints use this same credential pair with HTTP Basic auth.
    // Only a SHA-256 of the password is persisted; the plaintext password
    // is never stored in NVS or returned through the JSON API.
    uint8_t  web_auth_required;
    char     web_auth_username[CB_WEB_AUTH_USER_LEN];
    uint8_t  web_auth_password_sha256[CB_WEB_AUTH_SHA256_LEN];
    uint8_t  _pad4[2];        // align crc32 to 4 bytes

    // Added in v7. Lifetime of newly-created "Remember this device"
    // cookies. Existing cookies are intentionally unaffected when this
    // value changes.
    uint32_t web_auth_remember_seconds;

    uint32_t crc32;           // CRC32 over all preceding bytes
} clockbox_settings_t;

// Load settings blob from NVS. On bad magic / version / CRC, populate
// from Kconfig defaults. Always returns valid contents.
void settings_load(void);

// Pointer to the in-RAM authoritative copy. Read-only for callers other
// than the settings module; mutate via settings_get_mut() then
// settings_mark_dirty(), or via the higher-level helpers below.
const clockbox_settings_t *settings_get(void);

// Mutable pointer. Caller is responsible for calling settings_mark_dirty()
// after editing.
clockbox_settings_t *settings_get_mut(void);

// Schedule a flash write after the 5 s debounce window. Cheap to call
// repeatedly; the actual write happens at most once per debounce window
// and only if the bytes differ from what is already on flash.
void settings_mark_dirty(void);

// Push current settings into g_state (display_mode, brightness, color,
// hide_status_leds). Called once during boot, and any time a preset is
// applied.
void settings_apply_to_state(void);

// Start the background debounce-and-flush task. Idempotent.
void settings_start_task(void);

// Erase the entire NVS partition and reboot. Does not return.
void settings_factory_reset(void);

// Effective hostname / OWM API key: returns the persisted value if set,
// otherwise the compile-time Kconfig default. Always non-NULL.
const char *settings_effective_hostname(void);
const char *settings_effective_owm_api_key(void);
