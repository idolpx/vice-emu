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

// Compiler option -include (/FI) for firmware files that use std::mutex: from
// here on it is mlMutex. The standard headers that use the real one come first.
// A std::condition_variable takes only the real one.

#ifndef MEATLOAF_ML_STD_MUTEX_H
#define MEATLOAF_ML_STD_MUTEX_H
#ifdef __cplusplus

#include <condition_variable>
#include <future>
#include <mutex>
#include <shared_mutex>
#include <thread>

#include "tasks.h"

namespace std { using ::mlMutex; }
#define mutex mlMutex

#endif
#endif
