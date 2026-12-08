// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../view/fm_cvbs_demod.c"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FS      15360000.0
#define FSC     (1e6 * 315.0 / 88.0)
#define LINE    (227.5 / FSC)
#define FIELD   (262.5 * LINE)
#define FIELDS  26
#define WARM    10
#define Y0      8
#define Y1      232

static fm_cvbs_demod_t d;
static uint32_t rng = 0x2468ace1u;
static double gauss(void) {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    const double u1 = ((rng & 0xffffff) + 1) / 16777217.0;
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return sqrt(-2 * log(u1)) * cos(2 * M_PI * (rng & 0xffffff) / 16777216.0);
}

/* Composite level in IRE at time t: sync, a burst of `burst` x 20 IRE peak, and a flat colour of
 * `chroma` x the burst's amplitude. */
static double composite(double t, double burst, double chroma) {
    const double tf = fmod(t, FIELD), h = fmod(t, LINE), us = h * 1e6, wt = 2 * M_PI * FSC * t;
    if (tf < 3 * LINE) return fmod(tf, LINE / 2) < 27.1e-6 ? -40 : 0;
    if (us < 4.7) return -40;
    if (us > 5.6 && us < 7.8) return -20 * burst * cos(wt);
    if (tf < 20 * LINE || us < 10.5 || us > 62) return 0;
    return 45 + 20 * burst * chroma * cos(wt + 2.2);
}

/* The picture of the last FIELDS - WARM fields, 80 pixels in the middle of each row averaged */
static void run(double burst, double chroma, double sigma, int (*px)[240][3]) {
    fm_cvbs_init(&d, 15360000, 1);
    static uint8_t buf[4096];
    double phase = 0;
    int field = 0;
    for (long n = 0; field < FIELDS; ) {
        for (int i = 0; i < 4096; i++, n++) {
            phase += -0.3 + 0.858 / 40 * composite(n / FS, burst, chroma);
            buf[i] = (uint8_t)(int)lround((phase + sigma * gauss()) * 256 / (2 * M_PI));
        }
        if (fm_cvbs_process_phase8(&d, buf, 4096) > 0) {
            if (field >= WARM)
                for (int y = 0; y < 240; y++) {
                    int sum[3] = { 0, 0, 0 };
                    for (int x = 280; x < 360; x++) {
                        const uint32_t p = d.fb[y * CVBS_OUT_W + x];
                        sum[0] += (p >> 16) & 255; sum[1] += (p >> 8) & 255; sum[2] += p & 255;
                    }
                    for (int c = 0; c < 3; c++) px[field - WARM][y][c] = sum[c] / 80;
                }
            field++;
        }
    }
}

static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

static int px[FIELDS - WARM][240][3];

/* Share of rows, per tenth of the picture, that `ok` accepts */
static double worst_tenth(int (*ok)(const int *, const int *), const int *ref) {
    double worst = 1;
    for (int t = 0; t < 10; t++) {
        int n = 0, g = 0;
        for (int f = 0; f < FIELDS - WARM; f++)
            for (int y = Y0 + (Y1 - Y0) * t / 10; y < Y0 + (Y1 - Y0) * (t + 1) / 10; y++, n++) g += ok(px[f][y], ref);
        if ((double)g / n < worst) worst = (double)g / n;
    }
    return worst;
}
static int near_ref(const int *p, const int *r) { return abs(p[0] - r[0]) <= 16 && abs(p[1] - r[1]) <= 16 && abs(p[2] - r[2]) <= 16; }
/* Colour is on: the red-blue difference of the reference's sign and at least half its size. Chroma noise on a
 * weak burst moves a row around that, only a killed row is far from it. */
static int coloured(const int *p, const int *r) { const int dr = r[0] - r[2], dp = p[0] - p[2]; return dr > 0 ? dp * 2 >= dr : dp * 2 <= dr; }
static int grey(const int *p, const int *r) { (void)r; return abs(p[0] - p[1]) <= 8 && abs(p[1] - p[2]) <= 8; }

int main(void) {
    int ref[3];
    run(1.0, 1.5, 0.05, px);
    for (int c = 0; c < 3; c++) {
        int v[(FIELDS - WARM) * (Y1 - Y0)], k = 0;
        for (int f = 0; f < FIELDS - WARM; f++) for (int y = Y0; y < Y1; y++) v[k++] = px[f][y][c];
        qsort(v, (size_t)k, sizeof *v, cmp);
        ref[c] = v[k / 2];
    }
    CHECK(abs(ref[0] - ref[2]) > 40, "the reference is a saturated colour: %d %d %d", ref[0], ref[1], ref[2]);
    printf("reference colour %d %d %d, nominal burst: worst tenth %.3f\n", ref[0], ref[1], ref[2], worst_tenth(near_ref, ref));
    CHECK(worst_tenth(near_ref, ref) >= 0.97, "nominal burst: %.3f", worst_tenth(near_ref, ref));

    static const double weak[] = { 0.55, 0.40, 0.35 };
    for (unsigned i = 0; i < sizeof weak / sizeof *weak; i++) {
        run(weak[i], 1.5, 0.05, px);
        const double w = worst_tenth(coloured, ref);
        printf("burst %.2fx nominal: share of rows in colour, worst tenth %.3f\n", weak[i], w);
        CHECK(w >= 0.97, "burst %.2fx: colour only on %.3f of the rows of the worst tenth", weak[i], w);
    }
    static const double noise[] = { 0.05, 0.12 };
    for (unsigned i = 0; i < sizeof noise / sizeof *noise; i++) {
        run(0.0, 0.0, noise[i], px);
        const double w = worst_tenth(grey, ref);
        printf("no burst, phase noise %.2f rad: grey rows, worst tenth %.3f\n", noise[i], w);
        CHECK(w >= 0.97, "no burst, noise %.2f: only %.3f of the rows grey", noise[i], w);
    }
    return fails ? 1 : 0;
}
