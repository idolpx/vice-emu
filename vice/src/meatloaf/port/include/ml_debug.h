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

// Takes the place of the firmware's include/debug.h, which needs the UART of a
// board, and so has its include guard. The compiler option -include (/FI) puts
// it before that file.

#ifndef _DEBUG_H_
#define _DEBUG_H_

// The serial port is a file here: shell.cpp.
void serialPrintf(const char *format, ...);

inline const char *mlFileName(const char *path)
{
    for (const char *c = path; *c; c++) {
        if (*c == '/' || *c == '\\') path = c + 1;
    }
    return path;
}

// As in a debug build for a board.
#define Debug_printf(...)       serialPrintf(__VA_ARGS__)
#define Debug_printv(...)                                                                     \
    do {                                                                                      \
        serialPrintf("[%s:%u] %s(): ", mlFileName(__FILE__), (unsigned)__LINE__, __func__);   \
        serialPrintf(__VA_ARGS__);                                                            \
        serialPrintf("\r\n");                                                                 \
    } while (0)

#endif
