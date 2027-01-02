/*
 * meatloaf-bridge.c - Meatloaf as a library on the serial bus.
 *
 * Written by
 *  Jaime Idolpx <jaime@idolpx.com>
 *
 * This file is part of VICE, the Versatile Commodore Emulator.
 * See README for copyright notice.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA
 *  02111-1307  USA.
 *
 */

#include "vice.h"

#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if defined(WINDOWS_COMPILE)
#include <windows.h>
#endif

#include "alarm.h"
#include "archdep.h"
#include "cia.h"
#include "cmdline.h"
#include "drive.h"
#include "dynlib.h"
#include "iecbus.h"
#include "lib.h"
#include "log.h"
#include "machine.h"
#include "maincpu.h"
#include "meatloaf-bridge.h"
#include "ml_vice_api.h"
#include "resources.h"
#include "serial.h"
#include "util.h"

#if defined(WINDOWS_COMPILE)
#define MEATLOAF_SO_NAME "libmeatloaf.dll"
#elif defined(MACOS_COMPILE)
#define MEATLOAF_SO_NAME "libmeatloaf.dylib"
#else
#define MEATLOAF_SO_NAME "libmeatloaf.so"
#endif

/* The numbers a device on the serial bus can have. */
#define DEVICE_MIN 4
#define DEVICE_MAX 30

/* The library's functions, as in ml_vice_api.h. */
typedef int (*ml_vice_api_version_t)(void);
typedef int (*ml_start_t)(const ml_host_t *, const ml_config_t *, char *, size_t);
typedef uint64_t (*ml_run_until_t)(uint64_t);
typedef void (*ml_lines_changed_t)(uint64_t, uint8_t);
typedef void (*ml_set_devices_taken_t)(uint64_t);
typedef void (*ml_restart_t)(uint64_t, double);
typedef void (*ml_stop_t)(void);

static struct {
    ml_vice_api_version_t ml_vice_api_version;
    ml_start_t ml_start;
    ml_run_until_t ml_run_until;
    ml_lines_changed_t ml_lines_changed;
    ml_set_devices_taken_t ml_set_devices_taken;
    ml_restart_t ml_restart;
    ml_stop_t ml_stop;
} api;

/* NULL while Meatloaf is off. */
static void *library = NULL;

/* What Meatloaf pulls, ML_LINE_*. */
static uint8_t meatloaf_holds = 0;

/* Until the machine is ready, switching on is only remembered. */
static int machine_ready = 0;

static log_t meatloaf_log = LOG_DEFAULT;

/* ------------------------------------------------------------------------- */

/* Resources. Apart from the switch, a change while Meatloaf is on takes effect
   when it is next switched on: a settings file changes several at once, and
   each restart would end what Meatloaf and the computer are doing. */

static int meatloaf_resource = 0;
static char *library_name = NULL;
static char *flash_dir = NULL;
static char *sd_dir = NULL;
static char *console_log = NULL;
static char *line_log = NULL;
static char *devices = NULL;
static uint64_t devices_mask = 0;
static int tcp_port = -1;
static int remote_access = 0;

/* ------------------------------------------------------------------------- */

/* Time. VICE's clock starts again at 6 with every reset and goes anywhere with
   a snapshot. Meatloaf's goes on: it is VICE's plus an offset, which changes
   when VICE's jumps. */

/* Meatloaf must not fall further behind than this, in cycles. */
#define RUN_AT_LEAST_EVERY 1000

/* How long a reset of the computer holds the RESET line, in cycles. */
#define RESET_PULSE 20000

static uint64_t clock_offset = 0;
/* On Meatloaf's clock: how far it was run, and the end of the run that is going
   on (the same between runs). */
static uint64_t run_from = 0, run_end = 0;

/* More than 0 while a function of the library runs. */
static int library_runs = 0;
static int reentry_logged = 0;

/* A drive can stop in the middle of its run: the monitor opens at a checkpoint,
   or a dialog when its processor jams. Settings can be changed there and
   snapshots loaded, often with the library on the stack, because it runs the
   drives. Then the library may not be called, and even less unloaded. What was
   asked for waits until the main CPU goes on (change_alarm); until then
   Meatloaf pulls nothing, is not called, and no longer runs the drives. */
