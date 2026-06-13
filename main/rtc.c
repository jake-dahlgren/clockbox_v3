// SPDX-License-Identifier: MIT
//
// External I2C RTC backup: DS3231 (0x68) or PCF85263A (0x51).
//
// The chips store time in BCD; the layouts differ slightly:
//   DS3231 registers 0x00..0x06 : sec, min, hr, dow, day, mon, year
//                                 (year is 2-digit, MSB of month is century)
//   PCF85263A registers 0x00..0x07: hundredths, sec, min, hr, day, dow,
//                                  mon, year
//
// We keep wall time as UTC inside the RTC. localtime() handles the
// TZ/DST conversion, so we never have to rewrite the chip at a DST
// boundary.

#include "rtc.h"

#include "app_state.h"
#include "board_pins.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/time.h>

static const char *TAG = "rtc";

#define RTC_ADDR_DS3231    0x68
#define RTC_ADDR_PCF85263A 0x51

#define PCF85263A_REG_TIME        0x00
#define PCF85263A_REG_OSCILLATOR  0x25
#define PCF85263A_REG_BATTERY     0x26
#define PCF85263A_REG_FUNCTION    0x28
#define PCF85263A_REG_STOP        0x2e

#define I2C_BUS_PORT      0
#define I2C_BUS_HZ        100000
#define I2C_XFER_TIMEOUT  100  // ms

typedef enum {
    RTC_KIND_NONE = 0,
    RTC_KIND_DS3231,
    RTC_KIND_PCF85263A,
} rtc_kind_t;

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static rtc_kind_t s_kind = RTC_KIND_NONE;

// ---- BCD helpers --------------------------------------------------------
static inline uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0f); }
static inline uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

// ---- I2C plumbing -------------------------------------------------------
static esp_err_t rtc_read_regs(uint8_t reg, uint8_t *buf, size_t n)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, n, I2C_XFER_TIMEOUT);
}

static esp_err_t rtc_write_regs(uint8_t reg, const uint8_t *src, size_t n)
{
    // i2c_master_transmit needs reg + payload in one buffer.
    uint8_t buf[16];
    if (n + 1 > sizeof(buf)) return ESP_ERR_INVALID_SIZE;
    buf[0] = reg;
    memcpy(&buf[1], src, n);
    return i2c_master_transmit(s_dev, buf, n + 1, I2C_XFER_TIMEOUT);
}

// ---- Bus setup ----------------------------------------------------------
static esp_err_t i2c_bus_init(void)
{
    if (s_bus) return ESP_OK;
    i2c_master_bus_config_t bc = {
        .clk_source        = I2C_CLK_SRC_DEFAULT,
        .i2c_port          = I2C_BUS_PORT,
        .sda_io_num        = CB_PIN_I2C_SDA,
        .scl_io_num        = CB_PIN_I2C_SCL,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&bc, &s_bus);
}

static esp_err_t attach_device(uint8_t addr)
{
    if (s_dev) {
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
    }
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = addr,
        .scl_speed_hz    = I2C_BUS_HZ,
    };
    return i2c_master_bus_add_device(s_bus, &dc, &s_dev);
}

static bool probe_addr(uint8_t addr)
{
    return i2c_master_probe(s_bus, addr, 50) == ESP_OK;
}

// ---- Per-chip read/write ------------------------------------------------
static bool ds3231_read(struct tm *out)
{
    uint8_t r[7];
    if (rtc_read_regs(0x00, r, sizeof(r)) != ESP_OK) return false;
    out->tm_sec  = bcd2bin(r[0] & 0x7f);
    out->tm_min  = bcd2bin(r[1] & 0x7f);
    out->tm_hour = bcd2bin(r[2] & 0x3f);  // assume 24h mode (we set it)
    out->tm_mday = bcd2bin(r[4] & 0x3f);
    out->tm_mon  = bcd2bin(r[5] & 0x1f) - 1;
    int yr = bcd2bin(r[6]);
    int century = (r[5] & 0x80) ? 100 : 0;
    out->tm_year = yr + century + 100;  // tm_year = years since 1900
    out->tm_wday = (r[3] & 0x07) - 1;
    out->tm_isdst = 0;
    return true;
}

static bool ds3231_write(const struct tm *t)
{
    uint8_t r[7];
    r[0] = bin2bcd(t->tm_sec);
    r[1] = bin2bcd(t->tm_min);
    r[2] = bin2bcd(t->tm_hour);            // 24h mode (bit6=0)
    r[3] = (t->tm_wday & 0x07) + 1;
    r[4] = bin2bcd(t->tm_mday);
    int yr1900 = t->tm_year;               // years since 1900
    int century = (yr1900 >= 200) ? 1 : 0; // 21xx vs 20xx
    int yr2 = (yr1900 - 100 - 100 * century);
    r[5] = bin2bcd(t->tm_mon + 1) | (century ? 0x80 : 0);
    r[6] = bin2bcd(yr2);
    return rtc_write_regs(0x00, r, sizeof(r)) == ESP_OK;
}

