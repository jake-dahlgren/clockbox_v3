// SPDX-License-Identifier: MIT
//
// Clockbox web server + OTA.
//
// Routes:
//   GET  /                  -> SPA (embedded www/index.html)
//   GET  /app.css|/app.js   -> embedded static assets
//   GET  /api/status        -> live runtime flags + time/mode (JSON)
//   GET  /api/settings      -> full persisted settings (JSON; optional auth)
//   POST /api/settings      -> partial merge (JSON body; optional auth)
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
// after a 5 s debounce. Firmware upload endpoints always require HTTP
// Basic auth. The settings/config API and STA-mode SPA can also require
// that same credential pair when enabled from the Security tab.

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
#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"
#include "mdns.h"
#include "sdkconfig.h"
#include "settings.h"
#include "time_sync.h"
#include "weather.h"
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
// US time-zone table for the location tab.
// Definition lives in tz_table.c so the IP-geolocation auto-TZ code can
// share the same id/posix/iana mapping.
// ---------------------------------------------------------------------------
#include "tz_table.h"

// ---------------------------------------------------------------------------
// Static legacy pages (firmware upload).
// ---------------------------------------------------------------------------

// Minimal firmware-upload page. Uses XHR so we can report upload progress
// (the chip is silent for ~30s while the multi-MB image streams in, and a
// plain <form> POST gives the user no feedback at all).
static const char SERVER_INDEX_HTML[] =
    "<!doctype html><html><head><meta charset='utf-8'>"
    "<title>Clockbox firmware update</title>"
    "<style>"
    "body{font-family:sans-serif;max-width:480px;margin:2em auto;padding:0 1em}"
    "progress{width:100%;height:1.4em}"
    "#status{margin-top:.6em;font-family:monospace;white-space:pre-wrap}"
    "button{padding:.5em 1em;font-size:1em}"
    "</style></head><body>"
    "<h1>Clockbox firmware update</h1>"
    "<input type='file' id='f' accept='.bin'><br><br>"
    "<button id='go'>Upload</button>"
    "<progress id='p' value='0' max='100' style='display:none'></progress>"
    "<div id='status'></div>"
    "<script>"
    "var s=document.getElementById('status'),p=document.getElementById('p');"
    "document.getElementById('go').onclick=function(){"
    "var f=document.getElementById('f').files[0];"
    "if(!f){s.textContent='Pick a .bin file first';return;}"
    "var fd=new FormData();fd.append('update',f);"
    "var x=new XMLHttpRequest();x.open('POST','/update');"
    "p.style.display='block';p.value=0;s.textContent='Uploading '+f.name+' ('+f.size+' bytes)...';"
    "x.upload.onprogress=function(e){if(e.lengthComputable){"
    "var pct=Math.round(e.loaded*100/e.total);p.value=pct;"
    "s.textContent='Uploading: '+pct+'%  ('+e.loaded+' / '+e.total+' bytes)';}};"
    "x.onload=function(){if(x.status===200){"
    "s.textContent='Upload OK. Device is rebooting...';p.value=100;"
    "}else{s.textContent='Upload failed: HTTP '+x.status+'\\n'+x.responseText;}};"
    "x.onerror=function(){s.textContent='Network error during upload';};"
    "x.send(fd);};"
    "</script></body></html>";

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static void auth_hash_password_bytes(const unsigned char *input, size_t len,
                                     uint8_t out[CB_WEB_AUTH_SHA256_LEN])
{
    memset(out, 0, CB_WEB_AUTH_SHA256_LEN);
    if (!input) {
        input = (const unsigned char *)"";
        len = 0;
    }
    (void)mbedtls_sha256(input, len, out, 0);
}

static bool auth_hash_is_zero(const uint8_t hash[CB_WEB_AUTH_SHA256_LEN])
{
    uint8_t accum = 0;
    for (size_t i = 0; i < CB_WEB_AUTH_SHA256_LEN; ++i) accum |= hash[i];
    return accum == 0;
}

static bool auth_hash_equal(const uint8_t a[CB_WEB_AUTH_SHA256_LEN],
                            const uint8_t b[CB_WEB_AUTH_SHA256_LEN])
{
    uint8_t diff = 0;
    for (size_t i = 0; i < CB_WEB_AUTH_SHA256_LEN; ++i) diff |= a[i] ^ b[i];
    return diff == 0;
}

