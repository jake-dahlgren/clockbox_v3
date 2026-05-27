// SPDX-License-Identifier: MIT
#include "piezo.h"

#include "board_pins.h"
#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TIMER  LEDC_TIMER_0
#define MODE   LEDC_LOW_SPEED_MODE
#define CH     LEDC_CHANNEL_0

void piezo_init(void)
{
    ledc_timer_config_t tcfg = {
        .speed_mode = MODE,
        .timer_num = TIMER,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .freq_hz = 1000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&tcfg);

    ledc_channel_config_t ccfg = {
        .gpio_num = CB_PIN_PIEZO,
        .speed_mode = MODE,
        .channel = CH,
        .timer_sel = TIMER,
        .intr_type = LEDC_INTR_DISABLE,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&ccfg);
}

void piezo_tone(unsigned freq_hz, unsigned duration_ms)
{
    ledc_set_freq(MODE, TIMER, freq_hz);
    ledc_set_duty(MODE, CH, 512);  // 50% on 10-bit
    ledc_update_duty(MODE, CH);
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    ledc_set_duty(MODE, CH, 0);
    ledc_update_duty(MODE, CH);
}
