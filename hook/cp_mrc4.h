// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * cp_mrc4.h — integer-only 4-antenna maximal-ratio combining + optional [1,2,1]/4 I/Q low-pass -> PHASE8.
 *
 * Shared between the Sparrow2 CP Cortex-M7 hook (hook/cp_hook.c, -nostdlib -mfloat-abi=soft)
 * and the host unit test (test/cp_mrc4_test.c). Uses a 2,048-byte (I6 x Q5) phase LUT so the
 * table fits in zero-wait-state CP ITCM with < 0.6 deg RMS error.
 */
#ifndef TG_ANALOG_CP_MRC4_H
#define TG_ANALOG_CP_MRC4_H

#ifndef IQP_NO_STDINT
#include <stdint.h>
#endif
#include "../view/iq_pack.h"

#define CP_LUT_SIZE 2048u               /* I6 signed (-32..31) << 5 | Q5 unsigned (0..31) */

typedef struct {
    int32_t p[4], cr[4], ci[4];         /* smoothed power & correlation with ref */
    int32_t ref;
    int32_t have;
    int32_t lp_i0, lp_i1, lp_q0, lp_q1; /* [1, 2, 1]/4 low-pass delay line */
    int32_t lp_have;
    int8_t  W[8];                       /* cached MRC weights */
    int32_t b[2];                       /* cached DC bias */
    uint32_t w_age;                     /* frames since last weight update */
} cp_mrc4_t;

static inline void cp_mrc4_reset(cp_mrc4_t *m)
{
    for (int i = 0; i < 4; i++) { m->p[i] = 0; m->cr[i] = 0; m->ci[i] = 0; }
    m->ref = 0; m->have = 0;
    m->lp_i0 = m->lp_i1 = m->lp_q0 = m->lp_q1 = 0;
    m->lp_have = 0;
    for (int i = 0; i < 8; i++) m->W[i] = 0;
    m->b[0] = m->b[1] = 0;
    m->w_age = 0u;
}

static inline void cp_build_lut2k(uint8_t lut[CP_LUT_SIZE])
{
    for (uint32_t idx = 0; idx < CP_LUT_SIZE; idx++) {
        const int32_t i = (int32_t)((idx >> 5) ^ 32u) - 32;
        const int32_t q = (int32_t)(idx & 31u);
        lut[idx] = iqp_cell_phase(i, q);
    }
}

static inline uint32_t cp_isqrt(uint32_t v)
{
    uint32_t r = 0u, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return r;
}