static bool auth_username_valid(const char *username)
{
    if (!username || !username[0]) return false;
    size_t len = strlen(username);
    if (len >= CB_WEB_AUTH_USER_LEN) return false;
    for (const unsigned char *p = (const unsigned char *)username; *p; ++p) {
        if (*p == ':' || iscntrl(*p)) return false;
    }
    return true;
}

static bool auth_password_valid(const char *password)
{
    if (!password || !password[0]) return false;
    return strlen(password) <= CB_WEB_AUTH_PASS_MAX;
}

static const char *auth_expected_username(void)
{
    const clockbox_settings_t *c = settings_get();
    if (c->web_auth_username[0]) return c->web_auth_username;
    return CONFIG_CLOCKBOX_OTA_USERNAME;
}

static void auth_expected_password_hash(uint8_t out[CB_WEB_AUTH_SHA256_LEN])
{
    const clockbox_settings_t *c = settings_get();
    if (!auth_hash_is_zero(c->web_auth_password_sha256)) {
        memcpy(out, c->web_auth_password_sha256, CB_WEB_AUTH_SHA256_LEN);
        return;
    }
    auth_hash_password_bytes((const unsigned char *)CONFIG_CLOCKBOX_OTA_PASSWORD,
                             strlen(CONFIG_CLOCKBOX_OTA_PASSWORD), out);
}

static bool basic_auth_ok(httpd_req_t *req)
{
    // Expected header: "Authorization: Basic <base64(user:pass)>".
    char hdr[256];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"clockbox\"");
        httpd_resp_send(req, "auth required", HTTPD_RESP_USE_STRLEN);
        return false;
    }

    const char *p = hdr;
    while (*p == ' ' || *p == '\t') p++;
    if (strncasecmp(p, "Basic", 5) != 0) goto bad;
    p += 5;
    while (*p == ' ' || *p == '\t') p++;

    unsigned char decoded[128];
    size_t decoded_len = 0;
    if (mbedtls_base64_decode(decoded, sizeof(decoded) - 1, &decoded_len,
                              (const unsigned char *)p, strlen(p)) != 0) {
        goto bad;
    }

    unsigned char *sep = memchr(decoded, ':', decoded_len);
    if (!sep) goto bad;

    const size_t user_len = (size_t)(sep - decoded);
    const size_t pass_len = decoded_len - user_len - 1;

    const char *expected_user = auth_expected_username();
    if (strlen(expected_user) != user_len ||
        memcmp(decoded, expected_user, user_len) != 0) {
        goto bad;
    }

    uint8_t submitted_hash[CB_WEB_AUTH_SHA256_LEN];
    uint8_t expected_hash[CB_WEB_AUTH_SHA256_LEN];
    auth_hash_password_bytes(sep + 1, pass_len, submitted_hash);
    auth_expected_password_hash(expected_hash);

    if (!auth_hash_equal(submitted_hash, expected_hash)) {
        goto bad;
    }
    return true;

bad:
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"clockbox\"");
    httpd_resp_send(req, "bad auth", HTTPD_RESP_USE_STRLEN);
    return false;
}

static bool settings_auth_ok(httpd_req_t *req)
{
    if (!settings_get()->web_auth_required) return true;
    return basic_auth_ok(req);
}

