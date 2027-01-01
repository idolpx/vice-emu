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

#include <stddef.h>
#include <stdint.h>

#include "archdep.h"
#include "cmdline.h"
#include "dynlib.h"
#include "lib.h"
#include "log.h"
#include "machine.h"
#include "maincpu.h"
#include "meatloaf-bridge.h"
#include "ml_vice_api.h"
#include "resources.h"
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
typedef void (*ml_restart_t)(uint64_t);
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

/* ------------------------------------------------------------------------- */

/* What the library calls. It is not on the bus yet: it sees every line high,
   and its pulls go nowhere. */

static uint8_t host_read_lines(void *ctx, uint64_t clk)
{
    return 0;
}

static void host_set_pulls(void *ctx, uint64_t clk, uint8_t pulls)
{
}

static void host_log(void *ctx, const char *text)
{
    log_message(meatloaf_log, "%s", text);
}

static const ml_host_t host = { NULL, host_read_lines, host_set_pulls, host_log };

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

    config.start_clk = maincpu_clk;
    config.clock_hz = (double)machine_get_cycles_per_second();
    config.flash_dir = flash_path;
    config.sd_dir = sd_path;
    config.console_log = console_path;
    config.tcp_port = tcp_port;
    config.devices_on = devices_mask;
    config.devices_taken = 0;

    result = api.ml_start(&host, &config, error, sizeof error);
    if (result != 0) {
        log_error(LOG_DEFAULT, "Meatloaf: cannot start: %s", error);
    }

done:
    lib_free(flash_path);
    lib_free(sd_path);
    lib_free(console_path);
    return result == 0 ? 0 : -1;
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
        log_error(LOG_DEFAULT, "Meatloaf: cannot load %s (%s)",
                  path, vice_dynlib_error());
        lib_free(path);
        return -1;
    }
    if (look_up_functions(handle) < 0 || start_library() < 0) {
        vice_dynlib_close(handle);
        lib_free(path);
        return -1;
    }
    library = handle;
    log_message(meatloaf_log, "on, from %s", path);
    lib_free(path);
    return 0;
}

static void switch_off(void)
{
    api.ml_stop();
    vice_dynlib_close(library);
    library = NULL;
    log_message(meatloaf_log, "off");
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

    if (machine_ready && val != (library != NULL)) {
        if (!val) {
            switch_off();
        } else if (switch_on() < 0) {
            return -1;
        }
    }
    meatloaf_resource = val;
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
    { "-meatloafconsolelog", SET_RESOURCE, CMDLINE_ATTRIB_NEED_ARGS,
      NULL, NULL, "MeatloafConsoleLog", NULL,
      "<Name>", "Write what Meatloaf's console prints to this file" },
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

void meatloaf_init(void)
{
    meatloaf_log = log_open("Meatloaf");
    machine_ready = 1;

    /* A missing library must not keep VICE from starting. */
    if (meatloaf_resource && switch_on() < 0) {
        meatloaf_resource = 0;
    }
}

void meatloaf_shutdown(void)
{
    unsigned int i;

    if (library != NULL) {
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
