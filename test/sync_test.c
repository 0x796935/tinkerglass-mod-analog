// SPDX-License-Identifier: AGPL-3.0-or-later
/* The decoder's line and field flywheel on a synthetic NTSC signal whose timing is known exactly: after a fade into
 * pure noise, a transmitter restart at another phase, a radio pause and the setting switched off and on, every line
 * start lies on the camera's grid again and every line in its row. Off, the flywheel gives the old decoder. */
#include "../view/fm_cvbs_demod.c"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define FS 15360000.0
static const double PL = FS / 15734.2657;      /* samples a line */
static const double US = FS / 1e6;
static double n0 = 400.3;                       /* where the camera's line 0 begins (sync falling edge, 50 %) */
static fm_cvbs_demod_t d;
static long fed;                                /* stream position of the next sample */
static double phase;
static uint64_t rs = 88172645463325252ull;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static double urand(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (double)(rs >> 11) / 9007199254740992.0; }

/* frequency in radians a sample: blanking -0.65, sync 0.45 below, picture up to 1.1 above (as measured on our recordings) */
static double video(double n) {
    const double t = (n - n0) / PL;
    const long hl = (long)floor(2 * t);
    const long j = ((hl % 1050) + 1050) % 1050, fj = j % 525;
    const double x = (2 * t - (double)hl) * PL / 2 / US;           /* us into the half line */
    const int eq = fj < 6 || (fj >= 12 && fj < 18), broad = fj >= 6 && fj < 12, start = j % 2 == 0, normal = fj >= 18;
    if ((eq && x < 2.3) || (broad && x < 27.1) || (normal && start && x < 4.7)) return -0.65 - 0.45;
    const double lx = start ? x : x + PL / 2 / US;
    if (normal && fj >= 42 && lx > 10.9 && lx < 62.0) return -0.65 + 1.1 * (((int)((lx - 10.9) / 6.4) & 1) ? 0.3 : 0.8);
    return -0.65;
}

static int run(long n, int noise) {
    static uint8_t ph[2048];
    int fields = 0;
    while (n > 0) {
        const int k = n < 2048 ? (int)n : 2048;
        for (int i = 0; i < k; i++) {
            phase += video((double)(fed + i)) + 0.08 * (urand() + urand() + urand() - 1.5);
            ph[i] = noise ? (uint8_t)(urand() * 256) : (uint8_t)((long)lrint(phase * 256 / (2 * M_PI)) & 255);
        }
        fields += fm_cvbs_process_phase8(&d, ph, (uint32_t)k);
        fed += k;
        n -= k;
    }
    return fields;
}

/* The current line's start against the grid: horizontal error in samples, and its row against the camera's */
static double off_h;
static int off_v, have_off;
static void where(double *h, int *row) {
    const double s = (double)(fed - d.ph_pend_n - d.vb_len) + d.line_start - off_h;
    const long k = lround((s - n0) / PL);
    *h = s - (n0 + (double)k * PL);
    const long u = ((2 * k - 6) % 525 + 525) % 525;             /* half lines since the field's broad pulses */
    *row = (int)(((d.cur_line - (u + 1) / 2 - off_v) % 263 + 263 + 131) % 263) - 131;
}

/* For `ms`, every 2048 samples: the line start within 3 samples of the grid and, in the picture, in its row */
static int bad;
static void steady(double ms, const char *what) {
    long n = (long)(ms * FS / 1000);
    bad = 0;
    double worst = 0;
    while (n > 0) {
        run(2048, 0);
        n -= 2048;
        double h; int row;
        where(&h, &row);
        const int drawn = d.cur_line >= 20 && d.cur_line < 260;      /* the vertical interval is not drawn */
        if (fabs(h) > 3 || (drawn && row != 0)) bad++;
        if (fabs(h) > fabs(worst)) worst = h;
    }
    if (d.flywheel) CHECK(bad == 0, "%s: %d checks off the grid (worst %.1f samples)", what, bad, worst);
}

static void calibrate(void) {
    double hs = 0;
    off_h = 0; off_v = 0;
    double h; int row;
    for (int i = 0; i < 64; i++) {
        run(2048, 0);
        where(&h, &row);
        hs += h;
    }
    off_h = hs / 64;                    /* the decoder's line start lies a fixed distance after the 50 % point */
    where(&h, &row);
    off_v = row;                        /* and its line numbers a fixed distance from the camera's */
    have_off = 1;
}

