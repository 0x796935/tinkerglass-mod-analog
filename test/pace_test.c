// SPDX-License-Identifier: AGPL-3.0-or-later
/* pace.h against a simulated panel, camera and radio, each with its own clock: from any phase the refresh ends up right
 * behind the rows and stays there for a flight, and the panel is not touched more than it must. */
#include <stdio.h>
#include <stdlib.h>
#include "../view/pace.h"

static int g_fails;
#define CHECK(c, ...) do { if (!(c)) { g_fails++; printf("FAIL %s:%d %s: ", __func__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)
static double rnd(void) { return rand() / (RAND_MAX + 1.0); }

typedef struct { int sets, late, off; double low, high, end; } result_t;
static double g_miss;                   /* every start is this much off */
static pace_t g_last;                   /* as the last flight left it */
static int g_goes_on;                   /* the next one begins with that: the camera was switched to another standard */
static double g_away = -1;              /* after half the time no picture for 4 s, then the camera's fields begin this much later */
/* skew: of the panel's clock against the radio's; known: what is thought of it; field: the camera's, true time */
static result_t fly(double phase, double skew, double known, double field, double jitter, int seconds) {
    pace_t p;
    pace_init(&p, known);
    if (g_goes_on) { p = g_last; pace_new(&p); p.set = 0; p.vsync = 0; }
    const double slow = 1 / (1 + skew);         /* the panel's us, the radio's being true */
    double vs = 1e6, f = vs + phase;
    result_t r = { 0, 0, 0, 1e9, -1e9, -1e9 };
    const int fields = (int)(seconds * 1e6 / field);
    for (int i = 0; i < fields; i++, f += field) {
        if (g_away >= 0 && i == fields / 2) { pace_new(&p); f += 240 * field + g_away; }
        while (vs < f) { pace_vsync(&p, vs + 20 + rnd() * 80); vs += pace_period(&p) * slow; }
        if (i == (int)(10e6 / field)) p.skew = skew;    /* known to 1 ppm by then, as measured */
        if (p.due) {
            pace_begin(&p);                     /* the next field does not wait for the panel */
            const double at = p.at;
            pace_set(&p);
            CHECK(p.h > 2950 && p.h < 4300 && p.v >= PACE_V_MIN && p.v <= PACE_V_MAX, "%d x %d", p.h, p.v);
            const double T = pace_period(&p) * slow;
            vs = at + ceil((f + 25000 - at) / T) * T + (rnd() - 0.3) * 1000 + g_miss;
            r.sets++;
            continue;                           /* the panel is off for a moment */
        }
        pace_begin(&p);
        double least = 1e9;
        const double T = pace_period(&p) * slow;
        for (int row = 0; row < PACE_ROWS; row += 72) {
            if ((i == 30 || (g_away >= 0 && i == fields / 2 + 180)) && row == 144) p.field = field;         /* known in the middle of one */
            const double t = f + row * (field > 18000 ? 17.067 : 14.124) + rnd() * jitter;
            pace_rows(&p, row, t);
            double w = fmod(vs + (PACE_BLANK + row) * pace_row(&p) * slow - t, T);
            if (w < 0) w += T;
            if (w > T * 0.8) w -= T;
            if (w < least) least = w;
        }
        pace_end(&p);
        if (i < 90 || !p.set) continue;
        if (least < r.low) r.low = least;
        if (least > r.high) r.high = least;
        if (i > fields - 600 && least > r.end) r.end = least;
        if (g_away < 0 || i < fields / 2 || i > fields - 600) r.late += least < 0;
    }
    r.off = p.off;
    g_last = p;
    return r;
}

