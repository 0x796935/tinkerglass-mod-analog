/*
 * channels — the analog channel list, a full-screen app (tg_ui).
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
 * One OK on a channel tunes it, remembers it and closes: the picture is
 * only visible with the list closed. A search never starts by itself unless
 * nothing is remembered and there are no results yet; while a picture is on
 * air it needs a second OK within 5 s; an armed O4 aircraft refuses. Leaving after a
 * search without a lock re-sends the current mode, so the radio is never
 * left parked on a scan frequency.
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
#include <unistd.h>

#include "tg_ui.h"
#include "files_lock.h"
#include "tgc.h"

#define SCAN_MAX 88
#define SEARCH_WAIT_MS 40000   /* with the radio's start, and once more if that fails */
#define CONFIRM_MS 5000

/* Standard 5.8 GHz band letters (the backend may use other ranges). */
static const char *const BANDS[11] = { "A","B","E","F","R","L","D","U","O","H","X" };

typedef struct { int band, ch, freq, dbm, hit, rms; } ent_t;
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

/* The whole scan table, strongest first: the hits bright, the noise dimmed
 * (the item's dim flag), so the levels are all visible while the real
 * transmitters stand out. */
static int rows_of(const scan_t *sc, int *row_ent)
{
    int n = 0;
    for (int i = 0; i < sc->n && n < SCAN_MAX; i++) row_ent[n++] = i;
    return n;
}

/* The last screen drawn, kept so that a note can be shown over it */
static tg_ui_item g_items[SCAN_MAX + 1];
static tg_ui_screen g_screen;
static const char *g_note;              /* shown until the next key */
static int g_note_failed;

static void draw(tg_ui *ui, const conf_t *c, const scan_t *sc,
                 const int *row_ent, int nrows, int sel)
{
    /* the items point at their texts until the list is drawn */
    static char label[SCAN_MAX][32], detail[SCAN_MAX][48], tab_value[64];
    static tg_ui_tab tab;
    snprintf(tab_value, sizeof tab_value, "%d with video, %d searched", sc->hits, sc->n);
    tab = (tg_ui_tab){ c->mode ? "Analog on" : "Digital", TG_ICON_SIGNAL, c->mode ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY, NULL };
    g_items[0] = (tg_ui_item){ .label = nrows ? "Search again" : "Search", .detail = "all channels, about 10 s", .kind = TG_ITEM_ACTION };
    for (int i = 0; i < nrows; i++) {
        const ent_t *e = &sc->e[row_ent[i]];
        snprintf(label[i], sizeof label[i], "%s%d · %d MHz", BANDS[e->band], e->ch + 1, e->freq);
        snprintf(detail[i], sizeof detail[i], "%s · %d dBm", e->hit ? "video" : "no video", e->dbm);
        /* the remembered channel: LOCKED while on air, LAST while digital */
        const char *tag = e->band == c->band && e->ch == c->channel ? (c->mode ? "LOCKED" : "LAST") : NULL;
        g_items[i + 1] = (tg_ui_item){ .label = label[i], .detail = detail[i], .kind = TG_ITEM_ACTION,
                                       .dot = e->hit ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY, .tag = tag };
    }
    g_screen = (tg_ui_screen){ .tabs = &tab, .ntabs = 1, .tab = 0, .focus = 1, .dim_rail = 1,
                               .head = { .title = "Analog Channels", .note = g_note, .note_failed = g_note_failed, .status = tab_value },
                               .items = g_items, .n = nrows + 1, .sel = sel, .hint = "Back  leave" };
    tg_ui_pane(ui, &g_screen);
    tg_ui_present(ui);
}

/* A short result over the last screen, until the next key */
static void note(tg_ui *ui, const char *text, int failed)
{
    g_note = g_screen.head.note = text;
    g_note_failed = g_screen.head.note_failed = failed;
    tg_ui_pane(ui, &g_screen);
    tg_ui_present(ui);
}

/* Wait for the radio to replace scan-results.txt (it writes the new file by
 * rename), with the seconds elapsed on screen: a search is long enough that
 * the user needs to see it moving. EXIT (a stop) or BACK aborts.
 * 0 done or timed out, -1 aborted. */
