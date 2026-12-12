// SPDX-License-Identifier: AGPL-3.0-or-later
/* picture.c on the host; the same file built for aarch64 checks the NEON paths against the
 * numbers printed by the C ones (the last line is a checksum of all pictures). */
#include "../view/picture.c"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

static field_t f;
static scaler_t s;
static uint32_t argb[FIELD_H * FIELD_W];
static uint8_t out[1536 * PIC_H * 3 / 2];
#define Y(row, x)  out[(row) * 1536 + (x)]
#define UV(row, x) out[(PIC_H + (row)) * 1536 + (x)]

static void scale(void) {
    picture_begin(&s, &f);
    picture_across(&s, &f, 0, f.h);
    picture_down(&s, &f, out, out + 1536 * PIC_H, 1536, 0, PIC_H);
}
static void fill(uint32_t c) { for (int i = 0; i < FIELD_H * FIELD_W; i++) argb[i] = c; }

/* A field of one grey; lines [from, to) are torn: white, and the decoder says noise */
static void torn_field(calm_t *m, int lower, int grey, int from, int to, int noise) {
    f.h = 240; f.lower = lower;
    memset(f.c, 128, sizeof f.c);
    memset(f.noise, 0, sizeof f.noise);
    for (int l = 0; l < 240; l++) memset(f.y[l], l >= from && l < to ? 235 : grey, FIELD_W);
    for (int l = from; l < to; l++) f.noise[l] = (uint8_t)noise;
    for (int l = 0; l < 240; l += 8) field_calm(m, &f, l, l + 8);
}
static int white(void) { int n = 0; for (int l = 0; l < 240; l++) n += f.y[l][300] > 200; return n; }

static void bursts(void) {
    static calm_t m;
    torn_field(&m, 0, 60, 100, 106, 9);
    CHECK(white() == 6, "the first field has nothing to hold: %d", white());
    for (int i = 0; i < 4; i++) torn_field(&m, i & 1, 60, 0, 0, 0);
    torn_field(&m, 0, 120, 100, 106, 9);
    CHECK(white() == 0, "a burst is hidden: %d", white());
    CHECK(f.y[103][300] == 60 && f.y[106][300] == 60, "by the line of a frame ago, and the line after it: %d %d", f.y[103][300], f.y[106][300]);
    CHECK(f.y[99][300] == 120 && f.y[107][300] == 120, "the lines around it are today's: %d %d", f.y[99][300], f.y[107][300]);
    torn_field(&m, 0, 120, 100, 106, 9);
    CHECK(white() == 0, "a second time: %d", white());
    torn_field(&m, 0, 120, 100, 106, 9);
    CHECK(white() == 6, "not a third time, nothing is held for long: %d", white());
    for (int i = 0; i < 4; i++) torn_field(&m, i & 1, 120, 0, 0, 0);
    torn_field(&m, 0, 120, 100, 106, BURST_BEGIN - 1);
    CHECK(white() == 6, "a bright spot stays: %d", white());
    /* a weak transmitter: noise everywhere. Once it is, nothing is held */
    for (int i = 0; i < 8; i++) torn_field(&m, i & 1, 120, 0, 0, 0);
    torn_field(&m, 0, 120, 0, 240, 9);
    CHECK(white() >= 240 - BURST_LINES * 5 / 4, "the snow comes through at once: %d", white());
    torn_field(&m, 1, 120, 0, 240, 9);
    CHECK(white() == 240, "and then all of it: %d", white());
}