int main(void) {
    const double NTSC = 1001e6 / 60000, PAL = 20000;
    for (int pal = 0; pal < 2; pal++) for (int k = 0; k < 12; k++) for (int d = -2; d <= 2; d++) {
        const double field = pal ? PAL : NTSC;
        const double ppm = d * 20e-6;
        /* a known skew: set once, good for ten minutes */
        result_t r = fly(k * field / 12, ppm, ppm, field * (1 + d * 13e-6), 500, 600);
        CHECK(r.sets == 1 && !r.late, "phase %d, %d: set %d times, %d late, %.0f..%.0f", k, d, r.sets, r.late, r.low, r.high);
        CHECK(r.high < 5000, "phase %d, %d: up to %.0f ahead", k, d, r.high);
        /* goggles that are new to it: at most once more */
        r = fly(k * field / 12, ppm, 0, field, 500, 300);
        CHECK(r.sets <= 2 && !r.off && r.late < 200, "phase %d, skew %.0f ppm: set %d times, %d late", k, ppm * 1e6, r.sets, r.late);
    }
    /* the skew from the frames' arrival: a guess is soon corrected, what is known stays, a gain change (a gap of unknown
     * length) does no harm */
    for (int d = -2; d <= 2; d++) {
        skew_t s, s2;
        skew_init(&s, 18e-6, SKEW_GUESS);
        skew_init(&s2, d * 20e-6, SKEW_KNOWN);
        double t = 5e6, at30 = 0, off = 0;
        for (int i = 0; i < 60 * 1879; i++) {
            const double us = 8176 / 15.36, late = 100 + rnd() * rnd() * 1000;
            t += us * (1 + d * 20e-6);
            if (i % 20000 == 19999) { t += 20000 + rnd() * 9000; skew_gap(&s); skew_gap(&s2); }
            skew_frame(&s, us, t + late); skew_frame(&s2, us, t + late);
            if (i == 30 * 1879) at30 = skew_now(&s);
            off = fmax(off, fabs(skew_now(&s2) - d * 20e-6));
        }
        CHECK(fabs(at30 - d * 20e-6) < 5e-6 && fabs(skew_now(&s) - d * 20e-6) < 2.5e-6 && off < 1e-6, "%d ppm: after 30 s %.1f, 60 s %.1f, known off by %.1f", d * 20, at30 * 1e6, skew_now(&s) * 1e6, off * 1e6);
    }
    /* a picture that begins half a period off, where too late and too early are the same */
    for (int k = 0; k < 200; k++) {
        const result_t r = fly(k * NTSC / 200, 18e-6, 18e-6, NTSC, 900, 10);
        CHECK(r.sets == 1 && !r.late && r.high < 2700, "phase %d: set %d times, %d late, %.0f..%.0f", k, r.sets, r.late, r.low, r.high);
    }
    for (int k = 0; k < 200; k++) {     /* PAL, with a panel that still runs at 59.94 Hz */
        const result_t r = fly(k * PAL / 200, 18e-6, 18e-6, PAL, 900, 10);
        CHECK(r.sets == 1 && !r.late && r.high < 2700, "PAL, phase %d: set %d times, %d late, %.0f..%.0f", k, r.sets, r.late, r.low, r.high);
    }
    for (int k = 0; k < 200; k++) {     /* switched from one to the other while it is shown */
        const double field = k & 1 ? PAL : NTSC;
        const result_t r = fly(k * field / 200, 18e-6, 18e-6, field, 900, 10);
        CHECK(r.sets == 1 && !r.late && r.high < 2700, "switched to %s, phase %d: set %d times, %d late, %.0f..%.0f", k & 1 ? "PAL" : "NTSC", k, r.sets, r.late, r.low, r.high);
        g_goes_on = 1;
    }
    g_goes_on = 0;
    /* a camera that warms up, as measured: where it ends is known after 3 s; one that is warm, or cools down, gets nothing */
    for (int d = -1; d <= 1; d++) for (int k = 0; k < 20; k++) {
        rate_t r = { 0 };
        double at = 0, before[2] = { 0, 0 }, field = 0, warm = 0;
        for (int i = 0; i < RATE_PAIRS + 12; i++) {
            const double now = at + (rnd() - 0.5) * 1.0 + (rnd() < 0.02 ? 976 : 0);
            if (i > 1) rate_pair(&r, now - before[0]);
            before[0] = before[1]; before[1] = now;
            at += 256255.0 * (1 - d * 12.5e-6 * exp(-(i / 59.94 + 1) / PACE_TAU));
        }
        CHECK(rate_now(&r, &field, &warm) && fabs(field / 256255.0 - 1) < 13e-6, "%.3f", field);
        const double left = d == 1 ? 12.5e-6 * exp(-2.6 / PACE_TAU) : 0;
        CHECK(fabs(warm - left) < 4e-6, "%d: %.1f ppm to go, not %.1f", d, warm * 1e6, left * 1e6);
    }
    /* the quad was switched off and on: its fields begin at another moment, and the panel follows, once. After a picture
     * that was only lost they do not, and the panel is left alone, wherever it was. */
    for (int k = 0; k < 100; k++) {
        g_away = k * NTSC / 100;
        result_t r = fly(4000, 18e-6, 18e-6, NTSC, 900, 60);
        CHECK(r.sets <= 2 && !r.off && !r.late && r.end < 3300, "back %.0f later: set %d times, %d late, %.0f ahead", g_away, r.sets, r.late, r.end);
        g_away = 0; g_miss = k * 40;
        r = fly(4000, 18e-6, 18e-6, NTSC, 900, 60);
        CHECK(r.sets == 1 && !r.late, "back as it was, %.0f: set %d times, %d late", g_miss, r.sets, r.late);
        g_miss = 0;
    }
    g_away = -1;
    /* a panel that never starts where it should must not blink for ever */
    g_miss = -3000;
    const result_t never = fly(4000, 18e-6, 18e-6, NTSC, 500, 120);
    CHECK(!pace_again(600, 1) && pace_again(1800, 1) && !pace_again(1800, 2) && pace_again(5000, 2) && pace_again(-7600, 3), "which starts are done again");
    CHECK(pace_same(7870 - 7771, 100, 16683) && pace_same(8670 + 8112, 100, 16683) && !pace_same(7870 + 600, 100, 16683) && !pace_same(100 + 8500, 100, 16683), "which starts were fast");
    CHECK(never.sets == PACE_SETS && never.off, "set %d times, off %d", never.sets, never.off);
    g_miss = 0;
    /* how far a start missed: one wait that returned at once, a late wake-up and the period do not matter */
    double t[7] = { 500000 + 16683, 500040 + 2 * 16683, 500020 + 3 * 16683, 500900 + 4 * 16683, 503000, 500030 + 6 * 16683, 500010 + 7 * 16683 };
    CHECK(fabs(pace_missed(500000 - 40 * 16683 + 7600, 16683, t, 7) + 7570) < 50, "%.0f", t[3]);
    /* cameras without interlace: 262 or 263 lines in every field */
    for (int l = 262; l <= 263; l++) {
        const result_t r = fly(5000, 18e-6, 18e-6, NTSC * l / 262.5, 500, 300);
        CHECK(r.sets == 1 && !r.late, "%d lines: set %d times, %d late, %.0f..%.0f", l, r.sets, r.late, r.low, r.high);
    }
    /* one late wake-up is not a new rhythm, after a long silence it starts anew */
    pace_t p;
    pace_init(&p, 0);
    pace_vsync(&p, 1e6);
    pace_vsync(&p, 1e6 + pace_period(&p) + 300);
    CHECK(fabs(p.vsync - 1e6 - pace_period(&p)) < 20, "%.0f", p.vsync - 1e6 - pace_period(&p));
    pace_vsync(&p, 9e6);
    CHECK(p.vsync == 9e6, "%.0f", p.vsync);
    if (g_fails) printf("%d failed\n", g_fails); else printf("ok\n");
    return g_fails != 0;
}
