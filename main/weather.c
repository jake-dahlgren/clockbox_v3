// SPDX-License-Identifier: MIT
#include "weather.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_state.h"
#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "settings.h"

static const char *TAG = "weather";

#define MAX_RESP 4096

typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} resp_t;

static esp_err_t on_http_event(esp_http_client_event_t *e)
{
    resp_t *r = (resp_t *)e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && r && !esp_http_client_is_chunked_response(e->client)) {
        size_t room = (r->len + e->data_len < r->cap) ? e->data_len : (r->cap - r->len - 1);
        if (room > 0) {
            memcpy(r->buf + r->len, e->data, room);
            r->len += room;
            r->buf[r->len] = '\0';
        }
    }
    return ESP_OK;
}

static const char *WIND_DIRS[16] = {
    "N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE",
    "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW",
};

bool weather_update(void)
{
    const char *api_key = settings_effective_owm_api_key();
    if (api_key[0] == '\0') {
        ESP_LOGW(TAG, "no API key configured; skipping fetch");
        return false;
    }

    // Build "City,ST,US" query from runtime settings (falling back to the
    // Kconfig default seeded into the settings blob at first boot). We do
    // not URL-encode spaces here; OWM accepts a literal space, and the
    // settings UI rejects characters that would actually need escaping.
    const clockbox_settings_t *cfg_st = settings_get();
    char location[CB_OWM_CITY_LEN + CB_OWM_STATE_LEN + 8];
    if (cfg_st->owm_state[0]) {
        snprintf(location, sizeof(location), "%s,%s,US",
                 cfg_st->owm_city, cfg_st->owm_state);
    } else {
        snprintf(location, sizeof(location), "%s", cfg_st->owm_city);
    }

    char url[256];
    snprintf(url, sizeof(url),
             "http://api.openweathermap.org/data/2.5/weather?q=%s&APPID=%s&units=imperial",
             location, api_key);

    char *body = malloc(MAX_RESP);
    if (!body) return false;
    body[0] = '\0';
    resp_t resp = { .buf = body, .len = 0, .cap = MAX_RESP };

    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = on_http_event,
        .user_data = &resp,
        .timeout_ms = 10000,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    if (err != ESP_OK || status != 200) {
        ESP_LOGW(TAG, "HTTP err=%s status=%d", esp_err_to_name(err), status);
        free(body);
        return false;
    }

    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) {
        ESP_LOGW(TAG, "json parse failed");
        return false;
    }

    const char *desc = "";
    cJSON *weather_arr = cJSON_GetObjectItem(root, "weather");
    cJSON *w0 = weather_arr ? cJSON_GetArrayItem(weather_arr, 0) : NULL;
    if (w0) {
        cJSON *d = cJSON_GetObjectItem(w0, "description");
        if (cJSON_IsString(d)) desc = d->valuestring;
    }

    cJSON *main = cJSON_GetObjectItem(root, "main");
    double temp = 0, feels = 0;
    if (main) {
        cJSON *t = cJSON_GetObjectItem(main, "temp");
        cJSON *f = cJSON_GetObjectItem(main, "feels_like");
        if (cJSON_IsNumber(t)) temp = t->valuedouble;
        if (cJSON_IsNumber(f)) feels = f->valuedouble;
    }

    cJSON *wind = cJSON_GetObjectItem(root, "wind");
    double speed = 0;
    int deg = 0;
    if (wind) {
        cJSON *s = cJSON_GetObjectItem(wind, "speed");
        cJSON *dg = cJSON_GetObjectItem(wind, "deg");
        if (cJSON_IsNumber(s)) speed = s->valuedouble;
        if (cJSON_IsNumber(dg)) deg = dg->valueint;
    }

    int dir_idx = ((int)floor((deg / 22.5) + 0.5)) & 0x0F;

    // Format mirrors clockbox_v2 (uses '~' as degree placeholder for the
    // custom font that swaps '~' to a degree glyph).
    snprintf(g_state.weather_text, sizeof(g_state.weather_text),
             "%.0f~F %s, FL:%.0f~F,   Wind:%.0fmph %s",
             temp, desc, feels, speed, WIND_DIRS[dir_idx]);

    cJSON_Delete(root);
    g_state.weather_ok = true;
    ESP_LOGI(TAG, "%s", g_state.weather_text);
    return true;
}
