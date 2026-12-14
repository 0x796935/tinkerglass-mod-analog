/*
 * channels: the analog channel picker, a console page in a popup (tg_ui_pane).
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
 * Left rail has three tabs:
 *   Matrix    (default) 5x8 Band x Channel grid starting directly on the last
 *             channel — one OK tunes immediately with no forced scan. Top bar
 *             offers instant last-channel tune and Main 5 / More 5 band paging.
 *   Detected  channels that had video in the last scan, strongest first.
 *   Search    optional band scan (never forced on open unless search_on_open=1).
 *
 * Leaving after a search without a lock re-sends the current mode, so the
 * radio is never left parked on a scan frequency.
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
#define RADIO_MIN 5470         /* receiver's tunable range (view/service.c) */
#define RADIO_MAX 5969

/* Standard 5.8 GHz band letters (matches view/scan.c and quickbar.c). */
#define NBANDS 11
static const char *const BANDS[NBANDS] = { "A","B","E","F","R","L","D","U","O","H","X" };
static const char *const BAND_NAMES[NBANDS] = {
    "Boscam A", "Boscam B", "Boscam E", "Fatshark", "Raceband",
    "Lowband", "Band D", "Band U", "Band O", "Band H", "Band X",
};
static const unsigned short MHZ[NBANDS][8] = {
    { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 }, /* A */
    { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 }, /* B */
    { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 }, /* E */
    { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 }, /* F */
    { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 }, /* R */
    { 5333, 5373, 5413, 5453, 5493, 5533, 5573, 5613 }, /* L */
    { 5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621 }, /* D */
    { 5325, 5348, 5371, 5394, 5417, 5440, 5463, 5486 }, /* U */
    { 5474, 5492, 5510, 5528, 5546, 5564, 5582, 5600 }, /* O */
    { 5653, 5703, 5753, 5803, 5853, 5903, 5953, 6003 }, /* H */
    { 4990, 5020, 5050, 5080, 5110, 5140, 5170, 5200 }, /* X */
};

/* Matrix band pages: Main 5 (Raceband first) and More 5 */
static const int PAGE_BANDS[2][5] = {
    { 4, 3, 2, 1, 0 },   /* R, F, E, B, A */
    { 5, 6, 7, 8, 9 },   /* L, D, U, O, H */
};

static int tunable(int b, int ch)
{
    return b >= 0 && b < NBANDS && ch >= 0 && ch < 8 && MHZ[b][ch] >= RADIO_MIN && MHZ[b][ch] <= RADIO_MAX;
}

typedef struct { int band, ch, freq, dbm, hit, rms, unseen; } ent_t;
typedef struct { int n, hits; ent_t e[SCAN_MAX]; } scan_t;
typedef struct { int mode, locked, band, channel, freq, scan_bands; } conf_t;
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
    if (b) for (int i = 0; i < NBANDS; i++) if (BANDS[i][0] == *b) { c->band = i; break; }
    c->mode = kv_int(text, "mode", 0);
    c->locked = kv_int(text, "locked", 0);
    c->channel = kv_int(text, "channel", 0);
    c->freq = kv_int(text, "freq_mhz", 0);
    c->scan_bands = kv_int(text, "scan_bands", 0);
    if (c->channel < 0 || c->channel > 7) c->channel = 0;
    if (c->band < 0) c->band = 4;   /* R */
    if (!c->freq && tunable(c->band, c->channel)) c->freq = MHZ[c->band][c->channel];
}

typedef struct { const char *k, *v; } kv_t;

