/*
 * entry — what a press on ANALOG in Select Aircraft does.
 *
 * The press itself (aircraft_switch.c) only writes two files in the analog
 * dir: analog-enter ("the user chose ANALOG", ignored when older than 5 s)
 * and menu.cmd. A late thread here consumes them and decides, per the
 * plan's entry table:
 *
 *   armed                  nothing (refused, logged)
 *   already analog         the channel list, through the menu's launch
 *                          request, exactly as a tap starts an app
 *   a channel remembered   tune it at once: one set-mode line, no UI
 *   nothing remembered     search (all, or common per scan_bands) + the
 *                          list, which waits out the search with feedback
 *
 * The analog radio is a separate process: everything here is its command
 * files, the same protocol channels.c shows (see that file for the formats).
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
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tg.h"
#include "entry.h"

#define ENTER_FRESH_MS 5000
#define POLL_MS 250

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

/* armed first. "Already analog" is the conf's mode: the radio's status has
 * no mode key (it writes link, armed, signal_db, frames and friends), so
 * the conf is the UI's own record of what it switched. A remembered
 * channel on a digital conf is tuned at once. */
static entry_act_t decide(const char *conf, const char *status, long enter_age_ms)
{
    if (enter_age_ms < 0 || enter_age_ms > ENTER_FRESH_MS) return E_NOTHING;
    if (kv_int(status, "armed", 0)) return E_NOTHING;
    econf_t c;
    conf_load(&c, conf);
    if (c.mode) return E_LIST;
    if (c.locked) return E_TUNE;
    return E_SEARCH;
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

/* Set one key in a key=value file, passing every other line through, atomically. */
static int conf_set_mode(const char *path, const char *cur, const char *value)
{
    char out[8192];
    size_t o = 0;
    int done = 0;
    for (const char *p = cur; p && *p; ) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (o + 128 >= sizeof out) return -1;
        if (!done && len > 5 && !memcmp(p, "mode=", 5)) {
            done = 1;
            o += (size_t)snprintf(out + o, sizeof out - o, "mode=%s\n", value);
        } else {
            o += (size_t)snprintf(out + o, sizeof out - o, "%.*s\n", (int)len, p);
        }
        p = eol ? eol + 1 : NULL;
    }
    if (!done) {
        if (o + 128 >= sizeof out) return -1;
        o += (size_t)snprintf(out + o, sizeof out - o, "mode=%s\n", value);
    }
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    ssize_t w = write(fd, out, o);
    int ok = w == (ssize_t)o && close(fd) == 0 && rename(tmp, path) == 0;
    if (!ok) unlink(tmp);
    return ok ? 0 : -1;
}

static int cmd_append(const char *path, const char *line)
{
    FILE *f = fopen(path, "a");
    if (!f) return -1;
    int ok = fprintf(f, "%s\n", line) > 0 && fclose(f) == 0;
    return ok ? 0 : -1;
}

/* The menu's launch request (core.menu): "<mod> [args…]", picked up by the
 * UI's launch thread within ~100 ms. Written by rename so it is never read
 * half-written. */
static int launch_app(const char *req_path, const char *args)
{
    char tmp[300], line[128];
    snprintf(tmp, sizeof tmp, "%s.tmp", req_path);
    snprintf(line, sizeof line, "analog%s%s", args ? " " : "", args ? args : "");
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    ssize_t w = write(fd, line, strlen(line));
    int ok = w == (ssize_t)strlen(line) && close(fd) == 0 && rename(tmp, req_path) == 0;
    if (!ok) unlink(tmp);
    return ok ? 0 : -1;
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

/* One consumed press. Returns 0 on a clean decision, -1 when nothing should
 * happen (the files are consumed either way: a press is a press). */
static int entry_step(void)
{
    static char menu[64], conf[8192], status[2048];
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
    n = read_file(g_status, status, sizeof status);
    if (n < 0) status[0] = 0;

    econf_t c;
    conf_load(&c, conf);
    char line[64];
    switch (decide(conf, status, age)) {
    case E_NOTHING:
        if (age >= 0 && age <= ENTER_FRESH_MS && kv_int(status, "armed", 0))
            TG_LOG(H, TG_INFO, "entry refused: armed");
        else
            TG_LOG(H, TG_INFO, "entry ignored: analog-enter %s",
                   age >= 0 ? "stale" : "missing");
        return -1;
    case E_TUNE:
        tune_cmd(line, sizeof line, &c);
        if (cmd_append(g_cmd, line) == 0 && conf_set_mode(g_conf, conf, "1") == 0) {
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
    static char conf[8192];
    long n = read_file(g_conf, conf, sizeof conf);
    if (n < 0) conf[0] = 0;
    if (cmd_append(g_cmd, "set-mode digital") == 0 && conf_set_mode(g_conf, conf, "0") == 0)
        TG_LOG(H, TG_INFO, "an aircraft was chosen: the radio goes digital");
    else
        TG_LOG(H, TG_WARN, "the leave command could not be written");
}

static void *worker(void *arg)
{
    (void)arg;
    for (;;) {
        leave_step();
        entry_step();
        usleep(POLL_MS * 1000);
    }
    return NULL;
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
    snprintf(g_launch, sizeof g_launch, "%s/%s", TG_PATH_RUN, TG_FILE_LAUNCH_REQ);
    mkdir(g_dir, 0755);   /* best effort; a missing dir only means no entry */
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
entry_act_t test_decide(const char *conf, const char *status, long age) { return decide(conf, status, age); }
void test_tune_cmd(char *out, size_t n, const char *conf) { econf_t c; conf_load(&c, conf); tune_cmd(out, n, &c); }
#endif