static int change_waits = 0;
/* What make_changes() cannot see: that Meatloaf was switched off, though it may
   be on again, and that a snapshot was loaded. */
static int stop_waits = 0;
static int restart_waits = 0;
static alarm_t *change_alarm = NULL;

static struct cia_context_s *srq_cia = NULL;
static alarm_t *run_alarm = NULL;
static alarm_t *srq_alarm = NULL;
static alarm_t *reset_alarm = NULL;

/* VICE's own reset holds the line until this cycle of Meatloaf's clock. */
static int reset_held = 0;
static uint64_t reset_end;
/* The next reset of the computer is the one that Meatloaf asked for. */
static int reset_is_meatloafs = 0;

static FILE *line_file = NULL;
static unsigned int logged_lines;

static uint8_t lines_now(void)
{
    return iecbus_lines() | (reset_held ? ML_LINE_RESET : 0);
}

/* MeatloafLineLog. A change that a drive made is seen, and logged, when
   Meatloaf or the computer next uses the bus. */
static void log_lines(uint64_t clk)
{
    unsigned int lines, state;

    if (line_file == NULL) {
        return;
    }
    lines = lines_now();
    state = lines | (unsigned int)meatloaf_holds << 8;
    if (state == logged_lines) {
        return;
    }
    logged_lines = state;
    fprintf(line_file, "%" PRIu64 " A%d C%d D%d S%d R%d m%02x\n", clk,
            !(lines & ML_LINE_ATN), !(lines & ML_LINE_CLK),
            !(lines & ML_LINE_DATA), !(lines & ML_LINE_SRQ),
            !(lines & ML_LINE_RESET), (unsigned int)meatloaf_holds);
    fflush(line_file);
}

/* ------------------------------------------------------------------------- */

/* What the library calls. */

/* The library may only speak of the cycles it is being run for. Anything else
   would send the drives ahead of the computer, or to a cycle before a reset. */
static uint64_t within_run(uint64_t clk)
{
    return clk < run_from ? run_from : clk > run_end ? run_end : clk;
}

/* VICE's IEC devices, the ones without a processor, look at the lines only
   when they are run, and go one step each time. The computer runs them when it
   uses the bus. While it talks to one nobody else may: the device would send a
   bit and take it away again before the computer has looked. When Meatloaf talks
   to one it holds a line for 1 ms without looking at it, and a device that is
   not run meanwhile never sees that. So then they are run from here, at least
   this often, in cycles. */
#define IEC_DEVICES_EVERY 8

/* Whether it was Meatloaf that pulled ATN last, and not the computer. */
static int meatloaf_talks = 0;

/* On Meatloaf's clock: how far VICE's devices were run from here. */
static uint64_t devices_at = 0;

/* VICE's own devices up to this cycle of Meatloaf's clock */
static void run_devices(uint64_t clk)
{
    int iec_devices = meatloaf_talks && serial_iec_device_any();

    if (iec_devices) {
        while (devices_at + IEC_DEVICES_EVERY < clk && !change_waits) {
            devices_at += IEC_DEVICES_EVERY;
            drive_run_to(devices_at - clock_offset);
            serial_iec_device_exec(devices_at - clock_offset);
        }
    }
    if (change_waits) {
        return;
    }
    devices_at = clk;
    drive_run_to(clk - clock_offset);
    if (iec_devices) {
        serial_iec_device_exec(clk - clock_offset);
    }
}

static uint8_t host_read_lines(void *ctx, uint64_t clk)
{
    clk = within_run(clk);
    run_devices(clk);
    log_lines(clk);
    return lines_now();
}

static void srq_falls(CLOCK offset, void *data)
{
    alarm_unset(srq_alarm);
    ciacore_set_flag(srq_cia);
}

