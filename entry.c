/*
 * entry — what a press on ANALOG in Select Aircraft does.
 *
 * The press itself (aircraft_switch.c) only writes two files in the analog
 * dir: analog-enter ("the user chose ANALOG", ignored when older than 5 s)
 * and menu.cmd. A late thread here consumes them and decides, per the
 * plan's entry table:
 *
 *   an armed O4 aircraft   nothing (refused, logged)
 *   already analog         the channel list, through the menu's launch
 *                          request, exactly as a tap starts an app
 *   a channel remembered   tune it at once: one set-mode line, no UI
 *   nothing remembered     search (all, or common per scan_bands) + the
 *                          list, which waits out the search with feedback
 *
 * The analog radio is a separate process (view/service.c): everything here is
 * its command files, the same protocol channels.c shows (see that file for the
 * formats). It runs only while analog is wanted, so the same thread starts it:
 * when there is a command and no service, when the last session was analog,
 * and when a service was killed and left the radio to be put back.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "files_lock.h"
#include "tg.h"
#include "tg_request.h"
#include "entry.h"
#include "record.h"
#include "see_through.h"
#include "stock_ui.h"

#define ENTER_FRESH_MS 5000
#define POLL_MS 250
#define START_AFTER_S 5

/* Standard 5.8 GHz band letters (channels.c has the full table). */
static const char *const BANDS[11] = { "A","B","E","F","R","L","D","U","O","H","X" };

/* ---- the decision, over the files' contents (host-tested) --------------- */

typedef enum { E_NOTHING = 0, E_TUNE, E_LIST, E_SEARCH } entry_act_t;

typedef struct { int mode, locked, band, channel, freq, scan_bands; } econf_t;

static const char *kv_find(const char *text, const char *key)
{
    size_t n = strlen(key);
    for (const char *p = text; p && *p; ) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > n && !memcmp(p, key, n) && p[n] == '=') return p + n + 1;
        p = eol ? eol + 1 : NULL;
    }
    return NULL;
}

static int kv_int(const char *text, const char *key, int dflt)
{
    const char *v = kv_find(text, key);
    return v ? atoi(v) : dflt;
}

static void conf_load(econf_t *c, const char *text)
{
    memset(c, 0, sizeof *c);
    c->band = -1;
    const char *b = kv_find(text, "band");
    if (b) for (int i = 0; i < 11; i++) if (BANDS[i][0] == *b) { c->band = i; break; }
    c->mode = kv_int(text, "mode", 0);
    c->locked = kv_int(text, "locked", 0);
    c->channel = kv_int(text, "channel", 0);
    c->freq = kv_int(text, "freq_mhz", 0);
    c->scan_bands = kv_int(text, "scan_bands", 0);
    if (c->channel < 0 || c->channel > 7) c->channel = 0;
    if (c->band < 0) c->band = 4;   /* R */
}

/* The tune command for the remembered channel (ch on the wire is 1-based). */
static void tune_cmd(char *out, size_t n, const econf_t *c)
{
    snprintf(out, n, "set-mode analog band %s ch %d freq %d",
             BANDS[c->band], c->channel + 1, c->freq);
}

/* An armed O4 aircraft first. "Already analog" is the conf's mode: the radio's status has
 * no mode key, so
 * the conf is the UI's own record of what it switched. A remembered
 * channel on a digital conf is tuned at once. */
static entry_act_t decide(const char *conf, int flying, long enter_age_ms)
{
    if (enter_age_ms < 0 || enter_age_ms > ENTER_FRESH_MS) return E_NOTHING;
    if (flying) return E_NOTHING;
    econf_t c;
    conf_load(&c, conf);
    if (c.mode) return E_LIST;
    if (c.locked) return E_TUNE;
    return E_SEARCH;
}

/* What the service is needed for, when none runs. `last`: the last command
 * waiting (or ""), `ours`: a service took the radio in this boot and is gone. */
typedef enum { S_NOTHING = 0, S_START, S_DROP, S_RESUME } service_act_t;

