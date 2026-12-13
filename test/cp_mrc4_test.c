// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../hook/cp_mrc4.h"
#include "../view/fastgain.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t rng = 0x12345678u;
static double urand(void) { rng = rng * 1664525u + 1013904223u; return (rng >> 8) / 16777216.0; }
static double grand(void) {
    const double u1 = urand() + 1e-12, u2 = urand();
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

static int8_t clamp8(double v) {
    int x = (int)lrint(v);
    if (x > 127) x = 127;
    if (x < -128) x = -128;
    return (int8_t)x;
}

static uint32_t pack4(int8_t a, int8_t b, int8_t c, int8_t d) {
    return (uint32_t)(uint8_t)a | ((uint32_t)(uint8_t)b << 8)
         | ((uint32_t)(uint8_t)c << 16) | ((uint32_t)(uint8_t)d << 24);
}

/* Circular phase error RMS (in 1/256 turn) of a constant-frequency tone */
static double tone_rms(const uint8_t *ph, int n, double step)
{
    double sc = 0, ss = 0;
    for (int k = 0; k < n; k++) {
        const double d = (ph[k] - step * k) * (6.283185307179586 / 256.0);
        sc += cos(d); ss += sin(d);
    }
    const double base = atan2(ss, sc) * (256.0 / 6.283185307179586);
    double e2 = 0;
    for (int k = 0; k < n; k++) {
        double d = fmod(fmod(ph[k] - (base + step * k), 256.0) + 384.0, 256.0) - 128.0;
        e2 += d * d;
    }
    return sqrt(e2 / n);
}

int main(void)
{
    uint8_t lut[CP_LUT_SIZE];
    cp_build_lut2k(lut);

    /* ---- 2 KiB LUT phase accuracy across full circle ---- */
    double max_err = 0, sum_e2 = 0;
    int count = 0;
    for (int deg = 0; deg < 360; deg++) {
        const double rad = deg * (6.283185307179586 / 360.0);
        const int32_t yi = (int32_t)lrint(2000.0 * cos(rad));
        const int32_t yq = (int32_t)lrint(2000.0 * sin(rad));
        const uint8_t got = cp_phase_lut(yi, yq, lut);
        const double want = fmod(deg * 256.0 / 360.0 + 256.0, 256.0);
        double err = fabs(fmod(got - want + 384.0, 256.0) - 128.0);
        if (err > max_err) max_err = err;
        sum_e2 += err * err;
        count++;
    }
    const double rms_lut = sqrt(sum_e2 / count);
    CHECK(max_err <= 2.0 && rms_lut < 0.8);

    /* ---- 4 equal antennas with arbitrary phase offsets -> ~6 dB SNR gain ---- */
    enum { N = 4096 };
    static uint32_t buf[N * 4];
    static uint8_t out_cp[N], out_one[N];
    const double amp[4] = { 40.0, 40.0, 40.0, 40.0 };
    const double off[4] = { 0.0, 1.1, -2.2, 2.7 };
    const double noise = 14.0;
    const double step = 3.0; /* 3/256 turn per sample */

    for (int k = 0; k < N; k++) {
        const double phi = k * step * (6.283185307179586 / 256.0);
        int8_t s[8];
        for (int a = 0; a < 4; a++) {
            s[2 * a]     = clamp8(amp[a] * cos(phi + off[a]) + noise * grand());
            s[2 * a + 1] = clamp8(amp[a] * sin(phi + off[a]) + noise * grand());
        }
        buf[2 * k]     = pack4(s[0], s[1], s[2], s[3]);
        buf[2 * k + 1] = pack4(s[4], s[5], s[6], s[7]);
        out_one[k] = cp_phase_lut(s[0], s[1], lut);
    }

    cp_mrc4_t m;
    cp_mrc4_reset(&m);
    uint32_t full = 0, looked = 0;
    /* Warm up weights on first call, measure on second */
    (void)cp_mrc4_run(&m, buf, N, 2u, 0u, 0, 1, FG_TOP >> 4, lut, out_cp, &full, &looked);
    const uint32_t pk = cp_mrc4_run(&m, buf, N, 2u, 0u, 0, 1, FG_TOP >> 4, lut, out_cp, &full, &looked);
    const double rms_one = tone_rms(out_one, N, step);
    const double rms_four = tone_rms(out_cp, N, step);
    const double gain_db = 20.0 * log10(rms_one / rms_four);
    CHECK(gain_db > 5.0 && gain_db < 7.0);
    CHECK(pk > 0u && looked == (N / 32u) * 8u);

    /* ---- 1 strong antenna + 3 noise-only antennas -> no degradation ---- */
    for (int k = 0; k < N; k++) {
        const double phi = k * step * (6.283185307179586 / 256.0);
        int8_t s[8];
        s[0] = clamp8(50.0 * cos(phi) + noise * grand());
        s[1] = clamp8(50.0 * sin(phi) + noise * grand());
        for (int a = 1; a < 4; a++) {
            s[2 * a]     = clamp8(noise * grand());
            s[2 * a + 1] = clamp8(noise * grand());
        }
        buf[2 * k]     = pack4(s[0], s[1], s[2], s[3]);
        buf[2 * k + 1] = pack4(s[4], s[5], s[6], s[7]);
        out_one[k] = cp_phase_lut(s[0], s[1], lut);
    }
    cp_mrc4_reset(&m);
    (void)cp_mrc4_run(&m, buf, N, 2u, 0u, 0, 1, FG_TOP >> 4, lut, out_cp, NULL, NULL);
    (void)cp_mrc4_run(&m, buf, N, 2u, 0u, 0, 1, FG_TOP >> 4, lut, out_cp, NULL, NULL);
    const double rms_s1 = tone_rms(out_one, N, step);
    const double rms_s4 = tone_rms(out_cp, N, step);
    CHECK(rms_s4 <= rms_s1 * 1.12);

    /* ---- stride 4 (20 MHz shadd8) + LPF ---- */
    for (int k = 0; k < N; k++) {
        const double phi = k * step * (6.283185307179586 / 256.0);
        int8_t s[8];
        for (int a = 0; a < 4; a++) {
            s[2 * a]     = clamp8(40.0 * cos(phi + off[a]));
            s[2 * a + 1] = clamp8(40.0 * sin(phi + off[a]));
        }
        const uint32_t w0 = pack4(s[0], s[1], s[2], s[3]);
        const uint32_t w1 = pack4(s[4], s[5], s[6], s[7]);
        buf[4 * k] = w0; buf[4 * k + 1] = w1;
        buf[4 * k + 2] = w0; buf[4 * k + 3] = w1;
    }
    cp_mrc4_reset(&m);
    (void)cp_mrc4_run(&m, buf, N, 4u, 3u, 1, 1, FG_TOP >> 4, lut, out_cp, NULL, NULL);
    CHECK(tone_rms(out_cp + 16, N - 16, step) < 1.5);

    if (fails) return 1;
    printf("cp_mrc4: ok (lut max %.2f rms %.2f, 4-ant gain %.2f dB)\n", max_err, rms_lut, gain_db);
    return 0;
}