static void host_set_pulls(void *ctx, uint64_t clk, uint8_t pulls)
{
    uint8_t new_pulls;

    clk = within_run(clk);
    if (pulls & ~meatloaf_holds & ML_LINE_ATN) {
        /* First, so that VICE's devices see ATN high before it falls. */
        meatloaf_talks = 1;
    }
    run_devices(clk);
    if (change_waits) {
        /* It may have begun in run_devices(). */
        return;
    }
    new_pulls = pulls & ~meatloaf_holds;
    meatloaf_holds = pulls;
    iecbus_meatloaf_pulls(pulls);

    if (new_pulls & ML_LINE_SRQ) {
        /* The computer writes to the bus one cycle after maincpu_clk, and
           Meatloaf is run that far. */
        if (clk - clock_offset > maincpu_clk) {
            alarm_set(srq_alarm, clk - clock_offset);
        } else {
            srq_falls(0, NULL);
        }
    }
    if (new_pulls & ML_LINE_RESET) {
        reset_is_meatloafs = 1;
        machine_trigger_reset(MACHINE_RESET_MODE_RESET_CPU);
    }
    log_lines(clk);
}

static void host_log(void *ctx, const char *text)
{
    log_message(meatloaf_log, "%s", text);
}

static const ml_host_t host = { NULL, host_read_lines, host_set_pulls, host_log };

/* ------------------------------------------------------------------------- */

/* Running the library. */

/* The numbers in use that the library was last told. */
static uint64_t numbers_told;

/* The library does nothing before this cycle of its clock. VICE runs a drive
   after every instruction of the computer, and not calling the library each time
   is most of what an idle Meatloaf would cost. */
static uint64_t run_next = 0;
/* How far its clock was run. */
static uint64_t library_at = 0;

static uint64_t run_library(uint64_t clk)
{
    uint64_t next;

    library_runs++;
    next = api.ml_run_until(clk);
    library_runs--;
    library_at = clk;
    return next;
}

/* Before it is told something: it goes on from the time it believes it is. */
static void run_library_up_to(uint64_t clk)
{
    if (library_at < clk) {
        run_library(clk);
    }
}

/* VICE takes a number, or gives it back, by several settings in several places.
   So this looks at the result, each time before the library runs: that is at
   least every RUN_AT_LEAST_EVERY cycles, and before the computer changes a line
   of the bus. */
static void tell_numbers(void)
{
    uint64_t numbers = iecbus_numbers_in_use();

    if (numbers != numbers_told) {
        numbers_told = numbers;
        run_library_up_to(run_from);
        run_next = 0;
        library_runs++;
        api.ml_set_devices_taken(numbers);
        library_runs--;
    }
}

static void run_next_at(uint64_t clk)
{
    run_next = clk;
    alarm_set(run_alarm, clk - clock_offset);
}

/* Everything that runs VICE's drives comes here first, so that Meatloaf is
   never behind them. Meatloaf runs the drives itself, with drive_run_to(),
   which does not come here, and neither does the monitor when it has stopped a
   drive in the middle of that (see drive_before_catch_up). So this is not
   called again from the library; if it ever were, going on would run the
   library inside itself. */
void meatloaf_run_to(CLOCK clk)
{
    uint64_t next = 0;

    if (library == NULL || change_waits) {
        return;
    }
    if (library_runs) {
        if (!reentry_logged) {
            log_warning(meatloaf_log, "re-entered at cycle %" PRIu64, run_end);
            reentry_logged = 1;
        }
        return;
    }
    if (clk + clock_offset <= run_from) {
        return;
    }
    run_end = clk + clock_offset;
    tell_numbers();
    if (run_end >= run_next) {
        next = run_library(run_end);
    }
    if (meatloaf_talks && serial_iec_device_any()) {
        /* Not later than the computer, which runs them next. */
        run_devices(run_end);
    } else {
        devices_at = run_end;
    }
    run_from = run_end;
    log_lines(run_end);

    if (change_waits || run_end < run_next) {
        return;
    }
    if (next <= run_end) {
        next = run_end + 1;
    } else if (next - run_end > RUN_AT_LEAST_EVERY) {
        next = run_end + RUN_AT_LEAST_EVERY;
    }
    run_next_at(next);
}

static void run_alarm_callback(CLOCK offset, void *data)
{
    /* It must move, or VICE calls it for ever. */
    alarm_set(run_alarm, maincpu_clk + RUN_AT_LEAST_EVERY);
    meatloaf_run_to(maincpu_clk);
}

