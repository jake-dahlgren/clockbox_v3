// SPDX-License-Identifier: MIT
#include "weather.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app_state.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"
#include "settings.h"

static const char *TAG = "weather";

#define MAX_RESP 4096

typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} resp_t;

// Cached parsed-out values from the last successful OWM fetch. Bit set in
// `have_mask` means the corresponding field was present in the response.
// Re-rendered into g_state.weather_text whenever the settings mask changes.
typedef struct {
    uint32_t have_mask;
    bool     valid;            // at least one successful fetch
    double   temp;
    double   feels_like;
    double   temp_min;
    double   temp_max;
    int      humidity;
    int      pressure;
    int      visibility_m;
    double   wind_speed;
    int      wind_deg;
    double   wind_gust;
    int      clouds;
    double   rain_1h;
    double   snow_1h;
    int32_t  tz_offset_s;      // sys/timezone shift from UTC
    int64_t  sunrise_utc;
    int64_t  sunset_utc;
    char     description[48];
    char     city_name[48];
} wx_cache_t;

static wx_cache_t        s_cache;
static SemaphoreHandle_t s_lock;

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

// ---------------------------------------------------------------------------
// Field catalog. Render order is the array order (not bit order). Bit values
// come from cb_wx_bit_t in settings.h and are PERSISTED in the settings
// blob -- do not renumber.
// ---------------------------------------------------------------------------
static const weather_field_info_t WX_CATALOG[] = {
    { CB_WX_BIT_TEMP,        "TEMP",        "Temperature"          },
    { CB_WX_BIT_DESCRIPTION, "DESCRIPTION", "Conditions"           },
    { CB_WX_BIT_FEELS_LIKE,  "FEELS_LIKE",  "Feels like"           },
    { CB_WX_BIT_TEMP_MIN,    "TEMP_MIN",    "Low (current)"        },
    { CB_WX_BIT_TEMP_MAX,    "TEMP_MAX",    "High (current)"       },
    { CB_WX_BIT_HUMIDITY,    "HUMIDITY",    "Humidity"             },
    { CB_WX_BIT_PRESSURE,    "PRESSURE",    "Pressure (hPa)"       },
    { CB_WX_BIT_VISIBILITY,  "VISIBILITY",  "Visibility (mi)"      },
    { CB_WX_BIT_WIND,        "WIND",        "Wind"                 },
    { CB_WX_BIT_WIND_GUST,   "WIND_GUST",   "Wind gust"            },
    { CB_WX_BIT_CLOUDS,      "CLOUDS",      "Cloudiness"           },
    { CB_WX_BIT_RAIN_1H,     "RAIN_1H",     "Rain (1h)"            },
    { CB_WX_BIT_SNOW_1H,     "SNOW_1H",     "Snow (1h)"            },
    { CB_WX_BIT_SUNRISE,     "SUNRISE",     "Sunrise"              },
    { CB_WX_BIT_SUNSET,      "SUNSET",      "Sunset"               },
    { CB_WX_BIT_CITY_NAME,   "CITY_NAME",   "City name"            },
};
#define WX_CATALOG_LEN (sizeof(WX_CATALOG) / sizeof(WX_CATALOG[0]))

size_t weather_field_catalog_len(void) { return WX_CATALOG_LEN; }

const weather_field_info_t *weather_field_catalog_get(size_t idx)
{
    if (idx >= WX_CATALOG_LEN) return NULL;
    return &WX_CATALOG[idx];
}

// ---------------------------------------------------------------------------
// Local-time HH:MM formatter using the OWM "timezone" (UTC offset seconds).
// gmtime_r() on (unix_utc + offset) yields wall-clock components in the
// location's local time without touching the system TZ.
// ---------------------------------------------------------------------------
static void format_local_hm(char *dst, size_t dstsz, int64_t unix_utc, int32_t off_s)
{
    time_t t = (time_t)(unix_utc + off_s);
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(dst, dstsz, "%d:%02d", tm.tm_hour, tm.tm_min);
}

