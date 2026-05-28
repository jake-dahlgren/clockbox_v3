// SPDX-License-Identifier: MIT
//
// Clockbox web server + OTA.
//
// Routes:
//   GET  /                  -> SPA (embedded www/index.html)
//   GET  /app.css|/app.js   -> embedded static assets
//   GET  /api/status        -> live runtime flags + time/mode (JSON)
//   GET  /api/settings      -> full persisted settings (JSON)
//   POST /api/settings      -> partial merge (JSON body)
//   GET  /api/alarms        -> {alarms:[...]}
//   POST /api/alarms        -> {alarms:[...]}
//   GET  /api/presets       -> {presets:[...]}
//   POST /api/presets       -> {presets:[...]}
//   POST /api/preset/apply?n=N -> copy preset into live state + persist
//   GET  /api/tz_list       -> hardcoded US zone table
//   GET  /serverIndex       -> firmware upload form (HTTP Basic auth)
//   POST /update            -> OTA upload (HTTP Basic auth)
//
// Settings writes mark the in-RAM blob dirty; settings.c flushes to NVS
// after a 5 s debounce. The only authenticated routes are the firmware
// upload endpoints; the JSON config API is open on the local network by
// design (matches the original Clockbox v2 trust model).

#include "web_ota.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "app_state.h"
#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"
#include "sdkconfig.h"
#include "settings.h"
#include "time_sync.h"
#include "wifi_sta.h"

static const char *TAG = "web";

// ---------------------------------------------------------------------------
// Embedded SPA assets (registered in main/CMakeLists.txt EMBED_TXTFILES).
// ---------------------------------------------------------------------------
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[]   asm("_binary_index_html_end");
extern const char app_css_start[]    asm("_binary_app_css_start");
extern const char app_css_end[]      asm("_binary_app_css_end");
extern const char app_js_start[]     asm("_binary_app_js_start");
extern const char app_js_end[]       asm("_binary_app_js_end");
extern const char setup_html_start[] asm("_binary_setup_html_start");
extern const char setup_html_end[]   asm("_binary_setup_html_end");

// ---------------------------------------------------------------------------
// US time-zone table for the location tab. Compact, hand-curated; covers
// the common cases. Extending this only requires touching the table.
// ---------------------------------------------------------------------------
typedef struct {
    const char *id;
    const char *label;
    const char *posix;
} tz_entry_t;

static const tz_entry_t TZ_TABLE[] = {
    { "US/Eastern",      "Eastern (New York)",      "EST5EDT,M3.2.0,M11.1.0" },
    { "US/Central",      "Central (Chicago)",       "CST6CDT,M3.2.0,M11.1.0" },
    { "US/Mountain",     "Mountain (Denver)",       "MST7MDT,M3.2.0,M11.1.0" },
    { "US/Arizona",      "Arizona (no DST)",        "MST7" },
    { "US/Pacific",      "Pacific (Los Angeles)",   "PST8PDT,M3.2.0,M11.1.0" },
    { "US/Alaska",       "Alaska (Anchorage)",      "AKST9AKDT,M3.2.0,M11.1.0" },
    { "US/Hawaii",       "Hawaii (no DST)",         "HST10" },
    { "US/Indiana-East", "Indiana East",            "EST5EDT,M3.2.0,M11.1.0" },
};
#define TZ_TABLE_LEN (sizeof(TZ_TABLE) / sizeof(TZ_TABLE[0]))

// ---------------------------------------------------------------------------
// Static legacy pages (firmware upload).
// ---------------------------------------------------------------------------

static const char SERVER_INDEX_HTML[] =
    "<!doctype html><html><body><h1>Clockbox firmware update</h1>"
    "<form method='POST' action='/update' enctype='multipart/form-data'>"
    "<input type='file' name='update'>"
    "<input type='submit' value='Update'></form></body></html>";

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static bool basic_auth_ok(httpd_req_t *req)
{
    char hdr[128];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"clockbox\"");
        httpd_resp_send(req, "auth required", HTTPD_RESP_USE_STRLEN);
        return false;
    }
    if (strstr(hdr, CONFIG_CLOCKBOX_OTA_USERNAME) == NULL) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_send(req, "bad auth", HTTPD_RESP_USE_STRLEN);
        return false;
    }
    return true;
}

static int get_query_int(httpd_req_t *req, const char *key, int dflt)
{
    char qbuf[64];
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK) return dflt;
    char val[16];
    if (httpd_query_key_value(qbuf, key, val, sizeof(val)) != ESP_OK) return dflt;
    return atoi(val);
}