static service_act_t decide_service(const char *last, int ours, int flying, const char *conf)
{
    if (ours && flying) return last[0] ? S_DROP : S_NOTHING;        /* a load failed and an aircraft has the radio: later */
    econf_t c;
    conf_load(&c, conf);
    if (!strncmp(last, "set-mode digital", 16) && !ours) return S_DROP;   /* it is digital */
    if (last[0]) return S_START;
    if (!ours) return S_NOTHING;
    return c.mode && c.locked ? S_RESUME : S_START;   /* without a command it puts the radio back */
}

/* The service will want the screen: for a picture, or a search that ends in one. Not to put the radio back */
static int wants_screen(service_act_t act, const char *last)
{
    return act == S_RESUME || (act == S_START && last[0] && strncmp(last, "set-mode digital", 16));
}

static void last_line(const char *text, char *out, size_t n)
{
    out[0] = 0;
    for (const char *p = text; p && *p; ) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len) snprintf(out, n, "%.*s", (int)len, p);
        p = eol ? eol + 1 : NULL;
    }
}

/* ---- the file side ------------------------------------------------------- */

static long read_file(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n - 1);
    close(fd);
    if (r < 0) return -1;
    buf[r] = 0;
    return r;
}

/* mode=<value> in a key=value file, every other line passed through. All or nothing. */
static int conf_set_mode(const char *path, const char *value)
{
    const int lock = files_lock(path);
    if (lock < 0) return -1;
    int rc = files_mode_locked(path, value[0] == '1', 1);
    close(lock);
    return rc;
}

/* The menu's launch request (core.menu, tg_request.h): "<mod> [args…]", picked up by the
 * UI's launch thread within ~100 ms. One file per request, published by rename. */
static int launch_app(const char *prefix, const char *args)
{
    char line[128], path[TG_REQUEST_PATH];
    int len = snprintf(line, sizeof line, "analog%s%s\n", args ? " " : "", args ? args : "");
    return len > 0 && (size_t)len < sizeof line && tg_request_put(prefix, "analog", line, (size_t)len, path, sizeof path) == 0 ? 0 : -1;
}

static int64_t wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const tg_host *H;
static char g_dir[96], g_cmd[192], g_conf[192], g_status[192];
static char g_enter[192], g_menu[192], g_launch[192], g_leave[192];
static char g_flying[192];
static char g_lock[192], g_radio[192], g_view[300], g_hook[300], g_out[300];

/* One consumed press. Returns 0 on a clean decision, -1 when nothing should
 * happen (the files are consumed either way: a press is a press). */
