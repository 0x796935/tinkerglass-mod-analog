/*
 * channels: the analog channel list, a console page in a popup (tg_ui_pane).
 *
 * The radio belongs to the service (view/service.c): this app only reads its
 * files in the analog dir (the contract's analog_dir) and appends its commands.
 *
 *   scan-results.txt  the last scan: "band ch freq nf rms [rms3 pk2 pk3] est_dbm hit"
 *                     (band: one letter, ch: 1-based; est_dbm and hit are the
 *                     last two columns in both layouts the radio writes)
 *   analog.conf       key=value, kept across updates: mode, band, channel
 *                     (0-based), freq_mhz, locked, scan_bands; unknown keys pass through
 *   analog.status     link
 *   flying            there while an O4 aircraft is armed
 *   analog.cmd        appended: "set-mode analog band R ch 5 freq 5806",
 *                     "set-mode digital", "search all|common"
 *
 * The page opens on its first row, Search again. Below it only the channels
 * that had video in the last search, strongest first, and the remembered
 * channel; "All channels" at the end adds the rest on request.
 *
 * One OK on a channel tunes it, remembers it and closes: the picture is
 * only visible with the list closed. Opening in analog mode searches by
 * itself (setting search_on_open) when the last search is older than
 * TG_LIMIT_ANALOG_SEARCH_FRESH_MIN or found no video, never over a picture
 * on air; in O4 mode only the very first entry does, never with an O4
 * aircraft armed. A search the user starts while
 * a picture is on air needs a second OK within 5 s; an armed O4 aircraft
 * refuses. Leaving after a search without a lock re-sends the current
 * mode, so the radio is never left parked on a scan frequency.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tg_ui.h"
#include "files_lock.h"
#include "tgc.h"

#define SCAN_MAX 88
#define SEARCH_WAIT_MS 40000   /* with the radio's start, and once more if that fails */
#define CONFIRM_MS 5000

/* Standard 5.8 GHz band letters (the backend may use other ranges). */
static const char *const BANDS[11] = { "A","B","E","F","R","L","D","U","O","H","X" };

typedef struct { int band, ch, freq, dbm, hit, rms, unseen; } ent_t;   /* unseen: remembered, absent from the last search */
typedef struct { int n, hits; ent_t e[SCAN_MAX]; } scan_t;

typedef struct { int mode, locked, band, channel, freq, scan_bands; } conf_t;
/* The radio's status has no mode: link (a carrier). Analog-on is the
 * conf's mode, the UI's own record of what it switched. */
typedef struct { int link, armed; } status_t;

/* ---- key=value text ------------------------------------------------------ */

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

static void conf_load(conf_t *c, const char *text)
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

/* Set the given keys in a key=value file, passing every other line through,
 * and write it atomically. */
typedef struct { const char *k, *v; } kv_t;

/* All or nothing: what does not fit leaves the file as it is */
static int conf_write(const char *path, const kv_t *kv, int nkv)
{
    static char cur[16384], out[16384 + 256];
    size_t o = 0;
    int done[8] = { 0 };
    const int lock = files_lock(path);
    if (lock < 0) return -1;
    const long n = tgc_read(path, cur, sizeof cur);
    if (n < 0) cur[0] = 0;
    int ok = n < 0 ? files_missing(path) : n < (long)sizeof cur - 1;        /* full: there may be more */
    for (const char *p = cur; ok && p && *p; ) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        int set = -1;
        for (int i = 0; i < nkv; i++) if (!done[i] && len > strlen(kv[i].k) && !memcmp(p, kv[i].k, strlen(kv[i].k)) && p[strlen(kv[i].k)] == '=') { set = i; break; }
        const int k = set >= 0 ? snprintf(out + o, sizeof out - o, "%s=%s\n", kv[set].k, kv[set].v)
                               : snprintf(out + o, sizeof out - o, "%.*s\n", (int)len, p);
        if (set >= 0) done[set] = 1;
        if (k < 0 || (size_t)k >= sizeof out - o) ok = 0;
        else o += (size_t)k;
        p = eol ? eol + 1 : NULL;
    }
    for (int i = 0; ok && i < nkv; i++) if (!done[i]) {
        const int k = snprintf(out + o, sizeof out - o, "%s=%s\n", kv[i].k, kv[i].v);
        if (k < 0 || (size_t)k >= sizeof out - o) ok = 0;
        else o += (size_t)k;
    }
    ok = ok && tgc_write_atomic(path, out, o, 0644) == 0;
    close(lock);
    return ok ? 0 : -1;
}