static esp_err_t send_static(httpd_req_t *req, const char *mime,
                             const char *start, const char *end)
{
    // EMBED_TXTFILES appends a NUL byte so the symbol is a valid C string;
    // `_end` therefore points one past that NUL. Subtract 1 from the size
    // so the HTTP response does not include the trailing NUL (which can
    // break JS parsing in strict browsers and adds a stray byte to HTML).
    size_t len = (size_t)(end - start);
    if (len > 0) len -= 1;
    httpd_resp_set_type(req, mime);
    return httpd_resp_send(req, start, len);
}

// Read entire POST body into a heap buffer (caller must free). Caps size
// at `max` to avoid runaway allocations.
static char *read_body(httpd_req_t *req, size_t max, int *out_len)
{
    int total = req->content_len;
    if (total <= 0 || total > (int)max) return NULL;
    char *buf = malloc(total + 1);
    if (!buf) return NULL;
    int got = 0;
    while (got < total) {
        int n = httpd_req_recv(req, buf + got, total - got);
        if (n <= 0) {
            if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
            free(buf);
            return NULL;
        }
        got += n;
    }
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!s) { httpd_resp_send_500(req); return ESP_FAIL; }
    httpd_resp_set_type(req, "application/json");
    esp_err_t e = httpd_resp_send(req, s, strlen(s));
    free(s);
    return e;
}

static esp_err_t send_ok(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
}

// Pull an optional string out of a JSON object into a fixed buffer. No-op
// if the field is missing or not a string.
static void json_get_str(const cJSON *obj, const char *key, char *dst, size_t dst_sz)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(v) && v->valuestring) {
        strlcpy(dst, v->valuestring, dst_sz);
    }
}

static bool json_get_int(const cJSON *obj, const char *key, int *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(v)) { *out = v->valueint; return true; }
    return false;
}

// ---------------------------------------------------------------------------
// /api/status
// ---------------------------------------------------------------------------

static esp_err_t status_get(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "wifi",    g_state.wifi_connected);
    cJSON_AddBoolToObject(root, "ntp",     g_state.ntp_synced);
    cJSON_AddBoolToObject(root, "rtc",     g_state.rtc_updated);
    cJSON_AddBoolToObject(root, "weather", g_state.weather_ok);
    cJSON_AddBoolToObject(root, "ota",     g_state.ota_ready);
    cJSON_AddBoolToObject(root, "alarm_active", g_state.alarm_active);
    cJSON_AddStringToObject(root, "time", g_state.time_text);
    cJSON_AddNumberToObject(root, "display_mode", g_state.display_mode);
    cJSON_AddNumberToObject(root, "brightness",   g_state.brightness);
    return send_json(req, root);
}

// ---------------------------------------------------------------------------
// /api/settings  (GET full blob, POST partial merge)
// ---------------------------------------------------------------------------

static cJSON *build_alarm(const cb_alarm_t *a)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "enabled",   a->enabled);
    cJSON_AddNumberToObject(o, "hour",      a->hour);
    cJSON_AddNumberToObject(o, "minute",    a->minute);
    cJSON_AddNumberToObject(o, "days_mask", a->days_mask);
    cJSON_AddStringToObject(o, "message",   a->message);
    return o;
}

static cJSON *build_preset(const cb_preset_t *p)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name",             p->name);
    cJSON_AddNumberToObject(o, "color",            p->color);
    cJSON_AddNumberToObject(o, "display_mode",     p->display_mode);
    cJSON_AddNumberToObject(o, "hide_status_leds", p->hide_status_leds);
    cJSON_AddNumberToObject(o, "brightness",       p->brightness);
    return o;
}

static esp_err_t settings_get_handler(httpd_req_t *req)
{
    const clockbox_settings_t *c = settings_get();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "brightness",       c->brightness);
    cJSON_AddNumberToObject(root, "display_mode",     c->display_mode);
    cJSON_AddNumberToObject(root, "hide_status_leds", c->hide_status_leds);
    cJSON_AddNumberToObject(root, "color",            c->dynamic_color);
    cJSON_AddNumberToObject(root, "active_preset",    c->active_preset);
    cJSON_AddStringToObject(root, "owm_city",         c->owm_city);
    cJSON_AddStringToObject(root, "owm_state",        c->owm_state);
    cJSON_AddStringToObject(root, "tz_id",            c->tz_id);
    cJSON_AddStringToObject(root, "posix_tz",         c->posix_tz);

    cJSON *al = cJSON_AddArrayToObject(root, "alarms");
    for (int i = 0; i < CB_NUM_ALARMS; ++i) cJSON_AddItemToArray(al, build_alarm(&c->alarms[i]));
    cJSON *pr = cJSON_AddArrayToObject(root, "presets");
    for (int i = 0; i < CB_NUM_PRESETS; ++i) cJSON_AddItemToArray(pr, build_preset(&c->presets[i]));
    return send_json(req, root);
}

