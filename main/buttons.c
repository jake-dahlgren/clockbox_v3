// SPDX-License-Identifier: MIT
#include "buttons.h"

#include "app_state.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

static void task(void *arg)
{
    (void)arg;
    int last2 = 1, last3 = 1, last4 = 1;
    for (;;) {
        if (edge(CB_PIN_BUTTON_FOUR, &last4)) {
            uint8_t b = g_state.brightness;
            b = (b <= 1) ? 5 : (b - 1);
            g_state.brightness = b;
            ESP_LOGI(TAG, "brightness -> %u", b);
        }
        if (edge(CB_PIN_BUTTON_THREE, &last3)) {
            g_state.hide_status_leds = !g_state.hide_status_leds;
        }
        if (edge(CB_PIN_BUTTON_TWO, &last2)) {
            g_state.hide_weather = !g_state.hide_weather;
        }
        vTaskDelay(pdMS_TO_TICKS(40));  // ~25 Hz poll = adequate debounce
    }
}

void buttons_start_task(void)
{
    xTaskCreate(task, "buttons", 2048, NULL, 5, NULL);
}