static int conf_write(const char *path, const kv_t *kv, int nkv)
{
    static char cur[16384], out[16384 + 256];
    size_t o = 0;
    int done[8] = { 0 };
    const int lock = files_lock(path);
    if (lock < 0) return -1;
    const long n = tgc_read(path, cur, sizeof cur);
    if (n < 0) cur[0] = 0;
    int ok = n < 0 ? files_missing(path) : n < (long)sizeof cur - 1;
    for (const char *p = cur; ok && p && *p; ) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        int set = -1;
        for (int i = 0; i < nkv; i++)
            if (!done[i] && len > strlen(kv[i].k) && !memcmp(p, kv[i].k, strlen(kv[i].k)) && p[strlen(kv[i].k)] == '=') {
                set = i; break;
            }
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
    for (int i = 0; i < out->n; i++)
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
        ent_t e = { 0 };
        e.band = -1;
        for (int i = 0; i < NBANDS; i++) if (BANDS[i][0] == tok[0][0]) { e.band = i; break; }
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

static const ent_t *scan_find(const scan_t *sc, int band, int ch)
{
    for (int i = 0; i < sc->n; i++)
        if (sc->e[i].band == band && sc->e[i].ch == ch) return &sc->e[i];
    return NULL;
}

static int dbm_bars(int dbm)
{
    return dbm >= -55 ? 4 : dbm >= -65 ? 3 : dbm >= -75 ? 2 : 1;
}

static void reload_conf(const char *path, conf_t *c, char *text, size_t n)
{
    long r = tgc_read(path, text, n);
    conf_load(c, r >= 0 ? text : "");
}

static int is_armed(const char *dir)
{
    char p[TGC_PATH_MAX];
    return access(tgc_join(p, sizeof p, dir, FILES_FLYING), F_OK) == 0;
}

/* ---- detected list ------------------------------------------------------- */

typedef struct {
    ent_t row[SCAN_MAX + 1];
    int n, more;
} list_t;

static int is_mine(const conf_t *c, const ent_t *e)
{
    return e->band == c->band && e->ch == c->channel && (c->mode || c->locked);
}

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

/* Auto-search on open only when explicitly enabled in Settings (default off). */
static int search_on_open(int enabled, const conf_t *c, int picture, int armed, const scan_t *sc, long age_s)
{
    if (armed || !enabled || !c->mode || picture) return 0;
    if (sc->n == 0 || sc->hits == 0) return 1;
    return age_s < 0 || age_s >= (long)TG_LIMIT_ANALOG_SEARCH_FRESH_MIN * 60;
}

/* ---- UI state & native tg_ui drawing ------------------------------------- */

enum { TAB_MATRIX = 0, TAB_DETECTED = 1, TAB_SEARCH = 2, NTABS = 3 };

typedef struct {
    const char *note;
    int failed;
    int searching;      /* seconds into a search, -1: none */
    int picture;        /* a picture is on air: a search stops it */
    int tab;            /* TAB_* */
    int focus;          /* 0 = left rail, 1 = content pane */
    int page;           /* 0 = Main 5 (R F E B A), 1 = More 5 (L D U O H) */
    int mat_row;        /* -1 = top bar, 0..4 = matrix band row */
    int mat_col;        /* 0..7 when mat_row >= 0 */
    int mat_top;        /* 0 = last-channel quick tune, 1 = band page switch */
    int det_sel;        /* selected index in Detected tab */
    int srch_sel;       /* selected index in Search tab (0 = Search, 1 = Scope) */
} view_t;

/* Exact tg_ui_pane content geometry (matches device/lib/ui/draw.c) */
#define POP_X        340
#define POP_Y        70
#define POP_W        1240
#define POP_H        940
#define PAD          26
#define RAIL_W       300
#define PANE_GAP     24
#define PX           (POP_X + PAD + RAIL_W + PANE_GAP)        /* 690 */
#define PW           (POP_X + POP_W - PAD - PX)               /* 864 */
#define TOP          (POP_Y + PAD + 125)                      /* 221 */

#define C_PANE_ROW   0xff141f22u
#define C_PANE_SEL   0xff1b2d30u
#define C_PANE_CHIP  0xff19272au
#define C_PANE_DIM   0xff0f1719u
#define C_ACCENT     0xff5fd4c4u
#define C_ACCENT_INK 0xff062320u
#define C_TEXT       0xffe8f1f1u
#define C_MUTED      0xffa3b5b7u
#define C_DIM        0xff5d7073u
#define C_LINE       0x28ffffffu
#define C_HIT_BG     0xff132820u
#define C_HIT_EDGE   0xff2f7a50u

static void draw_signal_bars(tg_ui *ui, int x, int y, int level, uint32_t col)
{
    for (int i = 0; i < 4; i++) {
        int bh = 5 + i * 3;
        tg_ui_rect(ui, x + i * 5, y + 14 - bh, 3, bh, 1, i < level ? col : 0xff324245u);
    }
}

static void matrix_snap_tunable(int page, int *row, int *col)
{
    if (*row < 0) return;
    if (tunable(PAGE_BANDS[page][*row], *col)) return;
    /* Find nearest tunable channel on this row, else scan rows */
    for (int d = 1; d < 8; d++) {
        if (*col - d >= 0 && tunable(PAGE_BANDS[page][*row], *col - d)) { *col -= d; return; }
        if (*col + d < 8 && tunable(PAGE_BANDS[page][*row], *col + d)) { *col += d; return; }
    }
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 8; c++)
            if (tunable(PAGE_BANDS[page][r], c)) { *row = r; *col = c; return; }
}

static void matrix_init_cursor(const conf_t *c, view_t *v)
{
    v->page = 0;
    v->mat_row = 0;
    v->mat_col = c->channel >= 0 && c->channel < 8 ? c->channel : 0;
    for (int p = 0; p < 2; p++)
        for (int r = 0; r < 5; r++)
            if (PAGE_BANDS[p][r] == c->band) {
                v->page = p;
                v->mat_row = r;
                matrix_snap_tunable(v->page, &v->mat_row, &v->mat_col);
                return;
            }
}

