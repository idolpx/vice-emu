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

#include "tasks.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <list>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <poll.h>
#endif
#if defined(__GNUC__) && !defined(__arm__)
#include <cxxabi.h>
#define ML_SWAPS_EXCEPTIONS
#endif
#ifdef _LIBCPPABI_VERSION
// The runtime of clang (macOS) has it too, but its header does not say so.
namespace __cxxabiv1 {
struct __cxa_eh_globals;
extern "C" __cxa_eh_globals *__cxa_get_globals();
}
#endif

#include "core.h"

// The current coroutine in a plain static: the library may change threads
// between two runs, and a thread-local one would stay behind.
#define MCO_NO_MULTITHREAD
#define MCO_NO_DEBUG
#define MINICORO_IMPL
#include "minicoro.h"

constexpr size_t MIN_STACK = 256 * 1024;
constexpr int WATCHDOG_MS = 250, WATCHDOG_LOOKS = 8;     // together 2 s

// The C++ runtime keeps the exceptions being handled per thread. Each task has
// its own, or two that wait inside a catch would mix theirs up.
struct Exceptions { void *caught = nullptr; unsigned int uncaught = 0; };

struct MlTask {
    mco_coro *co = nullptr;
    TaskFunction_t code = nullptr;
    void *arg = nullptr;
    const char *name = "";              // in MlCore::names
    uint32_t id = 0;
    int priority = 0;

    bool ready = true;
    uint64_t wakeAt = ML_NEVER;         // when not ready
    const void *waitsFor = nullptr;     // a queue or mlMutex, and which end of it
    bool waitsToSend = false;
    bool idle = false;                  // in mlIdleUntilLineChange()
    uint64_t readyAt = 0;               // of equal priority the first to wake is next,
    uint64_t order = 0;                 // and of those that woke together the lowest
    uint64_t sliceEnd = 0;

    MlReason reason = MlReason::Turn;
    uint64_t target = 0;                // with RunEnd
    uint32_t notified = 0;
    uint32_t lineChanges = 0;           // those it knows of
    Exceptions exceptions;
};

struct MlQueue {
    size_t itemSize, length;
    size_t count = 0, first = 0;
    bool isMutex = false;
    uint32_t owner = 0;                 // a mutex's task, 0 if taken by none
    std::vector<uint8_t> items;
};

struct MlCore {
    std::list<MlTask> tasks;
    std::list<MlQueue> queues;
    std::set<std::string> names;        // kept to the end: the watchdog reads them
    uint32_t ids = 0;
    uint64_t orders = 0;
    uint32_t lineChanges = 0;
    std::string offText;

    std::thread watchdog;
    std::mutex lock;
    std::condition_variable wake;
    bool quit = false;
};

// Between the watchdog's thread and VICE's.
static std::atomic<bool> off, watched;
static std::atomic<uint32_t> beats;             // counts what is no standstill though time stands
static std::atomic<const char *> curName;

struct StopTask { };
static int stopCalls, stopThrows;

// ---- switching ----

static Exceptions swapExceptions(Exceptions mine)
{
#ifdef ML_SWAPS_EXCEPTIONS
    Exceptions *runtime = (Exceptions *)abi::__cxa_get_globals();
    std::swap(*runtime, mine);
#endif
    return mine;
}

static void resume(MlTask *t)
{
    ml.cur = t;
    ml.onTask = true;
    ml.horizon = 0;
    curName.store(t->name, std::memory_order_relaxed);
    Exceptions vices = swapExceptions(t->exceptions);
    mco_resume(t->co);
    t->exceptions = swapExceptions(vices);
    ml.onTask = false;
}

static void yield(MlReason reason)
{
    ml.cur->reason = reason;
    if (mco_yield(ml.cur->co) != MCO_SUCCESS) {
        // It ran over the end of its stack, into VICE's memory.
        std::string text = std::string("task ") + ml.cur->name + ": stack overflow";
        ml.host.log(ml.host.ctx, text.c_str());
        abort();
    }
}

