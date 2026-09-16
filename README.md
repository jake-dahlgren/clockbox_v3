# Clockbox v3

ESP-IDF firmware for the Clockbox: a WiFi-connected HUB75 LED matrix clock
running on an ESP32-WROOM-32E (16 MB flash) custom PCB.

This is a port of the original Arduino-based `clockbox_v2` (kept in
[clockbox_v2/clockbox_v2/clockbox_v2.ino](clockbox_v2/clockbox_v2/clockbox_v2.ino))
to ESP-IDF 5.5.

## Features

| Feature | Status |
| ------- | ------ |
| WiFi STA + auto-reconnect | done |
| Up to 4 saved WiFi networks, tried in slot order | done |
| SoftAP captive setup page when no known network reachable | done |
| SNTP time sync (`pool.ntp.org`) | done |
| OpenWeatherMap fetch + JSON parse + scrolling text | done |
| Configurable scroll fields (16 selectable, persisted bitmask) | done |
| HUB75 64x32 LED matrix rendering (Adafruit-GFX font format) | done |
| Three display modes: time+weather / time only / time+date | done |
| Three user buttons (brightness / status LEDs / mode cycle) | done |
| Up to 7 weekly alarms with per-DOW schedule and scrolling message | done |
| Up to 4 saved color / mode presets, one-click apply | done |
| Single-page web UI (JSON API) for all runtime configuration | done |
| Runtime-editable hostname (mDNS) and OWM API key | done |
| Web-triggered reboot and factory reset (text-confirm) | done |
| Runtime-configurable OWM city/state and US time zone | done |
| Settings persisted in NVS with 5s debounce (limits flash wear) | done |
| Piezo boot beep + alarm chirp (LEDC PWM) | done |
| Web OTA (HTTP Basic auth, multipart upload, `esp_ota_*`) | done |
| HTTPS weather fetch (`esp_crt_bundle`) | done |
| Auto time-zone + (optional) auto-location via IP geolocation | done |
| mDNS (`<hostname>.local`) | done |
| External I2C RTC fallback (DS3231 / PCF85263A) | done |

## Hardware

- ESP32-WROOM-32E module, 16 MB flash
- 64x32 HUB75 LED matrix panel (1/16 scan, A/B/C/D, no E)
- 3 momentary push-buttons (active-low, external pull-ups required - GPIO 34/35/36 are input-only)
- Passive piezo buzzer
- Status LED
- Optional I2C RTC (DS3231 / PCF85263A) - autoprobed at boot, seeds the system
  clock before WiFi/SNTP and is refreshed from SNTP whenever a sync occurs

### Pin map

Defined in [main/board_pins.h](main/board_pins.h).

| Function | GPIO |
| -------- | ---- |
| HUB75 R1 / G1 / B1   | 25 / 27 / 26 |
| HUB75 R2 / G2 / B2   | 14 / 13 / 12 |
| HUB75 A / B / C / D  | 23 / 19 /  5 / 17 |
| HUB75 CLK / LAT / OE | 16 /  4 / 15 |
| I2C SDA / SCL        | 21 / 22 |
| Button TWO (weather toggle)        | 34 |
| Button THREE (status LEDs toggle)  | 35 |
| Button FOUR (brightness cycle)     | 36 |
| Piezo                | 33 |
| Status LED           | 18 |

Note: the physical panel connector has G and B swapped; the `CB_PIN_MATRIX_G*` /
`CB_PIN_MATRIX_B*` macros already account for that so the rest of the code can
use logical color names.

## Source layout

