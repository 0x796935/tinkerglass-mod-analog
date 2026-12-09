// SPDX-License-Identifier: AGPL-3.0-or-later
#include "mrc4.h"
#include "iq_pack.h"
#include <math.h>
#include <string.h>

#define SUM_K   0.25f           /* sums by a quarter a frame: fades at flight speed are slower */
#define LEVEL   40.0f           /* the combined sample's size for the phase table, as PHASE8 aims */
#define REF_UP  2.0f            /* another antenna becomes the reference with this much more power: each change turns
                                   the output's phase once */

void mrc4_reset(mrc4_t *m) { memset(m, 0, sizeof *m); }

static inline uint8_t phase_of(int32_t yi, int32_t yq, const uint8_t *lut)
{
    const int32_t sg = yq < 0 ? -1 : 0;           /* as the table's fold: ~I, ~Q for Q < 0 */
    const int32_t fi = yi ^ sg, fq = yq ^ sg;
    uint32_t big = (uint32_t)(fi < 0 ? -fi : fi) | (uint32_t)fq;
    uint32_t sh = 0;
    if (big > 63u) sh = 32u - (uint32_t)__builtin_clz(big) - 6u;   /* the table takes |I|, |Q| < 64: the phase kept */
    if (yi > 32767) yi = 32767;
    if (yi < -32768) yi = -32768;
    if (yq > 32767) yq = 32767;
    if (yq < -32768) yq = -32768;
    return (uint8_t)iqp_phase_byte(((uint32_t)yi & 0xffffu) | ((uint32_t)yq << 16), sh, lut);
}

/* The combined sample: y = sum of W_a x_a (W in 8 fractional bits), then its phase byte as iqp_phase_byte gives it, with
 * a shift per sample that brings |I|, |Q| under 64 */
#if defined(__aarch64__)
#include <arm_neon.h>
/* 8 samples a turn: the 16-bit lanes of vld4q are one antenna's (I, Q) bytes each. Measured on the host the scalar loop
 * took 16 ns a sample, which on the goggles' 1.2 GHz cores would take most of one. */
static void combine(const int8_t *s, int n, const int16_t W[8], const uint8_t *lut, uint8_t *ph)
{
    int k = 0;
    for (; k + 8 <= n; k += 8) {
        const int16x8x4_t v = vld4q_s16((const int16_t *)(const void *)(s + 8 * k));
        int32x4_t il = vdupq_n_s32(0), ih = il, ql = il, qh = il;
        for (int a = 0; a < 4; a++) {
            const int16x8_t I = vshrq_n_s16(vshlq_n_s16(v.val[a], 8), 8), Q = vshrq_n_s16(v.val[a], 8);
            const int16_t wr = W[2 * a], wi = W[2 * a + 1];
            il = vmlal_n_s16(il, vget_low_s16(I), wr);  il = vmlsl_n_s16(il, vget_low_s16(Q), wi);
            ih = vmlal_high_n_s16(ih, I, wr);           ih = vmlsl_high_n_s16(ih, Q, wi);
            ql = vmlal_n_s16(ql, vget_low_s16(Q), wr);  ql = vmlal_n_s16(ql, vget_low_s16(I), wi);
            qh = vmlal_high_n_s16(qh, Q, wr);           qh = vmlal_high_n_s16(qh, I, wi);
        }
        const int16x8_t yi = vcombine_s16(vqshrn_n_s32(il, 8), vqshrn_n_s32(ih, 8));
        const int16x8_t yq = vcombine_s16(vqshrn_n_s32(ql, 8), vqshrn_n_s32(qh, 8));
        const int16x8_t sg = vshrq_n_s16(yq, 15);                         /* all ones for Q < 0 */
        const int16x8_t fi = veorq_s16(yi, sg), fq = veorq_s16(yq, sg);
        const uint16x8_t big = vorrq_u16(vreinterpretq_u16_s16(vabsq_s16(fi)), vreinterpretq_u16_s16(fq));
        const int16x8_t sh = vmaxq_s16(vsubq_s16(vdupq_n_s16(10), vreinterpretq_s16_u16(vclzq_u16(big))), vdupq_n_s16(0));
        const int16x8_t ri = vshlq_s16(fi, vnegq_s16(sh)), rq = vshlq_s16(fq, vnegq_s16(sh));
        const uint16x8_t idx = vorrq_u16(vshlq_n_u16(vandq_u16(vreinterpretq_u16_s16(ri), vdupq_n_u16(127)), 6),
                                         vandq_u16(vreinterpretq_u16_s16(rq), vdupq_n_u16(63)));
        const uint16x8_t neg = vandq_u16(vreinterpretq_u16_s16(sg), vdupq_n_u16(128));
        uint16_t ix[8], ng[8];
        vst1q_u16(ix, idx); vst1q_u16(ng, neg);
        for (int j = 0; j < 8; j++) ph[k + j] = (uint8_t)(lut[ix[j]] ^ ng[j]);
    }
    for (; k < n; k++) {
        const int8_t *x = s + 8 * k;
        int32_t yi = 0, yq = 0;
        for (int a = 0; a < 4; a++) { yi += W[2 * a] * x[2 * a] - W[2 * a + 1] * x[2 * a + 1]; yq += W[2 * a] * x[2 * a + 1] + W[2 * a + 1] * x[2 * a]; }
        ph[k] = phase_of(yi >> 8, yq >> 8, lut);
    }
}
#else
static void combine(const int8_t *s, int n, const int16_t W[8], const uint8_t *lut, uint8_t *ph)
{
    for (int k = 0; k < n; k++) {
        const int8_t *x = s + 8 * k;
        int32_t yi = 0, yq = 0;
        for (int a = 0; a < 4; a++) { yi += W[2 * a] * x[2 * a] - W[2 * a + 1] * x[2 * a + 1]; yq += W[2 * a] * x[2 * a + 1] + W[2 * a + 1] * x[2 * a]; }
        ph[k] = phase_of(yi >> 8, yq >> 8, lut);
    }
}
#endif