static bool setup_wifi_auth_ok(httpd_req_t *req)
{
    if (g_state.wifi_ap_mode) return true;
    return settings_auth_ok(req);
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

static bool json_get_boolish(const cJSON *obj, const char *key, bool *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsBool(v)) {
        *out = cJSON_IsTrue(v);
        return true;
    }
    if (cJSON_IsNumber(v)) {
        *out = v->valueint != 0;
        return true;
    }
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
    if (!settings_auth_ok(req)) return ESP_OK;

    const clockbox_settings_t *c = settings_get();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "brightness",       c->brightness);
    cJSON_AddNumberToObject(root, "display_mode",     c->display_mode);
    cJSON_AddNumberToObject(root, "hide_status_leds", c->hide_status_leds);
    cJSON_AddNumberToObject(root, "color",            c->dynamic_color);
    cJSON_AddNumberToObject(root, "active_preset",    c->active_preset);
    cJSON_AddStringToObject(root, "owm_city",         c->owm_city);
    cJSON_AddStringToObject(root, "owm_state",        c->owm_state);
    cJSON_AddStringToObject(root, "owm_country",      c->owm_country);
    cJSON_AddNumberToObject(root, "owm_lat",          c->owm_lat);
    cJSON_AddNumberToObject(root, "owm_lon",          c->owm_lon);
    cJSON_AddNumberToObject(root, "auto_tz",          c->auto_tz);
    cJSON_AddNumberToObject(root, "auto_location",    c->auto_location);
    cJSON_AddStringToObject(root, "tz_id",            c->tz_id);
    cJSON_AddStringToObject(root, "posix_tz",         c->posix_tz);
    cJSON_AddStringToObject(root, "hostname",         c->hostname);
    cJSON_AddNumberToObject(root, "weather_fields",   (double)c->weather_fields);
    cJSON_AddBoolToObject(root,   "web_auth_required", c->web_auth_required != 0);
    cJSON_AddStringToObject(root, "web_auth_username", auth_expected_username());
    // OWM API key is never returned to the client; only report whether
    // one is set so the UI can prompt accordingly.
    cJSON_AddBoolToObject(root,   "has_owm_api_key",  c->owm_api_key[0] != '\0');

    // Static catalog of selectable weather scroll fields. Sent alongside
    // the current mask so the UI can render the Weather tab without
    // hardcoding the field list.
    cJSON *wxcat = cJSON_AddArrayToObject(root, "weather_field_catalog");
    for (size_t i = 0; i < weather_field_catalog_len(); ++i) {
        const weather_field_info_t *info = weather_field_catalog_get(i);
        cJSON *e = cJSON_CreateObject();
        cJSON_AddNumberToObject(e, "bit",   info->bit);
        cJSON_AddStringToObject(e, "id",    info->id);
        cJSON_AddStringToObject(e, "label", info->label);
        cJSON_AddItemToArray(wxcat, e);
    }

    cJSON *al = cJSON_AddArrayToObject(root, "alarms");
    for (int i = 0; i < CB_NUM_ALARMS; ++i) cJSON_AddItemToArray(al, build_alarm(&c->alarms[i]));
    cJSON *pr = cJSON_AddArrayToObject(root, "presets");
    for (int i = 0; i < CB_NUM_PRESETS; ++i) cJSON_AddItemToArray(pr, build_preset(&c->presets[i]));
    return send_json(req, root);
}