static bool pcf85263a_read(struct tm *out)
{
    uint8_t r[8];
    if (rtc_read_regs(PCF85263A_REG_TIME, r, sizeof(r)) != ESP_OK) return false;
    // Reading the complete block in one transfer gives a coherent snapshot.
    // Bit 7 of Seconds is the sticky oscillator-stop flag.
    if (r[1] & 0x80) {
        ESP_LOGW(TAG, "PCF85263A reports oscillator stopped - time invalid");
        return false;
    }
    out->tm_sec  = bcd2bin(r[1] & 0x7f);
    out->tm_min  = bcd2bin(r[2] & 0x7f);  // bit 7 is the event monitor
    out->tm_hour = bcd2bin(r[3] & 0x3f);
    out->tm_mday = bcd2bin(r[4] & 0x3f);
    out->tm_wday = r[5] & 0x07;
    out->tm_mon  = bcd2bin(r[6] & 0x1f) - 1;
    out->tm_year = bcd2bin(r[7]) + 100;   // assume 20xx
    out->tm_isdst = 0;

    return out->tm_sec <= 59 && out->tm_min <= 59 &&
           out->tm_hour <= 23 && out->tm_mday >= 1 &&
           out->tm_mday <= 31 && out->tm_wday <= 6 &&
           out->tm_mon >= 0 && out->tm_mon <= 11;
}

static bool pcf85263a_write(const struct tm *t)
{
    int yr2 = t->tm_year - 100;  // 20xx -> 0..99
    if (yr2 < 0 || yr2 > 99) return false;

    // The PCF85263A address pointer wraps from 0x2f to 0x00. Starting at
    // Stop_enable lets one transfer stop the clock, clear its prescaler,
    // and write the complete time block as required by the data sheet.
    const uint8_t set_time[] = {
        0x01,                         // 0x2e: STOP = 1
        0xa4,                         // 0x2f: clear prescaler command
        0x00,                         // 0x00: hundredths
        bin2bcd(t->tm_sec) & 0x7f,    // 0x01: seconds, clear OS
        bin2bcd(t->tm_min),           // 0x02: minutes
        bin2bcd(t->tm_hour),          // 0x03: hours, 24-hour mode
        bin2bcd(t->tm_mday),          // 0x04: day
        t->tm_wday & 0x07,            // 0x05: weekday
        bin2bcd(t->tm_mon + 1),       // 0x06: month
        bin2bcd((uint8_t)yr2),        // 0x07: year
    };
    if (rtc_write_regs(PCF85263A_REG_STOP, set_time, sizeof(set_time)) != ESP_OK) {
        return false;
    }

    uint8_t run = 0x00;
    if (rtc_write_regs(PCF85263A_REG_STOP, &run, 1) != ESP_OK) {
        return false;
    }

    struct tm verify;
    return pcf85263a_read(&verify) &&
           verify.tm_sec == t->tm_sec &&
           verify.tm_min == t->tm_min &&
           verify.tm_hour == t->tm_hour &&
           verify.tm_mday == t->tm_mday &&
           verify.tm_mon == t->tm_mon &&
           verify.tm_year == t->tm_year;
}

static bool pcf85263a_one_time_init(void)
{
    uint8_t oscillator;
    if (rtc_read_regs(PCF85263A_REG_OSCILLATOR, &oscillator, 1) != ESP_OK) {
        return false;
    }
    oscillator &= ~(1u << 5);  // 12_24 = 0: 24-hour mode
    if (rtc_write_regs(PCF85263A_REG_OSCILLATOR, &oscillator, 1) != ESP_OK) {
        return false;
    }

    uint8_t function;
    if (rtc_read_regs(PCF85263A_REG_FUNCTION, &function, 1) != ESP_OK) {
        return false;
    }
    // Select RTC mode, disable hundredths, and make STOP software-controlled.
    function &= ~((1u << 7) | (1u << 4) | (1u << 3));
    if (rtc_write_regs(PCF85263A_REG_FUNCTION, &function, 1) != ESP_OK) {
        return false;
    }

    uint8_t battery;
    if (rtc_read_regs(PCF85263A_REG_BATTERY, &battery, 1) != ESP_OK) {
        return false;
    }
    battery &= ~(1u << 4);  // BSOFF = 0: enable automatic battery switchover
    if (rtc_write_regs(PCF85263A_REG_BATTERY, &battery, 1) != ESP_OK) {
        return false;
    }

    // Recover if an interrupted previous write left the counter stopped.
    uint8_t run = 0x00;
    if (rtc_write_regs(PCF85263A_REG_STOP, &run, 1) != ESP_OK) return false;
    return true;
}