// Append "<sep><seg>" to dst (no overflow), updating *first to false. The
// first segment is appended bare with no separator.
static void append_seg(char *dst, size_t dstsz, bool *first, const char *seg)
{
    if (!seg || !*seg) return;
    size_t cur = strnlen(dst, dstsz);
    if (cur + 1 >= dstsz) return;
    if (!*first) {
        // ", " separator
        if (cur + 2 < dstsz) {
            dst[cur++] = ',';
            dst[cur++] = ' ';
            dst[cur]   = '\0';
        }
    }
    strncat(dst, seg, dstsz - strnlen(dst, dstsz) - 1);
    *first = false;
}

bool weather_render(void)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_cache.valid) {
        xSemaphoreGive(s_lock);
        return false;
    }
    uint32_t want = settings_get()->weather_fields;
    uint32_t have = s_cache.have_mask;
    char buf[sizeof(g_state.weather_text)];
    buf[0] = '\0';
    bool first = true;
    char seg[64];

    for (size_t i = 0; i < WX_CATALOG_LEN; ++i) {
        uint8_t bit = WX_CATALOG[i].bit;
        uint32_t mask = 1u << bit;
        if (!(want & mask)) continue;
        if (!(have & mask)) continue;   // silently skip missing data
        seg[0] = '\0';
        switch (bit) {
        case CB_WX_BIT_TEMP:
            snprintf(seg, sizeof(seg), "%.0f~F", s_cache.temp);
            break;
        case CB_WX_BIT_DESCRIPTION:
            snprintf(seg, sizeof(seg), "%s", s_cache.description);
            break;
        case CB_WX_BIT_FEELS_LIKE:
            snprintf(seg, sizeof(seg), "FL:%.0f~F", s_cache.feels_like);
            break;
        case CB_WX_BIT_TEMP_MIN:
            snprintf(seg, sizeof(seg), "Lo:%.0f~F", s_cache.temp_min);
            break;
        case CB_WX_BIT_TEMP_MAX:
            snprintf(seg, sizeof(seg), "Hi:%.0f~F", s_cache.temp_max);
            break;
        case CB_WX_BIT_HUMIDITY:
            snprintf(seg, sizeof(seg), "Hum:%d%%", s_cache.humidity);
            break;
        case CB_WX_BIT_PRESSURE:
            snprintf(seg, sizeof(seg), "%dhPa", s_cache.pressure);
            break;
        case CB_WX_BIT_VISIBILITY: {
            // meters -> miles (OWM caps visibility at 10000m / ~6.2mi).
            double mi = s_cache.visibility_m / 1609.344;
            snprintf(seg, sizeof(seg), "Vis:%.1fmi", mi);
            break;
        }
        case CB_WX_BIT_WIND: {
            int dir_idx = ((int)floor((s_cache.wind_deg / 22.5) + 0.5)) & 0x0F;
            snprintf(seg, sizeof(seg), "Wind:%.0fmph %s",
                     s_cache.wind_speed, WIND_DIRS[dir_idx]);
            break;
        }
        case CB_WX_BIT_WIND_GUST:
            snprintf(seg, sizeof(seg), "Gust:%.0fmph", s_cache.wind_gust);
            break;
        case CB_WX_BIT_CLOUDS:
            snprintf(seg, sizeof(seg), "Clouds:%d%%", s_cache.clouds);
            break;
        case CB_WX_BIT_RAIN_1H:
            snprintf(seg, sizeof(seg), "Rain:%.1fmm/h", s_cache.rain_1h);
            break;
        case CB_WX_BIT_SNOW_1H:
            snprintf(seg, sizeof(seg), "Snow:%.1fmm/h", s_cache.snow_1h);
            break;
        case CB_WX_BIT_SUNRISE: {
            char hm[8];
            format_local_hm(hm, sizeof(hm), s_cache.sunrise_utc, s_cache.tz_offset_s);
            snprintf(seg, sizeof(seg), "Sunrise:%s", hm);
            break;
        }
        case CB_WX_BIT_SUNSET: {
            char hm[8];
            format_local_hm(hm, sizeof(hm), s_cache.sunset_utc, s_cache.tz_offset_s);
            snprintf(seg, sizeof(seg), "Sunset:%s", hm);
            break;
        }
        case CB_WX_BIT_CITY_NAME:
            snprintf(seg, sizeof(seg), "%s", s_cache.city_name);
            break;
        default:
            break;
        }
        append_seg(buf, sizeof(buf), &first, seg);
    }

    strlcpy(g_state.weather_text, buf, sizeof(g_state.weather_text));
    xSemaphoreGive(s_lock);
    return true;
}