static esp_err_t settings_post_handler(httpd_req_t *req)
{
    if (!settings_auth_ok(req)) return ESP_OK;

    char *body = read_body(req, 4096, NULL);
    if (!body) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body"); return ESP_FAIL; }
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "json"); return ESP_FAIL; }

    clockbox_settings_t *s = settings_get_mut();
    int iv;
    bool tz_changed = false;
    bool owm_key_submitted = false;

    const cJSON *jauth_user = cJSON_GetObjectItemCaseSensitive(root, "web_auth_username");
    const cJSON *jauth_pw = cJSON_GetObjectItemCaseSensitive(root, "web_auth_password");
    if (cJSON_IsString(jauth_user) && jauth_user->valuestring &&
        !auth_username_valid(jauth_user->valuestring)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "web_auth_username must be 1-32 chars with no colon/control chars");
        return ESP_FAIL;
    }
    if (cJSON_IsString(jauth_pw) && jauth_pw->valuestring &&
        jauth_pw->valuestring[0] && !auth_password_valid(jauth_pw->valuestring)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "web_auth_password must be 1-64 chars");
        return ESP_FAIL;
    }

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
    json_get_str(root, "owm_city",    s->owm_city,    sizeof(s->owm_city));
    json_get_str(root, "owm_state",   s->owm_state,   sizeof(s->owm_state));
    json_get_str(root, "owm_country", s->owm_country, sizeof(s->owm_country));
    json_get_str(root, "tz_id",       s->tz_id,       sizeof(s->tz_id));
    json_get_str(root, "posix_tz",    s->posix_tz,    sizeof(s->posix_tz));
    if (strcmp(prev_tz, s->posix_tz) != 0) tz_changed = true;

    if (json_get_int(root, "auto_tz", &iv)) {
        s->auto_tz = iv ? 1 : 0;
    }
    if (json_get_int(root, "auto_location", &iv)) {
        s->auto_location = iv ? 1 : 0;
    }
    // Lat/lon are normally written by the geo-IP task, but accept them
    // here so a future UI / power user can pin a manual location.
    const cJSON *jlat = cJSON_GetObjectItemCaseSensitive(root, "owm_lat");
    const cJSON *jlon = cJSON_GetObjectItemCaseSensitive(root, "owm_lon");
    if (cJSON_IsNumber(jlat)) s->owm_lat = jlat->valuedouble;
    if (cJSON_IsNumber(jlon)) s->owm_lon = jlon->valuedouble;

    // hostname: light validation. Accept [A-Za-z0-9-], lowercase it, and
    // strip leading/trailing hyphens. Empty/missing -> keep current.
    // Hostname changes only take effect after a reboot (mdns + esp_netif
    // are configured once at startup).
    const cJSON *jhost = cJSON_GetObjectItemCaseSensitive(root, "hostname");
    if (cJSON_IsString(jhost) && jhost->valuestring && jhost->valuestring[0]) {
        char clean[CB_HOSTNAME_LEN] = {0};
        size_t n = 0;
        for (const char *p = jhost->valuestring; *p && n + 1 < sizeof(clean); ++p) {
            char ch = *p;
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-') {
                clean[n++] = ch;
            }
        }
        // Trim leading/trailing hyphens.
        size_t start = 0, end = n;
        while (start < end && clean[start] == '-') start++;
        while (end > start && clean[end - 1] == '-') end--;
        if (end > start) {
            size_t len = end - start;
            memmove(clean, clean + start, len);
            clean[len] = '\0';
            strlcpy(s->hostname, clean, sizeof(s->hostname));
        }
    }

    // owm_api_key: null/missing -> preserve. Empty string -> clear.
    // Non-empty -> replace. (Matches the wifi-password convention.)
    const cJSON *jkey = cJSON_GetObjectItemCaseSensitive(root, "owm_api_key");
    if (cJSON_IsString(jkey) && jkey->valuestring) {
        strlcpy(s->owm_api_key, jkey->valuestring, sizeof(s->owm_api_key));
        owm_key_submitted = s->owm_api_key[0] != '\0';
    }

    bool bv = false;
    if (json_get_boolish(root, "web_auth_required", &bv)) {
        s->web_auth_required = bv ? 1 : 0;
    }
    if (cJSON_IsString(jauth_user) && jauth_user->valuestring) {
        strlcpy(s->web_auth_username, jauth_user->valuestring,
                sizeof(s->web_auth_username));
    }
    if (cJSON_IsString(jauth_pw) && jauth_pw->valuestring &&
        jauth_pw->valuestring[0]) {
        auth_hash_password_bytes((const unsigned char *)jauth_pw->valuestring,
                                 strlen(jauth_pw->valuestring),
                                 s->web_auth_password_sha256);
        memset(s->_pad4, 0, sizeof(s->_pad4));
    }

    // weather_fields: bitmask of cb_wx_bit_t entries. Accept as a JSON
    // number; cast to uint32. If it changed, re-render the scroll from
    // the cached OWM response so the user sees the new field set
    // immediately instead of waiting for the next 10-minute poll.
    bool wx_changed = false;
    const cJSON *jwx = cJSON_GetObjectItemCaseSensitive(root, "weather_fields");
    if (cJSON_IsNumber(jwx)) {
        uint32_t nv = (uint32_t)jwx->valuedouble;
        if (nv != s->weather_fields) {
            s->weather_fields = nv;
            wx_changed = true;
        }
    }

    // Manual changes deselect any active preset.
    s->active_preset = -1;

    cJSON_Delete(root);
    settings_mark_dirty();
    if (tz_changed) time_sync_reapply_tz();
    if (wx_changed) weather_render();

    // A newly submitted API key should take effect immediately. Without
    // this, a failed boot-time fetch leaves the fallback text on-screen
    // until the next ten-minute scheduler tick, making a valid key look
    // broken. Keep the request synchronous so the UI can report whether
    // OpenWeatherMap accepted the key.
    bool weather_refresh_attempted = owm_key_submitted && g_state.wifi_connected;
    bool weather_refresh_ok = false;
    if (weather_refresh_attempted) {
        weather_refresh_ok = weather_update();
    }

    cJSON *response = cJSON_CreateObject();
    cJSON_AddBoolToObject(response, "ok", true);
    if (owm_key_submitted) {
        cJSON_AddBoolToObject(response, "weather_refresh_attempted",
                              weather_refresh_attempted);
        cJSON_AddBoolToObject(response, "weather_refresh_ok",
                              weather_refresh_ok);
    }
    return send_json(req, response);
}

// ---------------------------------------------------------------------------
// /api/alarms
// ---------------------------------------------------------------------------

