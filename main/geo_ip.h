// SPDX-License-Identifier: MIT
//
// Lightweight IP-geolocation client used by the auto-TZ and
// auto-weather-location features. One call returns the public IP's
// approximate city / region / country / lat-lon / IANA time zone.
//
// We use https://ipapi.co/json/ -- HTTPS, no API key required, and the
// free tier is generous enough (1000 requests/day) that polling once a
// day is well within limits.

#pragma once

#include <stdbool.h>

#include "settings.h"     // for the *_LEN constants

typedef struct {
    bool   valid;
    char   city   [CB_OWM_CITY_LEN];     // e.g. "Milwaukee"
    char   region [CB_OWM_STATE_LEN];    // ISO-3166-2 sub-code, e.g. "WI"
    char   country[CB_OWM_COUNTRY_LEN];  // ISO-3166-1 alpha-2, e.g. "US"
    char   iana   [CB_TZ_ID_LEN];        // e.g. "America/Chicago"
    double lat;
    double lon;
} cb_geo_result_t;

// Synchronous HTTPS fetch + parse. Returns true and populates *out on
// success; returns false on any network / parse / API error.
//
// Must be called from a context with WiFi up, and is intentionally
// blocking -- expect up to ~10s in the worst case. Designed to be
// driven from a dedicated low-priority task.
bool cb_geo_lookup(cb_geo_result_t *out);
