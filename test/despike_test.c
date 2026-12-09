// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../view/fm_cvbs_demod.c"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FS     15360000.0
#define FSC    (1e6 * 315.0 / 88.0)
#define LINE   (227.5 / FSC)
#define FIELD  (262.5 * LINE)
#define FIELDS 22
#define WARM   8

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

static fm_cvbs_demod_t d;
static uint32_t rng = 0x13579bdfu;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* ---- the kernel on its own ---- */
#define N 4096
static int16_t raw[N], got[N];

static void smooth(void) {
    for (int i = 0; i < N; i++) raw[i] = (int16_t)lround(6000 * sin(i * 0.02) + 3000 * sin(i * 0.31));
}

static void run_blocks(const int *sizes) {
    fm_cvbs_init(&d, 15360000, 1);
    memcpy(got, raw, sizeof raw);
    int pos = 0;
    for (int k = 0; pos < N; k++) {
        int n = sizes[k % 3];
        if (pos + n > N) n = N - pos;
        despike_q13(&d, got + pos, n, pos + n < N ? got + pos + n : NULL);
        pos += n;
    }
}

static void kernel(void) {
    static const int plans[][3] = { { 256, 256, 256 }, { 16, 48, 256 }, { 21, 7, 133 }, { 2, 3, 5 } };
    for (unsigned p = 0; p < sizeof plans / sizeof *plans; p++) {
        smooth();
        int spikes[40], ns = 0;
        for (int i = 50; i < N - 50 && ns < 40; i += 97 + (int)(rnd() % 40)) {
            raw[i] = (int16_t)(raw[i] + ((rnd() & 1) ? 16000 : -16000));
            spikes[ns++] = i;
        }
        run_blocks(plans[p]);
        int bad = 0, kept = 0;
        for (int s = 0; s < ns; s++) {
            const int i = spikes[s];
            if (got[i] != (raw[i - 1] + raw[i + 1]) >> 1) { bad++; }
        }
        for (int i = 0; i < N; i++) {
            int is_spike = 0;
            for (int s = 0; s < ns; s++) is_spike |= spikes[s] == i;
            kept += !is_spike && got[i] != raw[i];
        }
        uint32_t crc = 0;
        for (int i = 0; i < N; i++) crc = crc * 31u + (uint16_t)got[i];
        printf("plan %u: %d spikes, checksum %08x\n", p, ns, crc);
        CHECK(ns > 20, "plan %u: %d spikes", p, ns);
        CHECK(bad == 0, "plan %u: %d of %d spikes not replaced by the neighbours' mean", p, bad, ns);
        CHECK(kept == 0, "plan %u: %d samples that were no spike were changed", p, kept);
    }

    smooth();
    for (int i = 0; i < N; i++) raw[i] = i < N / 2 ? -2000 : 6000;
    run_blocks((int[]){ 256, 256, 256 });
    CHECK(!memcmp(raw, got, sizeof raw), "a sharp step of 1 rad was changed");

    for (int i = 0; i < N; i++) raw[i] = i < N / 2 ? -9000 : 12000;
    run_blocks((int[]){ 256, 256, 256 });
    CHECK(!memcmp(raw, got, sizeof raw), "a monotonic edge of 2.6 rad was changed");

    smooth();
    raw[255] = 20000;
    run_blocks((int[]){ 256, 256, 256 });
    CHECK(got[255] == (raw[254] + raw[256]) >> 1, "a spike on the last sample of a block: the next block's first sample decides");

    smooth();
    raw[N - 1] = 20000;
    run_blocks((int[]){ 256, 256, 256 });
    CHECK(got[N - 1] == 20000, "the last sample of a call has no successor and stays");

    smooth();
    raw[0] = 20000;
    fm_cvbs_init(&d, 15360000, 1);
    memcpy(got, raw, sizeof raw);
    despike_q13(&d, got, 256, NULL);
    CHECK(got[0] == 20000, "nothing before the first block to judge its first sample by");

    smooth();
    raw[256] = -20000;
    run_blocks((int[]){ 256, 256, 256 });
    CHECK(got[256] == (raw[255] + raw[257]) >> 1, "the first sample of a block follows the previous block's last: %d", got[256]);

    smooth();
    raw[100] = 20000;
    fm_cvbs_init(&d, 15360000, 1);
    d.despike = 0;
    memcpy(got, raw, sizeof raw);
    despike_q13(&d, got, 256, NULL);
    CHECK(!memcmp(raw, got, sizeof raw), "despike = 0 must leave the samples alone");
}