static void draw_matrix_content(tg_ui *ui, const conf_t *c, const scan_t *sc, const view_t *v)
{
    const int focused = v->focus == 1;
    const int ay = TOP, ah = 62, gap = 14;
    const int w2 = 248, w1 = PW - w2 - gap;
    const int x2 = PX + w1 + gap;

    /* 1. Top-left: Instant Last-Channel Quick Tune */
    const int has_last = c->mode || c->locked;
    const int top0_sel = focused && v->mat_row == -1 && v->mat_top == 0;
    tg_ui_rect(ui, PX, ay, w1, ah, 14, top0_sel ? C_PANE_SEL : C_PANE_ROW);
    tg_ui_outline(ui, PX, ay, w1, ah, 14, top0_sel ? 2 : 1, top0_sel ? C_ACCENT : C_LINE);
    if (top0_sel) tg_ui_rect(ui, PX + 2, ay + 10, 4, ah - 20, 2, C_ACCENT);
    if (has_last) {
        const char *chip_txt = c->mode ? "live" : "last";
        tg_ui_rect(ui, PX + 16, ay + 16, 62, 30, 8, C_ACCENT);
        int cw0 = tg_ui_text_width(ui, TG_FONT_SMALL, chip_txt);
        tg_ui_text(ui, TG_FONT_SMALL, PX + 16 + (62 - cw0) / 2, ay + 13, chip_txt, C_ACCENT_INK);
        char last_lbl[40];
        snprintf(last_lbl, sizeof last_lbl, "%s%d  ·  %d MHz", BANDS[c->band], c->channel + 1,
                 c->freq ? c->freq : (int)MHZ[c->band][c->channel]);
        tg_ui_text(ui, TG_FONT_STRONG, PX + 92, ay + 10, last_lbl, top0_sel ? C_ACCENT : C_TEXT);
        const char *ok_lbl = "OK to tune";
        int okw = tg_ui_text_width(ui, TG_FONT_SMALL, ok_lbl);
        tg_ui_text(ui, TG_FONT_SMALL, PX + w1 - okw - 18, ay + 13, ok_lbl, top0_sel ? C_ACCENT : C_MUTED);
    } else {
        tg_ui_text(ui, TG_FONT_BODY, PX + 20, ay + 10, "No channel yet", C_MUTED);
        const char *pick_lbl = "Pick below";
        int pw0 = tg_ui_text_width(ui, TG_FONT_SMALL, pick_lbl);
        tg_ui_text(ui, TG_FONT_SMALL, PX + w1 - pw0 - 18, ay + 13, pick_lbl, C_DIM);
    }

    /* 2. Top-right: Band Page Switcher (Main 5 / More 5) */
    const int top1_sel = focused && v->mat_row == -1 && v->mat_top == 1;
    tg_ui_rect(ui, x2, ay, w2, ah, 14, top1_sel ? C_PANE_SEL : C_PANE_ROW);
    tg_ui_outline(ui, x2, ay, w2, ah, 14, top1_sel ? 2 : 1, top1_sel ? C_ACCENT : C_LINE);
    tg_ui_text(ui, TG_FONT_STRONG, x2 + 16, ay + 10, "‹", v->page == 1 || top1_sel ? C_ACCENT : C_MUTED);
    const char *bscope = v->page == 0 ? "Main 5" : "More 5";
    int bsw = tg_ui_text_width(ui, TG_FONT_STRONG, bscope);
    tg_ui_text(ui, TG_FONT_STRONG, x2 + (w2 - bsw) / 2, ay + 10, bscope, top1_sel ? C_ACCENT : C_TEXT);
    int rw = tg_ui_text_width(ui, TG_FONT_STRONG, "›");
    tg_ui_text(ui, TG_FONT_STRONG, x2 + w2 - rw - 16, ay + 10, "›", v->page == 0 || top1_sel ? C_ACCENT : C_MUTED);

    /* 3. 5x8 Band x Channel Matrix */
    const int bcol = 40;
    const int cgap = 8, rgap = 9;
    const int gx = PX + bcol;
    const int cw = (PW - bcol - 7 * cgap) / 8;   /* 96 px */
    const int ch = 94;
    const int gy = ay + ah + 52;

    for (int col = 0; col < 8; col++) {
        char cn[4]; snprintf(cn, sizeof cn, "%d", col + 1);
        int cx = gx + col * (cw + cgap) + (cw - tg_ui_text_width(ui, TG_FONT_SMALL, cn)) / 2;
        int col_hi = focused && v->mat_row >= 0 && v->mat_col == col;
        tg_ui_text(ui, TG_FONT_SMALL, cx, gy - 36, cn, col_hi ? C_ACCENT : C_MUTED);
    }

    for (int r = 0; r < 5; r++) {
        const int b = PAGE_BANDS[v->page][r];
        const int ry = gy + r * (ch + rgap);
        const int row_hi = focused && v->mat_row == r;
        tg_ui_text(ui, TG_FONT_STRONG, PX + 4, ry + (ch - 44) / 2, BANDS[b], row_hi ? C_ACCENT : C_MUTED);

        for (int col = 0; col < 8; col++) {
            const int cx = gx + col * (cw + cgap);
            const int ok = tunable(b, col);
            const int sel = focused && v->mat_row == r && v->mat_col == col;
            const ent_t *e = ok ? scan_find(sc, b, col) : NULL;
            const int hit = e && e->hit;
            const int bars = hit ? dbm_bars(e->dbm) : 0;
            const int last = (b == c->band && col == c->channel && (c->mode || c->locked));

            uint32_t bg = !ok ? C_PANE_DIM : sel ? C_PANE_SEL : hit ? C_HIT_BG : C_PANE_ROW;
            uint32_t bd = !ok ? 0x14ffffffu : sel ? C_ACCENT : hit ? C_HIT_EDGE : last ? TG_UI_DOT_BLUE : C_LINE;
            tg_ui_rect(ui, cx, ry, cw, ch, 12, bg);
            tg_ui_outline(ui, cx, ry, cw, ch, 12, sel ? 3 : (last && ok) ? 2 : 1, bd);
            if (sel) tg_ui_rect(ui, cx + 2, ry + 10, 4, ch - 20, 2, C_ACCENT);

            char name[8], freq[8];
            snprintf(name, sizeof name, "%s%d", BANDS[b], col + 1);
            snprintf(freq, sizeof freq, "%u", MHZ[b][col]);
            tg_ui_text(ui, TG_FONT_STRONG, cx + 12, ry + 6, name, !ok ? C_DIM : sel ? C_ACCENT : C_TEXT);
            if (hit) draw_signal_bars(ui, cx + cw - 28, ry + 16, bars, TG_UI_DOT_GREEN);
            else if (last && ok) tg_ui_rect(ui, cx + cw - 18, ry + 16, 8, 8, 4, TG_UI_DOT_BLUE);
            tg_ui_text(ui, TG_FONT_MONO, cx + 12, ry + 54, freq,
                       !ok ? 0xff3b494cu : sel ? C_TEXT : hit ? C_MUTED : C_DIM);
        }
    }

    /* 4. Selected cell detail strip */
    const int fy = gy + 5 * ch + 4 * rgap + 14;
    const int fh = 52;
    tg_ui_rect(ui, PX, fy, PW, fh, 12, C_PANE_CHIP);
    tg_ui_outline(ui, PX, fy, PW, fh, 12, 1, C_LINE);
    const int sb = v->mat_row >= 0 ? PAGE_BANDS[v->page][v->mat_row] : c->band;
    const int sc_ch = v->mat_row >= 0 ? v->mat_col : c->channel;
    const ent_t *se = scan_find(sc, sb, sc_ch);
    const uint32_t dot = (se && se->hit) ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY;
    tg_ui_rect(ui, PX + 16, fy + 20, 12, 12, 6, dot);
    char info[80];
    snprintf(info, sizeof info, "%s%d  ·  %u MHz  ·  %s", BANDS[sb], sc_ch + 1, MHZ[sb][sc_ch], BAND_NAMES[sb]);
    tg_ui_text(ui, TG_FONT_BODY, PX + 38, fy + 4, info, C_TEXT);
    char sig[48];
    if (!tunable(sb, sc_ch)) snprintf(sig, sizeof sig, "Out of radio range");
    else if (se && se->hit) snprintf(sig, sizeof sig, "Video  ·  %d dBm", se->dbm);
    else if (se) snprintf(sig, sizeof sig, "No video  ·  %d dBm", se->dbm);
    else snprintf(sig, sizeof sig, "Not scanned");
    int sigw = tg_ui_text_width(ui, TG_FONT_SMALL, sig);
    tg_ui_text(ui, TG_FONT_SMALL, PX + PW - sigw - 18, fy + 8, sig, (se && se->hit) ? TG_UI_DOT_GREEN : C_MUTED);
}