void mlSuspend(MlReason reason, uint64_t target)
{
    MlTask *t = ml.cur;
    t->target = target;
    yield(reason);
    if (ml.stopping) mlStopPoint();
}

[[noreturn]] static void leaveForGood()
{
    for (;;) yield(MlReason::Ended);
}

void mlStopPoint()
{
    // Code that will not end is left where it is, and its stack freed.
    if (++stopCalls > 100000) leaveForGood();
    if (std::uncaught_exceptions() == 0) {
        if (++stopThrows > 100) leaveForGood();
        throw StopTask();
    }
}

// The task did what a board would not survive.
static void fatal(const char *text)
{
    if (off) return;
    const char *who = ml.onTask ? ml.cur->name : "start";
    ml.core->offText = std::string("task ") + who + ": " + text;
    off = true;
}

static void taskEntry(mco_coro *)
{
    MlTask *t = ml.cur;
    if (!ml.stopping) {
        try {
            t->code(t->arg);
        } catch (StopTask &) {
        } catch (std::exception &e) {
            if (!ml.stopping) fatal(e.what());
        } catch (...) {
            if (!ml.stopping) fatal("unknown exception");
        }
    }
    t->reason = MlReason::Ended;
}

// ---- scheduling ----

static uint64_t tickOf(uint64_t t) { return (t - ml.start) / ML_TICK_NS; }
static uint64_t tickAfter(uint64_t t, uint64_t ticks) { return ml.start + (tickOf(t) + ticks) * ML_TICK_NS; }

static bool isBefore(const MlTask &a, const MlTask &b)
{
    if (a.priority != b.priority) return a.priority > b.priority;
    if (a.readyAt != b.readyAt) return a.readyAt < b.readyAt;
    return a.order < b.order;
}

static void makeReady(MlTask &t)
{
    t.ready = true;
    t.waitsFor = nullptr;
    t.readyAt = mlNow();
    t.order = ++ml.core->orders;
    ml.horizon = 0;
}

MlEvent mlNextEvent()
{
    MlEvent e = { ML_NEVER, MlEvent::None };
    if (!ml.interrupts || ml.inHandler) return e;
    if (ml.atnPending) e = { ml.atnDue, MlEvent::Atn };
    for (MlTask &t : ml.core->tasks) {
        if (&t == ml.cur || t.priority < ml.cur->priority) continue;
        uint64_t at = t.ready ? 0 : t.wakeAt;
        bool equal = t.priority == ml.cur->priority;
        if (equal && at != ML_NEVER) {      // at a tick, when this one's turn is over
            at = std::max({ at, mlNow(), ml.cur->sliceEnd });
            at = tickAfter(at - 1, 1);
        }
        if (at < e.at) e = { at, equal ? MlEvent::Slice : MlEvent::Higher };
    }
    return e;
}

static MlTask *nextTask()
{
    MlTask *best = nullptr;
    for (MlTask &t : ml.core->tasks) {
        if (!t.ready && t.wakeAt <= mlNow()) {
            t.ready = true;
            t.waitsFor = nullptr;
            t.readyAt = t.wakeAt;
        }
        if (t.ready && (!best || isBefore(t, *best))) best = &t;
    }
    best->sliceEnd = tickAfter(mlNow(), 1);
    return best;
}

static void destroy(MlTask *t)
{
    if (t == ml.cur) {
        ml.cur = nullptr;
        ml.inHandler = false;
        ml.interrupts = true;
    }
    mco_destroy(t->co);
    ml.core->tasks.remove_if([t](MlTask &other) { return &other == t; });
    ml.horizon = 0;
}

// Calls the host with the watchdog looking away: VICE can stop in there.
static void callHost(void (*call)())
{
    watched = false;
    call();
    beats++;
    watched = true;
}

