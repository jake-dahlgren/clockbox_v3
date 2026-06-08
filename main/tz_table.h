// SPDX-License-Identifier: MIT
//
// Hand-curated time-zone table shared by the web UI (Location tab) and
// the IP-geolocation auto-TZ path.
//
// Each entry maps a stable display id (kept v2-compatible for the API
// contract) to a human-readable label, the POSIX TZ string that newlib
// will actually use, and the canonical IANA name that the geo-IP service
// returns (e.g. "America/Chicago"). The table covers the original US set
// plus a handful of common world zones so an auto-TZ lookup outside the
// US can still resolve to a sane POSIX string.

#pragma once

#include <stddef.h>

typedef struct {
    const char *id;     // stable API id ("US/Central", "Europe/Berlin", ...)
    const char *label;  // human-readable
    const char *posix;  // POSIX TZ for setenv("TZ", ...)
    const char *iana;   // IANA zone returned by geo-IP services
} cb_tz_entry_t;

const cb_tz_entry_t *cb_tz_table(void);
size_t cb_tz_table_len(void);

// Find an entry by IANA name (case-sensitive). Returns NULL when the
// zone is not in our table.
const cb_tz_entry_t *cb_tz_find_by_iana(const char *iana);