static bool ds3231_one_time_init(void)
{
    // Make sure 24h mode is selected and the OSF flag, if set, is cleared
    // (status reg 0x0f bit7).  Reading current values keeps anything else
    // the user might have configured.
    uint8_t status;
    if (rtc_read_regs(0x0f, &status, 1) != ESP_OK) return false;
    if (status & 0x80) {
        ESP_LOGW(TAG, "DS3231 OSF set - chip lost power; will be refreshed on next sync");
        status &= ~0x80;
        if (rtc_write_regs(0x0f, &status, 1) != ESP_OK) return false;
    }
    return true;
}

// ---- Public API ---------------------------------------------------------
bool ext_rtc_init(void)
{
    if (i2c_bus_init() != ESP_OK) {
        ESP_LOGE(TAG, "i2c bus init failed");
        return false;
    }

    if (probe_addr(RTC_ADDR_DS3231) && attach_device(RTC_ADDR_DS3231) == ESP_OK) {
        s_kind = RTC_KIND_DS3231;
        ESP_LOGI(TAG, "found DS3231 at 0x%02x", RTC_ADDR_DS3231);
        ds3231_one_time_init();
    } else if (probe_addr(RTC_ADDR_PCF85263A) &&
               attach_device(RTC_ADDR_PCF85263A) == ESP_OK) {
        s_kind = RTC_KIND_PCF85263A;
        ESP_LOGI(TAG, "found PCF85263A at 0x%02x", RTC_ADDR_PCF85263A);
        if (!pcf85263a_one_time_init()) {
            ESP_LOGE(TAG, "PCF85263A initialization failed");
            s_kind = RTC_KIND_NONE;
            g_state.rtc_present = false;
            return false;
        }
    } else {
        ESP_LOGI(TAG, "no RTC found");
        g_state.rtc_present = false;
        return false;
    }

    g_state.rtc_present = true;

    // Seed the system clock from the RTC immediately (if it's plausible).
    struct tm t;
    if (ext_rtc_read(&t)) {
        // Pretend the RTC is UTC; localtime() will localize.
        // Skip setting the clock if the year is implausibly old (chip never
        // had its time set) - SNTP will populate it later instead.
        if (t.tm_year >= 124) {  // >= 2024
            time_t epoch = 0;
            // mktime() interprets struct tm in local time; the RTC holds UTC,
            // so use timegm() equivalent. ESP-IDF/newlib lacks timegm, so we
            // temporarily set TZ=UTC.
            char *old_tz = getenv("TZ");
            char saved[64] = "";
            if (old_tz) strncpy(saved, old_tz, sizeof(saved) - 1);
            setenv("TZ", "UTC0", 1); tzset();
            epoch = mktime(&t);
            if (saved[0]) setenv("TZ", saved, 1); else unsetenv("TZ");
            tzset();

            struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
            settimeofday(&tv, NULL);
            ESP_LOGI(TAG, "system time seeded from RTC: %04d-%02d-%02d %02d:%02d:%02d UTC",
                     t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                     t.tm_hour, t.tm_min, t.tm_sec);
        } else {
            ESP_LOGW(TAG, "RTC time looks unset (year=%d) - waiting for SNTP",
                     t.tm_year + 1900);
        }
    }
    return true;
}

bool ext_rtc_read(struct tm *out)
{
    if (!out || s_kind == RTC_KIND_NONE) return false;
    memset(out, 0, sizeof(*out));
    switch (s_kind) {
        case RTC_KIND_DS3231:    return ds3231_read(out);
        case RTC_KIND_PCF85263A: return pcf85263a_read(out);
        default: return false;
    }
}

bool ext_rtc_write_from_system(void)
{
    if (s_kind == RTC_KIND_NONE) return false;

    time_t now;
    time(&now);
    if (now < 1700000000) return false;   // system clock not set yet

    struct tm utc;
    gmtime_r(&now, &utc);

    bool ok = false;
    switch (s_kind) {
        case RTC_KIND_DS3231:    ok = ds3231_write(&utc); break;
        case RTC_KIND_PCF85263A: ok = pcf85263a_write(&utc); break;
        default: break;
    }
    if (ok) {
        g_state.rtc_updated = true;
        ESP_LOGI(TAG, "RTC refreshed from system time");
    } else {
        ESP_LOGW(TAG, "RTC write failed");
    }
    return ok;
}