/* The computer changed ATN, or RESET changed. What Meatloaf said of when it
   must run next no longer holds. */
static void tell_lines(void)
{
    log_lines(run_end);
    if (change_waits) {
        return;
    }
    run_library_up_to(run_end);
    library_runs++;
    api.ml_lines_changed(run_end, lines_now());
    library_runs--;
    run_next_at(run_end + 1);
}

static void computer_wrote(CLOCK clk, int atn)
{
    if (atn) {
        meatloaf_talks = 0;
        tell_lines();
    } else {
        log_lines(run_end);
    }
}

/* VICE's clock is now new_clk, wherever it was. */
void meatloaf_clock_jump(CLOCK new_clk)
{
    if (change_waits) {
        alarm_set(change_alarm, new_clk);
    }
    if (library == NULL) {
        return;
    }
    run_from = devices_at = ++run_end;
    clock_offset = run_end - new_clk;
    alarm_unset(srq_alarm);
    run_next_at(run_end + 1);
    if (reset_held) {
        alarm_set(reset_alarm, reset_end - clock_offset);
    }
}

/* Meatloaf's pulls end here whatever the library does. */
static void drop_pulls(void)
{
    meatloaf_holds = 0;
    iecbus_meatloaf_pulls(0);
}

static void end_reset_pulse(CLOCK offset, void *data)
{
    alarm_unset(reset_alarm);
    meatloaf_run_to(maincpu_clk);
    reset_held = 0;
    tell_lines();
}

/* Whether a change must wait, see change_waits. */
static int must_wait(void)
{
    return library_runs || drive_cpu_running();
}

static void change_later(void)
{
    change_waits = 1;
    alarm_set(change_alarm, maincpu_clk);
    if (library != NULL) {
        drop_pulls();
    }
}

void meatloaf_snapshot_start(void)
{
    if (library != NULL) {
        drop_pulls();
    }
}

/* The cycles per second the library was told. */
static long library_rate;

static void restart_library(void)
{
    library_runs++;
    api.ml_restart(run_end, (double)library_rate);
    library_runs--;
    library_at = run_end;
    drop_pulls();
    /* It pulls no ATN now. */
    meatloaf_talks = 0;
    reset_is_meatloafs = 0;
    log_lines(run_end);
}

void meatloaf_restart(void)
{
    if (library != NULL && must_wait()) {
        restart_waits = 1;
        change_later();
    } else if (library != NULL) {
        restart_library();
        if (reset_held) {
            end_reset_pulse(0, NULL);
        }
    }
}

static void make_changes(void);

int meatloaf_reset(void)
{
    if (change_waits) {
        make_changes();
    }
    if (library == NULL) {
        return 0;
    }
    if (reset_is_meatloafs) {
        reset_is_meatloafs = 0;
        return 1;
    }
    restart_library();
    reset_held = 1;
    reset_end = run_end + RESET_PULSE;
    alarm_set(reset_alarm, reset_end - clock_offset);
    tell_lines();
    return 0;
}

/* ------------------------------------------------------------------------- */

/* To be freed, or NULL after an error message: a relative path needs the
   working folder, and that may be gone. */
static char *full_path(const char *name)
{
    char *path = NULL;

    if (archdep_expand_path(&path, name) < 0 || path == NULL) {
        log_error(LOG_DEFAULT, "Meatloaf: cannot find the full path of %s", name);
        return NULL;
    }
    return path;
}

/* Full path of the library, to be freed, or NULL after an error message. */
static char *find_library(void)
{
    char *data_dir, *beside_program, *in_data_dir, *path = NULL;

    if (*library_name != '\0') {
        return full_path(library_name);
    }

    data_dir = archdep_get_vice_datadir();
    beside_program = util_join_paths(archdep_boot_path(), MEATLOAF_SO_NAME, NULL);
    in_data_dir = util_join_paths(data_dir, MEATLOAF_SO_NAME, NULL);
    lib_free(data_dir);

    if (util_file_exists(beside_program)) {
        path = lib_strdup(beside_program);
    } else if (util_file_exists(in_data_dir)) {
        path = lib_strdup(in_data_dir);
    } else {
        log_error(LOG_DEFAULT,
                  "Meatloaf: cannot load " MEATLOAF_SO_NAME ": there is no %s and no %s",
                  beside_program, in_data_dir);
    }
    lib_free(beside_program);
    lib_free(in_data_dir);
    return path;
}

