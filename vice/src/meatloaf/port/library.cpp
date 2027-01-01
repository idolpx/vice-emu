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

// What VICE calls: see ml_vice_api.h. No exception may leave these functions.

#include "ml_vice_api.h"

#include <cstdio>
#include <cstdlib>
#include <exception>

#include "IECBusHandler.h"
#include "devices.h"
#include "tasks.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

namespace {

struct {
    bool started;
    ml_host_t host;
    double hz;
    uint64_t on, taken;
} library;

// Only for tests/test_devices.py: bytes on SRQ, one second after the first
// ATN. "iec send" takes its place.
bool atnSeen;

void sendSrqTest(void *)
{
    while (!atnSeen) vTaskDelay(1);
    vTaskDelay(pdMS_TO_TICKS(1000));
    for (const char *c = getenv("ML_TEST_SRQ"); *c; c++) IEC.sendSRQByte((uint8_t)*c);
    vTaskDelete(nullptr);
}

// Returns why it cannot, or null.
const char *start(uint64_t clk)
{
    mlTasksStop();
    try {
        if (!mlTasksStart(&library.host, clk, library.hz)) return "its tasks cannot be started";
        mlDevicesStart(library.on, library.taken);
        atnSeen = false;
        if (getenv("ML_TEST_SRQ")) xTaskCreate(sendSrqTest, "srq_test", 4096, nullptr, 5, nullptr);
        return nullptr;
    } catch (const std::exception &) {
        mlTasksStop();
        return "there is not enough memory";
    }
}

} // namespace

EXPORT int ml_vice_api_version(void)
{
    return ML_VICE_API_VERSION;
}

EXPORT int ml_start(const ml_host_t *host, const ml_config_t *config, char *error, size_t error_size)
{
    library.host = *host;
    library.hz = config->clock_hz;
    library.on = config->devices_on;
    library.taken = config->devices_taken;
    const char *why = start(config->start_clk);
    if (why && error_size) snprintf(error, error_size, "%s", why);
    library.started = !why;
    return why ? 1 : 0;
}

EXPORT uint64_t ml_run_until(uint64_t clk)
{
    uint64_t next = mlTasksRunUntilNs(mlCycleToNs(clk + 1) - 1);
    return next == UINT64_MAX ? UINT64_MAX : mlNsToCycle(next);
}

EXPORT void ml_lines_changed(uint64_t clk, uint8_t lines)
{
    if (lines & ML_LINE_ATN) atnSeen = true;
    mlLinesChanged(mlCycleToNs(clk), lines);
}

EXPORT void ml_set_devices_taken(uint64_t taken)
{
    library.taken = taken;
    mlDevicesSetTaken(taken);
}

EXPORT void ml_restart(uint64_t clk)
{
    if (!library.started) return;
    if (const char *why = start(clk)) {
        char text[100];
        snprintf(text, sizeof text, "Meatloaf did not start again: %s", why);
        library.host.log(library.host.ctx, text);
    }
}

EXPORT void ml_stop(void)
{
    mlTasksStop();
    library.started = false;
}
