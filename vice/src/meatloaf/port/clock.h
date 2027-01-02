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

// Meatloaf's clock, bus lines and interrupts in VICE.
//
// The clock is the emulated computer's: it moves only when Meatloaf's code
// spends time (reading or setting a pin, reading the cycle counter, waiting),
// so what Meatloaf does on the bus does not depend on the speed of the PC.
//
// All of it runs on the thread that calls mlTasksRunUntilNs() (tasks.h). The
// two cores of an ESP32 are one here: everything takes turns, and interrupts
// that are off are off for all.

#ifndef MEATLOAF_PORT_CLOCK_H
#define MEATLOAF_PORT_CLOCK_H

#include <cstdint>

#include "ml_vice_api.h"

constexpr uint64_t ML_PIN_COST_NS = 100;
constexpr uint64_t ML_ATN_RESPONSE_NS = 2000;
constexpr uint32_t ML_CPU_MHZ = 240;               // what esp_cpu_get_cycle_count() counts

uint64_t mlNowNs();                                // costs nothing: never wait by polling it
void     mlSpendNs(uint64_t ns);                   // moves time; may switch task or run the ATN handler
void     mlWaitUntilNs(uint64_t t);
uint32_t mlCycleCount();                           // costs ML_PIN_COST_NS, as mlReadLines and mlSetPull do

// Lines are ML_LINE_* bits, set = low. Reads and the cycle counter tell what
// is true at the end of their cost; a pull is made at its beginning.
//
// When no line but SRQ has changed for 10 ms, whoever reads them only waits
// for the computer, perhaps for ever. A read then takes until the computer's
// next cycle, and other tasks may run meanwhile, lower ones too. The first
// change is still seen in its cycle, and from then on reads cost what they did.
uint8_t  mlReadLines();
void     mlSetPull(uint8_t line, bool low);

// Off: no ATN handler, and no other task runs, even if this one waits.
void     mlInterrupts(bool on);

// The handler runs ML_ATN_RESPONSE_NS after the edge, on top of the task that
// runs then. An edge that comes while interrupts are off is remembered, once.
// Attaching forgets a remembered edge; a null handler detaches.
void     mlAttachAtn(void (*handler)(void *), void *arg, bool falling);

// While on, Meatloaf asks to run in every cycle of the computer, for protocols
// whose lines must be seen to the cycle. Turning it on ends the current run.
// It counts: it is off when every true has had its false.
void     mlPrecise(bool on);

// For library.cpp: the computer changed ATN or RESET at this time. lines is
// the whole bus, Meatloaf's own pulls included.
void     mlLinesChanged(uint64_t ns, uint8_t lines);

// The computer's cycles and nanoseconds, both counted from cycle 0. Exact for
// any length of time: whole seconds are converted apart from the rest. A cycle
// begins at the first whole nanosecond in it, so mlNsToCycle(mlCycleToNs(c))
// is c. hz is at most 1e9.
constexpr uint64_t ML_NS_PER_S = 1000000000;

inline uint64_t mlCycleToNs(uint64_t cycle, uint32_t hz)
{
    return cycle / hz * ML_NS_PER_S + (cycle % hz * ML_NS_PER_S + hz - 1) / hz;
}

inline uint64_t mlNsToCycle(uint64_t ns, uint32_t hz)
{
    return ns / ML_NS_PER_S * hz + ns % ML_NS_PER_S * hz / ML_NS_PER_S;
}

// The same, for the computer given to mlTasksStart().
uint64_t mlCycleToNs(uint64_t cycle);
uint64_t mlNsToCycle(uint64_t ns);

#endif