```
CMakeLists.txt
partitions.csv          16 MB layout with dual OTA slots
sdkconfig.defaults      target=esp32, 16 MB flash, custom partitions
main/
  CMakeLists.txt
  Kconfig.projbuild     WiFi creds, OWM API key, hostname, OTA login, TZ
  idf_component.yml     managed-component manifest (mdns)
  clockbox_main.c       app_main + 1 Hz periodic task
  app_state.h           shared runtime state (display_mode, alarm flags, ...)
  board_pins.h          GPIO map for the custom PCB
  colors.h              RGB565 helpers, status / time / weather palettes
  settings.[ch]         NVS-backed config blob (CRC32, versioned, debounced)
  alarms.[ch]           1 Hz scheduler, piezo chirp, dismiss API
  wifi_sta.[ch]         Multi-network manager + SoftAP provisioning fallback
  time_sync.[ch]        SNTP + POSIX TZ (live-reapply for runtime TZ change)
  rtc.[ch]              External I2C RTC backup (DS3231 / PCF85263A)
  weather.[ch]          OpenWeatherMap HTTPS + cJSON (reads city/state/country
                        or lat/lon from settings)
  geo_ip.[ch]           One-shot HTTPS client for ipapi.co (auto-TZ + auto-location)
  tz_table.[ch]         Shared id/label/POSIX/IANA TZ table (web UI + auto-TZ)
  buttons.[ch]          debounced edge-triggered handlers, alarm dismiss
  piezo.[ch]            LEDC tone
  display.[ch]          render loop (pinned to core 1); mode switch + alarm overlay
  display_panel.[h/cpp] thin C wrapper over the HUB75-DMA driver
  gfx_font.h            Adafruit_GFX-compatible glyph structs (header-only)
  gfx_text.[ch]         1bpp glyph rasterizer
  fonts/                FreeSansBold12pt7b, FreeSans9pt7b_mod, Picopixel (date)
  web_ota.[ch]          mDNS + SPA serving + JSON config API + OTA upload
  www/                  index.html / app.css / app.js / setup.html
                        (embedded via EMBED_TXTFILES; setup.html is the
                        standalone WiFi-provisioning page served in AP mode)
components/
  ESP32-HUB75-MatrixPanel-DMA/   vendored, gitignored (see Build below)
```

## Build prerequisites

- Espressif IDF **5.5.x** (tested with 5.5.1)
- Python venv from the same IDF install
- The vendored HUB75 driver is gitignored. Clone it into
  `components/ESP32-HUB75-MatrixPanel-DMA/` before the first build:

  ```powershell
  git clone --branch 3.0.14 --depth 1 `
    https://github.com/mrcodetastic/ESP32-HUB75-MatrixPanel-DMA.git `
    components/ESP32-HUB75-MatrixPanel-DMA
  ```

## Build & flash

From an ESP-IDF 5.5 environment:

```powershell
idf.py set-target esp32
idf.py menuconfig    # Clockbox Configuration -> WiFi SSID/PW, OWM API key, etc.
idf.py build
idf.py -p COMx flash monitor
```

If you previously built the hello-world template, run `idf.py fullclean` once
so the project's `sdkconfig.defaults` (16 MB flash, custom partitions) takes
effect.

### Configuration

The `Clockbox Configuration` menu in `menuconfig`
(see [main/Kconfig.projbuild](main/Kconfig.projbuild)) provides the
**compile-time defaults**. After first boot, the device-side persistent
store (NVS) takes over for most fields; edit them live from the web UI
at `http://<hostname>.local/`. The Kconfig values are only re-read if
the NVS blob is missing or fails its CRC check (e.g. first flash, or
after `idf.py erase-flash`).

- `CLOCKBOX_WIFI_SSID` / `CLOCKBOX_WIFI_PASSWORD` &mdash; **first-boot default**;
  seed the very first saved-network slot. After that, networks are managed
  entirely from the web UI (see *WiFi networks* below) and the Kconfig
  values are only consulted again after `idf.py erase-flash` or a settings
  blob corruption.
- `CLOCKBOX_AP_SSID` (default `clockbox-setup`) &mdash; SSID of the open
  SoftAP that comes up when no saved network can be joined
- `CLOCKBOX_HOSTNAME` (mDNS, default `clockbox` -> `clockbox.local`) &mdash;
  **first-boot default**; editable from the *Advanced* tab. Hostname
  changes take effect after the next reboot.
