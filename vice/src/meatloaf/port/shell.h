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

// Meatloaf's console in VICE: its commands, and the serial output, which goes
// to a file.

#ifndef MEATLOAF_PORT_SHELL_H
#define MEATLOAF_PORT_SHELL_H

#include <cstdarg>
#include <string>

#include "console/Commands/IECBusCommands.h"

// Opens the file for the serial output (UTF-8, null = none), until shellStop().
// Returns why it cannot be written, or nothing.
std::string shellStart(const char *logPath);
void shellStop();

// Runs one command and returns when it is done. Only for the console's task:
// commands run one at a time.
void shellRun(const char *line, IecPrint print);

// What a board prints on its serial port: the boot messages and the debug log.
// Each line is in the file at once.
void serialPrintf(const char *format, ...);

std::string formatText(const char *format, va_list args);

#endif
