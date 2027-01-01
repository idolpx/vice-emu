/* What the native tests share: TEST() and its checks, a bus whose computer the
   test plays, and tasks made of lambdas. ctest runs each test by its name;
   without a name all are run. */

#include "clock.h"
#include "tasks.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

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
    std::function<void(uint8_t)> onPull;
    /* The watchdog logs from its own thread. In a test of firmware code
       std::mutex is one for tasks: ml_std_mutex.h. */
    std::recursive_mutex lock;
    std::vector<std::string> log;
    bool logged(const char *part)
    {
        std::lock_guard<std::recursive_mutex> g(lock);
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
        if (bus->onPull) bus->onPull(pulls);
    },
    [](void *, const char *text) {
        std::lock_guard<std::recursive_mutex> g(bus->lock);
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

[[maybe_unused]] static TaskHandle_t task(const char *name, int priority, Body b)
{
    TaskHandle_t t = nullptr;
    bodies.emplace_back(new Body(std::move(b)));
    BaseType_t ok = xTaskCreate(runBody, name, 4096, bodies.back().get(), (UBaseType_t)priority, &t);
    CHECK(ok == pdPASS);
    return t;
}

/* As the computer does it: at a moment to which Meatloaf has run. */
[[maybe_unused]] static void lines(uint64_t ns, uint8_t l)
{
    mlTasksRunUntilNs(ns);
    bus->computer = l;
    mlLinesChanged(ns, l);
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