static void scenario(int flywheel) {
    memset(&d, 0, sizeof d);
    fm_cvbs_init(&d, (uint32_t)FS, 1);
    d.flywheel = flywheel;
    fed = 0; phase = 0; n0 = 400.3; rs = 88172645463325252ull;
    run((long)(0.25 * FS), 0);
    if (flywheel) CHECK(d.hsync_locked && d.v_locked, "not locked after 250 ms of a clean picture");
    calibrate();
    steady(100, "clean");

    /* the signal gone for 60 ms: 3 or 4 fields go by, and the picture comes back in place */
    const int during = run((long)(0.060 * FS), 1);
    if (flywheel) CHECK(during == 3 || during == 4, "%d fields in a 60 ms fade", during);
    run((long)(0.017 * FS), 0);
    steady(150, "after a 60 ms fade");

    /* the transmitter restarts at another phase: taken within 8 fields */
    n0 = (double)fed + 123456.7;
    run((long)(0.135 * FS), 0);
    steady(150, "after a restart");

    /* a radio pause of 20 ms: the timing runs on across it */
    const long gap = (long)(0.020 * FS);
    const int in_gap = fm_cvbs_skip(&d, (uint32_t)gap);
    fed += gap;
    phase += 0;                         /* a pause loses samples, the transmitter goes on */
    for (long i = fed - gap; i < fed; i++) phase += video((double)i);
    CHECK(in_gap >= 1 && in_gap <= 2, "%d fields reported in a 20 ms pause", in_gap);
    run((long)(0.017 * FS), 0);
    steady(150, "after a pause");

    /* the setting switched off and on again while running */
    d.flywheel = !flywheel;
    run((long)(0.2 * FS), 0);
    d.flywheel = flywheel;
    run((long)(0.25 * FS), 0);
    steady(100, "after the setting was switched");
}

/* Half a second of noise before the transmitter is on: whatever the flywheel locked onto in it is given up */
static void starts_in_noise(void) {
    memset(&d, 0, sizeof d);
    fm_cvbs_init(&d, (uint32_t)FS, 1);
    fed = 0; phase = 0; rs = 1234567ull;
    run((long)(0.5 * FS), 1);
    n0 = (double)fed + 777.7;
    run((long)(0.3 * FS), 0);
    steady(150, "after starting in noise");
}

/* Gaps at the edges of a field: one ending before line 0 (cur_line below 0 after a field sync taken early) leaves
 * the buffer's write offset in it; one starting after the predicted field sync, before that field has ended,
 * keeps the field's phase */
static void field_edge_gaps(void) {
    static fm_cvbs_demod_t t;
    memset(&d, 0, sizeof d);
    fm_cvbs_init(&d, (uint32_t)FS, 1);
    fed = 0; phase = 0; n0 = 400.3; rs = 88172645463325252ull;
    run((long)(0.25 * FS), 0);
    calibrate();
    t = d; t.cur_line = -1;
    fm_cvbs_skip(&t, 200);
    CHECK(t.vb_len >= 0 && t.cur_line == -1, "a gap ending before line 0: vb_len %d, line %d", t.vb_len, t.cur_line);
    t = d; t.cur_line = -1;
    fm_cvbs_skip(&t, 2000);
    CHECK(t.vb_len >= 0 && t.cur_line >= 0, "a gap across line 0: vb_len %d, line %d", t.vb_len, t.cur_line);

    /* a clean field sync ends its field at once: this one is lost in noise, and the gap comes before the flywheel
     * ends the field */
    int found = 0, near = 0;
    for (long i = 0; i < (long)(0.1 * FS) / 16 && !found; i++) {
        run(16, near);
        const double pos = d.cur_line + (d.vb_len - d.line_start) / d.p_est, exp = d.vs_frac + d.v_len;
        near = near || (d.v_locked && pos > exp - 2.0 && pos < exp - 1.0);
        found = near && d.v_locked && pos > exp + 0.05 && pos < exp + CVBS_V_WIN;
    }
    CHECK(found, "no moment between a predicted field sync and its field's end");
    const double frac = fmod(d.vs_frac + d.v_len, 1.0);
    const long gap = (long)(0.003 * FS);
    const int fields = fm_cvbs_skip(&d, (uint32_t)gap);
    for (long i = fed; i < fed + gap; i++) phase += video((double)i);
    fed += gap;
    CHECK(fields == 1 && fabs(d.vs_frac - frac) < 1e-3, "a gap after a predicted field sync: %d fields, phase %.3f, not %.3f",
          fields, d.vs_frac, frac);
    run((long)(0.017 * FS), 0);
    steady(150, "after a gap at a field's end");
}

int main(void) {
    scenario(1);
    starts_in_noise();
    field_edge_gaps();
    scenario(0);                        /* the old decoder: runs through, its errors are not judged */
    if (fails) return 1;
    puts("sync: ok");
    return 0;
}
