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

// Meatloaf's console on a TCP port, for telnet and terminal programs.

#ifndef MEATLOAF_PORT_TCP_CONSOLE_H
#define MEATLOAF_PORT_TCP_CONSOLE_H

#include <string>

// Opens the port (0 = a free one) to this computer, or to all. It stays open,
// and a client connected, while Meatloaf's tasks are stopped and started again.
// Returns a line for VICE's log.
std::string tcpConsoleOpen(int port, bool remoteAccess);
void tcpConsoleClose();

// The console's task. Returns at once if no port is open.
void tcpConsoleRun();

#endif