/* ---- scan-results.txt ---------------------------------------------------- */

/* rms is printed with two decimals and compared x100. */
static int fixed2(const char *p)
{
    int v = 0;
    while (*p >= '0' && *p <= '9') { if (v < 1000000) v = v * 10 + (*p - '0'); p++; }
    if (*p != '.') return v * 100;
    p++;
    int f = 0, n = 0;
    while (n < 2 && *p >= '0' && *p <= '9') { f = f * 10 + (*p - '0'); p++; n++; }
    while (n++ < 2) f *= 10;
    return v * 100 + f;
}

static void scan_insert(scan_t *out, const ent_t *e)
{
    for (int i = 0; i < out->n; i++)     /* a repeated channel replaces its row */
        if (out->e[i].band == e->band && out->e[i].ch == e->ch) {
            out->hits -= out->e[i].hit;
            out->e[i] = *e;
            out->hits += e->hit;
            return;
        }
    if (out->n >= SCAN_MAX) return;
    int at = out->n;
    while (at > 0 && (out->e[at - 1].hit != e->hit ? e->hit : out->e[at - 1].rms < e->rms))
        at--;
    memmove(&out->e[at + 1], &out->e[at], (size_t)(out->n - at) * sizeof *e);
    out->e[at] = *e;
    out->n++;
    out->hits += e->hit;
}

static int scan_load(scan_t *out, const char *text)
{
    memset(out, 0, sizeof *out);
    char *buf = strdup(text ? text : "");
    if (!buf) return -1;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *tok[10], *ls = NULL;
        int nt = 0;
        for (char *t = strtok_r(line, " \t\r", &ls); t && nt < 10; t = strtok_r(NULL, " \t\r", &ls)) tok[nt++] = t;
        if (nt < 7 || tok[0][0] == '#' || tok[0][1] != 0) continue;
        ent_t e;
        e.band = -1;
        for (int i = 0; i < 11; i++) if (BANDS[i][0] == tok[0][0]) { e.band = i; break; }
        e.ch = atoi(tok[1]) - 1;
        e.freq = atoi(tok[2]);
        if (e.band < 0 || e.ch < 0 || e.ch > 7 || e.freq < 4900 || e.freq > 6100) continue;
        e.rms = fixed2(tok[4]);
        if (nt >= 10) { int r3 = fixed2(tok[5]); if (r3 > e.rms) e.rms = r3; }
        e.dbm = atoi(tok[nt - 2]);
        if (e.dbm < -120) e.dbm = -120;
        if (e.dbm > 0) e.dbm = 0;
        e.hit = atoi(tok[nt - 1]) != 0;
        scan_insert(out, &e);
    }
    free(buf);
    return out->n;
}

/* ---- analog.cmd ---------------------------------------------------------- */

/* Re-read the conf: another actor (the entry worker, another app instance)
 * may have switched the mode while this app was open. */
static void reload_conf(const char *path, conf_t *c, char *text, size_t n)
{
    long r = tgc_read(path, text, n);
    conf_load(c, r >= 0 ? text : "");
}

/* An O4 aircraft is armed, as the UI sees it (entry.c) */
static int is_armed(const char *dir)
{
    char p[TGC_PATH_MAX];
    return access(tgc_join(p, sizeof p, dir, FILES_FLYING), F_OK) == 0;
}

/* ---- one screen ---------------------------------------------------------- */

typedef struct {
    ent_t row[SCAN_MAX + 1];
    int n, more;    /* more: channels of the last search that are not shown */
} list_t;

static int is_mine(const conf_t *c, const ent_t *e)
{
    return e->band == c->band && e->ch == c->channel && (c->mode || c->locked);
}