static void turnOff()
{
    MlCore *core = ml.core;
    if (!core->offText.empty()) {
        ml.host.log(ml.host.ctx, core->offText.c_str());
        core->offText.clear();
    }
    if (ml.pulls) {
        ml.pulls = 0;
        mlHostPulls();
    }
}

static uint64_t whenNext()
{
    if (!ml.cur) return mlNow();
    return std::min(ml.cur->target, mlNextEvent().at);
}

uint64_t mlTasksRunUntilNs(uint64_t end)
{
    if (!ml.core) return ML_NEVER;
    if (ml.running) return end;
    if (!off && end >= mlNow()) {
        ml.running = true;
        ml.runEnd = end;
        ml.seenUntil = 0;
        beats.fetch_add(1, std::memory_order_relaxed);
        watched.store(true, std::memory_order_relaxed);
        while (!off.load(std::memory_order_relaxed)) {
            MlTask *t = ml.cur ? ml.cur : (ml.cur = nextTask());
            if (t->reason == MlReason::RunEnd && whenNext() > end) {
                mlSetNow(end);          // nothing to do: not worth a switch
                break;
            }
            resume(t);
            if (off.load(std::memory_order_relaxed)) break;
            switch (t->reason) {
            case MlReason::RunEnd:    break;
            case MlReason::HostRead:  callHost(mlHostRead); break;
            case MlReason::HostPulls: callHost(mlHostPulls); break;
            case MlReason::Turn:      ml.cur = nullptr; break;
            case MlReason::Ended:     destroy(t); break;
            }
        }
        watched.store(false, std::memory_order_relaxed);
        ml.horizon = 0;
        ml.running = false;
    }
    if (off) {
        turnOff();
        return ML_NEVER;
    }
    uint64_t next = whenNext();
    return ml.precise ? std::min(next, mlCycleToNs(mlNsToCycle(end) + 1)) : next;
}

bool mlTasksOff() { return off.load(std::memory_order_relaxed); }

// Gives others their turn. False: this cannot be waited for.
static bool block(uint64_t until)
{
    if (ml.stopping) mlStopPoint();
    if (ml.stopping) return false;
    if (!mlMaySwitch()) {
        if (until == ML_NEVER) {
            if (!ml.onTask) return false;
            fatal("waits for ever with interrupts off");
            mlSuspend(MlReason::Turn);
            return false;
        }
        mlWaitUntilNs(until);
        return true;
    }
    MlTask *t = ml.cur;
    t->ready = false;
    t->wakeAt = until;
    t->order = ++ml.core->orders;
    mlSuspend(MlReason::Turn);
    t->waitsFor = nullptr;
    return !ml.stopping;
}

void mlSleepNs(uint64_t ns) { block(mlAdd(mlNow(), ns)); }

// Wakes the first of those that wait at this end of a queue.
static void wakeOne(const void *what, bool toSend)
{
    MlTask *best = nullptr;
    for (MlTask &t : ml.core->tasks) {
        if (!t.ready && t.waitsFor == what && t.waitsToSend == toSend
            && (!best || t.priority > best->priority
                || (t.priority == best->priority && t.order < best->order))) {
            best = &t;
        }
    }
    if (best) makeReady(*best);
}

// Lets a task run that is more urgent than this one.
static void letHigherRun()
{
    ml.horizon = 0;
    if (mlMaySwitch()) mlWaitSlow(mlNow());
}

void mlWakeIdle(uint64_t at)
{
    ml.core->lineChanges++;
    for (MlTask &t : ml.core->tasks) {
        if (!t.ready && t.idle) t.wakeAt = std::min(t.wakeAt, at);
    }
    ml.horizon = 0;
}

void mlIdleUntilLineChange(uint64_t maxNs)
{
    if (!ml.onTask) {
        mlSpendNs(maxNs);
        return;
    }
    MlTask *t = ml.cur;
    if (t->lineChanges == ml.core->lineChanges) {
        t->idle = true;
        block(mlAdd(mlNow(), maxNs));
        t->idle = false;
    }
    t->lineChanges = ml.core->lineChanges;
}

