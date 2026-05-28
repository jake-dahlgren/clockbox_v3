// SPDX-License-Identifier: MIT
#include "time_sync.h"

#include "app_state.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "sdkconfig.h"
#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "time";
static bool s_ready = false;
static bool s_sntp_started = false;
static time_sync_cb_t s_user_cb = NULL;

static void on_sync(struct timeval *tv)
{
    (void)tv;
    s_ready = true;
    g_state.ntp_synced = true;
    ESP_LOGI(TAG, "SNTP synced");
    if (s_user_cb) {
        s_user_cb();
    }
}

void time_sync_apply_tz(void)
{
    // POSIX TZ string (e.g. "CST6CDT,M3.2.0,M11.1.0") encodes the standard
    // offset and the DST switchover rules, so localtime() handles DST for
    // us without any per-year reconfiguration. Source from runtime
    // settings, which are seeded from CONFIG_CLOCKBOX_POSIX_TZ on first
    // boot.
    const char *tz = settings_get()->posix_tz;
    if (!tz || !tz[0]) tz = CONFIG_CLOCKBOX_POSIX_TZ;
    setenv("TZ", tz, 1);
    tzset();
    ESP_LOGI(TAG, "TZ=%s", tz);
}

void time_sync_reapply_tz(void)
{
    time_sync_apply_tz();
}

void time_sync_set_callback(time_sync_cb_t cb)
{
    s_user_cb = cb;
}

void time_sync_start(void)
{
    if (s_sntp_started) {
        return;
    }
    time_sync_apply_tz();
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    sntp_set_time_sync_notification_cb(on_sync);
    esp_sntp_init();
    s_sntp_started = true;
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