/* The remembered channel first unless it had video itself, then the channels with video, strongest
 * first; expanded adds the rest after them, so the rows keep their places. */
static void list_build(list_t *l, const scan_t *sc, const conf_t *c, int expanded)
{
    memset(l, 0, sizeof *l);
    int skip[SCAN_MAX] = { 0 };
    if (c->mode || c->locked) {
        ent_t mine = { .band = c->band, .ch = c->channel, .freq = c->freq, .unseen = 1 };
        int at = -1;
        for (int i = 0; i < sc->n; i++) if (is_mine(c, &sc->e[i])) at = i;
        if (at >= 0) mine = sc->e[at];
        if (!mine.hit && mine.freq) {
            l->row[l->n++] = mine;
            if (at >= 0) skip[at] = 1;
        }
    }
    for (int i = 0; i < sc->n; i++) {
        if (skip[i]) continue;
        if (sc->e[i].hit) l->row[l->n++] = sc->e[i];
        else l->more++;
    }
    if (!expanded) return;
    for (int i = 0; i < sc->n; i++)
        if (!skip[i] && !sc->e[i].hit) l->row[l->n++] = sc->e[i];
    l->more = 0;
}

/* Whether opening the page searches by itself. Off, and in O4 mode, only the very first entry does: nothing
 * remembered, no results at all. This process cannot see whether an O4 aircraft is linked, and a search takes
 * the radio from it. */
static int search_on_open(int enabled, const conf_t *c, int picture, int armed, const scan_t *sc, long age_s)
{
    if (armed) return 0;
    if (!enabled || !c->mode) return !c->locked && !c->mode && sc->n == 0;
    if (picture) return 0;
    if (sc->n == 0 || sc->hits == 0) return 1;
    return age_s < 0 || age_s >= (long)TG_LIMIT_ANALOG_SEARCH_FRESH_MIN * 60;
}

/* The console's page frame (tg_ui_pane): item 0 the search, 1 a header, the channels from FIRST_CH */
#define FIRST_CH 2

typedef struct {
    const char *note;
    int failed;
    int searching;      /* seconds into a search, -1: none */
    int picture;        /* a picture is on air: a search stops it */
} view_t;

static int item_of(int sel) { return sel ? sel + FIRST_CH - 1 : 0; }