static bool socketReady(int fd, bool write)
{
#ifdef _WIN32
    WSAPOLLFD p = { (SOCKET)fd, (SHORT)(write ? POLLWRNORM : POLLRDNORM), 0 };
    return WSAPoll(&p, 1, 0) != 0;
#else
    struct pollfd p = { fd, (short)(write ? POLLOUT : POLLIN), 0 };
    return poll(&p, 1, 0) != 0;
#endif
}

void mlWaitSocket(int fd, bool write)
{
    while (fd >= 0 && !socketReady(fd, write)) {
        if (!block(mlAdd(mlNow(), 1000000))) return;
    }
}

// ---- watchdog ----

static void watchdog(MlCore *core)
{
    uint64_t now = 0;
    uint32_t beat = 0;
    int same = 0;
    std::unique_lock<std::mutex> lock(core->lock);
    while (!core->wake.wait_for(lock, std::chrono::milliseconds(WATCHDOG_MS), [core] { return core->quit; })) {
        // Looks are counted, not time: the PC itself may have slept.
        uint64_t n = mlNow();
        uint32_t b = beats;
        same = watched && n == now && b == beat ? same + 1 : 0;
        now = n;
        beat = b;
        if (same == WATCHDOG_LOOKS && !off) {
            std::string text = std::string("task ") + curName.load() + " is stuck";
            ml.host.log(ml.host.ctx, text.c_str());
            off = true;
        }
    }
}

// ---- start and stop ----

static MlTask *newTask(TaskFunction_t code, const char *name, size_t stack, void *arg, int priority)
{
    MlCore *core = ml.core;
    mco_desc desc = mco_desc_init(taskEntry, std::max(stack, MIN_STACK));
    // These can throw, so they come before the stack.
    const char *kept = core->names.insert(name ? name : "").first->c_str();
    core->tasks.emplace_back();
    MlTask *t = &core->tasks.back();
    if (mco_create(&t->co, &desc) != MCO_SUCCESS) {
        core->tasks.pop_back();
        return nullptr;
    }
    t->code = code;
    t->arg = arg;
    t->name = kept;
    t->id = ++core->ids;
    t->priority = priority;
    t->lineChanges = core->lineChanges;
    makeReady(*t);
    return t;
}

bool mlTasksStart(const ml_host_t *host, uint64_t startCycle, double hz)
{
    if (ml.running) return false;
    mlTasksStop();
    ml.hz = (uint32_t)std::min(std::max(std::round(hz), 1.0), 1e9);
    ml.host = *host;
    ml.start = mlCycleToNs(startCycle);
    mlSetNow(ml.start);
    ml.runEnd = ml.start;
    ml.changedAt = ml.start;
    if (++ml.starts == 0) ml.starts = 1;
    ml.interrupts = true;
    off = false;
    curName = "";
    ml.core = new MlCore;
    // It always has something to wait for, so that there is always a stack for
    // the ATN handler.
    if (!newTask([](void *) { for (;;) mlWaitUntilNs(ML_NEVER); }, "idle", 0, nullptr, -1)) {
        ml.host.log(ml.host.ctx, "no memory for the tasks");
        delete ml.core;
        ml.core = nullptr;
        return false;
    }
    mlHostRead();
    ml.atnLow = ml.seen & ML_LINE_ATN;
    try {
        ml.core->watchdog = std::thread(watchdog, ml.core);
    } catch (std::exception &) {
        ml.host.log(ml.host.ctx, "no thread for the watchdog");
    }
    return true;
}

static std::terminate_handler vicesTerminate;