void mrc4_phase(mrc4_t *m, const int8_t *s, int n, const uint8_t *lut, uint8_t *ph)
{
    if (n <= 0) return;
    /* powers, and each one's correlation with the reference (the last frame's), from every 8th sample */
    const int r = m->ref;
    float p[4] = { 0 }, cr[4] = { 0 }, ci[4] = { 0 };
    for (int k = 0; k < n; k += 8) {
        const float ri = s[8 * k + 2 * r], rq = s[8 * k + 2 * r + 1];
        for (int a = 0; a < 4; a++) {
            const float i = s[8 * k + 2 * a], q = s[8 * k + 2 * a + 1];
            p[a] += i * i + q * q; cr[a] += i * ri + q * rq; ci[a] += q * ri - i * rq;
        }
    }
    if (!m->have) { memcpy(m->p, p, sizeof p); memcpy(m->cr, cr, sizeof cr); memcpy(m->ci, ci, sizeof ci); m->have = 1; }
    else for (int a = 0; a < 4; a++) {
        m->p[a] += SUM_K * (p[a] - m->p[a]); m->cr[a] += SUM_K * (cr[a] - m->cr[a]); m->ci[a] += SUM_K * (ci[a] - m->ci[a]);
    }
    int best = 0;
    for (int a = 1; a < 4; a++) if (m->p[a] > m->p[best]) best = a;
    if (m->p[best] > REF_UP * m->p[r]) {        /* a new reference: its sums start from this frame's */
        m->ref = best;
        m->have = 0;
        mrc4_phase(m, s, n, lut, ph);
        return;
    }
    /* weights conj(c) / sqrt(p_r), then scaled so that the combined sample is about LEVEL (measured on every 16th) */
    const float norm = 1.0f / sqrtf(m->cr[r] > 1.0f ? m->cr[r] : 1.0f);
    float wr[4], wi[4];
    for (int a = 0; a < 4; a++) { wr[a] = m->cr[a] * norm; wi[a] = -m->ci[a] * norm; }
    double e = 0;
    int cnt = 0;
    for (int k = 0; k < n; k += 16, cnt++) {
        float yi = 0, yq = 0;
        for (int a = 0; a < 4; a++) { const float i = s[8 * k + 2 * a], q = s[8 * k + 2 * a + 1]; yi += wr[a] * i - wi[a] * q; yq += wr[a] * q + wi[a] * i; }
        e += (double)(yi * yi + yq * yq);
    }
    float g = LEVEL / sqrtf((float)(e / cnt) > 1e-6f ? (float)(e / cnt) : 1e-6f) * 256.0f, big = 0;
    for (int a = 0; a < 4; a++) big = fmaxf(big, fmaxf(fabsf(wr[a]), fabsf(wi[a])) * g);
    if (big > 16000.0f) g *= 16000.0f / big;    /* 16-bit weights; the shift per sample takes up any excess */
    int16_t W[8];
    for (int a = 0; a < 4; a++) { W[2 * a] = (int16_t)lrintf(wr[a] * g); W[2 * a + 1] = (int16_t)lrintf(wi[a] * g); }
    combine(s, n, W, lut, ph);
}