static esp_err_t settings_post_handler(httpd_req_t *req)
{
    char *body = read_body(req, 4096, NULL);
    if (!body) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body"); return ESP_FAIL; }
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "json"); return ESP_FAIL; }

    clockbox_settings_t *s = settings_get_mut();
    int iv;
    bool tz_changed = false;

    if (json_get_int(root, "brightness", &iv)) {
        if (iv < 1) iv = 1;
        if (iv > 5) iv = 5;
        s->brightness = iv; g_state.brightness = iv;
    }
    if (json_get_int(root, "display_mode", &iv)) {
        if (iv < 0) iv = 0;
        if (iv > 2) iv = 2;
        s->display_mode = iv; g_state.display_mode = (display_mode_t)iv;
    }
    if (json_get_int(root, "hide_status_leds", &iv)) {
        s->hide_status_leds = iv ? 1 : 0;
        g_state.hide_status_leds = iv ? true : false;
    }
    if (json_get_int(root, "color", &iv)) {
        s->dynamic_color = (uint16_t)iv;
        g_state.dynamic_color = (uint16_t)iv;
    }
    char prev_tz[CB_POSIX_TZ_LEN];
    strlcpy(prev_tz, s->posix_tz, sizeof(prev_tz));
    json_get_str(root, "owm_city",  s->owm_city,  sizeof(s->owm_city));
    json_get_str(root, "owm_state", s->owm_state, sizeof(s->owm_state));
    json_get_str(root, "tz_id",     s->tz_id,     sizeof(s->tz_id));
    json_get_str(root, "posix_tz",  s->posix_tz,  sizeof(s->posix_tz));
    if (strcmp(prev_tz, s->posix_tz) != 0) tz_changed = true;

    // Manual changes deselect any active preset.
    s->active_preset = -1;

    cJSON_Delete(root);
    settings_mark_dirty();
    if (tz_changed) time_sync_reapply_tz();
    return send_ok(req);
}

// ---------------------------------------------------------------------------
// /api/alarms
// ---------------------------------------------------------------------------

static esp_err_t alarms_get_handler(httpd_req_t *req)
{
    const clockbox_settings_t *c = settings_get();
    cJSON *root = cJSON_CreateObject();
    cJSON *al = cJSON_AddArrayToObject(root, "alarms");
    for (int i = 0; i < CB_NUM_ALARMS; ++i) cJSON_AddItemToArray(al, build_alarm(&c->alarms[i]));
    return send_json(req, root);
}

static esp_err_t alarms_post_handler(httpd_req_t *req)
{
    char *body = read_body(req, 4096, NULL);
    if (!body) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body"); return ESP_FAIL; }
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "json"); return ESP_FAIL; }

    cJSON *al = cJSON_GetObjectItemCaseSensitive(root, "alarms");
    if (cJSON_IsArray(al)) {
        clockbox_settings_t *s = settings_get_mut();
        int i = 0;
        cJSON *item;
        cJSON_ArrayForEach(item, al) {
            if (i >= CB_NUM_ALARMS) break;
            cb_alarm_t *a = &s->alarms[i++];
            memset(a, 0, sizeof(*a));
            int v;
            if (json_get_int(item, "enabled",   &v)) a->enabled   = v ? 1 : 0;
            if (json_get_int(item, "hour",      &v)) a->hour      = (v < 0 || v > 23) ? 0 : v;
            if (json_get_int(item, "minute",    &v)) a->minute    = (v < 0 || v > 59) ? 0 : v;
            if (json_get_int(item, "days_mask", &v)) a->days_mask = (uint8_t)(v & 0x7F);
            json_get_str(item, "message", a->message, sizeof(a->message));
        }
    }
    cJSON_Delete(root);
    settings_mark_dirty();
    return send_ok(req);
}

// ---------------------------------------------------------------------------
// /api/presets
// ---------------------------------------------------------------------------