static void draw(tg_ui *ui, const conf_t *c, const scan_t *sc, const list_t *l, int sel, const view_t *v)
{
    static char label[SCAN_MAX + 1][32], detail[SCAN_MAX + 1][48];
    static char status[48], search_detail[48], channel[16], more[24];
    tg_ui_item items[SCAN_MAX + FIRST_CH + 2];
    int n = 0;
    const char *scope = c->scan_bands ? "Common bands" : "All channels";
    if (v->searching >= 0) {
        snprintf(search_detail, sizeof search_detail, "%s  ·  %d s", scope, v->searching);
        items[n++] = (tg_ui_item){ .label = "Searching", .value = search_detail, .kind = TG_ITEM_LIVE, .icon = TG_ICON_SIGNAL,
                                   .level = v->searching % 5, .dot = TG_UI_DOT_AMBER };
    } else {
        snprintf(search_detail, sizeof search_detail, "%s  ·  about 10 s", v->picture ? "Stops the picture" : scope);
        items[n++] = (tg_ui_item){ .label = sc->n ? "Search again" : "Search", .detail = search_detail, .kind = TG_ITEM_ACTION };
    }
    items[n++] = (tg_ui_item){ .label = l->n ? "CHANNELS" : sc->n ? "No video found" : "No channels yet",
                               .kind = l->n ? TG_ITEM_HEADER : TG_ITEM_NOTE };
    for (int i = 0; i < l->n; i++) {
        const ent_t *e = &l->row[i];
        snprintf(label[i], sizeof label[i], "%s%d  ·  %d MHz", BANDS[e->band], e->ch + 1, e->freq);
        if (e->unseen) snprintf(detail[i], sizeof detail[i], "Not in the last search");
        else snprintf(detail[i], sizeof detail[i], "%s  ·  %d dBm", e->hit ? "Video" : "No video", e->dbm);
        const int mine = is_mine(c, e);
        items[n++] = (tg_ui_item){ .label = label[i], .detail = detail[i], .kind = TG_ITEM_ACTION,
                                   .dot = e->hit ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY,
                                   .tag = mine ? (c->mode ? "on air" : "last") : NULL };
    }
    if (l->more) {
        snprintf(more, sizeof more, "%d more  ·  no video", l->more);
        items[n++] = (tg_ui_item){ .label = "All channels", .detail = more, .kind = TG_ITEM_SUBMENU };
    }
    if (sc->n) snprintf(status, sizeof status, "%d with video  ·  %d found", sc->hits, sc->n);
    else status[0] = 0;
    if (c->mode || c->locked) snprintf(channel, sizeof channel, "%s%d", BANDS[c->band], c->channel + 1);
    else snprintf(channel, sizeof channel, "-");
    const tg_ui_tab tab = { .label = "Analog", .icon = TG_ICON_PICTURE, .dot = c->mode ? TG_UI_DOT_GREEN : 0 };
    const tg_ui_line live[2] = {
        { .label = "Mode", .value = c->mode ? "Analog" : "O4", .dot = c->mode ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY },
        { .label = "Channel", .value = channel, .dot = c->mode ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY },
    };
    const tg_ui_screen screen = { .tabs = &tab, .ntabs = 1, .tab = 0, .focus = 1,
                                  .head = { .title = "Analog channels", .note = v->note, .note_failed = v->failed,
                                            .status = v->note ? NULL : status },
                                  .live = live, .nlive = 2, .items = items, .n = n, .sel = item_of(sel),
                                  .hint = v->searching >= 0 ? "Back  stop" : "Back  close" };
    tg_ui_pane(ui, &screen);
    tg_ui_present(ui);
}

/* Wait for the radio to replace scan-results.txt (it writes the new file by
 * rename), with the seconds elapsed on the search row: a search is long enough that
 * the user needs to see it moving. EXIT (a stop) or BACK aborts.
 * 0 done or timed out, -1 aborted. */
static int wait_search(tg_ui *ui, const char *scan_p, const conf_t *c, const scan_t *sc, const list_t *l, int picture)
{
    struct stat before;
    if (stat(scan_p, &before) != 0) memset(&before, 0, sizeof before);
    int64_t t0 = tgc_mono_ms();
    view_t v = { .searching = -1, .picture = picture };
    for (;;) {
        int64_t gone = tgc_mono_ms() - t0;
        if ((int)(gone / 1000) != v.searching) {
            v.searching = (int)(gone / 1000);
            draw(ui, c, sc, l, 0, &v);
        }
        int k = tg_ui_key(ui, 200);
        if (k == TG_UI_EXIT || k == TG_UI_BACK) return -1;
        struct stat now;
        if (stat(scan_p, &now) == 0 &&
            (now.st_ino != before.st_ino || now.st_mtime != before.st_mtime ||
             now.st_size != before.st_size))
            return 0;
        if (tgc_mono_ms() - t0 > SEARCH_WAIT_MS) return 0;   /* keep the previous results */
    }
}

/* The picture is on the plane this app draws on. The radio's service takes it
 * away while list.lock is held (view/service.h) and brings it back when the
 * lock goes, however this app ends. */
static void clear_the_plane(const char *dir, const char *status_p)
{
    char p[TGC_PATH_MAX], t[512];
    tgc_join(p, sizeof p, dir, "list.lock");
    int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);   /* open until the end */
    int held = -1;
    for (int i = 0; fd >= 0 && i < 20 && (held = flock(fd, LOCK_EX | LOCK_NB)) != 0; i++) tgc_sleep_ms(10);
    if (held != 0) return;
    for (int i = 0; i < 30; i++) {
        if (tgc_read(status_p, t, sizeof t) < 0 || strncmp(t, "state=viewing", 13)) return;
        tgc_sleep_ms(100);
    }
}

