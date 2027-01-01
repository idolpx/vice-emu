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

#include "clock.h"

#include <algorithm>

#include "core.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

MlState ml;

uint64_t mlCycleToNs(uint64_t cycle) { return mlCycleToNs(cycle, ml.hz ? ml.hz : 1); }
uint64_t mlNsToCycle(uint64_t ns) { return mlNsToCycle(ns, ml.hz ? ml.hz : 1); }

// ---- time ----

uint64_t mlNowNs() { return mlNow(); }

void mlWaitUntilNs(uint64_t t)
{
    if (t < ml.horizon) {
        if (t > mlNow()) mlSetNow(t);
    } else {
        mlWaitSlow(t);
    }
}

void mlSpendNs(uint64_t ns) { mlWaitUntilNs(mlAdd(mlNow(), ns)); }

static void runAtnHandler()
{
    ml.atnPending = false;
    ml.inHandler = true;
    ml.interrupts = false;
    ml.horizon = 0;
    ml.atnHandler(ml.atnArg);
    ml.inHandler = false;
    ml.interrupts = true;
    mlWakeIdle(mlNow());
}

// Time reaches t, or something else happens before.
void mlWaitSlow(uint64_t t)
{
    if (ml.stopping) mlStopPoint();
    if (!ml.onTask || ml.stopping) {
        if (t > mlNow() && t != ML_NEVER) mlSetNow(t);
        return;
    }
    for (;;) {
        MlEvent e = mlNextEvent();
        uint64_t to = std::max(mlNow(), std::min(t, e.at));
        if (to > ml.runEnd) {
            mlSetNow(ml.runEnd);
            mlSuspend(MlReason::RunEnd, t);
            continue;
        }
        mlSetNow(to);
        if (e.at <= to) {
            if (e.what == MlEvent::Atn) runAtnHandler();
            else if (e.what == MlEvent::Slice) taskYIELD();
            else mlSuspend(MlReason::Turn);
            continue;
        }
        ml.horizon = std::min(mlAdd(ml.runEnd, 1), e.at);
        if (to >= t) return;
    }
}

uint32_t mlCycleCount()
{
    static_assert(ML_CPU_MHZ * 25 == 6 * 1000, "the factor below");
    mlSpendNs(ML_PIN_COST_NS);
    return (uint32_t)(mlNow() * 6 / 25);
}

void mlPrecise(bool on)
{
    if (on) ++ml.precise;
    else if (ml.precise) --ml.precise;
    if (on && ml.onTask) mlWaitUntilNs(ml.runEnd);
}

// ---- interrupts ----

void mlInterrupts(bool on)
{
    ml.interrupts = on;
    ml.horizon = 0;
    if (on && mlMaySwitch() && !ml.stopping) mlWaitSlow(mlNow());  // what had to wait comes now
}

void mlAttachAtn(void (*handler)(void *), void *arg, bool falling)
{
    ml.atnHandler = handler;
    ml.atnArg = arg;
    ml.atnFalling = falling;
    ml.atnPending = false;
    ml.horizon = 0;
}

static void atnIs(bool low, uint64_t ns)
{
    if (low == ml.atnLow) return;
    ml.atnLow = low;
    if (ml.atnHandler && low == ml.atnFalling && !ml.atnPending) {
        ml.atnPending = true;
        ml.atnDue = mlAdd(ns, ML_ATN_RESPONSE_NS);
        ml.horizon = 0;
    }
}

// ---- lines ----

// SRQ does not count as a change of the lines: no transfer waits for it, and a
// lower task that pulls it must go on getting time until its pulses are out.
constexpr uint64_t QUIET_NS = ML_TICK_NS;

void mlLinesChanged(uint64_t ns, uint8_t lines)
{
    if (!ml.core) return;
    ml.seenUntil = 0;
    ml.changedAt = std::max(ns, mlNow());
    atnIs(lines & ML_LINE_ATN, ns);
    mlWakeIdle(std::max(ns, mlNow()));
}

void mlHostRead()
{
    uint64_t cycle = mlNsToCycle(mlNow());
    uint8_t lines = ml.host.read_lines(ml.host.ctx, cycle);
    if ((lines ^ ml.seen) & ~ML_LINE_SRQ) ml.changedAt = mlNow();
    ml.seen = lines;
    ml.seenUntil = mlCycleToNs(cycle + 1);
}

void mlHostPulls()
{
    ml.host.set_pulls(ml.host.ctx, mlNsToCycle(mlNow()), ml.pulls);
    ml.seenUntil = 0;
}

// The host's functions run on VICE's own stack: its monitor can open there.
static void askHost(MlReason what)
{
    if (!ml.core || ml.stopping || mlTasksOff()) return;
    if (ml.onTask) mlSuspend(what);
    else if (what == MlReason::HostRead) mlHostRead();
    else mlHostPulls();
}

// Within one of its cycles the computer changes nothing, so it is asked once.
static uint8_t linesNow()
{
    if (mlNow() >= ml.seenUntil) askHost(MlReason::HostRead);
    return ml.seen;
}

uint8_t mlReadLines()
{
    if (mlNow() >= mlAdd(ml.changedAt, QUIET_NS) && mlMaySwitch()) {
        uint64_t next = mlCycleToNs(mlNsToCycle(mlNow()) + 1);
        mlSleepNs(std::max(next - mlNow(), ML_PIN_COST_NS));
    } else {
        mlSpendNs(ML_PIN_COST_NS);
    }
    return linesNow();
}

void mlSetPull(uint8_t line, bool low)
{
    uint8_t pulls = low ? ml.pulls | line : ml.pulls & ~line;
    if (pulls != ml.pulls) {
        ml.pulls = pulls;
        if (line != ML_LINE_SRQ) ml.changedAt = mlNow();
        askHost(MlReason::HostPulls);
        // Nobody reports what Meatloaf itself does to ATN.
        if (line & ML_LINE_ATN) atnIs(linesNow() & ML_LINE_ATN, mlNow());
    }
    mlSpendNs(ML_PIN_COST_NS);
}

// ---- ESP-IDF's names ----

void portDISABLE_INTERRUPTS(void) { mlInterrupts(false); }
void portENABLE_INTERRUPTS(void) { mlInterrupts(true); }
esp_cpu_cycle_count_t esp_cpu_get_cycle_count(void) { return mlCycleCount(); }
uint32_t esp_rom_get_cpu_ticks_per_us(void) { return ML_CPU_MHZ; }
void esp_rom_delay_us(uint32_t us) { mlSpendNs((uint64_t)us * 1000); }

int64_t esp_timer_get_time(void)
{
    mlSpendNs(ML_PIN_COST_NS);
    return (int64_t)((mlNow() - ml.start) / 1000);
}
