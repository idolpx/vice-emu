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

// The part of FreeRTOS that Meatloaf uses, in VICE: see port/tasks.h.

#ifndef MEATLOAF_FREERTOS_H
#define MEATLOAF_FREERTOS_H

#include <stddef.h>
#include <stdint.h>

#include "esp_attr.h"

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef uint32_t TickType_t;

#define pdFALSE 0
#define pdTRUE  1
#define pdFAIL  pdFALSE
#define pdPASS  pdTRUE

#define configTICK_RATE_HZ 100      /* as on every board */
#define configMAX_PRIORITIES 25
#define portMAX_DELAY ((TickType_t)0xffffffffUL)
#define portTICK_PERIOD_MS ((TickType_t)1000 / configTICK_RATE_HZ)
#define pdMS_TO_TICKS(ms) ((TickType_t)((uint64_t)(ms) * configTICK_RATE_HZ / 1000))

#ifdef __cplusplus
extern "C" {
#endif

/* mlInterrupts(); they do not nest, as on a board. */
void portDISABLE_INTERRUPTS(void);
void portENABLE_INTERRUPTS(void);

#ifdef __cplusplus
}
#endif

#endif
