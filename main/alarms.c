// SPDX-License-Identifier: MIT
//
// Alarm scheduler. Up to CB_NUM_ALARMS alarms, each with hour/minute and
// a 7-bit days_mask (bit0 = Sunday). When a match fires, alarm_active is
// raised, alarm_message is copied into g_state, and a 2-tone chirp
// repeats until the user dismisses (any button press) or 5 minutes
// elapse.

#include "alarms.h"

#include <string.h>

#include "app_state.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "piezo.h"
#include "settings.h"
#include "time_sync.h"

static const char *TAG = "alarms";

#define MAX_ACTIVE_SECONDS  (5 * 60)

static bool       s_task_started = false;
static volatile bool s_dismissed = false;
static int        s_last_fired_yday  = -1;
static int        s_last_fired_min   = -1;
static int        s_last_fired_idx   = -1;
static int64_t    s_active_start_sec = 0;

void alarms_init(void)
{
    g_state.alarm_active = false;
    g_state.alarm_message[0] = '\0';
}

void alarms_dismiss(void)
{
    if (!g_state.alarm_active) return;
    s_dismissed = true;
    g_state.alarm_active = false;
    g_state.alarm_message[0] = '\0';
    ESP_LOGI(TAG, "alarm dismissed");
}

static void chirp_once(void)
{
    // Quick 2-tone chirp. piezo_tone blocks for the duration.
    piezo_tone(2000, 150);
    if (s_dismissed) return;
    vTaskDelay(pdMS_TO_TICKS(80));
    if (s_dismissed) return;
    piezo_tone(1500, 150);
}

static void chirp_task(void *arg)
{
    (void)arg;
    while (g_state.alarm_active && !s_dismissed) {
        chirp_once();
        // ~550 ms gap between chirps; check dismiss flag every 50 ms so
        // a button press silences quickly.
        for (int i = 0; i < 11 && !s_dismissed && g_state.alarm_active; ++i) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    vTaskDelete(NULL);
}

static void fire(int idx, const cb_alarm_t *a)
{
    ESP_LOGI(TAG, "alarm %d firing: %02u:%02u \"%s\"",
             idx, a->hour, a->minute, a->message);
    s_dismissed = false;
    strlcpy(g_state.alarm_message,
            a->message[0] ? a->message : "ALARM",
            sizeof(g_state.alarm_message));
    g_state.alarm_active = true;
    s_active_start_sec = (int64_t)time(NULL);
    xTaskCreate(chirp_task, "alarm_chirp", 2048, NULL, 5, NULL);
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));

        // Auto-stop after 5 minutes.
        if (g_state.alarm_active) {
            int64_t now = (int64_t)time(NULL);
            if (now - s_active_start_sec >= MAX_ACTIVE_SECONDS) {
                ESP_LOGI(TAG, "alarm auto-timeout");
                alarms_dismiss();
            }
            continue;  // do not start another alarm while one is active
        }

        struct tm tm;
        if (!time_sync_localtime(&tm)) continue;

        // Day-changed reset so an alarm can fire again the next day.
        if (tm.tm_yday != s_last_fired_yday) {
            s_last_fired_yday = tm.tm_yday;
            s_last_fired_min  = -1;
            s_last_fired_idx  = -1;
        }

        const clockbox_settings_t *cfg = settings_get();
        int minute_id = tm.tm_hour * 60 + tm.tm_min;
        uint8_t dow_bit = 1u << tm.tm_wday;  // tm_wday: 0=Sun..6=Sat

        for (int i = 0; i < CB_NUM_ALARMS; ++i) {
            const cb_alarm_t *a = &cfg->alarms[i];
            if (!a->enabled) continue;
            if (!(a->days_mask & dow_bit)) continue;
            if (a->hour != tm.tm_hour || a->minute != tm.tm_min) continue;
            // Don't re-fire the same alarm in the same minute.
            if (i == s_last_fired_idx && minute_id == s_last_fired_min) continue;
            s_last_fired_min = minute_id;
            s_last_fired_idx = i;
            fire(i, a);
            break;
        }
    }
}

void alarms_start_task(void)
{
    if (s_task_started) return;
    s_task_started = true;
    xTaskCreate(task, "alarms", 3072, NULL, 4, NULL);
}
