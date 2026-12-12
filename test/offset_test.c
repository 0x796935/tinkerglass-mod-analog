// SPDX-License-Identifier: AGPL-3.0-or-later
/* offset.c after a change of gain: the offset jumps, and offset_regain lets it be learnt again within a few blocks
 * where the slow tracking alone would still take most of the old one out. FM phases of a smooth synthetic picture. */
#include "../view/offset.c"
#include <stdio.h>

#define N 8176                          /* samples of a frame */
#define LINE 976                        /* samples of a line at 15.36 MHz */
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

static double g_phase;
static unsigned g_t, g_rng = 1;

static double noise(void) {
    g_rng = g_rng * 1103515245u + 12345u;
    return ((g_rng >> 8) / 16777216.0 - 0.5) * 0.02;
}

/* a block of phase bytes with the offset (re, im) as a part of the signal's amplitude; d: what offset.c holds */
static void block(double re, double im, float d[2]) {
    uint8_t ph[N];
    for (int k = 0; k < N; k++, g_t++) {
        const double x = (double)(g_t % LINE) / LINE;
        g_phase += 0.9 + 0.6 * x + 0.3 * sin(2 * M_PI * 3 * x);    /* rad a sample: a ramp with a ripple, a line long */
        const double i = cos(g_phase) + re + noise(), q = sin(g_phase) + im + noise();
        ph[k] = (uint8_t)(int)lrint(atan2(q, i) * 256 / (2 * M_PI));
    }
    offset_remove(ph, N, 0, 1, d);
}

static double off_by(const float d[2], double re, double im) { return hypot(d[0] - re, d[1] - im); }

/* blocks after a jump from (0.15, -0.05) to (-0.10, 0.12); how far from the new offset it then is */
static double after_jump(int regain, int blocks) {
    float d[2];
    offset_forget(0);
    for (int b = 0; b < 300; b++) block(0.15, -0.05, d);
    CHECK(off_by(d, 0.15, -0.05) < 0.02, "learnt (%.3f, %.3f)", d[0], d[1]);
    if (regain) offset_regain();
    for (int b = 0; b < blocks; b++) block(-0.10, 0.12, d);
    return off_by(d, -0.10, 0.12);
}

int main(void) {
    const double with = after_jump(1, 16), without = after_jump(0, 16);
    CHECK(with < 0.03, "16 blocks after offset_regain still %.3f off", with);
    CHECK(without > 0.15, "without offset_regain only %.3f off: the test no longer shows anything", without);
    printf("16 blocks after a jump: %.3f off with offset_regain, %.3f without\n", with, without);
    return fails != 0;
}