static void draw(tg_ui *ui, const conf_t *c, const scan_t *sc, const list_t *l, const view_t *v)
{
    static char label[SCAN_MAX + 1][32], detail[SCAN_MAX + 1][48];
    static char status[64], search_detail[48], channel[16], more[24], hits_val[16];
    tg_ui_item items[SCAN_MAX + 4];
    int n = 0, sel = -1;

    if (sc->hits > 0) snprintf(hits_val, sizeof hits_val, "%d", sc->hits);
    else hits_val[0] = 0;

    if (c->mode || c->locked) snprintf(channel, sizeof channel, "%s%d", BANDS[c->band], c->channel + 1);
    else snprintf(channel, sizeof channel, "-");

    const tg_ui_tab tabs[NTABS] = {
        { .label = "Matrix",   .icon = TG_ICON_PICTURE, .dot = c->mode ? TG_UI_DOT_GREEN : 0 },
        { .label = "Detected", .icon = TG_ICON_SIGNAL,  .value = hits_val[0] ? hits_val : NULL },
        { .label = "Search",   .icon = TG_ICON_ROUTER,  .dot = v->searching >= 0 ? TG_UI_DOT_AMBER : 0, .value = "~13 s" },
    };
    const tg_ui_line live[2] = {
        { .label = "Mode",    .value = c->mode ? "Analog" : "O4", .dot = c->mode ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY },
        { .label = "Channel", .value = channel, .dot = c->mode ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY },
    };

    if (sc->n) snprintf(status, sizeof status, "%d with video  ·  %d scanned", sc->hits, sc->n);
    else snprintf(status, sizeof status, "No scan needed");

    const char *hint = "BACK  close";
    if (v->tab == TAB_MATRIX) {
        items[n++] = (tg_ui_item){ .label = "", .kind = TG_ITEM_NOTE };
        hint = v->focus == 1 ? "UP DOWN LEFT RIGHT  pick   ·   OK  tune   ·   BACK  close" : "BACK  close";
    } else if (v->tab == TAB_DETECTED) {
        items[n++] = (tg_ui_item){ .label = l->n ? "DETECTED CHANNELS" : sc->n ? "No video found in last scan" : "No scan results yet",
                                   .kind = l->n ? TG_ITEM_HEADER : TG_ITEM_NOTE };
        for (int i = 0; i < l->n; i++) {
            const ent_t *e = &l->row[i];
            snprintf(label[i], sizeof label[i], "%s%d  ·  %d MHz", BANDS[e->band], e->ch + 1, e->freq);
            if (e->unseen) snprintf(detail[i], sizeof detail[i], "Remembered  ·  not in last scan");
            else snprintf(detail[i], sizeof detail[i], "%s  ·  %d dBm", e->hit ? "Video" : "No video", e->dbm);
            const int mine = is_mine(c, e);
            items[n++] = (tg_ui_item){ .label = label[i], .detail = detail[i], .kind = TG_ITEM_ACTION,
                                       .dot = e->hit ? TG_UI_DOT_GREEN : TG_UI_DOT_GREY,
                                       .tag = mine ? (c->mode ? "on air" : "last") : NULL };
        }
        if (l->more) {
            snprintf(more, sizeof more, "%d more  ·  no video", l->more);
            items[n++] = (tg_ui_item){ .label = "All scanned channels", .detail = more, .kind = TG_ITEM_SUBMENU };
        }
        if (l->n > 0 || l->more > 0) sel = 1 + v->det_sel;
        hint = v->focus == 1 ? "LEFT  tabs   ·   BACK  close" : "BACK  close";
    } else {
        const char *scope = c->scan_bands ? "Common bands" : "All channels";
        if (v->searching >= 0) {
            snprintf(search_detail, sizeof search_detail, "%s  ·  %d s", scope, v->searching);
            items[n++] = (tg_ui_item){ .label = "Searching", .value = search_detail, .kind = TG_ITEM_LIVE,
                                       .icon = TG_ICON_SIGNAL, .level = v->searching % 5, .dot = TG_UI_DOT_AMBER };
            hint = "BACK  stop";
        } else {
            snprintf(search_detail, sizeof search_detail, "%s  ·  about 13 s", v->picture ? "Stops the picture" : scope);
            items[n++] = (tg_ui_item){ .label = sc->n ? "Search again" : "Search band",
                                       .detail = search_detail, .kind = TG_ITEM_ACTION };
            items[n++] = (tg_ui_item){ .label = "Scan scope", .value = scope, .kind = TG_ITEM_CHOICE,
                                       .detail = "Common bands (R F E B A) or all tunable channels" };
            sel = v->srch_sel;
            hint = v->focus == 1 ? "LEFT  tabs   ·   BACK  close" : "BACK  close";
        }
    }

    const tg_ui_screen screen = {
        .tabs = tabs, .ntabs = NTABS, .tab = v->tab, .focus = v->focus,
        .head = { .title = "Analog channels", .note = v->note, .note_failed = v->failed,
                  .status = v->note ? NULL : status },
        .live = live, .nlive = 2, .items = items, .n = n, .sel = sel,
        .hint = hint,
    };
    tg_ui_pane(ui, &screen);
    if (v->tab == TAB_MATRIX) draw_matrix_content(ui, c, sc, v);
    tg_ui_present(ui);
}

