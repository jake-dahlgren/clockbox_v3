// SPDX-License-Identifier: MIT
#include "time_sync.h"

#include "app_state.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "time";
static bool s_ready = false;

static void on_sync(struct timeval *tv)
{
    (void)tv;
    s_ready = true;
    g_state.ntp_synced = true;
    ESP_LOGI(TAG, "SNTP synced");
}

void time_sync_start(void)
{
    // Build POSIX TZ string: e.g. "CST6CDT,M3.2.0,M11.1.0"
    // The original clockbox used fixed offsets; we honor those rather than
    // computing real DST rules. setenv works with hours -> simple offset TZ.
    int gmt_hours = -CONFIG_CLOCKBOX_GMT_OFFSET_SEC / 3600;  // POSIX sign flip
    char tz[32];
    snprintf(tz, sizeof(tz), "UTC%+d", gmt_hours);
    setenv("TZ", tz, 1);
    tzset();

    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    sntp_set_time_sync_notification_cb(on_sync);
    esp_sntp_init();
}

bool time_sync_ready(void) { return s_ready; }

bool time_sync_localtime(struct tm *out)
{
    time_t now;
    time(&now);
    if (now < 1700000000) {  // sanity: before ~2023 means clock not set
        return false;
    }
    localtime_r(&now, out);
    return true;
}
