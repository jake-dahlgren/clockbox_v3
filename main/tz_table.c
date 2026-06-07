// SPDX-License-Identifier: MIT
#include "tz_table.h"

#include <string.h>

// Adding entries: keep `id` stable forever (it is persisted via the
// `tz_id` field in NVS) and pick a POSIX string that encodes both the
// standard offset AND the DST rules so libc handles transitions for us.
static const cb_tz_entry_t TZ_TABLE[] = {
    // ----- United States -----
    { "US/Eastern",      "Eastern (New York)",     "EST5EDT,M3.2.0,M11.1.0",
      "America/New_York" },
    { "US/Central",      "Central (Chicago)",      "CST6CDT,M3.2.0,M11.1.0",
      "America/Chicago" },
    { "US/Mountain",     "Mountain (Denver)",      "MST7MDT,M3.2.0,M11.1.0",
      "America/Denver" },
    { "US/Arizona",      "Arizona (no DST)",       "MST7",
      "America/Phoenix" },
    { "US/Pacific",      "Pacific (Los Angeles)",  "PST8PDT,M3.2.0,M11.1.0",
      "America/Los_Angeles" },
    { "US/Alaska",       "Alaska (Anchorage)",     "AKST9AKDT,M3.2.0,M11.1.0",
      "America/Anchorage" },
    { "US/Hawaii",       "Hawaii (no DST)",        "HST10",
      "Pacific/Honolulu" },
    { "US/Indiana-East", "Indiana East",           "EST5EDT,M3.2.0,M11.1.0",
      "America/Indiana/Indianapolis" },

    // ----- Common world zones for auto-TZ outside the US -----
    { "Etc/UTC",         "UTC",                    "UTC0",
      "Etc/UTC" },
    { "Europe/London",   "UK (London)",            "GMT0BST,M3.5.0/1,M10.5.0",
      "Europe/London" },
    { "Europe/Berlin",   "Central Europe (Berlin)","CET-1CEST,M3.5.0,M10.5.0/3",
      "Europe/Berlin" },
    { "Europe/Paris",    "Central Europe (Paris)", "CET-1CEST,M3.5.0,M10.5.0/3",
      "Europe/Paris" },
    { "Europe/Helsinki", "Eastern Europe",         "EET-2EEST,M3.5.0/3,M10.5.0/4",
      "Europe/Helsinki" },
    { "Asia/Tokyo",      "Japan",                  "JST-9",
      "Asia/Tokyo" },
    { "Asia/Shanghai",   "China",                  "CST-8",
      "Asia/Shanghai" },
    { "Asia/Kolkata",    "India",                  "IST-5:30",
      "Asia/Kolkata" },
    { "Australia/Sydney","Australia East",         "AEST-10AEDT,M10.1.0,M4.1.0/3",
      "Australia/Sydney" },
};

#define TZ_TABLE_LEN_ (sizeof(TZ_TABLE) / sizeof(TZ_TABLE[0]))

const cb_tz_entry_t *cb_tz_table(void) { return TZ_TABLE; }
size_t cb_tz_table_len(void) { return TZ_TABLE_LEN_; }

const cb_tz_entry_t *cb_tz_find_by_iana(const char *iana)
{
    if (!iana || !iana[0]) return NULL;
    for (size_t i = 0; i < TZ_TABLE_LEN_; ++i) {
        if (TZ_TABLE[i].iana && strcmp(TZ_TABLE[i].iana, iana) == 0) {
            return &TZ_TABLE[i];
        }
    }
    return NULL;
}
