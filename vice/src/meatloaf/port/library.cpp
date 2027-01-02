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
#include <exception>
#include <string>

#include "IECBusHandler.h"
#include "devices.h"
#include "shell.h"
#include "tasks.h"
#include "tcp_console.h"
#include "version.h"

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

// As on a board: its shells have priority 4 or 5, the stack is that of the task
// that runs the commands.
constexpr uint32_t CONSOLE_STACK = 16384;
constexpr UBaseType_t CONSOLE_PRIORITY = 5;

void consoleTask(void *)
{
    std::string numbers;
    for (int i = 0; i < 64; i++) {
        if (library.on & ~library.taken & (uint64_t)1 << i) numbers += (numbers.empty() ? " " : ", ") + std::to_string(i);
    }
    serialPrintf("MEATLOAF CBM " FW_VERSION " in VICE\r\n");
    serialPrintf("Devices:%s\r\n", numbers.empty() ? " none" : numbers.c_str());
    tcpConsoleRun();
}

void logLine(const std::string &text)
{
    if (!text.empty()) library.host.log(library.host.ctx, text.c_str());
}

constexpr char NO_MEMORY[] = "there is not enough memory";

// Returns why it cannot, or null.
const char *start(uint64_t clk)
{
    mlTasksStop();
    try {
        if (!mlTasksStart(&library.host, clk, library.hz)) return "its tasks cannot be started";
        mlDevicesStart(library.on, library.taken);
        if (xTaskCreate(consoleTask, "console", CONSOLE_STACK, nullptr, CONSOLE_PRIORITY, nullptr) != pdPASS) {
            mlTasksStop();
            return "its tasks cannot be started";
        }
        return nullptr;
    } catch (const std::exception &) {
        mlTasksStop();
        return NO_MEMORY;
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
    if (why) return 1;
    try {
        logLine(shellStart(config->console_log));
        // Last: who can connect can send a command.
        if (config->tcp_port >= 0) logLine(tcpConsoleOpen(config->tcp_port, config->remote_access != 0));
        return 0;
    } catch (const std::exception &) {
        ml_stop();
        if (error_size) snprintf(error, error_size, "%s", NO_MEMORY);
        return 1;
    }
}

EXPORT uint64_t ml_run_until(uint64_t clk)
{
    uint64_t next = mlTasksRunUntilNs(mlCycleToNs(clk + 1) - 1);
    return next == UINT64_MAX ? UINT64_MAX : mlNsToCycle(next);
}

EXPORT void ml_lines_changed(uint64_t clk, uint8_t lines)
{
    mlLinesChanged(mlCycleToNs(clk), lines);
}

EXPORT void ml_set_devices_taken(uint64_t taken)
{
    library.taken = taken;
    mlDevicesSetTaken(taken);
}

EXPORT void ml_restart(uint64_t clk, double clock_hz)
{
    if (!library.started) return;
    library.hz = clock_hz;
    if (const char *why = start(clk)) {
        char text[100];
        snprintf(text, sizeof text, "Meatloaf did not start again: %s", why);
        library.host.log(library.host.ctx, text);
    }
}

EXPORT void ml_stop(void)
{
    mlTasksStop();
    tcpConsoleClose();
    shellStop();
    library.started = false;
}