/* ---- the decoder, over the phase byte stream ---- */
static double composite(double t) {
    const double tf = fmod(t, FIELD), h = fmod(t, LINE), us = h * 1e6, wt = 2 * M_PI * FSC * t;
    if (tf < 3 * LINE) return fmod(tf, LINE / 2) < 27.1e-6 ? -40 : 0;
    if (us < 4.7) return -40;
    if (us > 5.6 && us < 7.8) return -20 * cos(wt);
    if (tf < 20 * LINE || us < 10.5 || us > 62) return 0;
    return ((int)(us / 4) & 1) ? 70 : 20;
}

static uint8_t lum[FIELDS][240][640];

/* `clicks`: a phase step of 2.1 to 2.8 rad (a whole number of bytes, so that the quantisation stays what it
 * is without clicks), either sign, about every `clicks` samples: one sample of frequency. Only in the picture
 * part of a line: the mean of two neighbours is no replacement for a sample of the subcarrier burst, so a click
 * there still costs the line its burst, with or without this filter. */
static void decode(int clicks, int despike) {
    fm_cvbs_init(&d, 15360000, 1);
    d.despike = despike;
    static uint8_t buf[4096];
    double phase = 0;
    int field = 0, offset = 0;
    rng = 0x2468ace1u;
    for (long n = 0; field < FIELDS;) {
        for (int i = 0; i < 4096; i++, n++) {
            phase += -0.3 + 0.858 / 40 * composite(n / FS);
            if (clicks && rnd() % (uint32_t)clicks == 0 && fmod(n / FS, LINE) * 1e6 > 12 && fmod(n / FS, LINE) * 1e6 < 60) offset += (rnd() & 1 ? 1 : -1) * (85 + (int)(rnd() % 36));
            buf[i] = (uint8_t)((int)lround(phase * 256 / (2 * M_PI)) + offset);
        }
        if (fm_cvbs_process_phase8(&d, buf, 4096) > 0) {
            for (int y = 0; y < 240; y++)
                for (int x = 0; x < 640; x++) lum[field][y][x] = (uint8_t)(d.fb[y * CVBS_OUT_W + x] >> 8 & 255);
            field++;
        }
    }
}

static uint8_t clean[FIELDS][240][640];

/* Pixels of the last fields that differ from the clean picture by more than 8 of 255, per field */
static double visible(void) {
    long n = 0;
    for (int f = WARM; f < FIELDS; f++)
        for (int y = 16; y < 230; y++)
            for (int x = 40; x < 600; x++) n += abs(lum[f][y][x] - clean[f][y][x]) > 8;
    return (double)n / (FIELDS - WARM);
}

static void phase_blocks(void) {
    static fm_cvbs_demod_t ref;
    uint8_t p[CVBS_BLOCK + 1];
    int16_t want[CVBS_BLOCK + 1], actual[CVBS_BLOCK + 1], nx;
    for (int n = 16; n <= CVBS_BLOCK; n += 16) {
        for (int variant = 0; variant < 16; variant++) {
            for (int i = 0; i <= n; i++) p[i] = (uint8_t)rnd();
            d.despike = ref.despike = variant & 1;
            d.invert_fm = ref.invert_fm = (variant >> 1) & 1;
            d.spk_have = ref.spk_have = (variant >> 2) & 1;
            d.spk_prev = ref.spk_prev = (int16_t)rnd();
            d.ph_prev = ref.ph_prev = (uint8_t)rnd();
            const uint8_t *next = (variant & 8) ? p + n : NULL;
            disc_phase8(p, n, ref.invert_fm, &ref.ph_prev, want);
            despike_q13(&ref, want, n, phase8_ahead(&ref, ref.ph_prev, next, next != NULL, &nx));
            phase8_block(&d, p, n, next, actual);
            CHECK(!memcmp(want, actual, n * sizeof *actual) && ref.spk_have == d.spk_have &&
                  ref.spk_prev == d.spk_prev && ref.ph_prev == d.ph_prev, "block %d variant %d", n, variant);
        }
    }
}

int main(void) {
    phase_blocks();
    kernel();

    decode(0, 0);
    memcpy(clean, lum, sizeof clean);
    decode(0, 1);
    const double fp = visible();
    printf("clean signal, despike on vs off: pixels off by more than 8 per field: %.1f\n", fp);
    CHECK(fp == 0, "despiking changed %.1f pixels per field of a clean picture", fp);

    decode(2000, 0);
    const double off = visible();
    decode(2000, 1);
    const double on = visible();
    printf("a click every 2000 samples: pixels off by more than 8 per field: %.1f without, %.1f with\n", off, on);
    CHECK(off > 100, "the clicks must be visible without the filter: %.1f", off);
    CHECK(on < off * 0.1, "despiking left %.1f of %.1f", on, off);
    return fails ? 1 : 0;
}
