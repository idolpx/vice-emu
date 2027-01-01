/* Tests of port/clock.h and port/tasks.h. ctest runs each by its name; without
   a name all are run. */

#include "clock.h"
#include "tasks.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <driver/gpio.h>
#include <esp_attr.h>
#include <esp_cpu.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp_rom_crc.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

#if defined(__SANITIZE_ADDRESS__)
extern "C" void __lsan_disable(), __lsan_enable();
#define LEAKS(may) ((may) ? __lsan_disable() : __lsan_enable())
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
extern "C" void __lsan_disable(), __lsan_enable();
#define LEAKS(may) ((may) ? __lsan_disable() : __lsan_enable())
#endif
#endif
#ifndef LEAKS
#define LEAKS(may) ((void)0)
#endif

static int failures = 0;

#define CHECK(c)                                                          \
    do {                                                                  \
        if (!(c)) {                                                       \
            failures++;                                                   \
            printf("%s:%d: not true: %s\n", __FILE__, __LINE__, #c);      \
        }                                                                 \
    } while (0)
#define EQUAL(wanted, got)                                                \
    do {                                                                  \
        auto w_ = (unsigned long long)(wanted);                           \
        auto g_ = (unsigned long long)(got);                              \
        if (w_ != g_) {                                                   \
            failures++;                                                   \
            printf("%s:%d: %s is %llu, not %llu\n", __FILE__, __LINE__,   \
                   #got, g_, w_);                                         \
        }                                                                 \
    } while (0)

struct Test { const char *name; void (*run)(); };
static std::vector<Test> &tests() { static std::vector<Test> t; return t; }
struct Add { Add(const char *n, void (*f)()) { tests().push_back({n, f}); } };
#define TEST(name) \
    static void name(); static Add add_##name(#name, name); static void name()

/* ---- a bus to talk to ---- */

/* With this rate a cycle is a nanosecond, so the host sees exact times. */
constexpr double NS = 1e9;
constexpr double PAL = 985248, NTSC = 1022730;

static struct Bus {
    uint8_t computer = 0, pulls = 0;
    int reads = 0;
    std::vector<std::pair<uint64_t, uint8_t>> sent;
    std::function<void()> onRead;
    std::mutex lock;                /* the watchdog logs from its own thread */
    std::vector<std::string> log;
    bool logged(const char *part)
    {
        std::lock_guard<std::mutex> g(lock);
        for (auto &l : log) if (l.find(part) != std::string::npos) return true;
        return false;
    }
} *bus;

static const ml_host_t host = {
    nullptr,
    [](void *, uint64_t) -> uint8_t {
        bus->reads++;
        if (bus->onRead) bus->onRead();
        return bus->computer | bus->pulls;
    },
    [](void *, uint64_t clk, uint8_t pulls) {
        bus->pulls = pulls;
        bus->sent.push_back({clk, pulls});
    },
    [](void *, const char *text) {
        std::lock_guard<std::mutex> g(bus->lock);
        bus->log.push_back(text);
    }
};

struct Meatloaf {
    Bus b;
    explicit Meatloaf(double hz = NS, uint64_t clk = 0) { bus = &b; mlTasksStart(&host, clk, hz); b.reads = 0; }
    ~Meatloaf()
    {
        mlTasksStop();
        for (auto &l : b.log) printf("  log: %s\n", l.c_str());
    }
};

using Body = std::function<void()>;

/* Kept here, not by the tasks: some never start or are left half-way. */
static std::vector<std::unique_ptr<Body>> bodies;

static void runBody(void *arg)
{
    (*(Body *)arg)();
    vTaskDelete(nullptr);
}

static TaskHandle_t task(const char *name, int priority, Body b)
{
    TaskHandle_t t = nullptr;
    bodies.emplace_back(new Body(std::move(b)));
    BaseType_t ok = xTaskCreate(runBody, name, 4096, bodies.back().get(), (UBaseType_t)priority, &t);
    CHECK(ok == pdPASS);
    return t;
}

/* As the computer does it: at a moment to which Meatloaf has run. */
static void lines(uint64_t ns, uint8_t l)
{
    mlTasksRunUntilNs(ns);
    bus->computer = l;
    mlLinesChanged(ns, l);
}

/* ---- time ---- */

TEST(cycles_to_ns_exact)
{
    for (uint32_t hz : { 985248u, 1022730u }) {
        /* Whole seconds are whole, however many. */
        for (uint64_t s : { 1ull, 3600ull, 86400ull * 30, 86400ull * 366 }) {
            EQUAL(s * 1000000000ull, mlCycleToNs(s * hz, hz));
            EQUAL(s * hz, mlNsToCycle(s * 1000000000ull, hz));
            EQUAL(s * hz - 1, mlNsToCycle(s * 1000000000ull - 1, hz));
        }
        /* The first nanosecond of a cycle, there and back. */
        for (uint64_t from : { 0ull, 7ull * 86400 * hz, 366ull * 86400 * hz }) {
            bool ok = true;
            for (uint64_t c = from; c < from + 2 * (uint64_t)hz + 3; c++) {
                uint64_t ns = mlCycleToNs(c, hz);
                ok = ok && mlNsToCycle(ns, hz) == c && (ns == 0 || mlNsToCycle(ns - 1, hz) == c - 1);
            }
            CHECK(ok);
        }
    }
}

TEST(wait_ends_at_exact_time)
{
    Meatloaf m;
    uint64_t t = 0;
    task("a", 1, [&] { mlWaitUntilNs(5000); t = mlNowNs(); });
    mlTasksRunUntilNs(10000);
    EQUAL(5000, t);
}

TEST(pin_poll_moves_time)
{
    Meatloaf m;
    uint64_t t = 0, t2 = 0, t3 = 0;
    task("a", 1, [&] {
        for (int i = 0; i < 10; i++) mlReadLines();
        t = mlNowNs();
        for (int i = 0; i < 5; i++) { mlSetPull(ML_LINE_CLK, i % 2 == 0); mlSetPull(ML_LINE_CLK, i % 2 == 0); }
        t2 = mlNowNs();
        for (int i = 0; i < 10; i++) mlCycleCount();
        t3 = mlNowNs();
    });
    mlTasksRunUntilNs(1000000);
    EQUAL(1000, t);
    EQUAL(2000, t2);
    EQUAL(3000, t3);
    /* Only changes reach the bus, each at the moment it was made. */
    EQUAL(5, bus->sent.size());
    EQUAL(1000, bus->sent[0].first);
    EQUAL(1200, bus->sent[1].first);
    EQUAL(ML_LINE_CLK, bus->sent[4].second);
}

TEST(cycle_count_is_240_mhz)
{
    Meatloaf m;
    uint32_t a = 0, b = 0, wrapped = 1;
    task("a", 1, [&] {
        a = esp_cpu_get_cycle_count();
        mlWaitUntilNs(mlNowNs() + 999900);
        b = esp_cpu_get_cycle_count();
        mlWaitUntilNs(17895697067ull - 100);    /* 2^32 / 240 MHz */
        wrapped = mlCycleCount();
    });
    mlTasksRunUntilNs(18000000000ull);
    EQUAL(240000, b - a);
    EQUAL(ML_CPU_MHZ, esp_rom_get_cpu_ticks_per_us());
    EQUAL(0, wrapped / 2);
}

TEST(pins_read_once_per_cycle)
{
    Meatloaf m(PAL);
    uint8_t before = 9, after = 9;
    task("a", 1, [&] {
        for (int i = 0; i < 8; i++) before = mlReadLines();
        mlSetPull(ML_LINE_DATA, true);
        after = mlReadLines();
    });
    mlTasksRunUntilNs(mlCycleToNs(1, 985248) - 1);
    EQUAL(0, before);
    EQUAL(ML_LINE_DATA, after);         /* a pull is seen at once */
    EQUAL(2, bus->reads);
}

TEST(a_new_run_reads_the_lines_again)
{
    Meatloaf m(PAL);
    uint8_t last = 9;
    task("a", 1, [&] { for (;;) last = mlReadLines(); });
    mlTasksRunUntilNs(300);
    EQUAL(0, last);
    bus->computer = ML_LINE_CLK;        /* not told of CLK and DATA */
    mlTasksRunUntilNs(500);
    EQUAL(ML_LINE_CLK, last);
}

/* ---- runs ---- */

TEST(run_stops_at_end_and_resumes)
{
    Meatloaf m;
    uint64_t t = 0;
    task("a", 1, [&] { mlWaitUntilNs(10000); t = mlNowNs(); });
    EQUAL(10000, mlTasksRunUntilNs(4000));
    EQUAL(0, t);
    EQUAL(4000, mlNowNs());
    mlTasksRunUntilNs(12000);
    EQUAL(10000, t);
    EQUAL(12000, mlNowNs());
}

TEST(run_includes_its_end)
{
    Meatloaf m;
    uint64_t t = 0;
    task("a", 1, [&] { mlWaitUntilNs(4000); t = mlNowNs(); mlWaitUntilNs(4001); t = 1; });
    EQUAL(4001, mlTasksRunUntilNs(4000));
    EQUAL(4000, t);
}

TEST(next_run_is_the_earliest_wish)
{
    Meatloaf m;
    task("slow", 2, [&] { vTaskDelay(100); });
    EQUAL(1000000000, mlTasksRunUntilNs(1));
    task("fast", 1, [&] { vTaskDelay(1); });
    EQUAL(10000000, mlTasksRunUntilNs(2));
    EQUAL(1000000000, mlTasksRunUntilNs(20000000));
    EQUAL(UINT64_MAX, mlTasksRunUntilNs(2000000000));
}

TEST(run_to_the_past_does_nothing)
{
    Meatloaf m;
    task("a", 1, [&] { for (;;) mlReadLines(); });
    mlTasksRunUntilNs(5000);
    int reads = bus->reads;
    mlTasksRunUntilNs(3000);
    EQUAL(5000, mlNowNs());
    EQUAL(reads, bus->reads);
}

TEST(starts_at_the_computers_clock)
{
    Meatloaf m(PAL, 985248ull * 86400);
    uint64_t boot = 1, t = 0;
    task("a", 1, [&] { boot = (uint64_t)esp_timer_get_time(); vTaskDelay(1); t = mlNowNs(); });
    EQUAL(86400000000000ull, mlNowNs());
    mlTasksRunUntilNs(86401000000000ull);
    EQUAL(0, boot);
    EQUAL(86400010000000ull, t);
}

TEST(precise_runs_every_cycle)
{
    for (double hz : { PAL, NTSC }) {
        Meatloaf m(hz);
        uint64_t started = 0, ended = 0;
        task("a", 1, [&] {
            mlWaitUntilNs(3000);
            mlPrecise(true);
            started = mlNowNs();
            mlWaitUntilNs(900000);
            mlPrecise(false);
            ended = mlNowNs();
            vTaskDelay(100);
        });
        /* The rest of this run is given up: the wait ends at its end. */
        uint64_t next = mlTasksRunUntilNs(mlCycleToNs(500));
        EQUAL(mlCycleToNs(500), started);
        uint64_t c = 500;
        while (ended == 0 && c < 2000) {
            CHECK(next > mlNowNs());
            CHECK(next <= mlCycleToNs(c + 1));
            next = mlTasksRunUntilNs(mlCycleToNs(++c));
        }
        EQUAL(900000, ended);
        EQUAL(1000000000, next);
    }
}

/* As when IECBusHandler::sendSRQ() pulses while another task sends a byte. */
TEST(precise_counts)
{
    Meatloaf m(PAL);
    bool ended = false;
    task("a", 1, [&] {
        mlPrecise(true);
        mlWaitUntilNs(20000000);
        mlPrecise(false);
        ended = true;
        vTaskDelay(100);
    });
    task("b", 2, [&] {
        vTaskDelay(1);              /* "a" begins */
        mlPrecise(true);
        mlWaitUntilNs(mlNowNs() + 100000);
        mlPrecise(false);
        vTaskDelay(100);
    });
    uint64_t c = 0, next = mlTasksRunUntilNs(mlCycleToNs(c));
    while (!ended && next <= mlCycleToNs(c + 1)) {
        next = mlTasksRunUntilNs(mlCycleToNs(++c));
    }
    CHECK(ended);
    CHECK(next > mlCycleToNs(c + 1));
}

/* ---- tasks ---- */

TEST(higher_priority_first)
{
    Meatloaf m;
    std::string order;
    task("console", 5, [&] { mlWaitUntilNs(1000); order += "c"; mlWaitUntilNs(9000); order += "C"; });
    task("bus_iec", 17, [&] { mlWaitUntilNs(1000); order += "b"; vTaskDelay(1); order += "B"; });
    mlTasksRunUntilNs(20000000);
    CHECK(order == "bcCB");
}

TEST(higher_priority_takes_over_when_it_wakes)
{
    Meatloaf m;
    uint64_t t = 0;
    bool spinning = true;
    task("console", 5, [&] { while (spinning) mlReadLines(); });
    task("bus_iec", 17, [&] { vTaskDelay(1); t = mlNowNs(); spinning = false; });
    mlTasksRunUntilNs(20000000);
    EQUAL(10000000, t);
    CHECK(!spinning);
}

TEST(equal_priorities_take_turns)
{
    Meatloaf m;
    std::string yields;
    task("a", 1, [&] { for (int i = 0; i < 3; i++) { yields += "a"; taskYIELD(); } });
    task("b", 1, [&] { for (int i = 0; i < 3; i++) { yields += "b"; taskYIELD(); } });
    task("c", 1, [&] { for (int i = 0; i < 3; i++) { yields += "c"; vTaskDelay(0); } });
    mlTasksRunUntilNs(1);
    CHECK(yields == "abcabcabc");

    /* Two that only poll share the time, one tick each. */
    uint64_t spent[2] = { 0, 0 };
    for (int n = 0; n < 2; n++)
        task("poll", 1, [&spent, n] { for (;;) { mlReadLines(); spent[n] += 100; } });
    mlTasksRunUntilNs(1000000000);
    CHECK(spent[0] > 450000000 && spent[0] < 550000000);
    CHECK(spent[1] > 450000000 && spent[1] < 550000000);
}

TEST(equal_priorities_run_as_they_woke)
{
    Meatloaf m;
    std::string order;
    SemaphoreHandle_t s = xSemaphoreCreateBinary();
    task("a", 1, [&] { vTaskDelay(3); order += "a"; });
    task("given", 1, [&] { xSemaphoreTake(s, portMAX_DELAY); order += "g"; });
    task("b", 1, [&] { vTaskDelay(2); order += "b"; });
    task("bus_iec", 17, [&] {
        vTaskDelay(1);
        mlWaitUntilNs(25000000);
        xSemaphoreGive(s);
        mlWaitUntilNs(45000000);
    });
    mlTasksRunUntilNs(100000000);
    CHECK(order == "bga");
}

TEST(delay_counts_meatloaf_time)
{
    Meatloaf m;
    uint64_t t = 0, t2 = 0;
    TickType_t ticks = 0;
    task("a", 1, [&] {
        vTaskDelay(pdMS_TO_TICKS(10));
        t = mlNowNs();
        mlWaitUntilNs(13000000);
        vTaskDelay(pdMS_TO_TICKS(20));      /* ends on a tick, as on a board */
        t2 = mlNowNs();
        ticks = xTaskGetTickCount();
    });
    mlTasksRunUntilNs(50000000);
    EQUAL(10000000, t);
    EQUAL(30000000, t2);
    EQUAL(3, ticks);
}

TEST(delete_tasks)
{
    Meatloaf m;
    int count = 0;
    TaskHandle_t other = nullptr;
    task("a", 1, [&] { vTaskDelay(5); vTaskDelete(other); });
    other = task("b", 2, [&] { for (;;) { count++; vTaskDelay(1); } });
    /* One that simply returns. */
    CHECK(xTaskCreatePinnedToCore([](void *p) { ++*(int *)p; }, "returns", 999999, &count, 3, nullptr, 1) == pdPASS);
    mlTasksRunUntilNs(1000000000);
    EQUAL(1 + 6, count);
    EQUAL(UINT64_MAX, mlTasksRunUntilNs(1000000001));
}

TEST(new_higher_task_runs_at_once)
{
    Meatloaf m;
    std::string order;
    task("a", 1, [&] { order += "a"; task("b", 2, [&] { order += "b"; }); order += "A"; });
    mlTasksRunUntilNs(1);
    CHECK(order == "abA");
}

TEST(mutex_between_tasks)
{
    Meatloaf m;
    SemaphoreHandle_t mx = xSemaphoreCreateMutex();
    std::string order;
    uint64_t got = 0;
    task("low", 1, [&] {
        CHECK(xSemaphoreTake(mx, portMAX_DELAY));
        order += "l";
        mlWaitUntilNs(20000000);
        order += "L";
        CHECK(xSemaphoreGive(mx));
        order += ".";
    });
    task("high", 2, [&] {
        vTaskDelay(1);
        CHECK(!xSemaphoreTake(mx, 0));
        CHECK(!xSemaphoreGive(mx));         /* not its own */
        order += "h";
        CHECK(xSemaphoreTake(mx, portMAX_DELAY));
        got = mlNowNs();
        order += "H";
        xSemaphoreGive(mx);
    });
    mlTasksRunUntilNs(50000000);
    CHECK(order == "lhLH.");
    EQUAL(20000000, got);
    vSemaphoreDelete(mx);
}

/* shared_code.cpp, compiled as the firmware's files are. */
bool sharedMutexIsOurs();
void sharedLocked(void (*inside)(void *), void *arg);

TEST(std_mutex_between_tasks)
{
    /* IECSrqTx::send() holds a std::mutex while time passes. A real one would
       stop the emulation thread at the second task. */
    CHECK(sharedMutexIsOurs());
    for (int again = 0; again < 2; again++) {   /* stopped while it was locked */
        Meatloaf m;
        static std::string order;
        order.clear();
        task("low", 1, [&] { sharedLocked([](void *) { order += "l"; mlWaitUntilNs(20000000); order += "L"; }, nullptr); });
        task("high", 2, [&] {
            vTaskDelay(1);
            sharedLocked([](void *) { order += "h"; mlWaitUntilNs(30000000); order += "H"; mlWaitUntilNs(99000000); }, nullptr);
        });
        mlTasksRunUntilNs(50000000);
        CHECK(order == "lLhH");
    }
}

TEST(mutex_goes_to_the_higher_task)
{
    /* "iec send" locks and unlocks in a loop, without a pause between. */
    for (bool tries : { false, true }) {
        Meatloaf m;
        static mlMutex mx;
        uint64_t got = 0;
        task("low", 1, [&] {
            for (int i = 0; i < 100; i++) {
                if (tries) while (!mx.try_lock()) vTaskDelay(1);
                else mx.lock();
                mlSpendNs(1000000);
                mx.unlock();
            }
        });
        task("high", 2, [&] { mlWaitUntilNs(1); vTaskDelay(1); mx.lock(); got = mlNowNs(); mx.unlock(); });
        mlTasksRunUntilNs(500000000);
        CHECK(got >= 10000000 && got <= 11000000);
    }
}

TEST(mutex_locked_outside_a_task)
{
    Meatloaf m;
    static mlMutex mx;
    mx.lock();
    mx.unlock();
    CHECK(bus->log.empty());
    bool second = false;
    task("holds", 1, [&] { mx.lock(); vTaskDelay(1); CHECK(!mx.try_lock()); mx.unlock(); });
    mlTasksRunUntilNs(1000);
    mx.lock();                              /* cannot be had, and says so */
    CHECK(bus->logged("mutex"));
    mx.unlock();                            /* nor does this free the task's */
    task("second", 1, [&] { second = mx.try_lock(); });
    mlTasksRunUntilNs(2000);
    CHECK(!second);
}

TEST(semaphores)
{
    Meatloaf m;
    SemaphoreHandle_t b = xSemaphoreCreateBinary(), c = xSemaphoreCreateCounting(2, 1);
    std::vector<uint64_t> at;
    bool timedOut = false;
    task("taker", 2, [&] {
        CHECK(xSemaphoreTake(b, portMAX_DELAY));
        at.push_back(mlNowNs());
        timedOut = !xSemaphoreTake(b, pdMS_TO_TICKS(30));
        at.push_back(mlNowNs());
    });
    task("giver", 1, [&] {
        mlWaitUntilNs(700);
        CHECK(xSemaphoreGive(b));
        CHECK(xSemaphoreTake(c, 0));
        CHECK(!xSemaphoreTake(c, 0));
        CHECK(xSemaphoreGive(c) && xSemaphoreGive(c) && !xSemaphoreGive(c));
    });
    mlTasksRunUntilNs(100000000);
    EQUAL(2, at.size());
    EQUAL(700, at[0]);
    CHECK(timedOut);
    EQUAL(30000000, at[1]);
}

TEST(queues)
{
    Meatloaf m;
    QueueHandle_t q = xQueueCreate(2, sizeof(int));
    std::vector<int> got;
    std::string order;
    task("out", 1, [&] { for (int i = 1; i <= 5; i++) { CHECK(xQueueSend(q, &i, portMAX_DELAY)); order += "s"; } });
    task("in", 2, [&] {
        int v = 0;
        vTaskDelay(1);
        EQUAL(2, uxQueueMessagesWaiting(q));
        while (xQueueReceive(q, &v, pdMS_TO_TICKS(50))) { got.push_back(v); order += "r"; }
        int full = 7;
        CHECK(xQueueSend(q, &full, 0) && xQueueSend(q, &full, 0) && !xQueueSend(q, &full, pdMS_TO_TICKS(20)));
    });
    mlTasksRunUntilNs(1000000000);
    CHECK((got == std::vector<int>{ 1, 2, 3, 4, 5 }));
    EQUAL(10, order.size());
    vQueueDelete(q);
}

TEST(notifications)
{
    Meatloaf m;
    std::vector<uint32_t> got;
    TaskHandle_t t = task("waits", 2, [&] {
        vTaskDelay(1);
        got.push_back(ulTaskNotifyTake(pdFALSE, portMAX_DELAY));
        got.push_back(ulTaskNotifyTake(pdTRUE, portMAX_DELAY));
        got.push_back(ulTaskNotifyTake(pdTRUE, 1));
        got.push_back(ulTaskNotifyTake(pdTRUE, portMAX_DELAY));
    });
    task("gives", 1, [&] { for (int i = 0; i < 3; i++) xTaskNotifyGive(t); vTaskDelay(5); xTaskNotifyGive(t); });
    mlTasksRunUntilNs(1000000000);
    CHECK((got == std::vector<uint32_t>{ 3, 2, 0, 1 }));
}

/* ---- interrupts ---- */

static std::vector<uint64_t> atnAt;
static void atn(void *) { atnAt.push_back(mlNowNs()); }

TEST(atn_handler_after_2us)
{
    Meatloaf m;
    atnAt.clear();
    std::string order;
    mlAttachAtn(atn, nullptr, true);
    task("a", 1, [&] { for (;;) mlReadLines(); });
    lines(7000, ML_LINE_ATN);
    mlTasksRunUntilNs(8999);
    EQUAL(0, atnAt.size());
    mlTasksRunUntilNs(20000);
    lines(30000, 0);                        /* it rises: no interrupt */
    mlTasksRunUntilNs(40000);
    EQUAL(1, atnAt.size());
    EQUAL(9000, atnAt[0]);
}

TEST(atn_rising_and_detached)
{
    Meatloaf m;
    atnAt.clear();
    mlAttachAtn(atn, nullptr, false);
    lines(1000, ML_LINE_ATN);
    lines(5000, 0);
    mlTasksRunUntilNs(10000);
    EQUAL(1, atnAt.size());
    EQUAL(7000, atnAt[0]);
    lines(11000, ML_LINE_ATN);
    lines(12000, 0);
    mlAttachAtn(nullptr, nullptr, false);   /* what was on its way is dropped */
    mlTasksRunUntilNs(20000);
    EQUAL(1, atnAt.size());
}

TEST(atn_while_all_wait)
{
    /* No task runs, yet the handler does, in several runs, and its pins take time. */
    Meatloaf m;
    static uint64_t ended;
    ended = 0;
    mlAttachAtn([](void *) { for (int i = 0; i < 10; i++) mlReadLines(); ended = mlNowNs(); }, nullptr, true);
    task("a", 1, [&] { vTaskDelay(100); });
    lines(7000, ML_LINE_ATN);
    EQUAL(9000, mlTasksRunUntilNs(7001));
    for (uint64_t t = 7050; t < 12000; t += 50) mlTasksRunUntilNs(t);
    EQUAL(10000, ended);
}

TEST(atn_held_back)
{
    Meatloaf m;
    atnAt.clear();
    mlAttachAtn(atn, nullptr, true);
    task("a", 1, [&] {
        mlWaitUntilNs(5000);
        mlInterrupts(false);
        mlWaitUntilNs(20000);
        mlInterrupts(true);
        EQUAL(1, atnAt.size());             /* before anything else */
        mlWaitUntilNs(40000);
    });
    lines(7000, ML_LINE_ATN);
    lines(9000, 0);
    lines(11000, ML_LINE_ATN);
    lines(13000, 0);
    lines(19500, ML_LINE_ATN);              /* the first one counts */
    mlTasksRunUntilNs(50000);
    EQUAL(1, atnAt.size());
    EQUAL(20000, atnAt[0]);
}

TEST(atn_just_before_interrupts_come_on)
{
    Meatloaf m;
    atnAt.clear();
    mlAttachAtn(atn, nullptr, true);
    task("a", 1, [&] { mlInterrupts(false); mlWaitUntilNs(20000); mlInterrupts(true); mlWaitUntilNs(40000); });
    lines(19000, ML_LINE_ATN);
    mlTasksRunUntilNs(50000);
    EQUAL(1, atnAt.size());
    EQUAL(21000, atnAt[0]);
}

TEST(atn_from_own_pull)
{
    Meatloaf m;
    atnAt.clear();
    mlAttachAtn(atn, nullptr, true);
    task("a", 1, [&] {
        mlWaitUntilNs(1000);
        mlSetPull(ML_LINE_ATN, true);
        mlWaitUntilNs(6000);
        mlSetPull(ML_LINE_ATN, false);      /* the computer holds it by now */
        mlWaitUntilNs(7000);
        mlSetPull(ML_LINE_ATN, true);       /* so this is no edge */
        mlWaitUntilNs(10000);
    });
    lines(5000, ML_LINE_ATN);
    mlTasksRunUntilNs(20000);
    EQUAL(1, atnAt.size());
    EQUAL(3000, atnAt[0]);
}

TEST(no_switch_in_handler_or_with_interrupts_off)
{
    Meatloaf m;
    static uint64_t wokenAt;
    static SemaphoreHandle_t s;
    wokenAt = 0;
    s = xSemaphoreCreateBinary();
    /* The handler is at work from 9 002 000 to 12 ms, a tick falls within. */
    mlAttachAtn([](void *) { mlWaitUntilNs(12000000); EQUAL(0, wokenAt); xSemaphoreGive(s); EQUAL(0, wokenAt); }, nullptr, true);
    task("high", 2, [&] {
        vTaskDelay(1); wokenAt = mlNowNs();
        CHECK(xSemaphoreTake(s, portMAX_DELAY));
        vTaskDelay(1); wokenAt = mlNowNs();
    });
    task("low", 1, [&] {
        mlWaitUntilNs(15000000);
        mlInterrupts(false);
        mlWaitUntilNs(25000000);
        EQUAL(12000000, wokenAt);
        vTaskDelay(1);                      /* waits, without a switch */
        EQUAL(30000000, mlNowNs());
        EQUAL(12000000, wokenAt);
        mlInterrupts(true);
        EQUAL(30000000, wokenAt);
    });
    lines(9000000, ML_LINE_ATN);
    mlTasksRunUntilNs(50000000);
    EQUAL(30000000, wokenAt);
}

/* ---- waiting without polling ---- */

TEST(idle_until_line_change)
{
    Meatloaf m;
    std::vector<uint64_t> at;
    task("bus_iec", 17, [&] { for (;;) { mlIdleUntilLineChange(1000000); at.push_back(mlNowNs()); } });
    EQUAL(1000000, mlTasksRunUntilNs(0));
    mlTasksRunUntilNs(1000000);
    lines(1300000, ML_LINE_RESET);
    EQUAL(2300000, mlTasksRunUntilNs(1300001));
    CHECK((at == std::vector<uint64_t>{ 1000000, 1300000 }));
    EQUAL(0, bus->reads);
}

TEST(idle_misses_no_change)
{
    /* The line changes between the last look at it and the wait. */
    Meatloaf m;
    atnAt.clear();
    mlAttachAtn(atn, nullptr, true);
    std::vector<uint64_t> at;
    task("bus_iec", 17, [&] {
        mlWaitUntilNs(2000);
        mlIdleUntilLineChange(1000000000); at.push_back(mlNowNs());
        mlIdleUntilLineChange(1000000000); at.push_back(mlNowNs());  /* the handler ran */
        mlIdleUntilLineChange(1000000000); at.push_back(mlNowNs());
    });
    lines(1000, ML_LINE_ATN);
    mlTasksRunUntilNs(900000000);
    CHECK((at == std::vector<uint64_t>{ 2000, 3000 }));
}

#ifndef _WIN32
TEST(wait_for_a_socket)
{
    Meatloaf m;
    int fd[2];
    CHECK(pipe(fd) == 0);
    uint64_t readable = 0, writable = 1, other = 0;
    task("net", 5, [&] { mlWaitSocket(fd[1], true); writable = mlNowNs(); mlWaitSocket(fd[0], false); readable = mlNowNs(); });
    task("low", 1, [&] { for (;;) { vTaskDelay(1); other++; } });
    mlTasksRunUntilNs(100000000);
    EQUAL(0, writable);
    EQUAL(0, readable);
    EQUAL(10, other);
    CHECK(write(fd[1], "x", 1) == 1);
    mlTasksRunUntilNs(110000000);
    CHECK(readable > 100000000 && readable <= 101000000);
    close(fd[0]);
    close(fd[1]);
}
#endif

/* ---- the end ---- */

TEST(stop_with_tasks_waiting)
{
    static int freed;
    struct OnStack { std::string s = std::string(100, 'x'); ~OnStack() { freed++; } };
    for (int again = 0; again < 3; again++) {
        Meatloaf m;
        freed = 0;
        SemaphoreHandle_t s = xSemaphoreCreateBinary();
        QueueHandle_t q = xQueueCreate(4, 100);
        bool after = false;
        task("semaphore", 3, [&] { OnStack o; xSemaphoreTake(s, portMAX_DELAY); after = true; });
        task("queue", 3, [&] { OnStack o; char c[100]; xQueueReceive(q, c, portMAX_DELAY); after = true; });
        task("delay", 2, [&] { OnStack o; vTaskDelay(1000); after = true; });
        task("pins", 1, [&] { OnStack o; for (;;) { mlSetPull(ML_LINE_CLK, true); mlSetPull(ML_LINE_CLK, false); } });
        if (again < 2) mlTasksRunUntilNs(5050);
        size_t sent = bus->sent.size();
        mlTasksStop();
        EQUAL(again < 2 ? 4 : 0, freed);
        EQUAL(sent, bus->sent.size());      /* nothing reaches the bus any more */
        CHECK(!after);
        mlTasksStop();
        EQUAL(UINT64_MAX, mlTasksRunUntilNs(9000));
        mlLinesChanged(9000, 1);
    }
    mlTasksStop();
}

TEST(stop_when_code_resists)
{
    /* Cleaning up that waits, that swallows everything, and that may not throw. */
    Meatloaf m;
    static bool waited;
    waited = false;
    struct Waits { ~Waits() { vTaskDelay(50); for (int i = 0; i < 100; i++) mlReadLines(); mlWaitUntilNs(mlNowNs() + 5); waited = true; } };
    struct Inside { ~Inside() { vTaskDelay(1000); } };      /* stopped in here */
    struct Never { ~Never() { while (!mlReadLines()) ; } };
    task("waits", 1, [&] { Waits w; vTaskDelay(1000); });
    task("swallows", 1, [&] { for (;;) { try { vTaskDelay(1000); } catch (...) { } } });
    task("inside", 1, [&] { sharedLocked([](void *) { Inside i; }, nullptr); });
    task("never", 1, [&] { Never n; vTaskDelay(1000); });
    mlTasksRunUntilNs(1000);
    LEAKS(true);                            /* what is left half-way frees nothing */
    mlTasksStop();
    LEAKS(false);
    CHECK(waited);
    /* Nobody is left to unlock what "inside" had locked. */
    bool locked = false;
    mlTasksStart(&host, 0, NS);
    task("next", 1, [&] { sharedLocked([](void *l) { *(bool *)l = true; }, &locked); });
    mlTasksRunUntilNs(1000);
    CHECK(locked);
}

TEST(stop_child_that_uses_its_parents_stack)
{
    Meatloaf m;
    static int seen;
    seen = 0;
    task("parent", 1, [] {
        struct Job { int value = 42; ~Job() { value = 0; } } job;
        struct Uses { Job *j; ~Uses() { seen = j->value; } };
        xTaskCreate([](void *j) { Uses u{ (Job *)j }; vTaskDelay(1000); }, "child", 0, &job, 2, nullptr);
        vTaskDelay(1000);
    });
    mlTasksRunUntilNs(1000);
    mlTasksStop();
    EQUAL(42, seen);
}

TEST(stop_while_destructors_use_handles)
{
    /* Each tells the other, and one deletes a queue the other still gives to. */
    Meatloaf m;
    TaskHandle_t t[2];
    int told = 0;
    SemaphoreHandle_t s = xSemaphoreCreateCounting(5, 0);
    struct Tells { std::function<void()> f; ~Tells() { f(); } };
    for (int n = 0; n < 2; n++) {
        t[n] = task("tells", 1, [&, n] {
            Tells x{ [&, n] {
                CHECK(xTaskNotifyGive(t[1 - n]));
                CHECK(pcTaskGetName(t[1 - n])[0] == 't');
                CHECK(xSemaphoreGive(s));
                vSemaphoreDelete(s);
                vTaskDelete(t[1 - n]);
                told++;
            } };
            vTaskDelay(1000);
        });
    }
    mlTasksRunUntilNs(1000);
    mlTasksStop();
    EQUAL(2, told);
}

TEST(three_threads)
{
    auto b = std::make_unique<Bus>();
    bus = b.get();
    for (int again = 0; again < 2; again++) {
        int ticks = 0;
        bool clean = false;
        std::string caught;
        std::thread([&] {
            mlTasksStart(&host, 0, PAL);
            task("a", 2, [&] {
                struct Clean { bool &c; ~Clean() { c = true; } } c{ clean };
                try { throw std::string("thrown"); } catch (std::string &s) { caught = s; }
                for (;;) { vTaskDelay(1); ticks++; mlReadLines(); }
            });
            task("b", 1, [&] { for (;;) mlReadLines(); });
        }).join();
        std::thread([&] { for (int i = 1; i <= 100; i++) mlTasksRunUntilNs(i * 1000000ull); }).join();
        std::thread([&] { for (int i = 101; i <= 200; i++) mlTasksRunUntilNs(i * 1000000ull); }).join();
        std::thread([&] { mlTasksStop(); }).join();
        EQUAL(20, ticks);
        CHECK(clean);
        CHECK(caught == "thrown");
    }
}

TEST(tasks_that_wait_in_a_catch)
{
    /* The C++ runtime keeps what is caught per thread, not per task. */
    Meatloaf m;
    std::string got;
    for (int n = 1; n <= 3; n++) {
        task("catches", n, [&, n] {
            try {
                try {
                    throw std::string(1, (char)('0' + n));
                } catch (std::string &) {
                    vTaskDelay((TickType_t)(n == 2 ? 1 : 2));
                    throw;
                }
            } catch (std::string &s) {
                got += s;
            }
        });
    }
    std::thread([] { mlTasksRunUntilNs(1000); }).join();
    std::thread([] { mlTasksRunUntilNs(50000000); }).join();
    CHECK(got == "231");
}

TEST(create_fails_when_stopped)
{
    mlTasksStop();
    CHECK(xTaskCreate([](void *) {}, "a", 1, nullptr, 1, nullptr) != pdPASS);
    CHECK(xSemaphoreCreateMutex() == nullptr);
    CHECK(xQueueCreate(1, 1) == nullptr);
    EQUAL(UINT64_MAX, mlTasksRunUntilNs(1));
}

TEST(used_outside_a_task)
{
    /* As devices are set up in ml_start(): time passes, nothing switches. */
    Meatloaf m;
    bool ran = false;
    task("a", 1, [&] { ran = true; });
    SemaphoreHandle_t s = xSemaphoreCreateBinary();
    CHECK(!xSemaphoreTake(s, portMAX_DELAY));
    EQUAL(0, mlReadLines());
    mlSetPull(ML_LINE_DATA, true);
    EQUAL(ML_LINE_DATA, mlReadLines());
    esp_rom_delay_us(10);
    vTaskDelay(1);
    EQUAL(10000000, mlNowNs());
    CHECK(!ran);
    mlTasksRunUntilNs(10);
    CHECK(!ran);
    mlTasksRunUntilNs(10000000);
    CHECK(ran);
}

/* ---- what goes wrong ---- */

static void spin(double seconds)
{
    auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end) { }
}

TEST(watchdog)
{
    Meatloaf m;
    bool loggedWhileStuck = false, later = false;
    task("fine", 2, [&] { mlWaitUntilNs(100); });
    task("looper", 1, [&] {
        mlSetPull(ML_LINE_DATA, true);
        spin(2.8);
        loggedWhileStuck = bus->logged("task looper is stuck");
        mlSpendNs(1);
        vTaskDelay(1);
        later = true;
    });
    uint64_t next = mlTasksRunUntilNs(1000000);
    CHECK(loggedWhileStuck);
    EQUAL(UINT64_MAX, next);                /* it came back: Meatloaf is off */
    CHECK(mlTasksOff());
    EQUAL(0, bus->pulls);
    EQUAL(UINT64_MAX, mlTasksRunUntilNs(100000000));
    CHECK(!later);
    mlTasksStart(&host, 0, NS);
    CHECK(!mlTasksOff());
}

TEST(watchdog_yields_without_time)
{
    Meatloaf m;
    task("one", 1, [&] { for (;;) taskYIELD(); });
    task("two", 1, [&] { for (;;) taskYIELD(); });
    EQUAL(UINT64_MAX, mlTasksRunUntilNs(1000));
    CHECK(bus->logged("is stuck"));
}

TEST(watchdog_leaves_host_and_pauses_alone)
{
    /* VICE's monitor can stop a drive within read_lines(), and VICE can pause. */
    Meatloaf m;
    task("a", 1, [&] { for (;;) mlReadLines(); });
    bus->onRead = [] { bus->onRead = nullptr; spin(2.6); };
    mlTasksRunUntilNs(1000);
    spin(2.6);
    mlTasksRunUntilNs(2000);
    CHECK(!mlTasksOff());
    CHECK(bus->log.empty());
}

TEST(uncaught_exception_turns_off)
{
    Meatloaf m;
    task("thrower", 1, [&] { mlWaitUntilNs(10); throw std::runtime_error("oh no"); });
    EQUAL(UINT64_MAX, mlTasksRunUntilNs(1000));
    CHECK(mlTasksOff());
    CHECK(bus->logged("task thrower: oh no"));
}

TEST(waiting_for_ever_with_interrupts_off_turns_off)
{
    Meatloaf m;
    SemaphoreHandle_t s = xSemaphoreCreateBinary();
    task("a", 1, [&] { mlInterrupts(false); xSemaphoreTake(s, portMAX_DELAY); });
    EQUAL(UINT64_MAX, mlTasksRunUntilNs(1000));
    CHECK(mlTasksOff());
    CHECK(bus->logged("interrupts off"));
}

/* ---- the rest ---- */

TEST(small_replacements)
{
    DRAM_ATTR static int inRam = 1;
    EQUAL(1, inRam);
    void *p = heap_caps_malloc(10, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    p = heap_caps_realloc(p, 20, MALLOC_CAP_8BIT);
    CHECK(p != nullptr && !esp_ptr_external_ram(p));
    heap_caps_free(p);
    EQUAL(0xCBF43926, esp_rom_crc32_le(0, (const uint8_t *)"123456789", 9));
    EQUAL(0xCBF43926, esp_rom_crc32_le(esp_rom_crc32_le(0, (const uint8_t *)"1234", 4), (const uint8_t *)"56789", 5));
    CHECK(GPIO_IS_VALID_OUTPUT_GPIO((gpio_num_t)3) && !GPIO_IS_VALID_OUTPUT_GPIO(GPIO_NUM_NC));
}

int main(int argc, char **argv)
{
    int run = 0;
    for (auto &t : tests()) {
        if (argc > 1 && strcmp(argv[1], t.name) != 0) continue;
        int before = failures;
        t.run();
        bodies.clear();
        printf("%s %s\n", failures == before ? "ok    " : "FAILED", t.name);
        fflush(stdout);
        run++;
    }
    return failures != 0 || run == 0;
}