#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
static inline __attribute__((always_inline)) uint32_t cp_shadd8(uint32_t a, uint32_t b)
{ uint32_t r; __asm__("shadd8 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b)); return r; }
static inline __attribute__((always_inline)) uint32_t cp_sxtb16(uint32_t x)
{ uint32_t r; __asm__("sxtb16 %0, %1" : "=r"(r) : "r"(x)); return r; }
static inline __attribute__((always_inline)) uint32_t cp_sxtb16_r8(uint32_t x)
{ uint32_t r; __asm__("sxtb16 %0, %1, ror #8" : "=r"(r) : "r"(x)); return r; }
static inline __attribute__((always_inline)) int32_t cp_smlad(uint32_t a, uint32_t b, int32_t acc)
{ int32_t r; __asm__("smlad %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(acc)); return r; }
static inline __attribute__((always_inline)) void cp_pld(const void *p)
{ __asm__ volatile("pld [%0, #256]" :: "r"(p)); }
#else
static inline uint32_t cp_shadd8(uint32_t a, uint32_t b)
{
    uint32_t r = 0u;
    for (uint32_t j = 0; j < 4u; j++) {
        const int32_t x = (int8_t)(a >> (8u * j));
        const int32_t y = (int8_t)(b >> (8u * j));
        r |= ((uint32_t)((x + y) >> 1) & 0xffu) << (8u * j);
    }
    return r;
}
static inline void cp_pld(const void *p) { (void)p; }
#endif

static inline __attribute__((always_inline)) uint8_t cp_phase_lut(int32_t yi, int32_t yq, const uint8_t *lut)
{
    const int32_t sg = yq >> 31;
    const int32_t fi = yi ^ sg;
    const int32_t fq = yq ^ sg;
    const uint32_t afi = (uint32_t)(fi < 0 ? -fi : fi);
    const uint32_t big = afi | (uint32_t)fq;
    uint32_t sh = 0u;
    if (big > 31u) sh = 27u - (uint32_t)__builtin_clz(big);
    const uint32_t idx = (((uint32_t)(fi >> sh) & 63u) << 5) | ((uint32_t)(fq >> sh) & 31u);
    return (uint8_t)(lut[idx] ^ (uint32_t)(sg & 128));
}

#ifdef __clang__
#define CP_MINSIZE __attribute__((noinline, minsize))
#else
#define CP_MINSIZE
#endif

/* Computes 8-bit MRC weights W[8] (sum |W| <= 254) and DC bias b[2] from every 16th sample. */
static CP_MINSIZE void cp_mrc4_weights(cp_mrc4_t *m, const uint32_t *src, uint32_t n, uint32_t stride,
                                       uint32_t dc, int8_t W[8], int32_t b[2])
{
    for (int tries = 0; tries < 2; tries++) {
        const int r = m->ref;
        int32_t p[4] = { 0, 0, 0, 0 }, cr[4] = { 0, 0, 0, 0 }, ci[4] = { 0, 0, 0, 0 };
        for (uint32_t k = 0; k < n; k += 64u) {
            const uint32_t *x = src + k * stride;
            uint32_t w0 = x[0], w1 = x[1];
            if (stride == 4u) { w0 = cp_shadd8(w0, x[2]); w1 = cp_shadd8(w1, x[3]); }
            int32_t I[4] = { (int8_t)w0, (int8_t)(w0 >> 16), (int8_t)w1, (int8_t)(w1 >> 16) };
            int32_t Q[4] = { (int8_t)(w0 >> 8), (int8_t)(w0 >> 24), (int8_t)(w1 >> 8), (int8_t)(w1 >> 24) };
            const int32_t ri = I[r], rq = Q[r];
            for (int a = 0; a < 4; a++) {
                p[a]  += I[a] * I[a] + Q[a] * Q[a];
                cr[a] += I[a] * ri + Q[a] * rq;
                ci[a] += Q[a] * ri - I[a] * rq;
            }
        }
        if (!m->have) {
            for (int a = 0; a < 4; a++) { m->p[a] = p[a]; m->cr[a] = cr[a]; m->ci[a] = ci[a]; }
            m->have = 1;
        } else {
            for (int a = 0; a < 4; a++) {
                m->p[a]  += (p[a]  - m->p[a])  >> 2;
                m->cr[a] += (cr[a] - m->cr[a]) >> 2;
                m->ci[a] += (ci[a] - m->ci[a]) >> 2;
            }
        }
        int best = 0;
        for (int a = 1; a < 4; a++) if (m->p[a] > m->p[best]) best = a;
        if (m->p[best] <= 2 * m->p[r]) break;
        m->ref = best;
        m->have = 0;
    }

    int32_t wr[4], wi[4], sum = 0, top = 0;
    for (int a = 0; a < 4; a++) {
        wr[a] = m->cr[a];
        wi[a] = -m->ci[a];
        const int32_t ar = wr[a] < 0 ? -wr[a] : wr[a];
        const int32_t ai = wi[a] < 0 ? -wi[a] : wi[a];
        sum += ar + ai;
        if (ar > top) top = ar;
        if (ai > top) top = ai;
    }

    if (sum <= 0 || top <= 0) {
        for (int j = 0; j < 8; j++) W[j] = 0;
        W[2 * m->ref] = 127;
    } else {
        /* Scale weights into int8 with sum(|W|) <= 254 and max(|W|) <= 127 (32-bit integer only) */
        uint32_t usum = (uint32_t)sum, utop = (uint32_t)top, norm_sh = 0u;
        while (usum > 65535u) { usum >>= 1; utop >>= 1; norm_sh++; }
        if (usum == 0u) usum = 1u;
        if (utop == 0u) utop = 1u;
        const uint32_t s_sum = (254u << 16) / usum;
        const uint32_t s_top = (127u << 16) / utop;
        const uint32_t g = s_sum < s_top ? s_sum : s_top;
        for (int a = 0; a < 4; a++) {
            const int32_t nr = wr[a] >> norm_sh;
            const int32_t ni = wi[a] >> norm_sh;
            int32_t vr = (nr * (int32_t)g + (nr >= 0 ? 32768 : -32768)) >> 16;
            int32_t vi = (ni * (int32_t)g + (ni >= 0 ? 32768 : -32768)) >> 16;
            if (vr > 127) vr = 127; if (vr < -127) vr = -127;
            if (vi > 127) vi = 127; if (vi < -127) vi = -127;
            W[2 * a] = (int8_t)vr;
            W[2 * a + 1] = (int8_t)vi;
        }
        for (;;) {
            int32_t s = 0, big = 0, bigv = 0;
            for (int j = 0; j < 8; j++) {
                const int32_t av = W[j] < 0 ? -W[j] : W[j];
                s += av;
                if (av > bigv) { bigv = av; big = j; }
            }
            if (s <= 254) break;
            W[big] = (int8_t)(W[big] > 0 ? W[big] - 1 : W[big] + 1);
        }
    }

    int32_t br = 0, bi = 0;
    for (int a = 0; a < 4; a++) {
        br += (int32_t)W[2 * a] - (int32_t)W[2 * a + 1];
        bi += (int32_t)W[2 * a] + (int32_t)W[2 * a + 1];
    }
    b[0] = (br * (int32_t)dc) >> 2;
    b[1] = (bi * (int32_t)dc) >> 2;
}

#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
/* Zero-spill Thumb-2 Cortex-M7 DSP inner loop: 4-ant MRC (+ optional [1,2,1]/4 LPF) -> ITCM 2 KiB LUT -> PHASE8.
 * ~25-30 cycles/sample at 20 MHz (stride 4), ~20-24 cycles/sample at 10 MHz (stride 2). */
typedef struct {
    uint32_t w[4];      /* wr01, wi01, wr23, wi23 */
    int32_t  b[2];      /* DC bias b0, b1 */
    int32_t  lp[4];     /* [1, 2, 1]/4 delay line: i0, i1, q0, q1 */
} cp_mrc4_ctx_t;

#define CP_MRC4_DOT(B_OFF)                                                                  \
    "ldrd    r12, r14, [sp, #" #B_OFF "]\n\t"   /* yi = b0, yq = b1 */                      \
    "sxtb16  r10, r8\n\t"                       /* i01 (fills ldrd shadow) */               \
    "sxtb16  r11, r8,  ror #8\n\t"              /* q01 */                                   \
    "smlad   r12, r10, r4, r12\n\t"             /* yi += i01.wr01 */                        \
    "smlad   r14, r11, r4, r14\n\t"             /* yq += q01.wr01 */                        \
    "smlad   r14, r10, r5, r14\n\t"             /* yq += i01.wi01 */                        \
    "smuad   r10, r11, r5\n\t"                  /* tmp = q01.wi01 */                        \
    "sxtb16  r8,  r9\n\t"                       /* i23 (fills smuad shadow) */              \
    "sxtb16  r11, r9,  ror #8\n\t"              /* q23 (fills smuad shadow) */              \
    "sub     r12, r12, r10\n\t"                 /* yi -= tmp */                             \
    "smlad   r12, r8,  r6, r12\n\t"             /* yi += i23.wr23 */                        \
    "smlad   r14, r11, r6, r14\n\t"             /* yq += q23.wr23 */                        \
    "smlad   r14, r8,  r7, r14\n\t"             /* yq += i23.wi23 */                        \
    "smuad   r10, r11, r7\n\t"                  /* tmp2 = q23.wi23 */

#define CP_MRC4_PHASE_TAIL                                                                  \
    "eor     r9,  r12, r12, asr #31\n\t"        /* ~|fi| */                                 \
    "orr     r9,  r9,  r14\n\t"                 /* big = |fi| | fq */                       \
    "orr     r9,  r9,  #31\n\t"                 /* clamp >= 31 -> clz <= 27, branchless */  \
    "clz     r9,  r9\n\t"                                                                   \
    "rsb     r9,  r9,  #27\n\t"                 /* sh = 27 - clz(big | 31) */               \
    "asr     r12, r12, r9\n\t"                  /* fi >> sh */                              \
    "lsr     r14, r14, r9\n\t"                  /* fq >> sh (0..31) */                      \
    "bfi     r14, r12, #5, #6\n\t"              /* idx = ((fi>>sh)&63)<<5 | (fq>>sh) */     \
    "ldrb    r10, [r3, r14]\n\t"                /* zero-wait-state ITCM LUT load */         \
    "and     r8,  r8,  #128\n\t"                /* (fills ldrb load-use shadow) */          \
    "eor     r10, r10, r8\n\t"                                                              \
    "strb    r10, [r1], #1\n\t"

/* Scheduled 4-ant MRC dot + branchless ITCM 2 KiB LUT -> PHASE8 store.
 * Hides both smuad 2-cycle latencies and ldrb load-use latency on Cortex-M7. */
#define CP_MRC4_SAMPLE                                                                      \
    CP_MRC4_DOT(0)                                                                          \
    "asr     r8,  r14, #31\n\t"                 /* sg = yq >> 31 (fills smuad shadow) */    \
    "eor     r14, r14, r8\n\t"                  /* fq = yq ^ sg (fills smuad shadow) */     \
    "sub     r12, r12, r10\n\t"                 /* yi -= tmp2 */                            \
    "eor     r12, r12, r8\n\t"                  /* fi = yi ^ sg */                          \
    CP_MRC4_PHASE_TAIL

#define CP_MRC4_SAMPLE_LPF                                                                  \
    CP_MRC4_DOT(16)                                                                         \
    "ldrd    r8,  r9,  [sp, #8]\n\t"            /* q0, q1 (fills smuad shadow) */           \
    "strd    r9,  r14, [sp, #8]\n\t"            /* q0 = q1, q1 = yq */                      \
    "add     r8,  r8,  r9,  lsl #1\n\t"         /* q0 + 2*q1 */                             \
    "sub     r12, r12, r10\n\t"                 /* yi -= tmp2 */                            \
    "add     r14, r14, r8\n\t"                  /* yq + q0 + 2*q1 */                        \
    "ldrd    r8,  r9,  [sp, #0]\n\t"            /* i0, i1 */                                \
    "strd    r9,  r12, [sp, #0]\n\t"            /* i0 = i1, i1 = yi */                      \
    "add     r8,  r8,  r9,  lsl #1\n\t"         /* i0 + 2*i1 */                             \
    "add     r12, r12, r8\n\t"                  /* yi + i0 + 2*i1 */                        \
    "asr     r14, r14, #2\n\t"                  /* fq_lp = (q0 + 2*q1 + yq) >> 2 */         \
    "asr     r12, r12, #2\n\t"                  /* fi_lp = (i0 + 2*i1 + yi) >> 2 */         \
    "asr     r8,  r14, #31\n\t"                 /* sg = yq >> 31 */                         \
    "eor     r14, r14, r8\n\t"                  /* fq = yq ^ sg */                          \
    "eor     r12, r12, r8\n\t"                  /* fi = yi ^ sg */                          \
    CP_MRC4_PHASE_TAIL

__attribute__((noinline, naked))
static void cp_mrc4_asm(const uint32_t *src, uint8_t *dst, uint8_t *end, const uint8_t *lut,
                        cp_mrc4_ctx_t *ctx, uint32_t mode)
{
    __asm__ volatile(
        "push    {r4-r11, lr}\n\t"
        "ldr     r12, [sp, #36]\n\t"            /* ctx */
        "ldr     r14, [sp, #40]\n\t"            /* mode: bit 0 = stride4, bit 1 = lpf */
        "ldmia   r12, {r4, r5, r6, r7, r8, r9}\n\t" /* wr01, wi01, wr23, wi23, b0, b1 */
        "push    {r8, r9}\n\t"                  /* [sp, #0] = b0, [sp, #4] = b1 */
        "cmp     r1,  r2\n\t"
        "bhs     9f\n\t"
        "tst     r14, #2\n\t"
        "bne     3f\n\t"
        "tst     r14, #1\n\t"
        "beq     2f\n\t"
        /* stride == 4, no LPF (20 MHz: 2x unrolled = 1 cache line / iter) */
        "1:\n\t"
        "pld     [r0, #1024]\n\t"
        "ldmia   r0!, {r8, r9, r10, r11}\n\t"
        "shadd8  r8,  r8,  r10\n\t"
        "shadd8  r9,  r9,  r11\n\t"
        CP_MRC4_SAMPLE
        "cmp     r1,  r2\n\t"
        "bhs     9f\n\t"
        "ldmia   r0!, {r8, r9, r10, r11}\n\t"
        "shadd8  r8,  r8,  r10\n\t"
        "shadd8  r9,  r9,  r11\n\t"
        CP_MRC4_SAMPLE
        "cmp     r1,  r2\n\t"
        "blo     1b\n\t"
        "b       9f\n\t"
        /* stride == 2, no LPF (10 MHz: 2x unrolled) */
        "2:\n\t"
        "pld     [r0, #512]\n\t"
        "ldmia   r0!, {r8, r9}\n\t"
        CP_MRC4_SAMPLE
        "cmp     r1,  r2\n\t"
        "bhs     9f\n\t"
        "ldmia   r0!, {r8, r9}\n\t"
        CP_MRC4_SAMPLE
        "cmp     r1,  r2\n\t"
        "blo     2b\n\t"
        "b       9f\n\t"
        /* LPF paths: push lp[0..3] so [sp,#0..12] = i0,i1,q0,q1 and [sp,#16..20] = b0,b1 */
        "3:\n\t"
        "add     r12, r12, #24\n\t"
        "ldmia   r12, {r8, r9, r10, r11}\n\t"
        "push    {r8, r9, r10, r11}\n\t"
        "tst     r14, #1\n\t"
        "beq     5f\n\t"
        /* stride == 4 + LPF */
        "4:\n\t"
        "pld     [r0, #1024]\n\t"
        "ldmia   r0!, {r8, r9, r10, r11}\n\t"
        "shadd8  r8,  r8,  r10\n\t"
        "shadd8  r9,  r9,  r11\n\t"
        CP_MRC4_SAMPLE_LPF
        "cmp     r1,  r2\n\t"
        "bhs     8f\n\t"
        "ldmia   r0!, {r8, r9, r10, r11}\n\t"
        "shadd8  r8,  r8,  r10\n\t"
        "shadd8  r9,  r9,  r11\n\t"
        CP_MRC4_SAMPLE_LPF
        "cmp     r1,  r2\n\t"
        "blo     4b\n\t"
        "b       8f\n\t"
        /* stride == 2 + LPF */
        "5:\n\t"
        "pld     [r0, #512]\n\t"
        "ldmia   r0!, {r8, r9}\n\t"
        CP_MRC4_SAMPLE_LPF
        "cmp     r1,  r2\n\t"
        "bhs     8f\n\t"
        "ldmia   r0!, {r8, r9}\n\t"
        CP_MRC4_SAMPLE_LPF
        "cmp     r1,  r2\n\t"
        "blo     5b\n\t"
        "8:\n\t"
        "pop     {r8, r9, r10, r11}\n\t"
        "ldr     r12, [sp, #44]\n\t"            /* ctx */
        "add     r12, r12, #24\n\t"
        "stmia   r12, {r8, r9, r10, r11}\n\t"
        "9:\n\t"
        "add     sp,  sp,  #8\n\t"
        "pop     {r4-r11, pc}\n\t"
    );
}
#endif

/* Combines n samples of 4-antenna 8-bit I/Q from `src` (stride 2 or 4 words) into PHASE8 `dst`.
 * Uses zero-spill Cortex-M7 Thumb-2 DSP SIMD when available; scans peak in a separate sparse pass. */
static inline uint32_t cp_mrc4_run(cp_mrc4_t *m, const uint32_t *src, uint32_t n, uint32_t stride,
                                   uint32_t dc, int lpf, int gap, uint32_t fg_top4,
                                   const uint8_t *lut, uint8_t *dst,
                                   uint32_t *out_full, uint32_t *out_looked)
{
    if (!m->have || (m->w_age & 3u) == 0u)
        cp_mrc4_weights(m, src, n, stride, dc, m->W, m->b);
    m->w_age++;
    const int8_t *const W = m->W;
    if (gap) m->lp_have = 0;

    /* Sparse fastgain peak scan (every 64th sample, kept out of the hot sample loop) */
    uint32_t pk = 0u, full = 0u, looked = 0u;
    for (uint32_t k = 0; k < n; k += 64u) {
        const uint32_t *x = src + k * stride;
        const uint32_t u0 = x[0], u1 = x[1];
        for (uint32_t j = 0; j < 4u; j++) {
            const int32_t vx = (int8_t)(u0 >> (8u * j));
            const int32_t vy = (int8_t)(u1 >> (8u * j));
            const uint32_t ax = (uint32_t)(vx < 0 ? -vx : vx);
            const uint32_t ay = (uint32_t)(vy < 0 ? -vy : vy);
            if (ax > pk) pk = ax;
            if (ay > pk) pk = ay;
            full += (ax >= fg_top4) + (ay >= fg_top4);
        }
        looked += 8u;
    }

#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
    if (lpf && !m->lp_have && n > 0u) {
        uint32_t u0 = src[0], u1 = src[1];
        if (stride == 4u) { u0 = cp_shadd8(u0, src[2]); u1 = cp_shadd8(u1, src[3]); }
        const int32_t x0i = (int8_t)u0,       x0q = (int8_t)(u0 >> 8);
        const int32_t x1i = (int8_t)(u0 >> 16), x1q = (int8_t)(u0 >> 24);
        const int32_t x2i = (int8_t)u1,       x2q = (int8_t)(u1 >> 8);
        const int32_t x3i = (int8_t)(u1 >> 16), x3q = (int8_t)(u1 >> 24);
        const int32_t yi0 = m->b[0] + W[0] * x0i - W[1] * x0q + W[2] * x1i - W[3] * x1q
                                    + W[4] * x2i - W[5] * x2q + W[6] * x3i - W[7] * x3q;
        const int32_t yq0 = m->b[1] + W[0] * x0q + W[1] * x0i + W[2] * x1q + W[3] * x1i
                                    + W[4] * x2q + W[5] * x2i + W[6] * x3q + W[7] * x3i;
        m->lp_i0 = m->lp_i1 = yi0;
        m->lp_q0 = m->lp_q1 = yq0;
        m->lp_have = 1;
    }
    cp_mrc4_ctx_t ctx = {
        .w = {
            ((uint32_t)(uint16_t)(int16_t)W[0]) | ((uint32_t)(uint16_t)(int16_t)W[2] << 16),
            ((uint32_t)(uint16_t)(int16_t)W[1]) | ((uint32_t)(uint16_t)(int16_t)W[3] << 16),
            ((uint32_t)(uint16_t)(int16_t)W[4]) | ((uint32_t)(uint16_t)(int16_t)W[6] << 16),
            ((uint32_t)(uint16_t)(int16_t)W[5]) | ((uint32_t)(uint16_t)(int16_t)W[7] << 16),
        },
        .b = { m->b[0], m->b[1] },
        .lp = { m->lp_i0, m->lp_i1, m->lp_q0, m->lp_q1 },
    };
    const uint32_t mode = (stride == 4u ? 1u : 0u) | (lpf ? 2u : 0u);
    cp_mrc4_asm(src, dst, dst + n, lut, &ctx, mode);
    if (lpf) {
        m->lp_i0 = ctx.lp[0]; m->lp_i1 = ctx.lp[1];
        m->lp_q0 = ctx.lp[2]; m->lp_q1 = ctx.lp[3];
    }
#else
    const int32_t b0 = m->b[0], b1 = m->b[1];
    int32_t i0 = m->lp_i0, i1 = m->lp_i1, q0 = m->lp_q0, q1 = m->lp_q1;
    const int32_t w0r = W[0], w0i = W[1], w1r = W[2], w1i = W[3];
    const int32_t w2r = W[4], w2i = W[5], w3r = W[6], w3i = W[7];
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t *x = src + k * stride;
        uint32_t u0 = x[0], u1 = x[1];
        if (stride == 4u) {
            u0 = cp_shadd8(u0, x[2]);
            u1 = cp_shadd8(u1, x[3]);
        }
        const int32_t x0i = (int8_t)u0,       x0q = (int8_t)(u0 >> 8);
        const int32_t x1i = (int8_t)(u0 >> 16), x1q = (int8_t)(u0 >> 24);
        const int32_t x2i = (int8_t)u1,       x2q = (int8_t)(u1 >> 8);
        const int32_t x3i = (int8_t)(u1 >> 16), x3q = (int8_t)(u1 >> 24);

        const int32_t yi = b0 + w0r * x0i - w0i * x0q + w1r * x1i - w1i * x1q
                              + w2r * x2i - w2i * x2q + w3r * x3i - w3i * x3q;
        const int32_t yq = b1 + w0r * x0q + w0i * x0i + w1r * x1q + w1i * x1i
                              + w2r * x2q + w2i * x2i + w3r * x3q + w3i * x3i;

        if (lpf) {
            if (!m->lp_have) { i0 = i1 = yi; q0 = q1 = yq; m->lp_have = 1; }
            const int32_t fi = (i0 + (i1 << 1) + yi) >> 2;
            const int32_t fq = (q0 + (q1 << 1) + yq) >> 2;
            i0 = i1; i1 = yi;
            q0 = q1; q1 = yq;
            dst[k] = cp_phase_lut(fi, fq, lut);
        } else {
            dst[k] = cp_phase_lut(yi, yq, lut);
        }
    }
    m->lp_i0 = i0; m->lp_i1 = i1; m->lp_q0 = q0; m->lp_q1 = q1;
#endif

    if (out_full) *out_full = full;
    if (out_looked) *out_looked = looked;
    return pk << 4;
}

#endif /* TG_ANALOG_CP_MRC4_H */
