/* The library as VICE sees it, when memory runs out. */

#include "testing.h"

#include <cstdlib>
#include <new>

static thread_local long memoryLeft = -1;      // allocations, -1 = no end

void *operator new(size_t size)
{
    if (memoryLeft == 0) throw std::bad_alloc();
    if (memoryLeft > 0) memoryLeft--;
    void *p = malloc(size ? size : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }

/* C code calls these functions: no exception may come out. */
TEST(no_memory_at_start_and_restart)
{
    Bus b;
    bus = &b;
    ml_host_t quiet = host;     // the test's own log needs memory
    quiet.log = [](void *, const char *) {};
    ml_config_t config = {};
    config.clock_hz = PAL;
    config.console_log = "/nowhere at all/a longer name than a string holds by itself";
    config.tcp_port = 0;
    config.devices_on = 1 << 9;
    long allowed = 0;
    bool started = false;
    for (; !started && allowed < 10000; allowed++) {
        char error[100] = "";
        memoryLeft = allowed;
        try {
            started = ml_start(&quiet, &config, error, sizeof error) == 0;
        } catch (const std::exception &) {
            memoryLeft = -1;
            CHECK(!"an exception came out of ml_start()");
            ml_stop();
            return;
        }
        memoryLeft = -1;
        CHECK(started || *error);
    }
    CHECK(started);
    CHECK(allowed > 10);
    for (long n = 0; n < allowed; n++) {
        memoryLeft = n;
        try {
            ml_restart(1000, NTSC);
        } catch (const std::exception &) {
            memoryLeft = -1;
            CHECK(!"an exception came out of ml_restart()");
            break;
        }
        memoryLeft = -1;
    }
    ml_stop();
}