static int wait_search(tg_ui *ui, const char *scan_p, const conf_t *c, const scan_t *sc, const list_t *l, view_t *v)
{
    struct stat before;
    if (stat(scan_p, &before) != 0) memset(&before, 0, sizeof before);
    int64_t t0 = tgc_mono_ms();
    v->tab = TAB_SEARCH;
    v->focus = 1;
    v->searching = -1;
    for (;;) {
        int64_t gone = tgc_mono_ms() - t0;
        if ((int)(gone / 1000) != v->searching) {
            v->searching = (int)(gone / 1000);
            draw(ui, c, sc, l, v);
        }
        int k = tg_ui_key(ui, 200);
        if (k == TG_UI_EXIT || k == TG_UI_BACK) { v->searching = -1; return -1; }
        struct stat now;
        if (stat(scan_p, &now) == 0 &&
            (now.st_ino != before.st_ino || now.st_mtime != before.st_mtime ||
             now.st_size != before.st_size)) {
            v->searching = -1;
            return 0;
        }
        if (tgc_mono_ms() - t0 > SEARCH_WAIT_MS) { v->searching = -1; return 1; }
    }
}

/* Returns 0 if sent and saved, 1 if sent but saving conf failed, -1 if command was not sent. */
static int tune_channel(const char *cmd_p, const char *conf_p, int band, int ch, int freq, view_t *v)
{
    char line[48];
    snprintf(line, sizeof line, "set-mode analog band %s ch %d freq %d", BANDS[band], ch + 1, freq);
    if (cmd_append(cmd_p, line) != 0) {
        v->note = "Not sent";
        v->failed = 1;
        return -1;
    }
    char bstr[2], cstr[8], fstr[16], mstr[4], lstr[4];
    bstr[0] = BANDS[band][0]; bstr[1] = 0;
    snprintf(cstr, sizeof cstr, "%d", ch);
    snprintf(fstr, sizeof fstr, "%d", freq);
    snprintf(mstr, sizeof mstr, "1");
    snprintf(lstr, sizeof lstr, "1");
    const kv_t kv[] = {
        { "mode", mstr }, { "band", bstr }, { "channel", cstr },
        { "freq_mhz", fstr }, { "locked", lstr },
    };
    if (conf_write(conf_p, kv, 5) != 0) {
        tgc_log('W', "analog", "%s%d was not saved", BANDS[band], ch + 1);
        v->note = "Tuned, not saved";
        v->failed = 1;
        return 1;
    }
    tgc_log('I', "analog", "locked %s%d %d MHz", BANDS[band], ch + 1, freq);
    return 0;
}