static esp_err_t presets_get_handler(httpd_req_t *req)
{
    const clockbox_settings_t *c = settings_get();
    cJSON *root = cJSON_CreateObject();
    cJSON *pr = cJSON_AddArrayToObject(root, "presets");
    for (int i = 0; i < CB_NUM_PRESETS; ++i) cJSON_AddItemToArray(pr, build_preset(&c->presets[i]));
    return send_json(req, root);
}

static esp_err_t presets_post_handler(httpd_req_t *req)
{
    char *body = read_body(req, 2048, NULL);
    if (!body) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body"); return ESP_FAIL; }
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "json"); return ESP_FAIL; }

    cJSON *pr = cJSON_GetObjectItemCaseSensitive(root, "presets");
    if (cJSON_IsArray(pr)) {
        clockbox_settings_t *s = settings_get_mut();
        int i = 0;
        cJSON *item;
        cJSON_ArrayForEach(item, pr) {
            if (i >= CB_NUM_PRESETS) break;
            cb_preset_t *p = &s->presets[i++];
            memset(p, 0, sizeof(*p));
            int v;
            json_get_str(item, "name", p->name, sizeof(p->name));
            if (json_get_int(item, "color",            &v)) p->color            = (uint16_t)v;
            if (json_get_int(item, "display_mode",     &v)) p->display_mode     = (uint8_t)(v & 3);
            if (json_get_int(item, "hide_status_leds", &v)) p->hide_status_leds = v ? 1 : 0;
            if (json_get_int(item, "brightness",       &v)) p->brightness       = (v < 1) ? 1 : ((v > 5) ? 5 : v);
        }
    }
    cJSON_Delete(root);
    settings_mark_dirty();
    return send_ok(req);
}

static esp_err_t preset_apply_handler(httpd_req_t *req)
{
    int n = get_query_int(req, "n", -1);
    if (n < 0 || n >= CB_NUM_PRESETS) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad n");
        return ESP_FAIL;
    }
    clockbox_settings_t *s = settings_get_mut();
    const cb_preset_t *p = &s->presets[n];
    s->dynamic_color    = p->color;
    s->display_mode     = p->display_mode;
    s->hide_status_leds = p->hide_status_leds;
    if (p->brightness) s->brightness = p->brightness;
    s->active_preset    = (int8_t)n;

    g_state.dynamic_color    = s->dynamic_color;
    g_state.display_mode     = (display_mode_t)s->display_mode;
    g_state.hide_status_leds = s->hide_status_leds != 0;
    g_state.brightness       = s->brightness;

    settings_mark_dirty();
    ESP_LOGI(TAG, "preset %d applied", n);
    return send_ok(req);
}

// ---------------------------------------------------------------------------
// /api/wifi  - list/edit saved networks
// ---------------------------------------------------------------------------

static esp_err_t wifi_get_handler(httpd_req_t *req)
{
    const clockbox_settings_t *c = settings_get();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "active_ssid", g_state.wifi_active_ssid);
    cJSON_AddBoolToObject(root, "ap_mode", g_state.wifi_ap_mode);
    cJSON *arr = cJSON_AddArrayToObject(root, "networks");
    for (int i = 0; i < CB_NUM_WIFI; ++i) {
        const cb_wifi_net_t *n = &c->wifi_nets[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "slot", i);
        cJSON_AddStringToObject(o, "ssid", n->ssid);
        // Passwords NEVER leave the device. Only report whether one is set.
        cJSON_AddBoolToObject(o, "has_password", n->password[0] != '\0');
        cJSON_AddBoolToObject(o, "in_use", n->in_use != 0);
        cJSON_AddItemToArray(arr, o);
    }
    return send_json(req, root);
}