void mlTasksStop()
{
    MlCore *core = ml.core;
    if (!core || ml.running) return;
    {
        std::lock_guard<std::mutex> lock(core->lock);
        core->quit = true;
    }
    core->wake.notify_all();
    if (core->watchdog.joinable()) core->watchdog.join();

    ml.running = ml.stopping = true;
    ml.seen = 0;
    ml.seenUntil = ML_NEVER;
    // A destructor must not throw. One that waits when its task is stopped
    // ends here, and is left where it is.
    vicesTerminate = std::set_terminate([] {
        if (ml.stopping && ml.onTask) leaveForGood();
        if (vicesTerminate) vicesTerminate();
        abort();
    });
    // The newest first: a task may use what is on the stack of the one that
    // created it. Destructors may use any handle, so all are freed afterwards.
    for (auto t = core->tasks.rbegin(); t != core->tasks.rend(); ++t) {
        stopCalls = stopThrows = 0;
        while (mco_status(t->co) == MCO_SUSPENDED && t->reason != MlReason::Ended) resume(&*t);
    }
    for (MlTask &t : core->tasks) mco_destroy(t.co);
    std::set_terminate(vicesTerminate);

    delete core;
    ml.core = nullptr;
    ml.cur = nullptr;
    ml.host = ml_host_t();
    ml.running = ml.stopping = false;
    ml.precise = 0;
    ml.atnPending = ml.atnLow = false;
    ml.atnHandler = nullptr;
    ml.inHandler = false;
    ml.pulls = 0;
    ml.seenUntil = 0;
    ml.horizon = 0;
    off = false;
}

// ---- mlMutex ----

static uint32_t currentId() { return ml.onTask ? ml.cur->id : 0; }

bool mlMutex::take()
{
    // Locked in an earlier start: whoever did is gone.
    if (ml.core && heldIn == ml.starts) return false;
    heldIn = ml.starts;
    heldBy = currentId();
    return true;
}

// unlock() may have woken a more urgent task and could not let it run. It runs
// now, or a task that locks again at once would keep the mutex from it.
bool mlMutex::try_lock()
{
    if (!ml.stopping) letHigherRun();
    return take();
}

void mlMutex::lock()
{
    if (!ml.stopping) letHigherRun();
    while (!take()) {
        if (ml.core && !ml.onTask) {
            ml.host.log(ml.host.ctx, "mutex locked outside a task while a task holds it");
            return;
        }
        if (ml.onTask && !ml.stopping) {
            ml.cur->waitsFor = this;
            ml.cur->waitsToSend = false;
        }
        if (!block(ML_NEVER)) return;
    }
}

// Switches to no other task: destructors call this, and may not throw.
void mlMutex::unlock()
{
    if (ml.core && heldIn == ml.starts && heldBy != currentId()) return;    // lock() did without
    heldIn = 0;
    if (ml.core) wakeOne(this, false);
}

// ---- FreeRTOS: tasks ----

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t code, const char *name, uint32_t stackSize,
                                   void *arg, UBaseType_t priority, TaskHandle_t *handle, BaseType_t)
{
    if (!ml.core || ml.stopping) return pdFAIL;
    MlTask *t = newTask(code, name, stackSize, arg, (int)std::min<UBaseType_t>(priority, configMAX_PRIORITIES - 1));
    if (!t) return pdFAIL;
    if (handle) *handle = t;
    letHigherRun();
    return pdPASS;
}

BaseType_t xTaskCreate(TaskFunction_t code, const char *name, uint32_t stackSize,
                       void *arg, UBaseType_t priority, TaskHandle_t *handle)
{
    return xTaskCreatePinnedToCore(code, name, stackSize, arg, priority, handle, 0);
}

void vTaskDelete(TaskHandle_t task)
{
    if (ml.onTask && (!task || task == ml.cur)) leaveForGood();
    if (ml.core && task && !ml.stopping) destroy(task);
}

void vTaskDelay(TickType_t ticks)
{
    if (ticks == 0) taskYIELD();
    else block(tickAfter(mlNow(), ticks));
}

void taskYIELD(void)
{
    if (ml.stopping) mlStopPoint();
    if (!mlMaySwitch() || ml.stopping) return;
    ml.cur->readyAt = mlNow();
    ml.cur->order = ++ml.core->orders;
    mlSuspend(MlReason::Turn);
}