int main(int argc, char **argv)
{
    /* --entry-search: the Select Aircraft entry (entry.c) already asked the
     * radio to search; this app only waits out the search, then shows the
     * list. The app's own auto-search must not fire on top of it. */
    int entry_search = argc > 1 && !strcmp(argv[1], "--entry-search");
    char dir[TGC_PATH_MAX], conf_p[TGC_PATH_MAX], status_p[TGC_PATH_MAX], scan_p[TGC_PATH_MAX], cmd_p[TGC_PATH_MAX];
    tgc_path(dir, sizeof dir, TG_PATH_ANALOG_DIR);
    tgc_join(conf_p, sizeof conf_p, dir, "analog.conf");
    tgc_join(status_p, sizeof status_p, dir, "analog.status");
    tgc_join(scan_p, sizeof scan_p, dir, "scan-results.txt");
    tgc_join(cmd_p, sizeof cmd_p, dir, "analog.cmd");
    tgc_mkdirs(dir, 0755);

    static char text[16384];
    /* before the picture goes for this list: was there one? */
    const int live = tgc_read(status_p, text, sizeof text) >= 0 && kv_int(text, "link", 0);
    clear_the_plane(dir, status_p);
    tg_ui *ui = tg_ui_open_popup("analog");
    if (!ui) return 1;

    conf_t c;
    long n = tgc_read(conf_p, text, sizeof text);
    conf_load(&c, n >= 0 ? text : "");
    status_t st;
    st.link = live;
    st.armed = is_armed(dir);
    scan_t sc;
    n = tgc_read(scan_p, text, sizeof text);
    scan_load(&sc, n >= 0 ? text : "");
    struct stat scan_st;
    const long age = stat(scan_p, &scan_st) == 0 ? (long)(time(NULL) - scan_st.st_mtime) : -1;

    list_t list;
    int expanded = 0;
    list_build(&list, &sc, &c, expanded);
    int sel = 0;               /* the search, so that another one is one OK away */

    int searched = 0;          /* a search ran (or the entry ran one for us): leaving re-sends the mode */
    int64_t confirm_until = 0; /* on air, the second OK must land before this */
    int declined = 0;          /* BACK/stop during the entry's search: the entry itself is declined */
    const int picture = c.mode && st.link;
    view_t v = { .searching = -1, .picture = picture };

    if (entry_search) {
        searched = 1;
        if (wait_search(ui, scan_p, &c, &sc, &list, picture) == 0) {
            n = tgc_read(scan_p, text, sizeof text);
            scan_load(&sc, n >= 0 ? text : "");
            list_build(&list, &sc, &c, expanded);
            sel = list.n > 0;   /* the entry is for choosing a channel */
        } else {
            declined = 1;   /* the user backed out before the search answered */
        }
    } else {
        char setting[8];
        const int enabled = tgc_cfg_get("analog", "search_on_open", setting, sizeof setting) < 0 || setting[0] != '0';
        if (search_on_open(enabled, &c, picture, st.armed, &sc, age)) {
            char line[24];
            snprintf(line, sizeof line, "search %s", c.scan_bands ? "common" : "all");
            if (cmd_append(cmd_p, line) == 0) {
                searched = 1;
                tgc_log('I', "analog", "search %s on open", c.scan_bands ? "common" : "all");
                wait_search(ui, scan_p, &c, &sc, &list, picture);
                n = tgc_read(scan_p, text, sizeof text);
                scan_load(&sc, n >= 0 ? text : "");
                list_build(&list, &sc, &c, expanded);
            }
        }
    }

    while (!declined) {
        const int last = list.n + (list.more ? 1 : 0);   /* the rows below the search */
        draw(ui, &c, &sc, &list, sel, &v);
        int k = tg_ui_key(ui, -1);
        v.note = NULL;
        v.failed = 0;
        if (k == TG_UI_EXIT || k == TG_UI_BACK) break;
        if (k == TG_UI_UP && sel > 0) sel--;
        else if (k == TG_UI_DOWN && sel < last) sel++;
        else if (k == TG_UI_OK) {
            /* decide on the state as of now, not as of the open */
            reload_conf(conf_p, &c, text, sizeof text);
            st.armed = is_armed(dir);

            if (sel == 0) {   /* SEARCH AGAIN */
                if (st.armed) { v.note = "Refused: O4 armed"; v.failed = 1; continue; }
                int64_t now = tgc_mono_ms();
                if (c.mode && st.link) {
                    if (confirm_until < now) {   /* a stray OK must not drop live video */
                        confirm_until = now + CONFIRM_MS;
                        v.note = "On air: OK again";
                        continue;
                    }
                }
                confirm_until = 0;
                const char *what = c.scan_bands ? "common" : "all";
                char line[24];
                snprintf(line, sizeof line, "search %s", what);
                if (cmd_append(cmd_p, line) == 0) {
                    searched = 1;
                    tgc_log('I', "analog", "search %s requested", what);
                    if (wait_search(ui, scan_p, &c, &sc, &list, picture) < 0) break;
                    n = tgc_read(scan_p, text, sizeof text);
                    scan_load(&sc, n >= 0 ? text : "");
                    list_build(&list, &sc, &c, expanded);
                    sel = 0;
                    tgc_log('I', "analog", "search done: %d channels, %d hits", sc.n, sc.hits);
                } else {
                    v.note = "Not sent";
                    v.failed = 1;
                }
            } else if (sel > list.n) {   /* ALL CHANNELS */
                expanded = 1;
                list_build(&list, &sc, &c, expanded);
            } else {             /* a channel: one OK tunes, remembers and closes */
                if (st.armed) { v.note = "Refused: O4 armed"; v.failed = 1; continue; }
                const ent_t *e = &list.row[sel - 1];
                char line[48];
                snprintf(line, sizeof line, "set-mode analog band %s ch %d freq %d",
                         BANDS[e->band], e->ch + 1, e->freq);
                if (cmd_append(cmd_p, line) == 0) {
                    char band[2], ch[8], freq[16], mode[4], locked[4];
                    band[0] = BANDS[e->band][0]; band[1] = 0;
                    snprintf(ch, sizeof ch, "%d", e->ch);
                    snprintf(freq, sizeof freq, "%d", e->freq);
                    snprintf(mode, sizeof mode, "1");
                    snprintf(locked, sizeof locked, "1");
                    const kv_t kv[] = {
                        { "mode", mode }, { "band", band }, { "channel", ch },
                        { "freq_mhz", freq }, { "locked", locked },
                    };
                    if (conf_write(conf_p, kv, 5) != 0) {   /* it is tuned once the list closes, but the next start won't know */
                        tgc_log('W', "analog", "%s%d was not saved", BANDS[e->band], e->ch + 1);
                        v.note = "Tuned, not saved";
                        v.failed = 1;
                        continue;
                    }
                    searched = 0;
                    tgc_log('I', "analog", "locked %s%d %d MHz", BANDS[e->band], e->ch + 1, e->freq);
                } else {
                    v.note = "Not sent";
                    v.failed = 1;
                    continue;
                }
                tg_ui_close(ui);
                return 0;   /* closed on purpose: the picture needs the screen */
            }
        }
    }

    /* A search retunes the receiver; leaving without a new lock restores the
     * current mode so the radio is not parked on a scan frequency — as of
     * now, not as of the open (the entry may have tuned meanwhile). */
    if (searched) {
        reload_conf(conf_p, &c, text, sizeof text);
        char line[48];
        if (c.mode)
            snprintf(line, sizeof line, "set-mode analog band %s ch %d freq %d",
                     BANDS[c.band], c.channel + 1, c.freq);
        else
            snprintf(line, sizeof line, "set-mode digital");
        int sent = -1;
        for (int i = 0; i < 3 && (sent = cmd_append(cmd_p, line)) != 0; i++) tgc_sleep_ms(100);
        if (sent != 0) {
            tgc_log('E', "analog", "the radio was not restored after the search: %s", line);
            v.note = "Radio not restored";
            v.failed = 1;
            draw(ui, &c, &sc, &list, sel, &v);
            tg_ui_key(ui, 3000);
        }
    }
    tg_ui_close(ui);
    return 0;
}