static void toggle_scan_scope(const char *conf_p, conf_t *c, view_t *v)
{
    const int next = c->scan_bands ^ 1;
    const kv_t kv = { "scan_bands", next ? "1" : "0" };
    if (conf_write(conf_p, &kv, 1) == 0) {
        c->scan_bands = next;
    } else {
        v->note = "Scope not saved";
        v->failed = 1;
    }
}

static void clear_the_plane(const char *dir, const char *status_p)
{
    char p[TGC_PATH_MAX], t[512];
    tgc_join(p, sizeof p, dir, "list.lock");
    int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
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
    int entry_search = argc > 1 && !strcmp(argv[1], "--entry-search");
    char dir[TGC_PATH_MAX], conf_p[TGC_PATH_MAX], status_p[TGC_PATH_MAX], scan_p[TGC_PATH_MAX], cmd_p[TGC_PATH_MAX];
    tgc_path(dir, sizeof dir, TG_PATH_ANALOG_DIR);
    tgc_join(conf_p, sizeof conf_p, dir, "analog.conf");
    tgc_join(status_p, sizeof status_p, dir, "analog.status");
    tgc_join(scan_p, sizeof scan_p, dir, "scan-results.txt");
    tgc_join(cmd_p, sizeof cmd_p, dir, "analog.cmd");
    tgc_mkdirs(dir, 0755);

    static char text[16384];
    const int live = tgc_read(status_p, text, sizeof text) >= 0 && kv_int(text, "link", 0);
    clear_the_plane(dir, status_p);
    tg_ui *ui = tg_ui_open_popup("analog");
    if (!ui) return 1;

    conf_t c;
    long n = tgc_read(conf_p, text, sizeof text);
    conf_load(&c, n >= 0 ? text : "");
    status_t st = { .link = live, .armed = is_armed(dir) };
    scan_t sc;
    n = tgc_read(scan_p, text, sizeof text);
    scan_load(&sc, n >= 0 ? text : "");
    struct stat scan_st;
    const long age = stat(scan_p, &scan_st) == 0 ? (long)(time(NULL) - scan_st.st_mtime) : -1;

    list_t list;
    int expanded = 0;
    list_build(&list, &sc, &c, expanded);

    int searched = 0;
    int64_t confirm_until = 0;
    int declined = 0;
    const int picture = c.mode && st.link;
    view_t v = { .searching = -1, .picture = picture, .tab = TAB_MATRIX, .focus = 1 };
    matrix_init_cursor(&c, &v);

    if (entry_search) {
        searched = 1;
        const int wr = wait_search(ui, scan_p, &c, &sc, &list, &v);
        if (wr < 0) {
            declined = 1;
        } else if (wr == 0) {
            n = tgc_read(scan_p, text, sizeof text);
            scan_load(&sc, n >= 0 ? text : "");
            list_build(&list, &sc, &c, expanded);
            v.tab = sc.hits > 0 ? TAB_DETECTED : TAB_MATRIX;
            v.det_sel = 0;
        } else {
            v.tab = TAB_SEARCH;
            v.srch_sel = 0;
            v.note = "Search timed out";
            v.failed = 1;
        }
    } else {
        char setting[8];
        const int enabled = tgc_cfg_get("analog", "search_on_open", setting, sizeof setting) >= 0 && setting[0] == '1';
        if (search_on_open(enabled, &c, picture, st.armed, &sc, age)) {
            char line[24];
            snprintf(line, sizeof line, "search %s", c.scan_bands ? "common" : "all");
            if (cmd_append(cmd_p, line) == 0) {
                searched = 1;
                tgc_log('I', "analog", "search %s on open", c.scan_bands ? "common" : "all");
                const int wr = wait_search(ui, scan_p, &c, &sc, &list, &v);
                if (wr == 0) {
                    n = tgc_read(scan_p, text, sizeof text);
                    scan_load(&sc, n >= 0 ? text : "");
                    list_build(&list, &sc, &c, expanded);
                    v.tab = sc.hits > 0 ? TAB_DETECTED : TAB_MATRIX;
                    v.det_sel = 0;
                } else if (wr > 0) {
                    v.tab = TAB_SEARCH;
                    v.srch_sel = 0;
                    v.note = "Search timed out";
                    v.failed = 1;
                }
            }
        }
    }

    while (!declined) {
        draw(ui, &c, &sc, &list, &v);
        int k = tg_ui_key(ui, -1);
        v.note = NULL;
        v.failed = 0;
        if (k == TG_UI_EXIT || k == TG_UI_BACK) break;

        if (v.focus == 0) {
            /* Left rail navigation */
            if (k == TG_UI_UP) v.tab = (v.tab + NTABS - 1) % NTABS;
            else if (k == TG_UI_DOWN) v.tab = (v.tab + 1) % NTABS;
            else if (k == TG_UI_RIGHT || k == TG_UI_OK) {
                if (v.tab == TAB_DETECTED && list.n == 0 && list.more == 0) {
                    v.note = "No scan hits yet";
                } else {
                    v.focus = 1;
                }
            }
            continue;
        }

        if (v.tab == TAB_MATRIX) {
            if (v.mat_row == -1) {
                /* Top action bar */
                if (k == TG_UI_DOWN) {
                    v.mat_row = 0;
                    matrix_snap_tunable(v.page, &v.mat_row, &v.mat_col);
                } else if (k == TG_UI_LEFT) {
                    if (v.mat_top > 0) v.mat_top = 0;
                    else v.focus = 0;
                } else if (k == TG_UI_RIGHT) {
                    if (v.mat_top == 0) v.mat_top = 1;
                    else v.page ^= 1;
                } else if (k == TG_UI_OK) {
                    if (v.mat_top == 1) {
                        v.page ^= 1;
                    } else {
                        if (!(c.mode || c.locked)) {
                            v.note = "No channel yet";
                            continue;
                        }
                        const int tb = c.band, tc = c.channel;
                        const int tf = c.freq ? c.freq : (int)MHZ[tb][tc];
                        reload_conf(conf_p, &c, text, sizeof text);
                        st.armed = is_armed(dir);
                        if (st.armed) { v.note = "Refused: O4 armed"; v.failed = 1; continue; }
                        const int tr = tune_channel(cmd_p, conf_p, tb, tc, tf, &v);
                        if (tr >= 0) searched = 0;
                        if (tr == 0) {
                            tg_ui_close(ui);
                            return 0;
                        }
                    }
                }
            } else {
                /* 5x8 Band x Channel grid */
                if (k == TG_UI_UP) {
                    if (v.mat_row == 0) { v.mat_row = -1; v.mat_top = v.mat_col >= 5 ? 1 : 0; }
                    else {
                        for (int r = v.mat_row - 1; r >= 0; r--) {
                            v.mat_row = r;
                            matrix_snap_tunable(v.page, &v.mat_row, &v.mat_col);
                            break;
                        }
                    }
                } else if (k == TG_UI_DOWN) {
                    if (v.mat_row < 4) {
                        v.mat_row++;
                        matrix_snap_tunable(v.page, &v.mat_row, &v.mat_col);
                    }
                } else if (k == TG_UI_LEFT) {
                    int found = -1;
                    for (int col = v.mat_col - 1; col >= 0; col--)
                        if (tunable(PAGE_BANDS[v.page][v.mat_row], col)) { found = col; break; }
                    if (found >= 0) v.mat_col = found;
                    else v.focus = 0;   /* left edge enters the rail */
                } else if (k == TG_UI_RIGHT) {
                    for (int col = v.mat_col + 1; col < 8; col++)
                        if (tunable(PAGE_BANDS[v.page][v.mat_row], col)) { v.mat_col = col; break; }
                } else if (k == TG_UI_OK) {
                    reload_conf(conf_p, &c, text, sizeof text);
                    st.armed = is_armed(dir);
                    if (st.armed) { v.note = "Refused: O4 armed"; v.failed = 1; continue; }
                    const int b = PAGE_BANDS[v.page][v.mat_row], ch = v.mat_col;
                    if (!tunable(b, ch)) { v.note = "Out of radio range"; v.failed = 1; continue; }
                    const int tr = tune_channel(cmd_p, conf_p, b, ch, MHZ[b][ch], &v);
                    if (tr >= 0) searched = 0;
                    if (tr == 0) {
                        tg_ui_close(ui);
                        return 0;
                    }
                }
            }
        } else if (v.tab == TAB_DETECTED) {
            const int total = list.n + (list.more ? 1 : 0);
            if (k == TG_UI_LEFT) v.focus = 0;
            else if (k == TG_UI_UP && total > 0) v.det_sel = (v.det_sel + total - 1) % total;
            else if (k == TG_UI_DOWN && total > 0) v.det_sel = (v.det_sel + 1) % total;
            else if (k == TG_UI_OK && total > 0) {
                if (v.det_sel >= list.n) {
                    expanded = 1;
                    list_build(&list, &sc, &c, expanded);
                } else {
                    reload_conf(conf_p, &c, text, sizeof text);
                    st.armed = is_armed(dir);
                    if (st.armed) { v.note = "Refused: O4 armed"; v.failed = 1; continue; }
                    const ent_t *e = &list.row[v.det_sel];
                    const int tr = tune_channel(cmd_p, conf_p, e->band, e->ch, e->freq, &v);
                    if (tr >= 0) searched = 0;
                    if (tr == 0) {
                        tg_ui_close(ui);
                        return 0;
                    }
                }
            }
        } else if (v.tab == TAB_SEARCH) {
            if (k == TG_UI_LEFT) {
                if (v.srch_sel == 1) toggle_scan_scope(conf_p, &c, &v);
                else v.focus = 0;
            } else if (k == TG_UI_RIGHT && v.srch_sel == 1) {
                toggle_scan_scope(conf_p, &c, &v);
            } else if (k == TG_UI_UP || k == TG_UI_DOWN) {
                v.srch_sel ^= 1;
            } else if (k == TG_UI_OK) {
                if (v.srch_sel == 1) {
                    toggle_scan_scope(conf_p, &c, &v);
                } else {
                    reload_conf(conf_p, &c, text, sizeof text);
                    st.armed = is_armed(dir);
                    if (st.armed) { v.note = "Refused: O4 armed"; v.failed = 1; continue; }
                    int64_t now = tgc_mono_ms();
                    if (c.mode && st.link && confirm_until < now) {
                        confirm_until = now + CONFIRM_MS;
                        v.note = "On air: OK again";
                        continue;
                    }
                    confirm_until = 0;
                    const char *what = c.scan_bands ? "common" : "all";
                    char line[24];
                    snprintf(line, sizeof line, "search %s", what);
                    if (cmd_append(cmd_p, line) == 0) {
                        searched = 1;
                        tgc_log('I', "analog", "search %s requested", what);
                        const int wr = wait_search(ui, scan_p, &c, &sc, &list, &v);
                        if (wr < 0) break;
                        if (wr == 0) {
                            n = tgc_read(scan_p, text, sizeof text);
                            scan_load(&sc, n >= 0 ? text : "");
                            list_build(&list, &sc, &c, expanded);
                            v.tab = sc.hits > 0 ? TAB_DETECTED : TAB_MATRIX;
                            v.det_sel = 0;
                            tgc_log('I', "analog", "search done: %d channels, %d hits", sc.n, sc.hits);
                        } else {
                            v.tab = TAB_SEARCH;
                            v.srch_sel = 0;
                            v.note = "Search timed out";
                            v.failed = 1;
                            tgc_log('W', "analog", "search timed out");
                        }
                    } else {
                        v.note = "Not sent";
                        v.failed = 1;
                    }
                }
            }
        }
    }

    if (searched) {
        reload_conf(conf_p, &c, text, sizeof text);
        char line[48];
        if (c.mode)
            snprintf(line, sizeof line, "set-mode analog band %s ch %d freq %d",
                     BANDS[c.band], c.channel + 1, c.freq ? c.freq : (int)MHZ[c.band][c.channel]);
        else
            snprintf(line, sizeof line, "set-mode digital");
        int sent = -1;
        for (int i = 0; i < 3 && (sent = cmd_append(cmd_p, line)) != 0; i++) tgc_sleep_ms(100);
        if (sent != 0) {
            tgc_log('E', "analog", "the radio was not restored after the search: %s", line);
            v.note = "Radio not restored";
            v.failed = 1;
            draw(ui, &c, &sc, &list, &v);
            tg_ui_key(ui, 3000);
        }
    }
    tg_ui_close(ui);
    return 0;
}
