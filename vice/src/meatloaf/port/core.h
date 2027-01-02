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

// What clock.cpp and tasks.cpp share. Nothing else includes this.

#ifndef MEATLOAF_PORT_CORE_H
#define MEATLOAF_PORT_CORE_H

#include <atomic>
#include <cstdint>

#include "tasks.h"

constexpr uint64_t ML_NEVER = UINT64_MAX;
constexpr uint64_t ML_TICK_NS = ML_NS_PER_S / configTICK_RATE_HZ;

// Why a task gave the thread back.
enum class MlReason : uint8_t {
    Turn,       // another task may run
    RunEnd,     // the run is over; it waits until MlTask::target
    HostRead,   // read the lines, and go on with it
    HostPulls,  // set the pulls, and go on with it
    Ended       // it is done, free it
};

struct MlEvent {
    uint64_t at;
    enum { None, Atn, Higher, Slice } what;
};

struct MlCore;

// Plain data, so that it needs no destructor if VICE exits without stopping.
struct MlState {
    std::atomic<uint64_t> now;      // the watchdog reads it
    uint64_t horizon;               // time may move to before this without asking mlNextEvent()
    uint64_t runEnd;
    uint64_t start;
    uint32_t hz;
    uint32_t starts;                // never 0 while started
    MlCore *core;                   // null when not started
    MlTask *cur;                    // whose turn it is
    ml_host_t host;

    bool onTask;                    // the code that runs now is a task's
    bool running;                   // within mlTasksRunUntilNs()
    bool stopping;
    unsigned precise;               // how many want every cycle

    bool interrupts;
    bool inHandler;
    bool atnFalling, atnPending, atnLow;
    uint64_t atnDue;
    void (*atnHandler)(void *);
    void *atnArg;

    uint8_t pulls;
    uint8_t seen;                   // what the host read, good until seenUntil
    uint64_t seenUntil;
    uint64_t changedAt;             // when a line or a pull was last seen to change
};

extern MlState ml;

inline uint64_t mlNow() { return ml.now.load(std::memory_order_relaxed); }
inline void mlSetNow(uint64_t t) { ml.now.store(t, std::memory_order_relaxed); }
inline uint64_t mlAdd(uint64_t t, uint64_t ns) { return ns < ML_NEVER - t ? t + ns : ML_NEVER; }

// True if another task or the ATN handler may run now.
inline bool mlMaySwitch() { return ml.onTask && ml.interrupts && !ml.inHandler; }

// clock.cpp
void mlWaitSlow(uint64_t t);
void mlHostRead();                  // on VICE's stack
void mlHostPulls();

// tasks.cpp
MlEvent mlNextEvent();              // the first thing to interrupt ml.cur
void mlSuspend(MlReason reason, uint64_t target = ML_NEVER);
void mlStopPoint();                 // in a task that is being stopped: throws, or returns while it unwinds
void mlWakeIdle(uint64_t at);

#endif
