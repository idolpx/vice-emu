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

#include "devices.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "IECBusHandler.h"
#include "IECBusHandlerInternal.h"
#include "IECFileDevice.h"
#include "tasks.h"

namespace {

constexpr int FIRST = 4, LAST = 30;
constexpr uint64_t IDLE_NS = 1000000;
constexpr uint32_t BUS_STACK = 20480;       // these three as on a board (iec.cpp)
constexpr UBaseType_t BUS_PRIORITY = 17;
constexpr BaseType_t BUS_CORE = 1;

uint64_t active;

// A device with one file in it, TEST.
class Device final : public IECFileDevice {
public:
    explicit Device(uint8_t number) : IECFileDevice(number), number(number)
    {
        closeAll();
        setActive(wanted());
    }

    bool wanted() const { return active >> number & 1; }

protected:
    bool open(uint8_t channel, const char *name, uint8_t) override
    {
        missing = strcmp(name, "TEST") != 0;
        position[channel & 15] = missing ? SIZE : 0;
        setStatus("", 0);       // clearStatus() copies from a null pointer
        return !missing;
    }

    void close(uint8_t channel) override { position[channel & 15] = SIZE; }

    uint8_t write(uint8_t, uint8_t *, uint8_t, bool) override { return 0; }

    uint8_t read(uint8_t channel, uint8_t *buffer, uint8_t size, bool *eoi) override
    {
        uint16_t &at = position[channel & 15];
        uint8_t count = 0;
        while (count < size && at < SIZE) buffer[count++] = contents(at++);
        *eoi = at == SIZE;
        return count;
    }

    void getStatus(char *buffer, uint8_t size) override
    {
        if (missing) snprintf(buffer, size, "62,FILE NOT FOUND,00,00\r");
        else snprintf(buffer, size, "73,MEATLOAF %d,00,00\r", number);
        missing = false;
    }

    // A loader that wants the bus for itself turns the other devices off. Only
    // a reset brings them back.
    void reset() override
    {
        IECFileDevice::reset();
        missing = false;
        closeAll();
        setActive(wanted());
    }

private:
    static constexpr uint16_t SIZE = 2 + 1024;

    // A channel that is not open has nothing to send.
    void closeAll() { std::fill_n(position, 16, SIZE); }

    uint8_t contents(uint16_t at) const
    {
        if (at < 2) return at == 0 ? 0x00 : 0xC0;       // the load address, $C000
        return (uint8_t)((at - 2) * 7 + number);
    }

    const uint8_t number;
    bool missing = false;
    uint16_t position[16];
};

std::unique_ptr<Device> devices[LAST + 1];

IECBusHandler newBus()
{
    return IECBusHandler(ML_LINE_ATN, ML_LINE_CLK, ML_LINE_DATA, ML_LINE_RESET, 0xFF, ML_LINE_SRQ);
}

void busTask(void *)
{
    IEC.begin();
    for (;;) {
        IEC.task();
        // In host mode another task has the bus, and task() does nothing. It
        // spends no time either, so without the sleep that task never ran.
        // Else a reset counts when RESET has been low for a while, so the bus
        // code must go on looking at it.
        if (IEC.isHostMode() || (IEC.isIdle() && !(mlReadLines() & (ML_LINE_ATN | ML_LINE_RESET)))) {
            mlIdleUntilLineChange(IDLE_NS);
        }
        taskYIELD();
    }
}

} // namespace

IECBusHandler IEC = newBus();

void mlDevicesStart(uint64_t on, uint64_t taken)
{
    // What the last start left behind. end() also makes the next begin()
    // attach the ATN interrupt again.
    IEC.end();
    IEC = newBus();
    haveInterrupts = true;

    active = on & ~taken;
    for (int n = FIRST; n <= LAST; n++) {
        devices[n].reset(on >> n & 1 ? new Device((uint8_t)n) : nullptr);
        if (devices[n]) IEC.attachDevice(devices[n].get());
    }
    if (xTaskCreatePinnedToCore(busTask, "bus_iec", BUS_STACK, nullptr, BUS_PRIORITY, nullptr, BUS_CORE) != pdPASS) {
        throw std::bad_alloc();
    }
}

void mlDevicesSetTaken(uint64_t taken)
{
    // The bus code asks whether a device is active only when it is addressed
    // under ATN. So a transfer that is going on ends as it began.
    active = ~taken;
    for (auto &device : devices) {
        // While a loader has the bus for itself, no other may come back.
        if (device && !(device->wanted() && IEC.isBusExclusive())) device->setActive(device->wanted());
    }
}