- `CLOCKBOX_OWM_API_KEY` (free key from <https://openweathermap.org>) &mdash;
  **first-boot default**; editable from the *Advanced* tab. The stored
  value is never returned to the client (the API only reports
  `has_owm_api_key: true/false`).
- `CLOCKBOX_OWM_LOCATION` (e.g. `Milwaukee,WI,US`) &mdash; **default**;
  city and state are editable at runtime (US country assumed)
- `CLOCKBOX_POSIX_TZ` (default `CST6CDT,M3.2.0,M11.1.0` for US Central) &mdash;
  **first-boot default**; the web UI picks from a US zone table at runtime and re-applies
  immediately without reboot. DST transitions are handled by libc. Auto-TZ is
  on by default and overwrites this value when the device's public-IP zone
  resolves to an entry in the table.
- `CLOCKBOX_OTA_USERNAME` / `CLOCKBOX_OTA_PASSWORD` &mdash; compile-time only

Display mode, brightness, dynamic color, status-LED visibility, alarms,
presets, WiFi networks, hostname, OWM API key, and the weather-scroll
field mask are stored entirely in NVS (no Kconfig knob).

## Runtime

### WiFi networks

The device remembers up to **4 WiFi networks** in the persistent settings
blob. On boot, the WiFi manager walks the populated slots in slot order
and tries to associate with each (~15 s timeout per slot). On success it
stays associated and the driver auto-reconnects across transient drops;
on a hard disconnect the manager re-walks the slot list.

If no saved network can be joined, the device drops into **AP
provisioning mode**:

- Brings up an open SoftAP named `CONFIG_CLOCKBOX_AP_SSID`
  (default `clockbox-setup`) at `http://192.168.4.1/`
- Serves a lightweight standalone setup page (`setup.html`) with a scan
  button and SSID/password form
- Every 60 s scans for any saved SSID in range, and immediately
  attempts to associate when one appears (so the device auto-recovers
  the moment a known AP comes back up - no reboot needed)
- Also reacts immediately to a save from the setup page

The full SPA's **WiFi** tab (visible once the device is on the LAN)
shows the four slots, an *Enabled* toggle and a *Forget* button per
slot, a *Scan* button, and a **Change Password** UX: existing slots
show the SSID but never the password, and the password input is gated
behind a button click so saving without touching it leaves the stored
password unchanged.

**Recovery hatch:** holding **BUTTON_FOUR** at boot forces the device
straight to AP provisioning mode, skipping the STA attempt. Use this if
all saved networks are unreachable and you don't want to wait for the
fallback.

### Display modes

Three layouts, switched via the web UI or by cycling Button TWO:

| Mode | Top row | Bottom row |
| ---- | ------- | ---------- |
| Time + weather (default) | `12:34` (FreeSansBold 12pt) | Scrolling weather (FreeSans 9pt) |
| Time only                | `12:34` centered vertically  | (blank) |
| Time + date              | `12:34`                       | `Wed May 27` static, centered (Picopixel) |

The last mode is persisted to NVS and restored on the next boot.

### Weather scroll

The *Weather* tab in the web UI lets you pick which OpenWeatherMap fields
appear in the scrolling text. Fields render in a fixed order (the order
listed below); fields are joined by a comma + space. Fields whose source data the API
omits in a given response (e.g. the `rain` block on a dry day) are
silently skipped even if checked, so the scroll stays clean.

Units are imperial throughout (F, mph, miles); pressure stays hPa and
precipitation stays mm/h because OpenWeatherMap only provides those units.
Sunrise/sunset are rendered in the **location's** local time using the
`timezone` offset from the API response, independent of the device TZ.

| Bit | Field          | Example         |
| --- | -------------- | --------------- |
| 0   | Temperature    | `72°F`          |
| 1   | Conditions     | `partly cloudy` |
| 2   | Feels like     | `FL:70°F`       |
| 3   | Low (current)  | `Lo:65°F`       |
| 4   | High (current) | `Hi:78°F`       |
| 5   | Humidity       | `Hum:60%`       |
| 6   | Pressure       | `1021hPa`       |
| 7   | Visibility     | `Vis:6.2mi`     |
| 8   | Wind           | `Wind:5mph N`   |
| 9   | Wind gust      | `Gust:8mph`     |
| 10  | Cloudiness     | `Clouds:83%`    |
| 11  | Rain (1h)      | `Rain:2.7mm/h`  |
| 12  | Snow (1h)      | `Snow:1.0mm/h`  |
| 13  | Sunrise        | `Sunrise:6:13`  |
| 14  | Sunset         | `Sunset:7:42`   |
| 15  | City name      | `Province of Turin` |

Defaults match the pre-configurable behavior (bits 0, 1, 2, 8 = temp,
conditions, feels-like, wind). Bit positions are **stable forever** so
the persisted mask survives firmware upgrades that add new entries to
the end of the catalog. Saving from the web UI re-renders the scroll
immediately from the cached last OWM response &mdash; no extra HTTP call
and no waiting for the next 10-minute poll.

At startup, weather is fetched as soon as WiFi and a valid system time
are available. If no weather response has succeeded yet, the firmware
retries every 30 seconds; after the first success it returns to the
normal 10-minute refresh cadence.

### Alarms

Up to **7** independent alarms, each with:

- Enable/disable toggle
- Hour and minute
- 7-bit weekday mask (any subset of Sun&hellip;Sat)
- Optional scrolling message (max 64 characters)

When an alarm fires, the display switches to a full-width red scroll of
the alarm message and the piezo emits a two-tone chirp until
**any** button is pressed (which dismisses without triggering that
button's normal action) or 5 minutes elapse. The same alarm never
re-fires within the same wall-clock minute.

### Presets

Up to **4** presets save a name, color, display mode,
status-LED visibility, and brightness. Apply a preset from the web UI
with one click. Any subsequent manual change (button or web) clears the
"active preset" indicator.

### Buttons

| Button | Normal action | While an alarm is firing |
| ------ | -------------- | ------------------------ |
| TWO   | Cycle display mode: time+weather -> time+date -> time only | Dismiss alarm |
| THREE | Toggle the status-LED column (top-left 5 pixels) | Dismiss alarm |
| FOUR  | Cycle display brightness (1-5) | Dismiss alarm |

Button changes are coalesced and written to NVS 5 seconds after the
last press to reduce flash wear.

### Web UI

Reachable at `http://<hostname>.local/` once WiFi is up. A single-page
app (embedded in firmware via `EMBED_TXTFILES`) provides tabs for
Display, Alarms, Presets, Location, Weather, WiFi, Advanced and
Firmware. Settings authentication is optional. When enabled, the web UI
uses a signed `HttpOnly`, `SameSite=Strict` cookie and can remember a
browser across restarts; the lifetime for newly-issued remembered-device
cookies is configurable in seconds on the Security tab and defaults to
90 days. Firmware-upload endpoints continue to require HTTP Basic auth.

### Auto time zone / auto location

The *Location* tab exposes two checkboxes that drive a background task
which hits `https://ipapi.co/json/` once per day (and once on boot):

- **Set time zone automatically** *(default: on)* &mdash; the IANA zone
  returned by the lookup is matched against [main/tz_table.c](main/tz_table.c) (US
  zones plus a handful of common world zones) and the resulting POSIX TZ
  is applied live. The dropdown stays visible (read-only) so the
  currently-active zone is always visible. If the IANA name is not in the
  table, the existing TZ is left alone.
- **Set weather location automatically** *(default: off)* &mdash; the
  detected `city`, `region_code`, `country_code`, `latitude`, and
  `longitude` are written into settings, the city/state/country inputs
  are disabled, and the OWM call switches to the `?lat=&lon=` URL form
  for accuracy.

Both flags can be toggled independently; the task no-ops while both are
off. ipapi.co is HTTPS-only and uses the same `esp_crt_bundle` as the
OpenWeatherMap fetch.

| Path | Method | Purpose |
| ---- | ------ | ------- |
| `/`                | GET  | Single-page UI |
| `/login`           | GET  | Settings login page when authentication is enabled |
| `/app.css`, `/app.js` | GET | SPA assets (embedded) |
| `/api/status`      | GET  | Live runtime flags, current time, mode, alarm state |
| `/api/auth/status` | GET  | Whether authentication is required and the request is authenticated |
| `/api/auth/login`  | POST | Validate credentials and issue a session or remembered-device cookie |
| `/api/auth/logout` | POST | Expire the current browser's cookie |
| `/api/auth/revoke` | POST | Rotate the signing key and sign out all trusted devices |
| `/api/settings`    | GET / POST | Full persisted settings + `weather_field_catalog`; POST does a partial merge. POSTing `weather_fields` re-renders the scroll immediately. |
| `/api/alarms`      | GET / POST | Array of 7 alarms |
| `/api/presets`     | GET / POST | Array of 4 presets |
| `/api/preset/apply?n=N` | POST | Apply preset N (0..3) to live state |
| `/api/wifi`        | GET / POST | Saved networks list; passwords are **never** returned (only a `has_password` flag). POST: `null`/missing password preserves the stored value; `""` clears it (open network); non-empty replaces it. Empty SSID + `in_use:false` erases a slot. |
| `/api/wifi/scan`   | POST | Trigger a station scan and return visible SSIDs |
| `/api/wifi/forget?n=N` | POST | Erase slot N (0..3) |
| `/api/tz_list`     | GET  | Hardcoded US time-zone table |
| `/api/reboot`      | POST | Soft-reboot the device (used by the Advanced tab) |
| `/api/factory_reset` | POST | Erase NVS and reboot. Body must contain `{"confirm":"CONFIRM"}` |
| `/setup`           | GET  | Standalone WiFi setup page (also served at `/` while in AP mode) |
| `/serverIndex`     | GET  | Firmware upload form (HTTP Basic auth) |
| `/update`          | POST | OTA upload (HTTP Basic auth) |

When settings authentication is enabled, protected API routes accept
either the signed cookie or an explicit Basic Authorization header.
Authenticated POST requests must also send `X-Clockbox-Request: 1`.

### Advanced tab

The *Advanced* tab in the web UI exposes settings that previously
required a rebuild or a physical re-flash:

- **mDNS hostname** &mdash; letters, digits and hyphens only; lowercased
  and trimmed of leading/trailing hyphens server-side. Used for both
  mDNS (`<hostname>.local`) and the DHCP client name. **Takes effect
  after the next reboot** because mDNS and `esp_netif` are configured
  once at startup; a Reboot button is provided on the same tab.
- **OpenWeatherMap API key** &mdash; the currently stored key is never
  returned by the API (only a `has_owm_api_key` boolean), so the UI
  shows *Change API Key* over the existing value rather than
  pre-populating an input. Saving a non-empty replacement immediately
  attempts a weather refresh and reports whether it succeeded. Leaving
  the field blank when saving keeps the existing key unchanged;
  submitting an explicit empty string through the JSON API clears it.
- **Reboot** &mdash; two-step confirm, then POST to `/api/reboot`. The
  display blanks for a few seconds while the device comes back up.
- **Factory Reset** &mdash; type-`CONFIRM` confirm, then POST to
  `/api/factory_reset` with `{"confirm":"CONFIRM"}`. Erases the entire
  NVS partition (settings, alarms, presets, WiFi networks, hostname,
  API key) and reboots; the device comes back up exactly as if freshly
  flashed (Kconfig defaults reseed slot 0 if WiFi creds are baked in).

### Status LEDs

When enabled, the leftmost column of the display shows five status pixels:

| Row | Meaning           | Green | Red |
| --- | ----------------- | ----- | --- |
| 0   | WiFi connected    | yes   | no  |
| 1   | Weather fetched   | yes   | no  |
| 2   | NTP synced        | yes   | no  |
| 3   | RTC updated       | yes   | no  |
| 4   | OTA server ready  | yes   | no  |

## Notes on the HUB75 driver

- Library: [mrcodetastic/ESP32-HUB75-MatrixPanel-DMA](https://github.com/mrcodetastic/ESP32-HUB75-MatrixPanel-DMA) v3.0.14
- Built without the Adafruit-GFX integration (`CONFIG_ESP32_HUB75_USE_GFX=n`)
  to keep the IDF build C-only and avoid an Arduino dependency. The font
  rasterizer in [main/gfx_text.c](main/gfx_text.c) plus the header-only glyph
  structs in [main/gfx_font.h](main/gfx_font.h) let stock Adafruit `.h` font
  files compile unchanged.
- Panel config (see [main/display_panel.cpp](main/display_panel.cpp)):
  double-buffered, 15 MHz I2S, latch_blanking=4, **clkphase=false** (this
  panel needs inverted clock polarity - the default `true` causes severe
  edge-column flicker), `pixel_color_depth_bits=5` to match v2 and keep the
  BCM planes short enough to be jitter-free under draw load.
- Weather scroll uses `esp_timer_get_time()` so position is a function of
  wall time, not frame count - smooth even if a frame runs late.

## Notes on persistence

- A single versioned blob (`clockbox_settings_t`, see
  [main/settings.h](main/settings.h)) holds all runtime-configurable state,
  stored in NVS namespace `cbox` under key `cfg` and guarded by a CRC32.
  The random trusted-device signing key is stored separately as `authkey`
  in the same namespace so it can be rotated without rewriting settings.
- Writes are debounced: any code path that mutates a field calls
  `settings_mark_dirty()`; a low-priority task flushes to flash 5 seconds
  after the last mutation, and only if the bytes actually differ from
  what is already on disk. Rapid button presses or web-UI edits coalesce
  into a single NVS write.
- On bad magic / version / size / CRC the loader regenerates defaults from
  the Kconfig values - that is the only time the compile-time defaults
  are consulted at runtime.
- The blob is versioned. The currently-supported v5 and v6 layouts migrate
  to v7 while preserving user data; v7 adds the remembered-device duration
  and seeds it to 7,776,000 seconds.

## Next steps

1. Broaden the `tz_table` IANA mapping (currently covers the US plus a
   handful of common world zones) so auto-TZ resolves more locations.
2. Use the auto-detected timezone offset to render alarm times in
   location-local time when location auto-detect is off but TZ
   auto-detect is on (today the two flags are independent).

## License

MIT - see [LICENSE](LICENSE). The vendored
[ESP32-HUB75-MatrixPanel-DMA](https://github.com/mrcodetastic/ESP32-HUB75-MatrixPanel-DMA)
driver is also MIT-licensed by its respective authors.