/* Folder from a resource, to be freed, or NULL after an error message.
   Empty = the one in VICE's user data. */
static char *find_folder(const char *resource, const char *name)
{
    char *path = NULL;

    if (*resource != '\0') {
        path = full_path(resource);
    } else {
#ifdef UNIX_COMPILE
        char *data_home = archdep_xdg_data_home();

        path = util_join_paths(data_home, "vice", "meatloaf", name, NULL);
        lib_free(data_home);
#else
        path = util_join_paths(archdep_user_config_path(), "meatloaf", name, NULL);
#endif
    }
    return path;
}

#define LOOK_UP(name)                                                      \
    do {                                                                   \
        api.name = (name##_t)vice_dynlib_symbol(handle, #name);            \
        if (api.name == NULL) {                                            \
            log_error(LOG_DEFAULT,                                         \
                      "Meatloaf: the library has no function " #name);     \
            return -1;                                                     \
        }                                                                  \
    } while (0)

static int look_up_functions(void *handle)
{
    int version;

    /* First, because other versions may have other functions. */
    LOOK_UP(ml_vice_api_version);
    version = api.ml_vice_api_version();
    if (version != ML_VICE_API_VERSION) {
        log_error(LOG_DEFAULT,
                  "Meatloaf: the library has interface version %d, this VICE needs %d",
                  version, ML_VICE_API_VERSION);
        return -1;
    }
    LOOK_UP(ml_start);
    LOOK_UP(ml_run_until);
    LOOK_UP(ml_lines_changed);
    LOOK_UP(ml_set_devices_taken);
    LOOK_UP(ml_restart);
    LOOK_UP(ml_stop);
    return 0;
}

static int start_library(void)
{
    char error[256] = "";
    char *flash_path, *sd_path, *console_path = NULL;
    ml_config_t config;
    int result = -1;

    flash_path = find_folder(flash_dir, "flash");
    sd_path = find_folder(sd_dir, "sd");
    if (*console_log != '\0') {
        console_path = full_path(console_log);
    }
    if (flash_path == NULL || sd_path == NULL
        || (*console_log != '\0' && console_path == NULL)) {
        goto done;
    }

    config.start_clk = run_end;
    library_rate = machine_get_cycles_per_second();
    config.clock_hz = (double)library_rate;
    config.flash_dir = flash_path;
    config.sd_dir = sd_path;
    config.console_log = console_path;
    config.tcp_port = tcp_port;
    config.remote_access = remote_access;
    config.devices_on = devices_mask;
    config.devices_taken = numbers_told = iecbus_numbers_in_use();

    library_runs++;
    result = api.ml_start(&host, &config, error, sizeof error);
    library_runs--;
    if (result != 0) {
        log_error(LOG_DEFAULT, "Meatloaf: cannot start: %s", error);
    }

done:
    lib_free(flash_path);
    lib_free(sd_path);
    lib_free(console_path);
    return result == 0 ? 0 : -1;
}

/* Where the library's calls of read_lines() and set_pulls() go, from before
   ml_start() until after ml_stop(). */
static void connect_bus(void)
{
    clock_offset = 0;
    run_from = run_end = library_at = devices_at = maincpu_clk;
    reentry_logged = 0;
    meatloaf_talks = 0;
    reset_is_meatloafs = 0;
    logged_lines = ~0u;
    iecbus_computer_wrote = computer_wrote;
    iecbus_meatloaf_enable(1);

    if (*line_log != '\0') {
        char *path = full_path(line_log);

        if (path != NULL) {
            line_file = fopen(path, "w");
            if (line_file == NULL) {
                log_error(LOG_DEFAULT, "Meatloaf: cannot write %s: %s",
                          path, strerror(errno));
            }
            lib_free(path);
        }
    }
}

static void disconnect_bus(void)
{
    /* The release of a line is a change like any other. */
    run_devices(run_end);
    drop_pulls();
    log_lines(run_end);

    drive_before_catch_up = NULL;
    iecbus_meatloaf_enable(0);
    iecbus_computer_wrote = NULL;
    alarm_unset(run_alarm);
    alarm_unset(srq_alarm);
    alarm_unset(reset_alarm);
    reset_held = 0;
    reset_is_meatloafs = 0;
    if (line_file != NULL) {
        fclose(line_file);
        line_file = NULL;
    }
}

/* Says in the log why it fails. */
static int switch_on(void)
{
    char *path = find_library();
    void *handle;

    if (path == NULL) {
        return -1;
    }
    handle = vice_dynlib_open(path);
    if (handle == NULL) {
#if defined(WINDOWS_COMPILE)
        DWORD error = GetLastError();
#endif

        log_error(LOG_DEFAULT, "Meatloaf: cannot load %s (%s)",
                  path, vice_dynlib_error());
#if defined(WINDOWS_COMPILE)
        /* There vice_dynlib_error() knows nothing. */
        log_error(LOG_DEFAULT, "Meatloaf: Windows error %lu%s", error,
                  error == 126 ? ": the file or a DLL it needs is missing"
                  : error == 193 ? ": it is not for this kind of processor"
                  : "");
#endif
        lib_free(path);
        return -1;
    }
    if (look_up_functions(handle) < 0) {
        vice_dynlib_close(handle);
        lib_free(path);
        return -1;
    }
    connect_bus();
    if (start_library() < 0) {
        disconnect_bus();
        vice_dynlib_close(handle);
        lib_free(path);
        return -1;
    }
    library = handle;
    drive_before_catch_up = meatloaf_run_to;
    run_next_at(run_end + 1);
    log_message(meatloaf_log, "on, from %s", path);
    lib_free(path);
    return 0;
}

static void switch_off(void)
{
    /* So that VICE's devices and Meatloaf have seen all up to now. */
    meatloaf_run_to(maincpu_clk);
    library_runs++;
    api.ml_stop();
    library_runs--;
    disconnect_bus();
    vice_dynlib_close(library);
    library = NULL;
    log_message(meatloaf_log, "off");
}

/* Not off and on: that would bring the settings changed since it was switched
   on, and its console would be closed. */
void meatloaf_clock_rate_changed(void)
{
    long rate = machine_get_cycles_per_second();

    /* The reset that follows is for Meatloaf too. */
    reset_is_meatloafs = 0;
    if (library == NULL || rate == library_rate) {
        return;
    }
    if (must_wait()) {
        change_later();
        return;
    }
    meatloaf_run_to(maincpu_clk);
    run_devices(run_end);
    library_rate = rate;
    restart_library();
    run_next_at(run_end + 1);
    log_message(meatloaf_log,
                "started again: the computer now runs at %ld cycles a second",
                rate);
}

/* What had to wait, on the main CPU and with no drive running. */
static void make_changes(void)
{
    int stop = stop_waits, restart = restart_waits;

    change_waits = stop_waits = restart_waits = 0;
    alarm_unset(change_alarm);

    if (library != NULL && stop) {
        switch_off();
        restart = 0;
    }
    if (library == NULL) {
        if (meatloaf_resource && switch_on() < 0) {
            meatloaf_resource = 0;
        }
        return;
    }
    meatloaf_clock_rate_changed();
    if (restart) {
        meatloaf_restart();
    }
}

static void change_alarm_callback(CLOCK offset, void *data)
{
    make_changes();
}

/* ------------------------------------------------------------------------- */

static void changed(const char *name)
{
    if (library != NULL) {
        log_message(meatloaf_log,
                    "%s takes effect when Meatloaf is switched on again", name);
    }
}

static int set_meatloaf(int val, void *param)
{
    val = val ? 1 : 0;

    if (!machine_ready) {
        meatloaf_resource = val;
    } else if (val != meatloaf_resource) {
        meatloaf_resource = val;
        if (must_wait() || change_waits) {
            stop_waits |= !val;
            change_later();
        } else if (!val) {
            switch_off();
        } else if (switch_on() < 0) {
            meatloaf_resource = 0;
            return -1;
        }
    }
    return 0;
}

static int set_tcp_port(int val, void *param)
{
    if (val < -1 || val > 65535) {
        return -1;
    }
    if (val != tcp_port) {
        tcp_port = val;
        changed("MeatloafTCPPort");
    }
    return 0;
}

static int set_remote_access(int val, void *param)
{
    if (val < 0 || val > 1) {
        return -1;
    }
    if (val != remote_access) {
        remote_access = val;
        changed("MeatloafRemoteAccess");
    }
    return 0;
}

static int parse_device(const char **text, int *device)
{
    const char *p = *text;

    for (*device = 0; *p >= '0' && *p <= '9' && *device <= DEVICE_MAX; p++) {
        *device = *device * 10 + (*p - '0');
    }
    *text = p;
    return *device >= DEVICE_MIN && *device <= DEVICE_MAX ? 0 : -1;
}

/* Numbers and ranges such as "4,9-15", or nothing. Bit n of mask = device n. */
static int parse_devices(const char *text, uint64_t *mask)
{
    *mask = 0;
    while (*text != '\0') {
        int first, last;

        if (parse_device(&text, &first) < 0) {
            return -1;
        }
        last = first;
        if (*text == '-') {
            text++;
            if (parse_device(&text, &last) < 0 || last < first) {
                return -1;
            }
        }
        for (; first <= last; first++) {
            *mask |= (uint64_t)1 << first;
        }
        if (*text == ',' && text[1] != '\0') {
            text++;
        } else if (*text != '\0') {
            return -1;
        }
    }
    return 0;
}

static int set_devices(const char *val, void *param)
{
    uint64_t mask;

    if (val == NULL) {
        val = "";
    }
    if (parse_devices(val, &mask) < 0) {
        log_error(LOG_DEFAULT,
                  "Meatloaf: \"%s\" is not a list of device numbers from %d to %d, such as 4,8-11,30",
                  val, DEVICE_MIN, DEVICE_MAX);
        return -1;
    }
    devices_mask = mask;
    if (util_string_set(&devices, val) == 0) {
        changed("MeatloafDevices");
    }
    return 0;
}

/* The resources that are a file or a folder. */
static const struct {
    const char *name;
    char **value;
} paths[] = {
    { "MeatloafLibrary", &library_name },
    { "MeatloafFlashDir", &flash_dir },
    { "MeatloafSDDir", &sd_dir },
    { "MeatloafConsoleLog", &console_log },
    { "MeatloafLineLog", &line_log }
};

static int set_path(const char *val, void *param)
{
    unsigned int i = vice_ptr_to_uint(param);

    if (util_string_set(paths[i].value, val != NULL ? val : "") == 0) {
        changed(paths[i].name);
    }
    return 0;
}

/* "Meatloaf" must be registered after all the others. VICE writes a settings
   file in the order of registration and sets the resources in the order of the
   file, so the library would start before the settings that came after it. */
static const resource_int_t resources_int[] = {
    { "MeatloafTCPPort", -1, RES_EVENT_NO, NULL,
      &tcp_port, set_tcp_port, NULL },
    { "MeatloafRemoteAccess", 0, RES_EVENT_NO, NULL,
      &remote_access, set_remote_access, NULL },
    { "Meatloaf", 0, RES_EVENT_NO, NULL,
      &meatloaf_resource, set_meatloaf, NULL },
    RESOURCE_INT_LIST_END
};

static const resource_string_t resources_string[] = {
    { "MeatloafLibrary", "", RES_EVENT_NO, NULL,
      &library_name, set_path, (void *)0 },
    { "MeatloafFlashDir", "", RES_EVENT_NO, NULL,
      &flash_dir, set_path, (void *)1 },
    { "MeatloafSDDir", "", RES_EVENT_NO, NULL,
      &sd_dir, set_path, (void *)2 },
    { "MeatloafConsoleLog", "", RES_EVENT_NO, NULL,
      &console_log, set_path, (void *)3 },
    { "MeatloafLineLog", "", RES_EVENT_NO, NULL,
      &line_log, set_path, (void *)4 },
    { "MeatloafDevices", "4,8,9,16,30", RES_EVENT_NO, NULL,
      &devices, set_devices, NULL },
    RESOURCE_STRING_LIST_END
};

int meatloaf_resources_init(void)
{
    /* The integers last: see resources_int. */
    if (resources_register_string(resources_string) < 0) {
        return -1;
    }
    return resources_register_int(resources_int);
}

static const cmdline_option_t cmdline_options[] =
{
    { "-meatloaf", SET_RESOURCE, CMDLINE_ATTRIB_NONE,
      NULL, NULL, "Meatloaf", (resource_value_t)1,
      NULL, "Switch Meatloaf on" },
    { "+meatloaf", SET_RESOURCE, CMDLINE_ATTRIB_NONE,
      NULL, NULL, "Meatloaf", (resource_value_t)0,
      NULL, "Switch Meatloaf off" },
    { "-meatloaflib", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "MeatloafLibrary", NULL,
      "<Name>", "Specify the Meatloaf library" },
    { "-meatloafflash", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "MeatloafFlashDir", NULL,
      "<Path>", "Specify the folder for Meatloaf's internal flash" },
    { "-meatloafsd", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "MeatloafSDDir", NULL,
      "<Path>", "Specify the folder for Meatloaf's SD card" },
    { "-meatloaftcp", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "MeatloafTCPPort", NULL,
      "<Port>", "Set the TCP port of Meatloaf's console (-1: off, 0: any free port)" },
    { "-meatloafremote", SET_RESOURCE, CMDLINE_ATTRIB_NONE,
      NULL, NULL, "MeatloafRemoteAccess", (resource_value_t)1,
      NULL, "Let other computers reach Meatloaf's console" },
    { "+meatloafremote", SET_RESOURCE, CMDLINE_ATTRIB_NONE,
      NULL, NULL, "MeatloafRemoteAccess", (resource_value_t)0,
      NULL, "Let only this computer reach Meatloaf's console" },
    { "-meatloafconsolelog", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "MeatloafConsoleLog", NULL,
      "<Name>", "Write Meatloaf's boot messages and debug log to this file" },
    { "-meatloaflinelog", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "MeatloafLineLog", NULL,
      "<Name>", "Write every change of the serial bus lines to this file" },
    { "-meatloafdevices", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "MeatloafDevices", NULL,
      "<Numbers>", "Set the device numbers Meatloaf uses, such as 4,8-11,30" },
    CMDLINE_LIST_END
};

int meatloaf_cmdline_options_init(void)
{
    return cmdline_register_options(cmdline_options);
}

/* ------------------------------------------------------------------------- */

void meatloaf_init(struct cia_context_s *cia)
{
    meatloaf_log = log_open("Meatloaf");
    srq_cia = cia;
    run_alarm = alarm_new(maincpu_alarm_context, "Meatloaf",
                          run_alarm_callback, NULL);
    srq_alarm = alarm_new(maincpu_alarm_context, "MeatloafSRQ",
                          srq_falls, NULL);
    reset_alarm = alarm_new(maincpu_alarm_context, "MeatloafReset",
                            end_reset_pulse, NULL);
    change_alarm = alarm_new(maincpu_alarm_context, "MeatloafChange",
                             change_alarm_callback, NULL);
    machine_ready = 1;

    /* A missing library must not keep VICE from starting. */
    if (meatloaf_resource && switch_on() < 0) {
        meatloaf_resource = 0;
    }
}

void meatloaf_shutdown(void)
{
    unsigned int i;

    if (library != NULL && library_runs) {
        /* VICE ends here and does not go back to the library. */
        log_warning(meatloaf_log, "VICE ends while Meatloaf runs: not stopped");
        drive_before_catch_up = NULL;
        if (line_file != NULL) {
            fclose(line_file);
            line_file = NULL;
        }
    } else if (library != NULL) {
        /* No drive can be run from inside a drive. */
        change_waits = drive_cpu_running();
        switch_off();
    }
    machine_ready = 0;

    for (i = 0; i < util_arraysize(paths); i++) {
        lib_free(*paths[i].value);
        *paths[i].value = NULL;
    }
    lib_free(devices);
    devices = NULL;
}

int meatloaf_enabled(void)
{
    return library != NULL;
}
