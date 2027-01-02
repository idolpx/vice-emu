/* A library that stands in for Meatloaf in the tests. It plays a script, so
   that errors of the bus in VICE and errors of Meatloaf cannot hide each other.

   ML_FAKE_SCRIPT names the script (none = no script). One action on a line, in
   the order of their cycles, which count from ml_start():

       <cycle> pull <lines>    pull these lines and no others: "ATN CLK", or "-"
       <cycle> read            log the lines that are low
       <cycle> say <text>      log the text

   Empty lines and lines that start with # are skipped. What it logs:

       fake: start             and "stop", "restart"
       fake: <name> = <value>  every setting, at the start; clock_hz also when
                               ml_restart() changes it
       fake: 1000 read ATN CLK
       fake: 1000 say hello
       fake: 1000 told ATN CLK the lines VICE gave to ml_lines_changed()

       fake: ml_stop while it runs     VICE called ml_stop() from inside
                               ml_run_until(), which it must not

   Built with -DFAKE_VERSION=n it claims another version of the interface, with
   -DFAKE_WITHOUT_RESTART it lacks ml_restart(). */

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ml_vice_api.h"

#ifndef FAKE_VERSION
#define FAKE_VERSION ML_VICE_API_VERSION
#endif

#define MAX_ACTIONS 10000

typedef struct action_s {
    uint64_t cycle;
    enum { PULL, READ, SAY } what;
    uint8_t lines;
    char text[80];
} action_t;

static const char *const line_names[] = { "ATN", "CLK", "DATA", "SRQ", "RESET" };
#define LINES (sizeof line_names / sizeof line_names[0])

static ml_host_t host;
static uint64_t start_clk;
static double clock_hz;
static action_t actions[MAX_ACTIONS];
static int action_count, next_action;
static int running;

static void say(const char *format, ...)
{
    char text[1100];
    va_list args;

    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    host.log(host.ctx, text);
}

/* VICE may not call anything else from inside what ml_run_until() calls. */
static void check_not_running(const char *function)
{
    if (running) {
        say("fake: %s while it runs", function);
    }
}

/* "ATN CLK" to bits. Returns 0 if a name is wrong. */
static int parse_lines(char *text, uint8_t *lines)
{
    char *name;
    size_t i;

    *lines = 0;
    if ((name = strtok(text, " ")) == NULL) {
        return 0;
    }
    if (!strcmp(name, "-")) {
        return strtok(NULL, " ") == NULL;
    }
    for (; name != NULL; name = strtok(NULL, " ")) {
        for (i = 0; i < LINES && strcmp(name, line_names[i]); i++) {
        }
        if (i == LINES) {
            return 0;
        }
        *lines |= (uint8_t)(1 << i);
    }
    return 1;
}

static void log_lines(uint64_t cycle, const char *what, uint8_t lines)
{
    char text[40] = "";
    size_t i;

    for (i = 0; i < LINES; i++) {
        if (lines & (1 << i)) {
            strcat(text, " ");
            strcat(text, line_names[i]);
        }
    }
    say("fake: %" PRIu64 " %s%s", cycle, what, lines ? text : " -");
}

static int parse_action(char *line, action_t *action)
{
    char word[8];
    int length = 0;

    if (sscanf(line, "%" SCNu64 " %7s %n", &action->cycle, word, &length) != 2) {
        return 0;
    }
    line += length;
    if (!strcmp(word, "pull")) {
        action->what = PULL;
        return parse_lines(line, &action->lines);
    }
    if (!strcmp(word, "read")) {
        action->what = READ;
        return *line == '\0';
    }
    action->what = SAY;
    if (strcmp(word, "say") || strlen(line) >= sizeof action->text) {
        return 0;
    }
    strcpy(action->text, line);
    return 1;
}

static int load_script(const char *path, char *error, size_t error_size)
{
    FILE *f = fopen(path, "r");
    char line[256], copy[256];
    int ok = 1;

    if (f == NULL) {
        snprintf(error, error_size, "no script %s", path);
        return -1;
    }
    while (ok && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }
        strcpy(copy, line);
        ok = action_count < MAX_ACTIONS
             && parse_action(line, &actions[action_count])
             && (action_count == 0
                 || actions[action_count].cycle >= actions[action_count - 1].cycle);
        if (ok) {
            action_count++;
        } else {
            snprintf(error, error_size, "bad line in the script: %s", copy);
        }
    }
    fclose(f);
    return ok ? 0 : -1;
}

int ml_vice_api_version(void)
{
    return FAKE_VERSION;
}

int ml_start(const ml_host_t *new_host, const ml_config_t *config, char *error, size_t error_size)
{
    const char *script = getenv("ML_FAKE_SCRIPT");

    action_count = next_action = 0;
    if (script != NULL && load_script(script, error, error_size) < 0) {
        return -1;
    }
    host = *new_host;
    start_clk = config->start_clk;
    say("fake: start");
    clock_hz = config->clock_hz;
    say("fake: clock_hz = %.0f", clock_hz);
    say("fake: flash_dir = %s", config->flash_dir);
    say("fake: sd_dir = %s", config->sd_dir);
    say("fake: console_log = %s", config->console_log ? config->console_log : "(none)");
    say("fake: tcp_port = %d", config->tcp_port);
    say("fake: remote_access = %d", config->remote_access);
    say("fake: devices_on = 0x%" PRIX64, config->devices_on);
    say("fake: devices_taken = 0x%" PRIX64, config->devices_taken);
    return 0;
}

uint64_t ml_run_until(uint64_t clk)
{
    check_not_running("ml_run_until");
    running++;
    while (next_action < action_count
           && start_clk + actions[next_action].cycle <= clk) {
        /* Counted first: the host may call back in. */
        const action_t *action = &actions[next_action++];
        uint64_t at = start_clk + action->cycle;

        switch (action->what) {
            case PULL:
                host.set_pulls(host.ctx, at, action->lines);
                break;
            case READ:
                log_lines(action->cycle, "read", host.read_lines(host.ctx, at));
                break;
            case SAY:
                say("fake: %" PRIu64 " say %s", action->cycle, action->text);
                break;
        }
    }
    running--;
    return next_action < action_count
           ? start_clk + actions[next_action].cycle : UINT64_MAX;
}

void ml_lines_changed(uint64_t clk, uint8_t lines)
{
    check_not_running("ml_lines_changed");
    log_lines(clk - start_clk, "told", lines);
}

void ml_set_devices_taken(uint64_t taken)
{
    say("fake: devices_taken = 0x%" PRIX64, taken);
}

#ifndef FAKE_WITHOUT_RESTART
/* The script goes on where it was: its cycles count from ml_start(). */
void ml_restart(uint64_t clk, double new_hz)
{
    check_not_running("ml_restart");
    say("fake: restart");
    if (new_hz != clock_hz) {
        clock_hz = new_hz;
        say("fake: clock_hz = %.0f", clock_hz);
    }
    host.set_pulls(host.ctx, clk, 0);
}
#endif

void ml_stop(void)
{
    check_not_running("ml_stop");
    say("fake: stop");
}
