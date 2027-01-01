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

/* What VICE and the Meatloaf library know of each other: nothing else is
   shared. VICE (src/iecbus/meatloaf-bridge.c) loads the library when Meatloaf
   is switched on and calls these functions: never two at once, but not always
   from the same thread. ml_start() at VICE's start-up runs on its main thread,
   a switch in the settings on the user interface's, the rest on the emulation
   thread. */

#ifndef ML_VICE_API_H
#define ML_VICE_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Goes up with every change that an older VICE or library cannot work with.
   VICE refuses a library with another version. */
#define ML_VICE_API_VERSION 1

/* A set bit means the line is low, or pulled low. */
#define ML_LINE_ATN   0x01
#define ML_LINE_CLK   0x02
#define ML_LINE_DATA  0x04
#define ML_LINE_SRQ   0x08
#define ML_LINE_RESET 0x10

/* Cycles (clk) are those of the computer and always count forwards. */

/* What the library may call, from inside the functions below only, except that
   log may also be called from a thread of the library's own, at any time. Valid
   until ml_stop() returns. */
typedef struct ml_host_s {
    void *ctx;
    /* Lines at cycle clk. VICE's drives are first run up to clk. */
    uint8_t (*read_lines)(void *ctx, uint64_t clk);
    /* Meatloaf's pulls from cycle clk on. VICE's drives are first run up to clk. */
    void (*set_pulls)(void *ctx, uint64_t clk, uint8_t pulls);
    /* One line for VICE's log, without a line end. */
    void (*log)(void *ctx, const char *text);
} ml_host_t;

/* Valid, with its strings, only until ml_start() returns. */
typedef struct ml_config_s {
    uint64_t start_clk;
    double   clock_hz;          /* C64 cycles per second */
    const char *flash_dir;      /* UTF-8 */
    const char *sd_dir;
    const char *console_log;    /* NULL = none */
    int      tcp_port;          /* -1 = off, 0 = any free port */
    int      remote_access;     /* 1 = other computers can reach it, too */
    uint64_t devices_on;        /* bit n = device n */
    uint64_t devices_taken;     /* bit n = VICE uses number n */
} ml_config_t;

int      ml_vice_api_version(void);
/* 0 = ok. Otherwise error says why, and ml_stop() is not called. */
int      ml_start(const ml_host_t *host, const ml_config_t *config, char *error, size_t error_size);
uint64_t ml_run_until(uint64_t clk);           /* returns the cycle it next needs to run at */
void     ml_lines_changed(uint64_t clk, uint8_t lines);  /* the computer changed ATN, or RESET changed */
void     ml_set_devices_taken(uint64_t taken);
/* Drop all pulls and start again, as after power-on, now with this many cycles
   per second. All else stays as ml_start() was told. */
void     ml_restart(uint64_t clk, double clock_hz);
/* Not called if VICE ends in the middle of ml_run_until(): its monitor can stop
   a drive that read_lines() or set_pulls() runs, and quit there. */
void     ml_stop(void);

#ifdef __cplusplus
}
#endif

#endif