int main(void) {
    picture_init();
    uint32_t sum = 2166136261u;

    static const struct { uint32_t c; int y, u, v; } flat[] = {
        { 0xff000000, 16, 128, 128 }, { 0xffffffff, 235, 128, 128 }, { 0xffff0000, 63, 102, 240 },
        { 0xff00ff00, 172, 42, 26 }, { 0xff0000ff, 32, 240, 118 } };
    for (unsigned i = 0; i < sizeof flat / sizeof *flat; i++) {
        fill(flat[i].c); f.h = 240; field_lines_from_argb(&f, argb, 0, 240); f.lower = i & 1; scale();
        int ok = 1;
        for (int r = 0; r < PIC_H; r++) for (int x = 0; x < PIC_W; x++) ok &= abs(Y(r, x) - flat[i].y) <= 1;
        for (int r = 0; r < PIC_H / 2; r++) for (int x = 0; x < PIC_W; x += 2)
            ok &= abs(UV(r, x) - flat[i].u) <= 1 && abs(UV(r, x + 1) - flat[i].v) <= 1;
        CHECK(ok, "flat %08x: got %d %d %d", flat[i].c, Y(500, 700), UV(250, 700), UV(250, 701));
    }

    /* A field that grows: the same picture as from the whole one, although the lines to come hold rubbish, and no row waits
     * for a line more than its filter needs */
    for (int v = 0; v < 8; v++) {
        static field_t all;
        static scaler_t g;
        static uint8_t want[1536 * PIC_H * 3 / 2], got[sizeof want];
        all.h = v & 1 ? 288 : 240; all.lower = v >> 1 & 1;
        for (int l = 0; l < all.h; l++) for (int x = 0; x < FIELD_W; x++) {
            all.y[l][x] = (x / 9 + l / 5) % 4 == 0 ? (x / 3 % 3 ? 235 : 20) : (uint8_t)(rand() % 200 + 20);
            all.c[0][l][x / 2] = (uint8_t)rand(); all.c[1][l][x / 2] = (uint8_t)rand();
        }
        memset(&g, 0, sizeof g);
        picture_begin(&g, &all);
        g.osd = v >> 2 & 1;
        picture_across(&g, &all, 0, all.h);
        picture_down(&g, &all, want, want + 1536 * PIC_H, 1536, 0, PIC_H);
        f = all;
        memset(f.y, 0x77, sizeof f.y); memset(f.c, 0x77, sizeof f.c);
        memset(&g, 0x77, sizeof g);
        memset(&g.white, 0, sizeof g.white); g.h = 0;
        picture_begin(&g, &f);
        g.osd = v >> 2 & 1;
        int rows = 0, waits = 0;
        for (int l = 0, e; l < f.h; l = e) {
            e = l + 1 + rand() % 6;
            if (e > f.h) e = f.h;
            memcpy(f.y[l], all.y[l], (size_t)(e - l) * FIELD_W);
            for (int p = 0; p < 2; p++) memcpy(f.c[p][l], all.c[p][l], (size_t)(e - l) * FIELD_W / 2);
            picture_across(&g, &f, l, e);
            const int r = picture_ready(&g, &f, rows, e);
            if (r > rows) picture_down(&g, &f, got, got + 1536 * PIC_H, 1536, rows, r);
            rows = r;
            if (e < f.h && e - rows * f.h / PIC_H > 3) waits++;
        }
        CHECK(rows == PIC_H && !waits, "%d lines, lower %d: %d rows, %d times more than 3 lines behind", f.h, f.lower, rows, waits);
        int bad = 0;
        for (int r = 0; r < PIC_H * 3 / 2; r++) bad += memcmp(want + r * 1536, got + r * 1536, PIC_W) != 0;
        CHECK(!bad, "%d lines, lower %d, text %d: %d rows differ", f.h, f.lower, g.osd, bad);
    }

    /* A slope seen by both fields of one frame must land on the same rows: no bobbing */
    for (int h = 240; h <= 288; h += 48) {
        int at[2][PIC_H];
        for (int lower = 0; lower < 2; lower++) {
            f.h = h; f.lower = lower;
            for (int l = 0; l < h; l++) memset(f.y[l], 16 + (2 * l + lower) * 200 / (2 * h), FIELD_W);
            memset(f.c, 128, sizeof f.c);
            scale();
            for (int r = 0; r < PIC_H; r++) at[lower][r] = Y(r, 720);
        }
        int worst = 0;
        for (int r = 12; r < PIC_H - 12; r++) { int d = abs(at[0][r] - at[1][r]); if (d > worst) worst = d; }
        CHECK(worst <= 1, "h=%d: the fields differ by %d", h, worst);
    }

    /* Noise: edges stay inside the picture, and a checksum to compare C with NEON */
    unsigned seed = 1;
    for (int i = 0; i < FIELD_H * FIELD_W; i++) { seed = seed * 1103515245u + 12345u; argb[i] = seed ^ (seed >> 13); }
    for (int h = 240; h <= 288; h += 48) for (int lower = 0; lower < 2; lower++) {
        memset(out, 7, sizeof out);
        f.h = h; field_lines_from_argb(&f, argb, 0, h); f.lower = lower; scale();
        int ok = 1;
        for (int r = 0; r < PIC_H * 3 / 2; r++) for (int x = PIC_W; x < 1536; x++) ok &= out[r * 1536 + x] == 7;
        CHECK(ok, "wrote outside the picture");
        for (size_t i = 0; i < sizeof out; i++) sum = (sum ^ out[i]) * 16777619u;
    }

    /* Field order */
    parity_t p = { 0 };
    int bad = 0;
    for (int i = 0; i < 200; i++) {
        int got = parity_next(&p, i % 37 == 30 ? 0.5f : (i & 1) ? 0.21f : 0.71f);
        if (i > 20) bad += got != (i & 1);
    }
    CHECK(!bad, "interlaced: %d wrong", bad);
    for (int i = 0; i < 60; i++) { int got = parity_next(&p, 0.21f); if (i > 40) bad += got != 1; }
    CHECK(!bad, "progressive: %d wrong", bad);

    bursts();

    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < 50; i++) { f.h = 240; field_lines_from_argb(&f, argb, 0, 240); scale(); }
    clock_gettime(CLOCK_MONOTONIC, &b);
    fprintf(stderr, "%.2f ms per field\n", ((b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6) / 50);
    printf("%s %08x\n", fails ? "FAIL" : "ok", sum);
    return fails != 0;
}
