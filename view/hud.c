// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hud.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include "tg_contract.h"

void hud_params(const hud_in_t *in, const analog_settings_t *set, int *shown_db, g3h_params_t *out) {
    static const char BANDS[] = "ABEFRLXHUOD";      /* the renderer's order */
    memset(out, 0, sizeof *out);
    out->hud_side = set->hud_side;
    out->hud_layout = set->hud_layout;
    out->hud_font = set->hud_font;
    out->hud_size = set->hud_size;
    out->hud_color = set->hud_color;
    out->is_4_3 = 1;                                /* the picture is 1440 wide, x 240..1680 (picture.h) */
    /* two or four combined: the renderer shows a pair, MRC; the best one: the one in use, AUTO.
     * Its chains are 0 A2, 1 A3, 2 R0, 3 R1; ours are the mask's bits, R0 R1 A2 A3. */
    out->ant_sel = in->combine ? 5u : 0u;
    out->auto_ant_idx = (unsigned)(in->ant + 2) & 3u;
    const char *b = in->channel && in->channel[0] ? strchr(BANDS, in->channel[0]) : NULL;
    const int ch = in->channel && in->channel[0] ? in->channel[1] - '1' : -1;
    out->band_idx = b ? (uint32_t)(b - BANDS) : 11u;   /* 11: not one of them, the renderer shows R */
    out->ch_idx = ch >= 0 && ch < 8 ? (uint32_t)ch : 0u;
    out->cvbs_ok = in->link;        /* without it the renderer shows NO SIG and no bars, however many fields are in sync */
    /* the bars from sync, as the quick bar counts them */
    out->bars = in->sync >= 90 ? 4 : in->sync >= 70 ? 3 : in->sync >= 45 ? 2 : 1;
    if (in->signal_db > *shown_db + 1 || in->signal_db < *shown_db - 1) *shown_db = in->signal_db;
    out->sig_db = *shown_db;
    out->bat_pct = -1;                              /* no source for the goggles' battery yet: "--%" */
}

int hud_publish(hud_out_t *o, const g3h_cache_t *c) {
    if (!c->main_valid) {
        if (!o->map) return 0;
        if (unlink(o->path) < 0 && errno != ENOENT) return -1;   /* the next call tries again */
        munmap(o->map, o->len);
        o->map = NULL;
        return 1;
    }
    tg_popup_hdr *m = o->map;
    if (m && m->x == c->main_x && m->y == c->main_y && m->w == c->main_w && m->h == c->main_h)
        return tg_popup_write_card(m, c->main_px, c->main_w, 1);
    /* a new place or size: a new file, complete before it is renamed into place */
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.new", o->path);
    const size_t len = sizeof(tg_popup_hdr) + (size_t)c->main_w * (size_t)c->main_h * 4;
    const int fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    /* blocks reserved, not a sparse file: a full run directory fails here, not as SIGBUS on a write to the map */
    m = posix_fallocate(fd, 0, (off_t)len) == 0 ? mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    close(fd);
    if (m == MAP_FAILED) { unlink(tmp); return -1; }
    *m = (tg_popup_hdr){ .magic = TG_POPUP_MAGIC, .x = c->main_x, .y = c->main_y, .w = c->main_w, .h = c->main_h };
    tg_popup_write_card(m, c->main_px, c->main_w, 1);
    if (rename(tmp, o->path) < 0) { munmap(m, len); unlink(tmp); return -1; }
    if (o->map) munmap(o->map, o->len);
    o->map = m;
    o->len = len;
    return 1;
}

static struct {
    pthread_t th;
    int on, quit, lock;
    hud_sample_fn sample;
    const char *config;
} R = { .lock = -1 };
static g3h_cache_t g_cache;                         /* 0.9 MB */

static void *run(void *arg) {
    (void)arg;
    const struct sched_param sp = { 0 };            /* not the viewer's real-time priority: last in line */
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
    setpriority(PRIO_PROCESS, 0, 10);
    hud_out_t out = { .map = NULL };
    snprintf(out.path, sizeof out.path, "%s/%s", TG_PATH_RUN, TG_FILE_OVERLAY);
    /* The lock is what core.display shows the card for; it goes with this process, also when it crashes. Taken here,
     * not on the viewer's way, and tried again: core.display's look holds it shared for a moment every 20 ms, and a
     * viewer that is restarting may still hold it. */
    for (int warned = 0; flock(R.lock, LOCK_EX | LOCK_NB) < 0; warned = 1) {
        if (!warned) fprintf(stderr, "hud: the overlay is taken, trying again\n");
        if (__atomic_load_n(&R.quit, __ATOMIC_RELAXED)) return NULL;
        nanosleep(&(struct timespec){ 0, 200 * 1000 * 1000 }, NULL);
    }
    unlink(out.path);                               /* a previous writer's, e.g. after a crash; core.display drops it */
    analog_settings_t set;
    int shown_db = 0;
    for (unsigned tick = 0; !__atomic_load_n(&R.quit, __ATOMIC_RELAXED); tick++) {
        if (tick % 5 == 0) settings_read(R.config, &set);   /* live, as Settings changes them */
        hud_in_t in;
        g3h_params_t p;
        R.sample(&in);
        hud_params(&in, &set, &shown_db, &p);
        g3h_update_cache(&g_cache, &p);
        hud_publish(&out, &g_cache);
        nanosleep(&(struct timespec){ 0, 200 * 1000 * 1000 }, NULL);
    }
    g_cache.main_valid = 0;
    hud_publish(&out, &g_cache);                    /* the card goes with the picture */
    return NULL;
}

void hud_start(hud_sample_fn sample, const char *config) {
    char lock[300];
    snprintf(lock, sizeof lock, "%s/%s", TG_PATH_RUN, TG_FILE_OVERLAY_LOCK);
    R.lock = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0644);   /* locked by the thread */
    if (R.lock < 0) {
        fprintf(stderr, "hud: no overlay (no run directory)\n");
        return;
    }
    R.sample = sample;
    R.config = config;
    R.quit = 0;
    R.on = pthread_create(&R.th, NULL, run, NULL) == 0;
    if (!R.on) {                                    /* no writer: no lock kept either */
        close(R.lock);
        R.lock = -1;
    }
}

void hud_stop(void) {
    if (R.on) {
        __atomic_store_n(&R.quit, 1, __ATOMIC_RELAXED);
        pthread_join(R.th, NULL);
        R.on = 0;
    }
    if (R.lock >= 0) close(R.lock);
    R.lock = -1;
}
