// SPDX-License-Identifier: MIT
// Hardware pin map for the clockbox_v3 board (ESP32-WROOM-32E custom PCB).
// Pins mirror clockbox_v2.ino.

#pragma once

// ---- HUB75 LED matrix ----------------------------------------------------
#define CB_PIN_MATRIX_CLK     16
#define CB_PIN_MATRIX_OE      15
#define CB_PIN_MATRIX_LATCH    4
#define CB_PIN_MATRIX_A       23
#define CB_PIN_MATRIX_B       19
#define CB_PIN_MATRIX_C        5
#define CB_PIN_MATRIX_D       17
#define CB_PIN_MATRIX_R1      25
#define CB_PIN_MATRIX_G1      27
#define CB_PIN_MATRIX_B1      26
#define CB_PIN_MATRIX_R2      14
#define CB_PIN_MATRIX_G2      13
#define CB_PIN_MATRIX_B2      12

// Matrix geometry
#define CB_MATRIX_WIDTH   64
#define CB_MATRIX_HEIGHT  32

// ---- I2C (RTC) -----------------------------------------------------------
#define CB_PIN_I2C_SDA  21
#define CB_PIN_I2C_SCL  22

// ---- User I/O ------------------------------------------------------------
#define CB_PIN_BUTTON_TWO    34   // toggle weather scroll
#define CB_PIN_BUTTON_THREE  35   // toggle status LEDs
#define CB_PIN_BUTTON_FOUR   36   // cycle brightness / wifi-debug at boot

#define CB_PIN_PIEZO   33
#define CB_PIN_LED     18
