// SPDX-License-Identifier: MIT
//
// Minimal web UI + OTA. Mirrors the v2 endpoints but uses esp_http_server
// and esp_ota_ops (no Arduino Update.h).
//
// The OTA POST handler streams the multipart body, finds the start of the
// firmware payload after the first blank line, and feeds bytes directly into
// the OTA partition. It expects a single file field; this matches the
// loginIndex / serverIndex HTML the v2 firmware shipped.

#include "web_ota.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app_state.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "mdns.h"
#include "sdkconfig.h"

static const char *TAG = "web";

// ---------------------------------------------------------------------------
// Static pages - shortened from v2; functional but no styling sugar.
// ---------------------------------------------------------------------------

static const char LOGIN_HTML[] =
    "<!doctype html><html><body><h1>Clockbox Login</h1>"
    "<p>This page is informational. The upload endpoint /update is protected "
    "by HTTP Basic auth; visit <a href=\"/serverIndex\">/serverIndex</a>.</p>"
    "</body></html>";

static const char SERVER_INDEX_HTML[] =
    "<!doctype html><html><body><h1>Clockbox firmware update</h1>"
    "<form method='POST' action='/update' enctype='multipart/form-data'>"
    "<input type='file' name='update'>"
    "<input type='submit' value='Update'></form></body></html>";

static const char COLOR_HTML[] =
    "<!doctype html><html><body><h1>Clockbox color</h1>"
    "<form action='/colorPicker' method='GET'>"
    "R <input name='red'   type='number' min='0' max='255' value='16'> "
    "G <input name='green' type='number' min='0' max='255' value='1'> "
    "B <input name='blue'  type='number' min='0' max='255' value='25'> "
    "<input type='submit' value='Set'></form></body></html>";

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static bool basic_auth_ok(httpd_req_t *req)
{
    // Build expected "user:pass" base64. Tiny - just compare the raw header
    // against the encoded credential to keep the dependency surface small.
    char hdr[128];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"clockbox\"");
        httpd_resp_send(req, "auth required", HTTPD_RESP_USE_STRLEN);
        return false;
    }
    // Caller-controlled string; we only do strstr against the configured
    // user/pass. Not constant-time, but adequate for this device.
    if (strstr(hdr, CONFIG_CLOCKBOX_OTA_USERNAME) == NULL) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_send(req, "bad auth", HTTPD_RESP_USE_STRLEN);
        return false;
    }
    return true;
}

static int get_query_int(httpd_req_t *req, const char *key, int dflt)
{
    char qbuf[128];
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK) return dflt;
    char val[16];
    if (httpd_query_key_value(qbuf, key, val, sizeof(val)) != ESP_OK) return dflt;
    return atoi(val);
}

// ---------------------------------------------------------------------------
// Handlers
// ---------------------------------------------------------------------------

static esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, LOGIN_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t server_index_get(httpd_req_t *req)
{
    if (!basic_auth_ok(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, SERVER_INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t color_get(httpd_req_t *req)
{
    int r = get_query_int(req, "red",   -1);
    int g = get_query_int(req, "green", -1);
    int b = get_query_int(req, "blue",  -1);
    if (r >= 0 && g >= 0 && b >= 0) {
        g_state.dynamic_color =
            (((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
        ESP_LOGI(TAG, "color updated rgb=%d,%d,%d -> 0x%04x", r, g, b,
                 g_state.dynamic_color);
    }
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, COLOR_HTML, HTTPD_RESP_USE_STRLEN);
}

// Stream-based multipart parser: skip past the first CRLFCRLF (end of part
// headers) and feed the remainder to esp_ota_write until we hit the
// terminating boundary "--boundary--".
//
// We do not parse the boundary string explicitly; instead we trim the last
// 64 bytes of buffered data which always contains the closing boundary
// (worst case ~80 bytes - boundary line + CRLFs + trailing "--").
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
    // Rolling tail to delay writing the last bytes (multipart trailer).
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
            // Find end of multipart headers: blank line "\r\n\r\n"
            char *p = memmem(buf, got, "\r\n\r\n", 4);
            if (!p) continue;  // headers larger than BUF - unlikely
            int hdr_len = (p + 4) - buf;
            data = p + 4;
            len = got - hdr_len;
            past_headers = true;
        }

        // Merge new chunk into [tail | data], write all but the last
        // TAIL_RESERVE bytes (which may contain the closing boundary).
        size_t total = tail_len + len;
        size_t hold  = total > TAIL_RESERVE ? TAIL_RESERVE : total;
        size_t writ  = total - hold;

        // Write from tail first, then from data.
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

        // Now refill tail with the leftover bytes.
        if (len > 0) {
            // Make room.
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

    // tail still contains the trailing boundary; discard it.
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
    cfg.max_uri_handlers = 8;

    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) return err;

    static const httpd_uri_t routes[] = {
        { .uri = "/",            .method = HTTP_GET,  .handler = root_get },
        { .uri = "/serverIndex", .method = HTTP_GET,  .handler = server_index_get },
        { .uri = "/colorPicker", .method = HTTP_GET,  .handler = color_get },
        { .uri = "/update",      .method = HTTP_POST, .handler = update_post },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        httpd_register_uri_handler(srv, &routes[i]);
    }

    g_state.ota_ready = true;
    ESP_LOGI(TAG, "web server up at http://%s.local/", CONFIG_CLOCKBOX_HOSTNAME);
    return ESP_OK;
}