static esp_err_t wifi_post_handler(httpd_req_t *req)
{
    char *body = read_body(req, 4096, NULL);
    if (!body) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body"); return ESP_FAIL; }
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "json"); return ESP_FAIL; }

    cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "networks");
    if (!cJSON_IsArray(arr)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "networks");
        return ESP_FAIL;
    }

    clockbox_settings_t *s = settings_get_mut();
    cJSON *item;
    cJSON_ArrayForEach(item, arr) {
        int slot;
        if (!json_get_int(item, "slot", &slot)) continue;
        if (slot < 0 || slot >= CB_NUM_WIFI) continue;
        cb_wifi_net_t *n = &s->wifi_nets[slot];

        const cJSON *jssid    = cJSON_GetObjectItemCaseSensitive(item, "ssid");
        const cJSON *jpw      = cJSON_GetObjectItemCaseSensitive(item, "password");
        const cJSON *jin_use  = cJSON_GetObjectItemCaseSensitive(item, "in_use");

        // SSID: empty + in_use=false -> erase slot.
        bool want_in_use = n->in_use != 0;
        if (cJSON_IsBool(jin_use)) want_in_use = cJSON_IsTrue(jin_use);

        const char *new_ssid = NULL;
        if (cJSON_IsString(jssid) && jssid->valuestring) new_ssid = jssid->valuestring;

        if (new_ssid && new_ssid[0] == '\0' && !want_in_use) {
            memset(n, 0, sizeof(*n));
            continue;
        }
        if (new_ssid) {
            strlcpy(n->ssid, new_ssid, sizeof(n->ssid));
        }
        // Password: null/missing -> preserve. Non-null string -> replace
        // (empty string clears = open network).
        if (cJSON_IsString(jpw) && jpw->valuestring) {
            strlcpy(n->password, jpw->valuestring, sizeof(n->password));
        }
        n->in_use = (want_in_use && n->ssid[0]) ? 1 : 0;
    }

    cJSON_Delete(root);
    settings_mark_dirty();
    wifi_mgr_notify_changed();
    return send_ok(req);
}

static esp_err_t wifi_forget_handler(httpd_req_t *req)
{
    int n = get_query_int(req, "n", -1);
    if (n < 0 || n >= CB_NUM_WIFI) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad n");
        return ESP_FAIL;
    }
    clockbox_settings_t *s = settings_get_mut();
    memset(&s->wifi_nets[n], 0, sizeof(s->wifi_nets[n]));
    settings_mark_dirty();
    wifi_mgr_notify_changed();
    return send_ok(req);
}

static esp_err_t wifi_scan_handler(httpd_req_t *req)
{
    enum { MAX = 24 };
    wifi_mgr_scan_entry_t entries[MAX];
    size_t got = 0;
    esp_err_t err = wifi_mgr_scan(entries, MAX, &got);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "scan");
        return ESP_FAIL;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "results");
    for (size_t i = 0; i < got; ++i) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", entries[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", entries[i].rssi);
        cJSON_AddNumberToObject(o, "auth", entries[i].authmode);
        cJSON_AddItemToArray(arr, o);
    }
    return send_json(req, root);
}

// ---------------------------------------------------------------------------
// /api/tz_list
// ---------------------------------------------------------------------------

static esp_err_t tz_list_handler(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "zones");
    for (size_t i = 0; i < TZ_TABLE_LEN; ++i) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id",    TZ_TABLE[i].id);
        cJSON_AddStringToObject(o, "label", TZ_TABLE[i].label);
        cJSON_AddStringToObject(o, "posix", TZ_TABLE[i].posix);
        cJSON_AddItemToArray(arr, o);
    }
    return send_json(req, root);
}

// ---------------------------------------------------------------------------
// Static asset handlers
// ---------------------------------------------------------------------------

static esp_err_t root_get(httpd_req_t *req)
{
    // While provisioning, serve the lightweight setup page at "/" so a
    // freshly-connected phone lands on it without typing /setup.
    if (g_state.wifi_ap_mode) {
        return send_static(req, "text/html; charset=utf-8",
                           setup_html_start, setup_html_end);
    }
    return send_static(req, "text/html; charset=utf-8",
                       index_html_start, index_html_end);
}
static esp_err_t setup_get(httpd_req_t *req)
{
    return send_static(req, "text/html; charset=utf-8",
                       setup_html_start, setup_html_end);
}
static esp_err_t css_get(httpd_req_t *req)
{
    return send_static(req, "text/css", app_css_start, app_css_end);
}
static esp_err_t js_get(httpd_req_t *req)
{
    return send_static(req, "application/javascript",
                       app_js_start, app_js_end);
}

