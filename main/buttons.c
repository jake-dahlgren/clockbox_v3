// SPDX-License-Identifier: MIT
#include "buttons.h"

#include "alarms.h"
#include "app_state.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings.h"

static const char *TAG = "buttons";

static void cfg_input(int pin)
{
    // Buttons 34/35/36 are input-only; no internal pull-up available.
    // External pull-ups are assumed (matches the v2 hardware design).
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
}

void buttons_init(void)
{
    cfg_input(CB_PIN_BUTTON_TWO);
    cfg_input(CB_PIN_BUTTON_THREE);
    cfg_input(CB_PIN_BUTTON_FOUR);
}

bool buttons_boot_button_pressed(void)
{
    return gpio_get_level(CB_PIN_BUTTON_FOUR) == 0;
}

// Active-low buttons. Returns true on a falling edge with simple debounce.
static bool edge(int pin, int *last)
{
    int cur = gpio_get_level(pin);
    bool pressed = (*last == 1 && cur == 0);
    *last = cur;
    return pressed;
}

static void commit_to_settings(void)
{
    clockbox_settings_t *s = settings_get_mut();
    s->brightness       = g_state.brightness;
    s->display_mode     = (uint8_t)g_state.display_mode;
    s->hide_status_leds = g_state.hide_status_leds ? 1 : 0;
    s->dynamic_color    = g_state.dynamic_color;
    s->active_preset    = -1;  // manual change deselects preset
    settings_mark_dirty();
}

static void task(void *arg)
{
    (void)arg;
    int last2 = 1, last3 = 1, last4 = 1;
    for (;;) {
        bool e4 = edge(CB_PIN_BUTTON_FOUR, &last4);
        bool e3 = edge(CB_PIN_BUTTON_THREE, &last3);
        bool e2 = edge(CB_PIN_BUTTON_TWO, &last2);

        // Any button press while an alarm is active dismisses without
        // running its normal handler.
        if (g_state.alarm_active && (e2 || e3 || e4)) {
            alarms_dismiss();
            vTaskDelay(pdMS_TO_TICKS(40));
            continue;
        }

        if (e4) {
            uint8_t b = g_state.brightness;
            b = (b <= 1) ? 5 : (b - 1);
            g_state.brightness = b;
            ESP_LOGI(TAG, "brightness -> %u", b);
            commit_to_settings();
        }
        if (e3) {
            g_state.hide_status_leds = !g_state.hide_status_leds;
            commit_to_settings();
        }
        if (e2) {
            // Cycle: TIME_WEATHER -> TIME_DATE -> TIME_ONLY -> repeat
            switch (g_state.display_mode) {
                case CB_DISPLAY_TIME_WEATHER: g_state.display_mode = CB_DISPLAY_TIME_DATE;    break;
                case CB_DISPLAY_TIME_DATE:    g_state.display_mode = CB_DISPLAY_TIME_ONLY;    break;
                default:                      g_state.display_mode = CB_DISPLAY_TIME_WEATHER; break;
            }
            ESP_LOGI(TAG, "display_mode -> %d", (int)g_state.display_mode);
            commit_to_settings();
        }

        vTaskDelay(pdMS_TO_TICKS(40));  // ~25 Hz poll = adequate debounce
    }
}

void buttons_start_task(void)
{
    xTaskCreate(task, "buttons", 2048, NULL, 5, NULL);
}
