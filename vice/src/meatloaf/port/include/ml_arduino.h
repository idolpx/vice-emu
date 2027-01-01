// Meatloaf - A Commodore 64/128 multi-device emulator
// https://github.com/idolpx/meatloaf
// Copyright(C) 2027 James Johnston
//
// Meatloaf is free software : you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// Meatloaf is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Meatloaf. If not, see <http://www.gnu.org/licenses/>.

// What the bus code of the firmware uses of Arduino, for VICE. A pin is a
// line: one of ML_LINE_*.

#ifndef MEATLOAF_ML_ARDUINO_H
#define MEATLOAF_ML_ARDUINO_H

// These use names that are macros below.
#include <algorithm>
#include <mutex>

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "tasks.h"

#define LOW          0
#define HIGH         1
#define INPUT        0
#define OUTPUT       1
#define INPUT_PULLUP 2
#define RISING       1
#define FALLING      2

#define bit(n)     (1UL << (n))
#define min(a, b)  ((a) < (b) ? (a) : (b))
#define max(a, b)  ((a) > (b) ? (a) : (b))

#define PROGMEM
#define PSTR(s)                 (s)
#define strcmp_P                strcmp
#define strncmp_P               strncmp
#define pgm_read_byte_near(p)   (*(const uint8_t *)(p))
#define pgm_read_word_near(p)   (*(const uint16_t *)(p))

// An output pulls its line low, as on a board: the bus code sets the pin to 0
// once and then changes only its direction.
#define pinMode(pin, mode)      mlSetPull((uint8_t)(pin), (mode) == OUTPUT)
#define digitalWrite(pin, level) ((void)0)

// ATN has the only interrupt.
#define digitalPinToInterrupt(pin) (pin)
#define attachInterrupt(pin, function, edge) mlAttachAtn(function, nullptr, (edge) == FALLING)
#define detachInterrupt(pin)    mlAttachAtn(nullptr, nullptr, true)

#define micros()                ((uint32_t)esp_timer_get_time())
#define delayMicroseconds(us)   mlSpendNs((uint64_t)(us) * 1000)
// On a board other tasks run meanwhile, on the other core.
#define delay(ms)               mlSleepNs((uint64_t)(ms) * 1000000)

// As in a release build for a board.
#define Debug_printf(...)       ((void)0)
#define Debug_printv(...)       ((void)0)

// For what a console command prints.
struct mlSerial {
    template <typename... Args> void printf(const char *format, Args... args) { ::printf(format, args...); }
};
#define Serial mlSerial()

#endif