static esp_err_t server_index_get(httpd_req_t *req)
{
    if (!basic_auth_ok(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, SERVER_INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

// ---------------------------------------------------------------------------
// OTA upload. Streams a multipart body straight into esp_ota_write,
// holding back the last 96 bytes (the closing boundary) until end-of-stream.
// ---------------------------------------------------------------------------

static esp_err_t update_post(httpd_req_t *req)
{
    if (!basic_auth_ok(req)) return ESP_OK;

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "OTA writing to %s @ 0x%08x", part->label,
             (unsigned)part->address);

    esp_ota_handle_t handle = 0;
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    enum { BUF = 2048, TAIL_RESERVE = 96 };
    char *buf = malloc(BUF);
    if (!buf) {
        esp_ota_abort(handle);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    int remaining = req->content_len;
    bool past_headers = false;
    char tail[TAIL_RESERVE];
    size_t tail_len = 0;

    while (remaining > 0) {
        int got = httpd_req_recv(req, buf, BUF < remaining ? BUF : remaining);
        if (got <= 0) {
            if (got == HTTPD_SOCK_ERR_TIMEOUT) continue;
            esp_ota_abort(handle);
            free(buf);
            return ESP_FAIL;
        }
        remaining -= got;

        char *data = buf;
        int   len  = got;

        if (!past_headers) {
            char *p = memmem(buf, got, "\r\n\r\n", 4);
            if (!p) continue;
            int hdr_len = (p + 4) - buf;
            data = p + 4;
            len = got - hdr_len;
            past_headers = true;
        }

        size_t total = tail_len + len;
        size_t hold  = total > TAIL_RESERVE ? TAIL_RESERVE : total;
        size_t writ  = total - hold;

        if (writ > 0) {
            size_t from_tail = writ < tail_len ? writ : tail_len;
            if (from_tail > 0) {
                esp_ota_write(handle, tail, from_tail);
                memmove(tail, tail + from_tail, tail_len - from_tail);
                tail_len -= from_tail;
                writ -= from_tail;
            }
            if (writ > 0) {
                esp_ota_write(handle, data, writ);
                data += writ;
                len  -= writ;
            }
        }

        if (len > 0) {
            if (tail_len + (size_t)len > TAIL_RESERVE) {
                size_t drop = tail_len + len - TAIL_RESERVE;
                memmove(tail, tail + drop, tail_len - drop);
                tail_len -= drop;
            }
            memcpy(tail + tail_len, data, len);
            tail_len += len;
        }
    }

    free(buf);

    if (esp_ota_end(handle) != ESP_OK ||
        esp_ota_set_boot_partition(part) != ESP_OK) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    httpd_resp_sendstr(req, "OK - rebooting");
    ESP_LOGI(TAG, "OTA success - restarting");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Bring-up
// ---------------------------------------------------------------------------

esp_err_t web_ota_start(void)
{
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(CONFIG_CLOCKBOX_HOSTNAME);
        mdns_instance_name_set("clockbox v3");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 24;

    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) return err;

    static const httpd_uri_t routes[] = {
        { .uri = "/",                  .method = HTTP_GET,  .handler = root_get },
        { .uri = "/setup",             .method = HTTP_GET,  .handler = setup_get },
        { .uri = "/app.css",           .method = HTTP_GET,  .handler = css_get },
        { .uri = "/app.js",            .method = HTTP_GET,  .handler = js_get },
        { .uri = "/api/status",        .method = HTTP_GET,  .handler = status_get },
        { .uri = "/api/settings",      .method = HTTP_GET,  .handler = settings_get_handler },
        { .uri = "/api/settings",      .method = HTTP_POST, .handler = settings_post_handler },
        { .uri = "/api/alarms",        .method = HTTP_GET,  .handler = alarms_get_handler },
        { .uri = "/api/alarms",        .method = HTTP_POST, .handler = alarms_post_handler },
        { .uri = "/api/presets",       .method = HTTP_GET,  .handler = presets_get_handler },
        { .uri = "/api/presets",       .method = HTTP_POST, .handler = presets_post_handler },
        { .uri = "/api/preset/apply",  .method = HTTP_POST, .handler = preset_apply_handler },
        { .uri = "/api/wifi",          .method = HTTP_GET,  .handler = wifi_get_handler },
        { .uri = "/api/wifi",          .method = HTTP_POST, .handler = wifi_post_handler },
        { .uri = "/api/wifi/scan",     .method = HTTP_POST, .handler = wifi_scan_handler },
        { .uri = "/api/wifi/forget",   .method = HTTP_POST, .handler = wifi_forget_handler },
        { .uri = "/api/tz_list",       .method = HTTP_GET,  .handler = tz_list_handler },
        { .uri = "/serverIndex",       .method = HTTP_GET,  .handler = server_index_get },
        { .uri = "/update",            .method = HTTP_POST, .handler = update_post },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        httpd_register_uri_handler(srv, &routes[i]);
    }

    g_state.ota_ready = true;
    ESP_LOGI(TAG, "web server up at http://%s.local/", CONFIG_CLOCKBOX_HOSTNAME);
    return ESP_OK;
}
