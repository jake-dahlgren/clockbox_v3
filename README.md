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
| SNTP time sync (`pool.ntp.org`) | done |
| OpenWeatherMap fetch + JSON parse + scrolling text | done |
| HUB75 64x32 LED matrix rendering (Adafruit-GFX font format) | done |
| Three user buttons (brightness / status LEDs / weather toggle) | done |
| Piezo boot beep (LEDC PWM) | done |
| Web OTA (HTTP Basic auth, multipart upload, `esp_ota_*`) | done |
| `/colorPicker` endpoint for dynamic display color | done |
| mDNS (`<hostname>.local`) | done |
| External I2C RTC fallback (DS3231 / PCF8523) | done |

## Hardware

- ESP32-WROOM-32E module, 16 MB flash
- 64x32 HUB75 LED matrix panel (1/16 scan, A/B/C/D, no E)
- 3 momentary push-buttons (active-low, external pull-ups required - GPIO 34/35/36 are input-only)
- Passive piezo buzzer
- Status LED
- Optional I2C RTC (DS3231 / PCF8523) - autoprobed at boot, seeds the system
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
  app_state.h           shared runtime state
  board_pins.h          GPIO map for the custom PCB
  colors.h              RGB565 helpers, status / time / weather palettes
  wifi_sta.[ch]         STA bring-up, reconnect, WIFI_PS_NONE
  time_sync.[ch]        SNTP + POSIX TZ
  rtc.[ch]              External I2C RTC backup (DS3231 / PCF8523)
  weather.[ch]          OpenWeatherMap HTTP + cJSON
  buttons.[ch]          debounced edge-triggered handlers
  piezo.[ch]            LEDC tone
  display.[ch]          render loop (pinned to core 1)
  display_panel.[h/cpp] thin C wrapper over the HUB75-DMA driver
  gfx_font.h            Adafruit_GFX-compatible glyph structs (header-only)
  gfx_text.[ch]         1bpp glyph rasterizer
  fonts/                FreeSansBold12pt7b, FreeSans9pt7b_mod
  web_ota.[ch]          mDNS + login / upload / color-picker pages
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

All site-specific settings live under `Clockbox Configuration` in
`menuconfig` (see [main/Kconfig.projbuild](main/Kconfig.projbuild)):

- `CLOCKBOX_WIFI_SSID` / `CLOCKBOX_WIFI_PASSWORD`
- `CLOCKBOX_HOSTNAME` (mDNS, default `clockbox` -> `clockbox.local`)
- `CLOCKBOX_OWM_LOCATION` (e.g. `Milwaukee,WI,US`)
- `CLOCKBOX_OWM_API_KEY` (free key from <https://openweathermap.org>)
- `CLOCKBOX_POSIX_TZ` (POSIX TZ string - default `CST6CDT,M3.2.0,M11.1.0`
  for US Central with DST; see
  [nayarsystems/posix_tz_db](https://github.com/nayarsystems/posix_tz_db) for
  ready-made strings for any region - DST transitions are handled by libc)
- `CLOCKBOX_OTA_USERNAME` / `CLOCKBOX_OTA_PASSWORD`

## Runtime

### Buttons

| Button | Action |
| ------ | ------ |
| TWO   | Toggle the scrolling weather text |
| THREE | Toggle the status-LED column (top-left 5 pixels) |
| FOUR  | Cycle display brightness (1-5) |

### Web endpoints

Reachable at `http://<hostname>.local/` once WiFi is up:

| Path | Purpose |
| ---- | ------- |
| `/`            | Login page (HTTP Basic) |
| `/serverIndex` | OTA firmware upload form |
| `/update`      | `POST` multipart binary handler |
| `/colorPicker` | Pick the dynamic display color (brightness level 5) |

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

## Next steps

1. **HTTPS weather call** using `esp_crt_bundle` once everything else is
   stable.
2. **Automatic TZ lookup** (e.g. from `ip-api.com`) so a brand-new board
   picks up the correct POSIX TZ without menuconfig.

## License

MIT - see [LICENSE](LICENSE). The vendored
[ESP32-HUB75-MatrixPanel-DMA](https://github.com/mrcodetastic/ESP32-HUB75-MatrixPanel-DMA)
driver is also MIT-licensed by its respective authors.