static int entry_step(void)
{
    static char menu[64], conf[8192];
    long n;
    int fd = open(g_menu, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;                       /* no press pending */
    n = read(fd, menu, sizeof menu - 1);
    close(fd);
    menu[n > 0 ? n : 0] = 0;

    /* the age first: the flag is consumed together with the command below */
    struct stat st;
    long age = stat(g_enter, &st) == 0 ? (long)(wall_ms() - (int64_t)st.st_mtime * 1000) : -1;
    unlink(g_menu);
    unlink(g_enter);

    n = read_file(g_conf, conf, sizeof conf);
    if (n < 0) conf[0] = 0;
    const int flying = stock_ui_flying();
    econf_t c;
    conf_load(&c, conf);
    char line[64];
    switch (decide(conf, flying, age)) {
    case E_NOTHING:
        if (age >= 0 && age <= ENTER_FRESH_MS && flying)
            TG_LOG(H, TG_INFO, "entry refused: armed");
        else
            TG_LOG(H, TG_INFO, "entry ignored: analog-enter %s",
                   age >= 0 ? "stale" : "missing");
        return -1;
    case E_TUNE:
        tune_cmd(line, sizeof line, &c);
        if (cmd_append(g_cmd, line) == 0 && conf_set_mode(g_conf, "1") == 0) {
            TG_LOG(H, TG_INFO, "entry: tuned %s%d %d MHz at once",
                   BANDS[c.band], c.channel + 1, c.freq);
            return 0;
        }
        TG_LOG(H, TG_WARN, "entry: the tune command could not be written");
        return -1;
    case E_LIST:
        if (launch_app(g_launch, NULL) == 0) {
            TG_LOG(H, TG_INFO, "entry: already analog, the channel list");
            return 0;
        }
        TG_LOG(H, TG_WARN, "entry: the launch request could not be written");
        return -1;
    case E_SEARCH:
        snprintf(line, sizeof line, "search %s", c.scan_bands ? "common" : "all");
        if (cmd_append(g_cmd, line) == 0 && launch_app(g_launch, "--entry-search") == 0) {
            TG_LOG(H, TG_INFO, "entry: nothing remembered, %s + the list", line);
            return 0;
        }
        TG_LOG(H, TG_WARN, "entry: the search command could not be written");
        return -1;
    }
    return -1;
}

/* An aircraft was chosen in Select Aircraft while analog ran: the radio goes
 * digital (the marker is written by the press hook). Unconditional on
 * purpose — a digital radio treats the command as a no-op, and the conf
 * refresh keeps the UI's own record straight. */
static void leave_step(void)
{
    if (access(g_leave, F_OK) != 0) return;
    unlink(g_leave);
    if (cmd_append(g_cmd, "set-mode digital") == 0 && conf_set_mode(g_conf, "0") == 0)
        TG_LOG(H, TG_INFO, "an aircraft was chosen: the radio goes digital");
    else
        TG_LOG(H, TG_WARN, "the leave command could not be written");
}

static int service_runs(void)
{
    int fd = open(g_lock, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    int held = flock(fd, LOCK_SH | LOCK_NB) != 0;
    close(fd);
    return held;
}

/* As the menu starts an app: not our child, its own session, and without our
 * preloads. Its messages go to a file that starts anew with it. */
static void service_start(void)
{
    extern char **environ;
    static char *env[256];
    int n = 0;
    for (int i = 0; environ[i] && n < 255; i++)
        if (strncmp(environ[i], "LD_PRELOAD=", 11) && strncmp(environ[i], "TG_", 3)) env[n++] = environ[i];
    env[n] = NULL;
    char *argv[] = { g_view, (char *)"serve", g_hook, NULL };
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        int nul = open("/dev/null", O_RDWR), out = open(g_out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (nul >= 0) dup2(nul, 0);
        if (out < 0) out = nul;
        if (out >= 0) { dup2(out, 1); dup2(out, 2); }
        for (int fd = 3; fd < 1024; fd++) close(fd);   /* the UI's devices */
        execve(g_view, argv, env);
        _exit(127);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

/* The camera view stays on: the command goes, and a radio still ours goes back to stock (that needs no screen) */
static void refuse_start(const char *last, int ours)
{
    static char text[65536];
    char now[96];
    const int lock = files_lock(g_cmd);
    if (lock < 0) return;
    last_line(read_file(g_cmd, text, sizeof text) > 0 ? text : "", now, sizeof now);
    if (!strcmp(now, last)) unlink(g_cmd);              /* else there is a newer one */
    if (files_missing(g_cmd)) files_mode_locked(g_conf, 0, 0);
    close(lock);
    if (ours && cmd_append(g_cmd, "set-mode digital") != 0) TG_LOG(H, TG_WARN, "the radio could not be sent back to digital");
    stock_ui_refuse_later("Close the camera view (double tap), then select Analog again");
}

/* Starts in a row without a picture or a search: something kills it at once, and the rest is left to a power cycle */
#define STARTS_MAX 20
static int works(const char *status)
{
    return !strncmp(status, "state=viewing\n", 14) || !strncmp(status, "state=searched\n", 15);
}

static void service_step(void)
{
    static char text[65536], conf[8192], status[512];
    static int quiet, starts;
    char last[96], boot[64], mark[64], line[64];
    if (quiet > 0) { quiet--; return; }
    int cmd = read_file(g_cmd, text, sizeof text) > 0;
    int ours = read_file(g_radio, mark, sizeof mark) > 0 &&
               read_file("/proc/sys/kernel/random/boot_id", boot, sizeof boot) > 0 && !strcmp(mark, boot);
    if (!cmd && !ours) return;
    if (service_runs()) {
        if (starts && read_file(g_status, status, sizeof status) > 0 && works(status)) starts = 0;
        return;
    }
    last_line(cmd ? text : "", last, sizeof last);
    if (read_file(g_conf, conf, sizeof conf) < 0) conf[0] = 0;
    service_act_t act = decide_service(last, ours, stock_ui_flying(), conf);
    if (act == S_DROP) {
        const int lock = files_lock(g_cmd);
        if (lock < 0) return;
        char now[96];
        last_line(read_file(g_cmd, text, sizeof text) > 0 ? text : "", now, sizeof now);
        if (!strcmp(now, last)) unlink(g_cmd);          /* else there is a newer one */
        close(lock);
        return;
    }
    if (act == S_NOTHING) return;
    /* DJI's camera view has the planes the picture needs (see_through.c) */
    const int clear = wants_screen(act, last) ? see_through_clear() : SEE_THROUGH_GO;
    if (clear == SEE_THROUGH_WAIT) return;
    if (clear == SEE_THROUGH_REFUSE) {
        refuse_start(last, ours);
        return;
    }
    if (act == S_RESUME) {
        econf_t c;
        conf_load(&c, conf);
        tune_cmd(line, sizeof line, &c);
        TG_LOG(H, TG_WARN, "the radio's service was killed: starting it again");
        if (cmd_append(g_cmd, line) != 0) return;
    }
    if (++starts > STARTS_MAX) {
        if (starts == STARTS_MAX + 1) TG_LOG(H, TG_ERROR, "the radio's service does not stay; no more starts");
        return;
    }
    TG_LOG(H, TG_INFO, "starting the radio's service");
    service_start();
    quiet = 8;             /* 2 s: until it holds its lock */
}

/* What to tell the pilot about the picture; "" when there is one, or when none is meant to be shown */
static void no_signal(const char *status, char *out, size_t n)
{
    const char *ch = kv_find(status, "channel");
    out[0] = 0;
    if (strncmp(status, "state=viewing\n", 14) || kv_int(status, "video", 1)) return;
    snprintf(out, n, "No video signal on %.*s (%d MHz). Check the video transmitter or select another channel in More > Analog Channel",
             ch ? (int)strcspn(ch, "\n") : 0, ch ? ch : "", kv_int(status, "freq_mhz", 0));
}

/* Analog was on last: the UI starts as analog instead of looking for O4 until the service runs. Rounds
 * left, in case it never does. */
static int g_coming;

static void stock_ui_step(void)
{
    char status[512], msg[STOCK_UI_MESSAGE] = "";
    int on = service_runs(), connecting = !on;
    if (on) g_coming = 0;
    if (on && read_file(g_status, status, sizeof status) > 0) {
        no_signal(status, msg, sizeof msg);
        connecting = !strncmp(status, "state=starting\n", 15);
    }
    if (g_coming > 0) g_coming--;
    stock_ui_set(on || g_coming > 0, connecting, msg);
    record_step(on);
}

static int was_analog(econf_t *c)
{
    static char conf[8192];
    if (read_file(g_conf, conf, sizeof conf) < 0) conf[0] = 0;
    conf_load(c, conf);
    return c->mode && c->locked && c->freq;
}

/* Commands from before this UI are stale unless a service still works on them;
 * the goggles come up analog again when that is how they were left. */
static void service_resume(void)
{
    char line[64];
    econf_t c;
    if (service_runs()) return;
    unlink(g_cmd);
    if (!was_analog(&c)) return;
    tune_cmd(line, sizeof line, &c);
    if (cmd_append(g_cmd, line) == 0) TG_LOG(H, TG_INFO, "analog was on last: %s", line);
}

/* For the channel list and the service, which are other processes */
static void flying_step(void)
{
    static int was;
    const int now = stock_ui_flying();
    if (now == was) return;
    if (now) {
        const int fd = open(g_flying, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) return;         /* again in the next round */
        close(fd);
    } else unlink(g_flying);
    TG_LOG(H, TG_INFO, "the O4 aircraft is %s", now ? "armed: analog is refused" : "disarmed");
    was = now;
}

static void *worker(void *arg)
{
    econf_t c;
    (void)arg;
    if (was_analog(&c)) g_coming = (START_AFTER_S + 5) * 1000 / POLL_MS;
    /* The stock service starts the radio itself at this time; taking it away
     * in the middle only costs another start, but there is no hurry either. */
    for (int i = 0; i < START_AFTER_S * 4; i++) {
        stock_ui_step();    /* the service outlives a restart of the UI */
        flying_step();
        usleep(POLL_MS * 1000);
    }
    service_resume();
    for (;;) {
        flying_step();
        leave_step();
        entry_step();
        service_step();
        stock_ui_step();
        usleep(POLL_MS * 1000);
    }
    return NULL;
}

static void service_output_path(const tg_host *host, const char *fallback, char *out, size_t n)
{
    char run[200];
    const int have_run = host->path(TG_PATH_KIND_RUN, NULL, run, sizeof run) > 0;
    snprintf(out, n, "%s/service.log", have_run ? run : fallback);
}

int analog_entry_start(const tg_host *host)
{
    H = host;
    snprintf(g_dir, sizeof g_dir, "%s", TG_PATH_ANALOG_DIR);
    snprintf(g_cmd, sizeof g_cmd, "%s/analog.cmd", g_dir);
    snprintf(g_conf, sizeof g_conf, "%s/analog.conf", g_dir);
    snprintf(g_status, sizeof g_status, "%s/analog.status", g_dir);
    snprintf(g_enter, sizeof g_enter, "%s/analog-enter", g_dir);
    snprintf(g_menu, sizeof g_menu, "%s/menu.cmd", g_dir);
    snprintf(g_leave, sizeof g_leave, "%s/analog-leave", g_dir);
    snprintf(g_launch, sizeof g_launch, "%s/%s", TG_PATH_RUN, TG_FILE_LAUNCH);
    snprintf(g_lock, sizeof g_lock, "%s/service.lock", g_dir);      /* view/service.h */
    snprintf(g_radio, sizeof g_radio, "%s/radio", g_dir);
    service_output_path(H, g_dir, g_out, sizeof g_out);
    char files[200];
    H->path(TG_PATH_KIND_FILES, NULL, files, sizeof files);
    snprintf(g_view, sizeof g_view, "%s/bin/analog_view", files);
    snprintf(g_hook, sizeof g_hook, "%s/assets/radio_hook.bin", files);
    snprintf(g_flying, sizeof g_flying, "%s/" FILES_FLYING, g_dir);
    unlink(g_flying);
    unlink(g_leave);      /* a marker from a UI that died unclaimed is stale */
    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&th, &a, worker, NULL);
    pthread_attr_destroy(&a);
    return r == 0 ? 0 : -1;
}

#ifdef TG_ANALOG_TEST
/* The host test drives decide() and the formatting helpers directly. */
void test_no_signal(const char *status, char *out, size_t n) { no_signal(status, out, n); }
entry_act_t test_decide(const char *conf, int flying, long age) { return decide(conf, flying, age); }
service_act_t test_service(const char *cmds, int ours, int flying, const char *conf) { char l[96]; last_line(cmds, l, sizeof l); return decide_service(l, ours, flying, conf); }
int test_wants_screen(const char *cmds, int ours, const char *conf) { char l[96]; last_line(cmds, l, sizeof l); return wants_screen(decide_service(l, ours, 0, conf), l); }
int test_works(const char *status) { return works(status); }
int test_set_mode(const char *path, const char *value) { return conf_set_mode(path, value); }
void test_tune_cmd(char *out, size_t n, const char *conf) { econf_t c; conf_load(&c, conf); tune_cmd(out, n, &c); }
#endif
