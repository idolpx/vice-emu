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

// Meatloaf's tasks in VICE: FreeRTOS's calls, for tasks that take turns on
// VICE's thread. Each task has its own stack (third_party/minicoro.h).
//
// - The highest-priority task that can run does; equal ones take turns, one
//   tick (10 ms, as on the boards) each.
// - A task is only interrupted while it spends time (clock.h) or waits.
// - Core numbers are accepted and mean nothing.
//
// The library may be started, run and stopped by different threads, but never
// by two at once.

#ifndef MEATLOAF_PORT_TASKS_H
#define MEATLOAF_PORT_TASKS_H

#include <cstdint>

#include "clock.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

// ---- for library.cpp ----

// Starts the clock at a cycle of the computer, with no tasks. The host is
// copied. Its read_lines and set_pulls are called on the caller's own stack,
// its log also from the watchdog's thread. Stops first if it was started.
// False: there was no memory, and nothing is started; or it was called from
// within mlTasksRunUntilNs(), and then the earlier start goes on.
bool mlTasksStart(const ml_host_t *host, uint64_t startCycle, double hz);

// Runs the tasks up to and including this time, and returns when one next
// wants to run (UINT64_MAX: never). To run cycle c whole, end at
// mlCycleToNs(c + 1) - 1.
uint64_t mlTasksRunUntilNs(uint64_t end);

// Ends all tasks and frees everything; no thread is left. Each task is unwound
// by an exception thrown from the call it waits in, so its destructors run
// (the library must be compiled with exceptions). Does nothing when called
// again, or from within mlTasksRunUntilNs(). Task, queue and semaphore handles
// are gone afterwards: clear any kept in statics before the next start.
void mlTasksStop();

// True once Meatloaf has been turned off because a task was stuck for 2 s, or
// did what would have crashed a board. It stays so until the next start.
bool mlTasksOff();

// ---- for the firmware ----

// Lets others run for exactly this long: vTaskDelay() goes by whole ticks. With
// interrupts off, or outside a task, it only spends the time.
void mlSleepNs(uint64_t ns);

// Sleeps until ATN or RESET changes or the ATN handler has run, at most this
// long. Returns at once if that has happened since this task last returned
// from here, so that none is missed.
void mlIdleUntilLineChange(uint64_t maxNs);

// Sleeps until the socket can be read or written, or has failed. It is looked
// at once per millisecond of Meatloaf's time.
void mlWaitSocket(int fd, bool write);

// A std::mutex for tasks. They share one thread, so a real one would stop VICE
// for good when a second task wants it. Here that task waits its turn.
// ml_std_mutex.h puts it in the place of std::mutex.
// - Its holder does not get the priority of a task that waits for it.
// - Code outside a task (in ml_start(), say) cannot wait. If a task holds the
//   mutex, lock() logs that and returns without it.
class mlMutex {
public:
    constexpr mlMutex() noexcept = default;
    mlMutex(const mlMutex &) = delete;
    mlMutex &operator=(const mlMutex &) = delete;
    void lock();
    bool try_lock();
    void unlock();
private:
    bool take();
    uint32_t heldIn = 0;    // the start it was locked in, 0 when free
    uint32_t heldBy = 0;    // the task, 0 for code outside one
};

#endif