static esp_err_t alarms_get_handler(httpd_req_t *req)
{
    if (!settings_auth_ok(req)) return ESP_OK;

    const clockbox_settings_t *c = settings_get();
    cJSON *root = cJSON_CreateObject();
    cJSON *al = cJSON_AddArrayToObject(root, "alarms");
    for (int i = 0; i < CB_NUM_ALARMS; ++i) cJSON_AddItemToArray(al, build_alarm(&c->alarms[i]));
    return send_json(req, root);
}

static esp_err_t alarms_post_handler(httpd_req_t *req)
{
    if (!settings_auth_ok(req)) return ESP_OK;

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
    if (!settings_auth_ok(req)) return ESP_OK;

    const clockbox_settings_t *c = settings_get();
    cJSON *root = cJSON_CreateObject();
    cJSON *pr = cJSON_AddArrayToObject(root, "presets");
    for (int i = 0; i < CB_NUM_PRESETS; ++i) cJSON_AddItemToArray(pr, build_preset(&c->presets[i]));
    return send_json(req, root);
}

static esp_err_t presets_post_handler(httpd_req_t *req)
{
    if (!settings_auth_ok(req)) return ESP_OK;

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
    if (!settings_auth_ok(req)) return ESP_OK;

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
    if (!setup_wifi_auth_ok(req)) return ESP_OK;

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
    if (!setup_wifi_auth_ok(req)) return ESP_OK;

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
    if (!settings_auth_ok(req)) return ESP_OK;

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
    if (!setup_wifi_auth_ok(req)) return ESP_OK;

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
    if (!settings_auth_ok(req)) return ESP_OK;

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "zones");
    const cb_tz_entry_t *t = cb_tz_table();
    size_t n = cb_tz_table_len();
    for (size_t i = 0; i < n; ++i) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id",    t[i].id);
        cJSON_AddStringToObject(o, "label", t[i].label);
        cJSON_AddStringToObject(o, "posix", t[i].posix);
        cJSON_AddItemToArray(arr, o);
    }
    return send_json(req, root);
}

// ---------------------------------------------------------------------------
// /api/reboot, /api/factory_reset  (advanced tab)
// ---------------------------------------------------------------------------

// Reboot from a short-lived task so the HTTP response actually flushes to
// the client before the chip resets.
static void deferred_reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGW(TAG, "rebooting on user request");
    esp_restart();
}

static esp_err_t reboot_handler(httpd_req_t *req)
{
    if (!settings_auth_ok(req)) return ESP_OK;

    esp_err_t e = send_ok(req);
    xTaskCreate(deferred_reboot_task, "reboot", 2048, NULL, 5, NULL);
    return e;
}

// Factory reset: requires JSON body {"confirm":"CONFIRM"}. Wipes NVS and
// reboots; the firmware will come back up with Kconfig defaults.
static void deferred_factory_reset_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    settings_factory_reset();   // does not return
}

static esp_err_t factory_reset_handler(httpd_req_t *req)
{
    if (!settings_auth_ok(req)) return ESP_OK;

    char *body = read_body(req, 256, NULL);
    if (!body) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body"); return ESP_FAIL; }
    cJSON *root = cJSON_Parse(body);
    free(body);
    if (!root) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "json"); return ESP_FAIL; }
    const cJSON *conf = cJSON_GetObjectItemCaseSensitive(root, "confirm");
    bool ok = cJSON_IsString(conf) && conf->valuestring &&
              strcmp(conf->valuestring, "CONFIRM") == 0;
    cJSON_Delete(root);
    if (!ok) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "must POST {\"confirm\":\"CONFIRM\"}");
        return ESP_FAIL;
    }
    esp_err_t e = send_ok(req);
    xTaskCreate(deferred_factory_reset_task, "freset", 2048, NULL, 5, NULL);
    return e;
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
    if (!settings_auth_ok(req)) return ESP_OK;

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
// OTA upload. Streams the firmware payload straight into esp_ota_write.
//
// Supports two upload styles:
//   - multipart/form-data (browser <input type=file> / FormData): we skip
//     the leading part-headers (up to the first "\r\n\r\n") and trim the
//     trailing "\r\n--<boundary>--\r\n" marker. The boundary is parsed
//     from the Content-Type header so we trim exactly the right number of
//     bytes -- the previous code reserved a fixed 96-byte tail and never
//     flushed it, which silently dropped the last ~30-50 bytes of the
//     image (including the checksum byte) and made every OTA fail with
//     "Checksum failed ... read 0xff".
//   - application/octet-stream (curl --data-binary, etc.): raw image,
//     written verbatim with no header/trailer handling.
// ---------------------------------------------------------------------------

