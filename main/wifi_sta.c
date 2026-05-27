// SPDX-License-Identifier: MIT
#include "wifi_sta.h"

#include <string.h>

#include "app_state.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "sdkconfig.h"

static const char *TAG = "wifi";

#define WIFI_CONNECTED_BIT BIT0

static EventGroupHandle_t s_wifi_events;
static esp_netif_t       *s_netif;

static void on_wifi_event(void *arg, esp_event_base_t base,
                          int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        // Log the reason so we can tell auth failures, AP deauth, beacon
        // timeout, etc. apart. Keep retrying - the driver will back off
        // internally between attempts.
        wifi_event_sta_disconnected_t *evt = (wifi_event_sta_disconnected_t *)data;
        g_state.wifi_connected = false;
        ESP_LOGW(TAG, "disconnected (reason=%u) - retrying", evt->reason);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *evt = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got ip: " IPSTR, IP2STR(&evt->ip_info.ip));
        g_state.wifi_connected = true;
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

esp_err_t wifi_sta_start(uint32_t connect_timeout_ms)
{
    s_wifi_events = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_netif, CONFIG_CLOCKBOX_HOSTNAME);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &on_wifi_event, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &on_wifi_event, NULL, NULL));

    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, CONFIG_CLOCKBOX_WIFI_SSID,
            sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, CONFIG_CLOCKBOX_WIFI_PASSWORD,
            sizeof(wc.sta.password) - 1);

    // Compatibility settings - many home routers (Verizon Fios CR1000A,
    // Eero, etc.) advertise WPA2/WPA3 transition mode with PMF "capable"
    // or "required". The default station config (threshold=WPA2_PSK, PMF
    // off) is enough to associate, but the AP will then immediately
    // deauth -- which is exactly the symptom we saw.
    //
    //   threshold.authmode = OPEN   -> accept whatever the AP offers
    //   pmf_cfg.capable    = true   -> negotiate PMF when offered
    //   sae_pwe_h2e        = BOTH   -> support both WPA3 password modes
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable    = true;
    wc.sta.pmf_cfg.required   = false;
    wc.sta.sae_pwe_h2e        = WPA3_SAE_PWE_BOTH;
    wc.sta.failure_retry_cnt  = 5;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());

    // Disable WiFi modem-sleep. The default DTM power-save schedule
    // periodically gates the radio, which on a shared core/IRQ load
    // shows up as visible jitter on the HUB75 refresh.
    (void)esp_wifi_set_ps(WIFI_PS_NONE);

    ESP_LOGI(TAG, "connecting to %s", CONFIG_CLOCKBOX_WIFI_SSID);

    // Only the success bit unblocks us here. Disconnects are handled by
    // on_wifi_event(), which keeps retrying until either we get an IP or
    // the caller's timeout elapses.
    EventBits_t bits = xEventGroupWaitBits(
        s_wifi_events, WIFI_CONNECTED_BIT,
        pdFALSE, pdFALSE, pdMS_TO_TICKS(connect_timeout_ms));

    if (bits & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "did not obtain an IP within %u ms (driver still retrying)",
             (unsigned)connect_timeout_ms);
    return ESP_ERR_TIMEOUT;
}