bool weather_update(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();

    const char *api_key = settings_effective_owm_api_key();
    if (api_key[0] == '\0') {
        ESP_LOGW(TAG, "no API key configured; skipping fetch");
        return false;
    }

    const clockbox_settings_t *cfg_st = settings_get();
    // URL choice:
    //   - If auto-location is enabled AND we have a valid lat/lon pair
    //     (set by the periodic IP-geo task), query OWM by coordinates.
    //   - Otherwise fall back to the legacy "q=City,ST,Country" path,
    //     using the persisted country code (defaults to US).
    bool use_latlon = (cfg_st->auto_location != 0)
                   && (cfg_st->owm_lat != 0.0 || cfg_st->owm_lon != 0.0);
    char url[256];
    if (use_latlon) {
        snprintf(url, sizeof(url),
                 "https://api.openweathermap.org/data/2.5/weather"
                 "?lat=%.6f&lon=%.6f&APPID=%s&units=imperial",
                 cfg_st->owm_lat, cfg_st->owm_lon, api_key);
    } else {
        char location[CB_OWM_CITY_LEN + CB_OWM_STATE_LEN + CB_OWM_COUNTRY_LEN + 4];
        const char *country = cfg_st->owm_country[0] ? cfg_st->owm_country : "US";
        if (cfg_st->owm_state[0]) {
            snprintf(location, sizeof(location), "%s,%s,%s",
                     cfg_st->owm_city, cfg_st->owm_state, country);
        } else if (cfg_st->owm_city[0]) {
            snprintf(location, sizeof(location), "%s,%s",
                     cfg_st->owm_city, country);
        } else {
            snprintf(location, sizeof(location), "%s", cfg_st->owm_city);
        }
        snprintf(url, sizeof(url),
                 "https://api.openweathermap.org/data/2.5/weather"
                 "?q=%s&APPID=%s&units=imperial",
                 location, api_key);
    }

    char *body = malloc(MAX_RESP);
    if (!body) return false;
    body[0] = '\0';
    resp_t resp = { .buf = body, .len = 0, .cap = MAX_RESP };

    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = on_http_event,
        .user_data = &resp,
        .timeout_ms = 10000,
        .crt_bundle_attach = esp_crt_bundle_attach,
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

    // Parse into a local cache first; only swap into s_cache on success.
    wx_cache_t nc = {0};

    cJSON *weather_arr = cJSON_GetObjectItem(root, "weather");
    cJSON *w0 = weather_arr ? cJSON_GetArrayItem(weather_arr, 0) : NULL;
    if (w0) {
        cJSON *d = cJSON_GetObjectItem(w0, "description");
        if (cJSON_IsString(d) && d->valuestring && d->valuestring[0]) {
            strlcpy(nc.description, d->valuestring, sizeof(nc.description));
            nc.have_mask |= 1u << CB_WX_BIT_DESCRIPTION;
        }
    }

    cJSON *main = cJSON_GetObjectItem(root, "main");
    if (main) {
        cJSON *t = cJSON_GetObjectItem(main, "temp");
        cJSON *f = cJSON_GetObjectItem(main, "feels_like");
        cJSON *lo = cJSON_GetObjectItem(main, "temp_min");
        cJSON *hi = cJSON_GetObjectItem(main, "temp_max");
        cJSON *h = cJSON_GetObjectItem(main, "humidity");
        cJSON *p = cJSON_GetObjectItem(main, "pressure");
        if (cJSON_IsNumber(t))  { nc.temp = t->valuedouble;
                                  nc.have_mask |= 1u << CB_WX_BIT_TEMP; }
        if (cJSON_IsNumber(f))  { nc.feels_like = f->valuedouble;
                                  nc.have_mask |= 1u << CB_WX_BIT_FEELS_LIKE; }
        if (cJSON_IsNumber(lo)) { nc.temp_min = lo->valuedouble;
                                  nc.have_mask |= 1u << CB_WX_BIT_TEMP_MIN; }
        if (cJSON_IsNumber(hi)) { nc.temp_max = hi->valuedouble;
                                  nc.have_mask |= 1u << CB_WX_BIT_TEMP_MAX; }
        if (cJSON_IsNumber(h))  { nc.humidity = h->valueint;
                                  nc.have_mask |= 1u << CB_WX_BIT_HUMIDITY; }
        if (cJSON_IsNumber(p))  { nc.pressure = p->valueint;
                                  nc.have_mask |= 1u << CB_WX_BIT_PRESSURE; }
    }

    cJSON *vis = cJSON_GetObjectItem(root, "visibility");
    if (cJSON_IsNumber(vis)) {
        nc.visibility_m = vis->valueint;
        nc.have_mask |= 1u << CB_WX_BIT_VISIBILITY;
    }

    cJSON *wind = cJSON_GetObjectItem(root, "wind");
    if (wind) {
        cJSON *s = cJSON_GetObjectItem(wind, "speed");
        cJSON *dg = cJSON_GetObjectItem(wind, "deg");
        cJSON *g = cJSON_GetObjectItem(wind, "gust");
        if (cJSON_IsNumber(s) && cJSON_IsNumber(dg)) {
            nc.wind_speed = s->valuedouble;
            nc.wind_deg   = dg->valueint;
            nc.have_mask |= 1u << CB_WX_BIT_WIND;
        }
        if (cJSON_IsNumber(g)) {
            nc.wind_gust = g->valuedouble;
            nc.have_mask |= 1u << CB_WX_BIT_WIND_GUST;
        }
    }

    cJSON *clouds = cJSON_GetObjectItem(root, "clouds");
    if (clouds) {
        cJSON *a = cJSON_GetObjectItem(clouds, "all");
        if (cJSON_IsNumber(a)) {
            nc.clouds = a->valueint;
            nc.have_mask |= 1u << CB_WX_BIT_CLOUDS;
        }
    }

    cJSON *rain = cJSON_GetObjectItem(root, "rain");
    if (rain) {
        cJSON *h1 = cJSON_GetObjectItem(rain, "1h");
        if (cJSON_IsNumber(h1)) {
            nc.rain_1h = h1->valuedouble;
            nc.have_mask |= 1u << CB_WX_BIT_RAIN_1H;
        }
    }
    cJSON *snow = cJSON_GetObjectItem(root, "snow");
    if (snow) {
        cJSON *h1 = cJSON_GetObjectItem(snow, "1h");
        if (cJSON_IsNumber(h1)) {
            nc.snow_1h = h1->valuedouble;
            nc.have_mask |= 1u << CB_WX_BIT_SNOW_1H;
        }
    }

    cJSON *tz = cJSON_GetObjectItem(root, "timezone");
    if (cJSON_IsNumber(tz)) {
        nc.tz_offset_s = tz->valueint;
    }
    cJSON *sys = cJSON_GetObjectItem(root, "sys");
    if (sys) {
        cJSON *sr = cJSON_GetObjectItem(sys, "sunrise");
        cJSON *ss = cJSON_GetObjectItem(sys, "sunset");
        if (cJSON_IsNumber(sr)) {
            nc.sunrise_utc = (int64_t)sr->valuedouble;
            nc.have_mask |= 1u << CB_WX_BIT_SUNRISE;
        }
        if (cJSON_IsNumber(ss)) {
            nc.sunset_utc = (int64_t)ss->valuedouble;
            nc.have_mask |= 1u << CB_WX_BIT_SUNSET;
        }
    }

    cJSON *name = cJSON_GetObjectItem(root, "name");
    if (cJSON_IsString(name) && name->valuestring && name->valuestring[0]) {
        strlcpy(nc.city_name, name->valuestring, sizeof(nc.city_name));
        nc.have_mask |= 1u << CB_WX_BIT_CITY_NAME;
    }

    cJSON_Delete(root);

    nc.valid = true;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cache = nc;
    xSemaphoreGive(s_lock);

    weather_render();
    g_state.weather_ok = true;
    ESP_LOGI(TAG, "%s", g_state.weather_text);
    return true;
}