static int wait_search(tg_ui *ui, const char *scan_p)
{
    struct stat before;
    if (stat(scan_p, &before) != 0) memset(&before, 0, sizeof before);
    int64_t t0 = tgc_mono_ms();
    int shown = -1;
    for (;;) {
        int k = tg_ui_key(ui, 200);
        if (k == TG_UI_EXIT || k == TG_UI_BACK) return -1;
        struct stat now;
        if (stat(scan_p, &now) == 0 &&
            (now.st_ino != before.st_ino || now.st_mtime != before.st_mtime ||
             now.st_size != before.st_size))
            return 0;
        int64_t gone = tgc_mono_ms() - t0;
        if (gone > SEARCH_WAIT_MS) return 0;   /* keep the previous results */
        int s = (int)(gone / 1000);
        if (s != shown) {
            shown = s;
            char msg[64];
            snprintf(msg, sizeof msg, "scanning the band · %d s", s);
            tg_ui_message(ui, "Searching", msg);
            tg_ui_present(ui);
        }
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
    tg_ui *ui = tg_ui_open("analog");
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

    int row_ent[SCAN_MAX + 1];
    int nrows = rows_of(&sc, row_ent);
    int sel = nrows > 0;       /* 0 is the search, above the channels: one UP away */
    if (c.locked || c.mode)     /* the cursor starts on the remembered channel */
        for (int i = 0; i < nrows; i++) if (sc.e[row_ent[i]].band == c.band && sc.e[row_ent[i]].ch == c.channel) { sel = i + 1; break; }

    int searched = 0;          /* a search ran (or the entry ran one for us): leaving re-sends the mode */
    int64_t confirm_until = 0;     /* on air, the second OK must land before this */
    int declined = 0;          /* BACK/stop during the entry's search: the entry itself is declined */

    if (entry_search) {
        searched = 1;
        if (wait_search(ui, scan_p) == 0) {
            n = tgc_read(scan_p, text, sizeof text);
            scan_load(&sc, n >= 0 ? text : "");
            nrows = rows_of(&sc, row_ent);
            sel = nrows > 0;
        } else {
            declined = 1;   /* the user backed out before the search answered */
        }
    } else if (!c.locked && !c.mode && sc.n == 0 && !st.armed) {
        /* A search starts by itself only on the very first entry: nothing
         * remembered, not analog yet, no results to show. */
        char line[24];
        snprintf(line, sizeof line, "search %s", c.scan_bands ? "common" : "all");
        if (cmd_append(cmd_p, line) == 0) searched = 1;
        wait_search(ui, scan_p);
        n = tgc_read(scan_p, text, sizeof text);
        scan_load(&sc, n >= 0 ? text : "");
        nrows = rows_of(&sc, row_ent);
        sel = nrows > 0;
    }

    while (!declined) {
        draw(ui, &c, &sc, row_ent, nrows, sel);
        int k = tg_ui_key(ui, -1);
        g_note = NULL;
        if (k == TG_UI_EXIT || k == TG_UI_BACK) break;
        if (k == TG_UI_UP && sel > 0) sel--;
        else if (k == TG_UI_DOWN && sel < nrows) sel++;
        else if (k == TG_UI_OK) {
            /* decide on the state as of now, not as of the open */
            reload_conf(conf_p, &c, text, sizeof text);
            st.armed = is_armed(dir);

            if (sel == 0) {   /* SEARCH AGAIN */
                if (st.armed) { note(ui, "REFUSED: ARMED", 1); continue; }
                int64_t now = tgc_mono_ms();
                if (c.mode && st.link) {
                    if (confirm_until < now) {   /* a stray OK must not drop live video */
                        confirm_until = now + CONFIRM_MS;
                        note(ui, "ON AIR · OK AGAIN", 0);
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
                    if (wait_search(ui, scan_p) < 0) break;
                    n = tgc_read(scan_p, text, sizeof text);
                    scan_load(&sc, n >= 0 ? text : "");
                    nrows = rows_of(&sc, row_ent);
                    sel = nrows > 0;   /* what has video is first */
                    tgc_log('I', "analog", "search done: %d channels, %d hits", sc.n, sc.hits);
                } else {
                    note(ui, "NOT SENT", 1);
                }
            } else {             /* a channel: one OK tunes, remembers and closes */
                if (st.armed) { note(ui, "REFUSED: ARMED", 1); continue; }
                const ent_t *e = &sc.e[row_ent[sel - 1]];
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
                        note(ui, "TUNED, NOT SAVED", 1);
                        continue;
                    }
                    searched = 0;
                    tgc_log('I', "analog", "locked %s%d %d MHz", BANDS[e->band], e->ch + 1, e->freq);
                } else {
                    note(ui, "NOT SENT", 1);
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
            note(ui, "RADIO NOT RESTORED", 1);
            tg_ui_key(ui, 3000);
        }
    }
    tg_ui_close(ui);
    return 0;
}
