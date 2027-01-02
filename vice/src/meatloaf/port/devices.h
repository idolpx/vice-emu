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

// Meatloaf's devices on the emulated bus.

#ifndef MEATLOAF_PORT_DEVICES_H
#define MEATLOAF_PORT_DEVICES_H

#include <cstdint>

class IECBusHandler;
extern IECBusHandler IEC;

// Bit n of a mask is device n, 4 to 30. A device answers when it is on and its
// number is not taken by one of VICE's own.
//
// Makes the bus and its devices anew and creates the bus task; nothing runs
// yet. Call it after each mlTasksStart(). Throws std::bad_alloc.
void mlDevicesStart(uint64_t on, uint64_t taken);

// Not from a task.
void mlDevicesSetTaken(uint64_t taken);

#endif