static esp_err_t update_post(httpd_req_t *req)
{
    if (!basic_auth_ok(req)) return ESP_OK;

    // Parse Content-Type to figure out the upload framing.
    char ctype[256] = {0};
    httpd_req_get_hdr_value_str(req, "Content-Type", ctype, sizeof(ctype));

    bool is_multipart = false;
    // "marker" is the full delimiter line that appears before the closing
    // "--" trailer, i.e. "\r\n--<boundary>". We trim from the first
    // occurrence of this string in the tail.
    char  marker[80] = {0};
    size_t marker_len = 0;

    const char *bp = strcasestr(ctype, "boundary=");
    if (bp) {
        bp += 9;
        if (*bp == '"') bp++;
        // Build "\r\n--<boundary>" into marker[].
        marker[0] = '\r'; marker[1] = '\n'; marker[2] = '-'; marker[3] = '-';
        size_t n = 4;
        while (*bp && *bp != '"' && *bp != ';' && *bp != '\r' && *bp != '\n'
               && n + 1 < sizeof(marker)) {
            marker[n++] = *bp++;
        }
        marker[n] = '\0';
        if (n > 4) {
            marker_len = n;
            is_multipart = true;
        }
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "OTA writing to %s @ 0x%08x (%s)", part->label,
             (unsigned)part->address,
             is_multipart ? "multipart" : "raw");

    esp_ota_handle_t handle = 0;
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    enum { BUF = 2048 };
    char *buf = malloc(BUF);
    if (!buf) {
        esp_ota_abort(handle);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    // We hold back at most `tail_reserve` bytes between recv() calls so we
    // can safely scan for the closing boundary marker without ever passing
    // it to esp_ota_write. For raw uploads no reservation is needed.
    const size_t tail_reserve = is_multipart ? (marker_len + 8) : 0;
    // tail capacity: must be >= tail_reserve. Use a small fixed cap; the
    // sanity check below rejects pathologically long boundaries.
    char tail[128];
    if (tail_reserve > sizeof(tail)) {
        free(buf);
        esp_ota_abort(handle);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "boundary too long");
        return ESP_FAIL;
    }
    size_t tail_len = 0;

    int  remaining   = req->content_len;
    bool past_headers = !is_multipart;  // raw upload has no part headers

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
            // Find end of multipart part-headers ("\r\n\r\n"). The headers
            // are short and always land in the first recv, so a simple
            // per-chunk scan is fine.
            char *p = memmem(buf, got, "\r\n\r\n", 4);
            if (!p) continue;
            int hdr_len = (p + 4) - buf;
            data = p + 4;
            len  = got - hdr_len;
            past_headers = true;
        }

        // Flush whatever exceeds the tail reservation, keeping the last
        // tail_reserve bytes buffered for end-of-stream trimming.
        size_t total = tail_len + (size_t)len;
        size_t hold  = total > tail_reserve ? tail_reserve : total;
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
            // The remainder fits in the tail by construction (we held
            // back exactly enough room above).
            memcpy(tail + tail_len, data, len);
            tail_len += len;
        }
    }

    free(buf);

    // End-of-stream: for multipart, locate the trailing boundary in the
    // tail and write everything before it. For raw uploads, write the
    // whole tail.
    size_t flush_len = tail_len;
    if (is_multipart && marker_len > 0 && tail_len >= marker_len) {
        char *m = memmem(tail, tail_len, marker, marker_len);
        if (m) {
            flush_len = (size_t)(m - tail);
        } else {
            ESP_LOGW(TAG, "OTA: closing boundary not found in tail (len=%u)",
                     (unsigned)tail_len);
        }
    }
    if (flush_len > 0) {
        esp_ota_write(handle, tail, flush_len);
    }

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
    const char *hostname = settings_effective_hostname();
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(hostname);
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
        { .uri = "/api/reboot",        .method = HTTP_POST, .handler = reboot_handler },
        { .uri = "/api/factory_reset", .method = HTTP_POST, .handler = factory_reset_handler },
        { .uri = "/serverIndex",       .method = HTTP_GET,  .handler = server_index_get },
        { .uri = "/update",            .method = HTTP_POST, .handler = update_post },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        httpd_register_uri_handler(srv, &routes[i]);
    }

    g_state.ota_ready = true;
    ESP_LOGI(TAG, "web server up at http://%s.local/", hostname);
    return ESP_OK;
}