TickType_t xTaskGetTickCount(void)
{
    mlSpendNs(ML_PIN_COST_NS);
    return (TickType_t)tickOf(mlNow());
}

TaskHandle_t xTaskGetCurrentTaskHandle(void) { return ml.onTask ? ml.cur : nullptr; }

char *pcTaskGetName(TaskHandle_t task)
{
    if (!task) task = xTaskGetCurrentTaskHandle();
    return const_cast<char *>(task ? task->name : "");
}

// Waits until done() or the ticks are over, at one end of a queue.
template <typename Done>
static bool waitFor(const void *what, bool toSend, TickType_t ticks, Done done)
{
    if (done()) return true;
    if (ticks == 0) return false;
    uint64_t until = ticks == portMAX_DELAY ? ML_NEVER : tickAfter(mlNow(), ticks);
    do {
        if (mlMaySwitch() && !ml.stopping) {
            ml.cur->waitsFor = what;
            ml.cur->waitsToSend = toSend;
        }
        if (!block(until)) return false;
        if (done()) return true;
    } while (mlNow() < until);
    return false;
}

BaseType_t xTaskNotifyGive(TaskHandle_t task)
{
    if (!ml.core || !task) return pdFAIL;
    task->notified++;
    wakeOne(task, false);
    letHigherRun();
    return pdPASS;
}

uint32_t ulTaskNotifyTake(BaseType_t clearOnExit, TickType_t ticks)
{
    if (!ml.onTask) return 0;
    MlTask *t = ml.cur;
    waitFor(t, false, ticks, [t] { return t->notified != 0; });
    uint32_t value = t->notified;
    if (value) t->notified = clearOnExit ? 0 : value - 1;
    return value;
}

// ---- FreeRTOS: queues, and semaphores, which are queues of nothing ----

static QueueHandle_t newQueue(size_t length, size_t itemSize, size_t count)
{
    if (!ml.core || ml.stopping) return nullptr;
    ml.core->queues.emplace_back();
    MlQueue *q = &ml.core->queues.back();
    q->length = length;
    q->itemSize = itemSize;
    q->count = count;
    q->items.resize(length * itemSize);
    return q;
}

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t itemSize) { return newQueue(length, itemSize, 0); }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return newQueue(1, 0, 0); }
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial) { return newQueue(max, 0, initial); }

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    MlQueue *q = newQueue(1, 0, 1);
    if (q) q->isMutex = true;
    return q;
}

BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t ticks)
{
    if (!q || !waitFor(q, true, ticks, [q] { return q->count < q->length; })) return pdFALSE;
    if (item) memcpy(&q->items[(q->first + q->count) % q->length * q->itemSize], item, q->itemSize);
    q->count++;
    wakeOne(q, false);
    letHigherRun();
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks)
{
    if (!q || !waitFor(q, false, ticks, [q] { return q->count > 0; })) return pdFALSE;
    if (item) memcpy(item, &q->items[q->first * q->itemSize], q->itemSize);
    q->first = (q->first + 1) % q->length;
    q->count--;
    if (q->isMutex) q->owner = currentId();
    wakeOne(q, true);
    letHigherRun();
    return pdTRUE;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks) { return xQueueReceive(semaphore, nullptr, ticks); }

BaseType_t xSemaphoreGive(SemaphoreHandle_t q)
{
    if (q && q->isMutex && q->owner != currentId()) return pdFALSE;
    return xQueueSend(q, nullptr, 0);
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { return q ? (UBaseType_t)q->count : 0; }

void vQueueDelete(QueueHandle_t q)
{
    if (ml.core && q && !ml.stopping) ml.core->queues.remove_if([q](MlQueue &other) { return &other == q; });
}

void vSemaphoreDelete(SemaphoreHandle_t semaphore) { vQueueDelete(semaphore); }
