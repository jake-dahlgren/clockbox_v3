// SPDX-License-Identifier: MIT
#include "geo_ip.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"

static const char *TAG = "geo_ip";

#define GEO_URL       "https://ipapi.co/json/"
#define GEO_MAX_RESP  2048

typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} resp_t;

static esp_err_t on_http_event(esp_http_client_event_t *e)
{
    resp_t *r = (resp_t *)e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && r &&
        !esp_http_client_is_chunked_response(e->client)) {
        size_t room = (r->len + e->data_len < r->cap)
                        ? e->data_len
                        : (r->cap - r->len - 1);
        if (room > 0) {
            memcpy(r->buf + r->len, e->data, room);
            r->len += room;
            r->buf[r->len] = '\0';
        }
    }
    return ESP_OK;
}

// ipapi.co returns:
//   {
//     "ip": "...",
//     "city": "Milwaukee",
//     "region": "Wisconsin",
//     "region_code": "WI",
//     "country_code": "US",
//     "postal": "53202",
//     "latitude": 43.0386,
//     "longitude": -87.9067,
//     "timezone": "America/Chicago",
//     "utc_offset": "-0500",
//     ...
//   }
// On rate-limit / error it instead returns {"error": true, "reason": "..."}.

bool cb_geo_lookup(cb_geo_result_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    char *body = malloc(GEO_MAX_RESP);
    if (!body) return false;
    body[0] = '\0';
    resp_t resp = { .buf = body, .len = 0, .cap = GEO_MAX_RESP };

    esp_http_client_config_t cfg = {
        .url               = GEO_URL,
        .event_handler     = on_http_event,
        .user_data         = &resp,
        .timeout_ms        = 10000,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    // ipapi.co rejects requests without a UA header.
    esp_http_client_set_header(cli, "User-Agent", "clockbox/3");
    esp_http_client_set_header(cli, "Accept",     "application/json");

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

    cJSON *jerr = cJSON_GetObjectItemCaseSensitive(root, "error");
    if (cJSON_IsTrue(jerr)) {
        cJSON *jreason = cJSON_GetObjectItemCaseSensitive(root, "reason");
        ESP_LOGW(TAG, "ipapi.co error: %s",
                 (cJSON_IsString(jreason) && jreason->valuestring)
                     ? jreason->valuestring : "?");
        cJSON_Delete(root);
        return false;
    }

    cJSON *jcity = cJSON_GetObjectItemCaseSensitive(root, "city");
    cJSON *jreg  = cJSON_GetObjectItemCaseSensitive(root, "region_code");
    cJSON *jcc   = cJSON_GetObjectItemCaseSensitive(root, "country_code");
    cJSON *jtz   = cJSON_GetObjectItemCaseSensitive(root, "timezone");
    cJSON *jlat  = cJSON_GetObjectItemCaseSensitive(root, "latitude");
    cJSON *jlon  = cJSON_GetObjectItemCaseSensitive(root, "longitude");

    if (cJSON_IsString(jcity) && jcity->valuestring) {
        strlcpy(out->city, jcity->valuestring, sizeof(out->city));
    }
    if (cJSON_IsString(jreg) && jreg->valuestring) {
        strlcpy(out->region, jreg->valuestring, sizeof(out->region));
    }
    if (cJSON_IsString(jcc) && jcc->valuestring) {
        strlcpy(out->country, jcc->valuestring, sizeof(out->country));
    }
    if (cJSON_IsString(jtz) && jtz->valuestring) {
        strlcpy(out->iana, jtz->valuestring, sizeof(out->iana));
    }
    if (cJSON_IsNumber(jlat)) out->lat = jlat->valuedouble;
    if (cJSON_IsNumber(jlon)) out->lon = jlon->valuedouble;

    cJSON_Delete(root);

    // Require at least lat/lon + IANA; without those there is nothing
    // useful to apply.
    out->valid = (out->iana[0] != '\0') ||
                 (out->lat != 0.0 || out->lon != 0.0);

    ESP_LOGI(TAG, "lookup: %s, %s, %s tz=%s lat=%.4f lon=%.4f",
             out->city, out->region, out->country, out->iana,
             out->lat, out->lon);
    return out->valid;
}
