/* SPDX-License-Identifier: GPL-3.0-or-later
 * q65dec.c - Q65 batch decoder, see q65dec.h.
 *
 * C port of the owner's Rust decoder "q65beacon" v4 (/data/claude/p6_apps/q65/decoder_patches/705: lib.rs, bp.rs,
 * fft.rs - Q65-60D only), generalised to the 15 / 30 / 60 s periods and sub-modes A..E:
 *
 *   1. sync      one forward pass over the PCM: an nsps-point real FFT every 1/8 symbol gives the row of sync-tone
 *                bins; each row is added at once to the comb accumulator comb[start][bin] of the 22 sync symbols
 *                (the only large array).  Candidates = local maxima over frequency of the best start per bin, the
 *                strongest Q65_MAXCAND are tried.
 *   2. extract   per candidate: one FFT per data symbol -> the wide energy row (64 * (2 + bins per tone) bins), reduced
 *                at once to the fast-fading (Lorentzian) metric of all 7 steps of the b90 sweep (WSJT-X
 *                q65_intrinsics_fastfading; b90 = 1.72^ibw Hz, ibw = ibwa .. ibwa + 6 of q65_decode.f90).
 *   3. b90 sweep metric -> symbol probabilities -> belief propagation over the QRA(15,65) code on GF(64)
 *                (WSJT-X qracodes.c: qra_extrinsic + qra_mapdecode), CRC-12, 77-bit unpack (q65msg.c, every
 *                WSJT-X message type, hashed calls from q65_params_t.calls), acceptance test.  First step that passes wins.
 *   4. SNR       after a decode: WSJT-X q65_snr (composite tone-aligned spectrum of the 85 symbols).
 *
 * The work area is re-carved per phase:  sync [FFT | row | comb],  extract [FFT | row | .. | 7 metric blocks],
 * sweep [BP scratch | 7 metric blocks],  SNR [FFT | spectrum | row].
 *
 * Differences from the Rust source: PCM comes from RAM (no SD spill: every candidate is extracted on its own), the
 * decode goes on after a success to the candidates outside the decoded signal's band (several stations per period),
 * a blank message (the all-zero codeword, which two carriers one tone spacing apart imitate) is refused, a message
 * that passes CRC-12 must also be a valid 77-bit message and pass the type-independent acceptance test accept_word
 * (2026-12-08; it replaced a callsign plausibility check that refused hashed / compound / contest / telemetry
 * messages), an optional work budget (max_polls), template
 * (known-message) mode is not ported.  Three additions that the source does not have (q65_tune_t in q65dec.h; each
 * one only runs after the source's own attempts on a candidate failed):
 *   - sub-modes B..E: the strongest candidate also gets the narrow b90 steps below the source's sweep (ibw 1 ..
 *     ibwa - 1); a signal without Doppler spread decodes about 2.5 dB weaker with them (Q65-60D on AWGN);
 *   - the strongest candidate is extracted once more 3/8 bin off the FFT grid, on the side of its stronger
 *     neighbour bin (complex FFT of the frequency-shifted symbols), with ibw 1 .. 7: about 0.8 dB at the 50 % point
 *     for signals between two bins;
 *   - sub-modes B..E: two more candidates from the comb smoothed along frequency (spread signals).
 * Not implemented: averaging over periods, a-priori (q1/q2) and list (q3) decoding, frequency-drift search.
 *
 * QRA code tables and Lorentzian fading tables: WSJT-X lib/qra/q65 (C) 2020 Nico Palermo IV3NWV (q65dec_tab.h).
 * Mixed-radix butterflies after kiss_fft (as the source's fft.rs).
 */
#include <string.h>
#include "q65dec.h"
#include "q65dec_tab.h"
#include "digi_math.h"

#define QM       64u            /* GF(64) alphabet */
#define QV       65             /* variable nodes (code symbols) */
#define QC       116            /* variable + factor nodes */
#define QK       15             /* information symbols (13 user + 2 CRC) */
#define QNUSER   13
#define QNC      50
#define QNMSG    216
#define QMAXVDEG 5
#define QMAXCDEG 3
#define NSYM     85
#define NDATA    63
#define NSYNC    22
#define NFADE    7              /* steps of the b90 sweep */
#define BLOCK    Q65_INTR_FLOATS
#define UNI      (1.0f / 64.0f)

#ifdef Q65_TUNABLE
static uint8_t q65_bp_last[QK];         /* information symbols of the last word BP converged on (trace) */
#endif
static const uint8_t sync_pos[NSYNC] = { 0, 8, 11, 12, 14, 21, 22, 25, 26, 32, 34, 37, 45, 49, 54, 59, 61, 65, 68, 73, 75, 84 };

/* ================================================================================================ real FFT */
uint32_t q65_rfft_floats(uint32_t n)
{
    if (n < 16u || (n & 1u) || n > 65534u) return 0;
    uint32_t m = n / 2u, r = m;
    while (r % 2u == 0) r /= 2u;
    while (r % 3u == 0) r /= 3u;
    while (r % 5u == 0) r /= 5u;
    if (r != 1u) return 0;
    return 3u * n + (m + 1u) / 2u;                       /* z, tw, bt: n floats each; perm: m u16 */
}

/* cplx = 0: plan for n real samples (complex FFT of n / 2 points + the real-spectrum twiddles bt);
 * cplx = 1: plan for n complex points (no bt): memory 4 n + (n + 1) / 2 floats. */
static uint32_t cfft_floats(uint32_t n) { return q65_rfft_floats(2u * n) ? 4u * n + (n + 1u) / 2u : 0u; }

static int rfft_init(q65_rfft_t *f, uint32_t n, float *mem, int cplx, int (*poll)(void))
{
    if (!f || !mem || !q65_rfft_floats(cplx ? 2u * n : n)) return Q65_ERR_ARGS;
    uint32_t m = cplx ? n : n / 2u, r = m, nf = 0;
    f->n = n; f->m = m;
    f->z = mem; f->tw = mem + 2u * m; f->bt = cplx ? 0 : mem + 4u * m; f->perm = (uint16_t *)(void *)(mem + (cplx ? 4u : 6u) * m);
    while (r % 4u == 0) { f->rad[nf++] = 4; r /= 4u; }
    while (r % 2u == 0) { f->rad[nf++] = 2; r /= 2u; }
    while (r % 3u == 0) { f->rad[nf++] = 3; r /= 3u; }
    while (r % 5u == 0) { f->rad[nf++] = 5; r /= 5u; }
    f->nfac = (uint8_t)nf;
    for (uint32_t i = 0, s = m; i < nf; i++) { s /= f->rad[i]; f->sub[i] = (uint16_t)s; }
    for (uint32_t j = 0; j < m; j++) {                   /* mixed-radix digit reversal */
        uint32_t rem = j, in = 0, fs = 1;
        if ((j & 255u) == 255u && poll && poll()) return Q65_ERR_ABORT;
        for (uint32_t i = 0; i < nf; i++) { in += (rem / f->sub[i]) * fs; rem %= f->sub[i]; fs *= f->rad[i]; }
        f->perm[j] = (uint16_t)in;
    }
    if (cplx) {
        for (uint32_t k = 0; k < m; k++) {               /* tw[k] = exp(-2 pi i k / m) */
            double s, c;
            if ((k & 255u) == 255u && poll && poll()) return Q65_ERR_ABORT;
            dm_sincos(6.283185307179586477 * (double)k / (double)m, &s, &c);
            f->tw[2u * k] = (float)c; f->tw[2u * k + 1u] = (float)-s;
        }
        return 0;
    }
    for (uint32_t k = 0; k < m; k++) {                   /* bt[k] = exp(-2 pi i k / n) */
        double s, c;
        if ((k & 255u) == 255u && poll && poll()) return Q65_ERR_ABORT;
        dm_sincos(6.283185307179586477 * (double)k / (double)n, &s, &c);
        f->bt[2u * k] = (float)c; f->bt[2u * k + 1u] = (float)-s;
    }
    for (uint32_t k = 0; k < m; k++) {                   /* tw[k] = exp(-2 pi i k / m) = bt[2k], or -bt[2k - m] */
        uint32_t q = 2u * k;
        if (q < m) { f->tw[2u * k] = f->bt[2u * q]; f->tw[2u * k + 1u] = f->bt[2u * q + 1u]; }
        else { q -= m; f->tw[2u * k] = -f->bt[2u * q]; f->tw[2u * k + 1u] = -f->bt[2u * q + 1u]; }
    }
    return 0;
}

int q65_rfft_init(q65_rfft_t *f, uint32_t n, float *mem) { return rfft_init(f, n, mem, 0, 0); }

/* The butterflies: one block of p * ms complex points at f, twiddles tw[k * fs] (fs * p * ms = m). */
static void bfly2(float *f, const float *tw, uint32_t fs, uint32_t ms)
{
    float *g = f + 2u * ms;
    for (uint32_t k = 0; k < ms; k++, tw += 2u * fs) {
        float wr = tw[0], wi = tw[1];
        float tr = g[2u * k] * wr - g[2u * k + 1u] * wi, ti = g[2u * k] * wi + g[2u * k + 1u] * wr;
        g[2u * k] = f[2u * k] - tr; g[2u * k + 1u] = f[2u * k + 1u] - ti;
        f[2u * k] += tr; f[2u * k + 1u] += ti;
    }
}

static void bfly4(float *f, const float *tw, uint32_t fs, uint32_t ms)
{
    float *a = f, *b = f + 2u * ms, *c = f + 4u * ms, *d = f + 6u * ms;
    if (ms == 1u) {                                      /* no twiddles */
        float s1r = c[0], s1i = c[1], s5r = a[0] - s1r, s5i = a[1] - s1i;
        float ar = a[0] + s1r, ai = a[1] + s1i;
        float s3r = b[0] + d[0], s3i = b[1] + d[1], s4r = b[0] - d[0], s4i = b[1] - d[1];
        c[0] = ar - s3r; c[1] = ai - s3i; a[0] = ar + s3r; a[1] = ai + s3i;
        b[0] = s5r + s4i; b[1] = s5i - s4r; d[0] = s5r - s4i; d[1] = s5i + s4r;
        return;
    }
    const float *t1 = tw, *t2 = tw, *t3 = tw;
    for (uint32_t k = 0; k < ms; k++, t1 += 2u * fs, t2 += 4u * fs, t3 += 6u * fs) {
        uint32_t i = 2u * k;
        float s0r = b[i] * t1[0] - b[i + 1u] * t1[1], s0i = b[i] * t1[1] + b[i + 1u] * t1[0];
        float s1r = c[i] * t2[0] - c[i + 1u] * t2[1], s1i = c[i] * t2[1] + c[i + 1u] * t2[0];
        float s2r = d[i] * t3[0] - d[i + 1u] * t3[1], s2i = d[i] * t3[1] + d[i + 1u] * t3[0];
        float s5r = a[i] - s1r, s5i = a[i + 1u] - s1i;
        float ar = a[i] + s1r, ai = a[i + 1u] + s1i;
        float s3r = s0r + s2r, s3i = s0i + s2i, s4r = s0r - s2r, s4i = s0i - s2i;
        c[i] = ar - s3r; c[i + 1u] = ai - s3i;
        a[i] = ar + s3r; a[i + 1u] = ai + s3i;
        b[i] = s5r + s4i; b[i + 1u] = s5i - s4r;
        d[i] = s5r - s4i; d[i + 1u] = s5i + s4r;
    }
}

static void bfly3(float *f, const float *tw, uint32_t fs, uint32_t ms)
{
    float *a = f, *b = f + 2u * ms, *c = f + 4u * ms;
    const float epi = tw[2u * fs * ms + 1u];             /* im exp(-2 pi i / 3) */
    const float *t1 = tw, *t2 = tw;
    for (uint32_t k = 0; k < ms; k++, t1 += 2u * fs, t2 += 4u * fs) {
        uint32_t i = 2u * k;
        float s1r = b[i] * t1[0] - b[i + 1u] * t1[1], s1i = b[i] * t1[1] + b[i + 1u] * t1[0];
        float s2r = c[i] * t2[0] - c[i + 1u] * t2[1], s2i = c[i] * t2[1] + c[i + 1u] * t2[0];
        float s3r = s1r + s2r, s3i = s1i + s2i, s0r = (s1r - s2r) * epi, s0i = (s1i - s2i) * epi;
        float br = a[i] - 0.5f * s3r, bi = a[i + 1u] - 0.5f * s3i;
        a[i] += s3r; a[i + 1u] += s3i;
        c[i] = br + s0i; c[i + 1u] = bi - s0r;
        b[i] = br - s0i; b[i + 1u] = bi + s0r;
    }
}

static void bfly5(float *f, const float *tw, uint32_t fs, uint32_t ms)
{
    float *f0 = f, *f1 = f + 2u * ms, *f2 = f + 4u * ms, *f3 = f + 6u * ms, *f4 = f + 8u * ms;
    const float yar = tw[2u * fs * ms], yai = tw[2u * fs * ms + 1u], ybr = tw[4u * fs * ms], ybi = tw[4u * fs * ms + 1u];
    for (uint32_t k = 0; k < ms; k++) {
        uint32_t i = 2u * k;
        const float *t1 = tw + 2u * k * fs, *t2 = tw + 4u * k * fs, *t3 = tw + 6u * k * fs, *t4 = tw + 8u * k * fs;
        float s0r = f0[i], s0i = f0[i + 1u];
        float s1r = f1[i] * t1[0] - f1[i + 1u] * t1[1], s1i = f1[i] * t1[1] + f1[i + 1u] * t1[0];
        float s2r = f2[i] * t2[0] - f2[i + 1u] * t2[1], s2i = f2[i] * t2[1] + f2[i + 1u] * t2[0];
        float s3r = f3[i] * t3[0] - f3[i + 1u] * t3[1], s3i = f3[i] * t3[1] + f3[i + 1u] * t3[0];
        float s4r = f4[i] * t4[0] - f4[i + 1u] * t4[1], s4i = f4[i] * t4[1] + f4[i + 1u] * t4[0];
        float s7r = s1r + s4r, s7i = s1i + s4i, s10r = s1r - s4r, s10i = s1i - s4i;
        float s8r = s2r + s3r, s8i = s2i + s3i, s9r = s2r - s3r, s9i = s2i - s3i;
        f0[i] = s0r + (s7r + s8r); f0[i + 1u] = s0i + (s7i + s8i);
        float s5r = s0r + s7r * yar + s8r * ybr, s5i = s0i + s7i * yar + s8i * ybr;
        float s6r = s10i * yai + s9i * ybi, s6i = -(s10r * yai) - s9r * ybi;
        f1[i] = s5r - s6r; f1[i + 1u] = s5i - s6i;
        f4[i] = s5r + s6r; f4[i + 1u] = s5i + s6i;
        float s11r = s0r + s7r * ybr + s8r * yar, s11i = s0i + s7i * ybr + s8i * yar;
        float s12r = s9i * yai - s10i * ybi, s12i = s10r * ybi - s9r * yai;
        f2[i] = s11r + s12r; f2[i + 1u] = s11i + s12i;
        f3[i] = s11r - s12r; f3[i + 1u] = s11i - s12i;
    }
}

static void fft_stages(q65_rfft_t *f)
{
    uint32_t m = f->m;
    for (int i = (int)f->nfac - 1; i >= 0; i--) {
        uint32_t p = f->rad[i], ms = f->sub[i], fs = m / (p * ms);
        float *b = f->z;
        for (uint32_t q = 0; q < fs; q++, b += 2u * p * ms) {
            if (p == 4u) bfly4(b, f->tw, fs, ms);
            else if (p == 2u) bfly2(b, f->tw, fs, ms);
            else if (p == 3u) bfly3(b, f->tw, fs, ms);
            else bfly5(b, f->tw, fs, ms);
        }
    }
}

void q65_rfft(q65_rfft_t *f, const int16_t *x)
{
    const float sc = 1.0f / 32768.0f;
    uint32_t m = f->m;
    float *z = f->z;
    for (uint32_t j = 0; j < m; j++) {                   /* z[i] = x[2i] + j x[2i + 1], in transform order */
        const int16_t *p = x + 2u * f->perm[j];
        z[2u * j] = (float)p[0] * sc; z[2u * j + 1u] = (float)p[1] * sc;
    }
    fft_stages(f);
}

/* complex plan: the spectrum of x[i] exp(-2 pi i d i / n), i.e. of the window shifted down by d bins
 * (step = d / n turns per sample as a 32-bit phase): Z[k] = X(k + d).  This loads the mixed window; fft_stages()
 * follows (two calls so that the caller can poll in between). */
static void cfft_load_shifted(q65_rfft_t *f, const int16_t *x, uint32_t step)
{
    const float sc = 1.0f / 32768.0f;
    uint32_t m = f->m;
    float *z = f->z;
    for (uint32_t j = 0; j < m; j++) {
        uint32_t p = f->perm[j];
        float s, c, v = (float)x[p] * sc;
        dm_sincos_u32(0u - p * step, &s, &c);
        z[2u * j] = v * c; z[2u * j + 1u] = v * s;
    }
}

static void cfft_powers(const q65_rfft_t *f, uint32_t k0, float *out, uint32_t count)
{
    const float *z = f->z + 2u * k0;
    for (uint32_t i = 0; i < count; i++) out[i] = z[2u * i] * z[2u * i] + z[2u * i + 1u] * z[2u * i + 1u];
}

/* X[k] = E[k] - j W^k D[k],  E / D = (Z[k] +- conj Z[m - k]) / 2,  W = exp(-2 pi i / n) */
void q65_rfft_powers(const q65_rfft_t *f, uint32_t k0, float *out, uint32_t count)
{
    uint32_t m = f->m;
    const float *z = f->z, *bt = f->bt;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t k = k0 + i, k2 = k ? m - k : 0;
        float ar = z[2u * k], ai = z[2u * k + 1u], br = z[2u * k2], bi = -z[2u * k2 + 1u];
        float er = 0.5f * (ar + br), ei = 0.5f * (ai + bi), dr = 0.5f * (ar - br), di = 0.5f * (ai - bi);
        float c = bt[2u * k], s = bt[2u * k + 1u];
        float xr = er + (c * di + s * dr), xi = ei - (c * dr - s * di);
        out[i] = xr * xr + xi * xi;
    }
}

/* ============================================================================================ code, CRC, text */
void q65_crc12(const uint8_t x[13], uint8_t crc[2])
{
    uint32_t sr = 0;
    for (int i = 0; i < QNUSER; i++) {
        uint32_t t = x[i];
        for (int k = 0; k < 6; k++) { sr = ((t ^ sr) & 1u) ? (sr >> 1) ^ 0xF01u : sr >> 1; t >>= 1; }
    }
    crc[0] = (uint8_t)(sr & 0x3Fu); crc[1] = (uint8_t)(sr >> 6);
}

void q65_qra_encode(const uint8_t x[15], uint8_t y[65])
{
    uint8_t chk = 0;
    for (int k = 0; k < QK; k++) y[k] = x[k] & 63u;
    for (int k = 0; k < QNC; k++) {
        uint8_t t = x[q65_acc_idx[k]] & 63u;
        if (t) chk ^= q65_gfexp[(q65_gflog[t] + q65_acc_wlog[k]) % 63u];
        y[QK + k] = chk;
    }
}

int q65_unpack(const uint8_t msg[13], char *text, uint32_t cap) { return q65_unpack77(msg, 0, text, cap); }

/* ========================================================================================= belief propagation */
/* Element-wise kernels over one 64-entry message.  NEON and scalar forms perform the same IEEE operations on the
 * same operands, so both give the same bits; sums stay sequential. */
#if defined(__ARM_NEON) && !defined(Q65_NO_NEON)
#include <arm_neon.h>
static inline float32x4_t h12(float32x4_t x)             /* stages h = 1, 2 inside one vector */
{
    float32x4_t r = vrev64q_f32(x);
    float32x4_t s = vaddq_f32(x, r), d = vsubq_f32(x, r);
    float32x4_t h1 = vtrnq_f32(s, d).val[0];
    float32x2_t lo = vget_low_f32(h1), hi = vget_high_f32(h1);
    return vcombine_f32(vadd_f32(lo, hi), vsub_f32(lo, hi));
}
static inline void fwht_half(const float *p, float32x4_t o[8])   /* stages h = 1 .. 16 of 32 floats */
{
    float32x4_t a0 = h12(vld1q_f32(p)), a1 = h12(vld1q_f32(p + 4)), a2 = h12(vld1q_f32(p + 8)), a3 = h12(vld1q_f32(p + 12));
    float32x4_t a4 = h12(vld1q_f32(p + 16)), a5 = h12(vld1q_f32(p + 20)), a6 = h12(vld1q_f32(p + 24)), a7 = h12(vld1q_f32(p + 28));
    float32x4_t b0 = vaddq_f32(a0, a1), b1 = vsubq_f32(a0, a1), b2 = vaddq_f32(a2, a3), b3 = vsubq_f32(a2, a3);
    float32x4_t b4 = vaddq_f32(a4, a5), b5 = vsubq_f32(a4, a5), b6 = vaddq_f32(a6, a7), b7 = vsubq_f32(a6, a7);
    float32x4_t c0 = vaddq_f32(b0, b2), c2 = vsubq_f32(b0, b2), c1 = vaddq_f32(b1, b3), c3 = vsubq_f32(b1, b3);
    float32x4_t c4 = vaddq_f32(b4, b6), c6 = vsubq_f32(b4, b6), c5 = vaddq_f32(b5, b7), c7 = vsubq_f32(b5, b7);
    o[0] = vaddq_f32(c0, c4); o[1] = vaddq_f32(c1, c5); o[2] = vaddq_f32(c2, c6); o[3] = vaddq_f32(c3, c7);
    o[4] = vsubq_f32(c0, c4); o[5] = vsubq_f32(c1, c5); o[6] = vsubq_f32(c2, c6); o[7] = vsubq_f32(c3, c7);
}
static void k_fwht(float *p)
{
    float32x4_t lo[8], hi[8];
    fwht_half(p, lo);
    fwht_half(p + 32, hi);
    for (int i = 0; i < 8; i++) {
        vst1q_f32(p + 4 * i, vaddq_f32(lo[i], hi[i]));
        vst1q_f32(p + 32 + 4 * i, vsubq_f32(lo[i], hi[i]));
    }
}
static inline void k_set_scaled(float *o, const float *a, float c)
{
    float32x4_t cv = vdupq_n_f32(c);
    for (int i = 0; i < 64; i += 4) vst1q_f32(o + i, vmulq_f32(cv, vld1q_f32(a + i)));
}
static inline void k_mul_assign(float *o, const float *a)
{
    for (int i = 0; i < 64; i += 4) vst1q_f32(o + i, vmulq_f32(vld1q_f32(o + i), vld1q_f32(a + i)));
}
static inline void k_scale(float *o, float c)
{
    float32x4_t cv = vdupq_n_f32(c);
    for (int i = 0; i < 64; i += 4) vst1q_f32(o + i, vmulq_f32(vld1q_f32(o + i), cv));
}
static inline float k_max0(const float *a)
{
    float32x4_t m = vdupq_n_f32(0.0f);
    for (int i = 0; i < 64; i += 4) m = vmaxq_f32(m, vld1q_f32(a + i));
    float32x2_t h = vmax_f32(vget_low_f32(m), vget_high_f32(m));
    h = vpmax_f32(h, h);
    return vget_lane_f32(h, 0);
}
#else
static void k_fwht(float *b)
{
    for (int h = 1; h < 64; h *= 2)
        for (int i = 0; i < 64; i += 2 * h)
            for (int j = i; j < i + h; j++) { float x = b[j], y = b[j + h]; b[j] = x + y; b[j + h] = x - y; }
}
static inline void k_set_scaled(float *o, const float *a, float c) { for (int j = 0; j < 64; j++) o[j] = c * a[j]; }
static inline void k_mul_assign(float *o, const float *a) { for (int j = 0; j < 64; j++) o[j] *= a[j]; }
static inline void k_scale(float *o, float c) { for (int j = 0; j < 64; j++) o[j] *= c; }
static inline float k_max0(const float *a) { float m = 0.0f; for (int j = 0; j < 64; j++) if (a[j] >= m) m = a[j]; return m; }
#endif

static inline float seq_sum(const float *a) { float s = 0.0f; for (int j = 0; j < 64; j++) s += a[j]; return s; }
static inline void k_fill(float *o, float c) { for (int j = 0; j < 64; j++) o[j] = c; }
static inline void fwdperm(float *dst, const float *src, const uint8_t *perm) { for (int j = 0; j < 64; j++) dst[j] = src[perm[j]]; }
static inline void bwdperm(float *dst, const float *src, const uint8_t *perm) { for (int j = 0; j < 64; j++) dst[perm[j]] = src[j]; }

/* WSJT-X qra_extrinsic.  The check->variable messages are split into intr (rows < V: the intrinsics, never written)
 * and edges (rows >= V); v2c rows < V receive the extrinsic outputs.  Returns the iteration count when converged. */
static int bp_extrinsic(float *v2c, float *intr, float *edges, int maxiter, int (*poll)(void))
{
    float tmp[64] __attribute__((aligned(16)));
#define ROW(a, i) ((a) + 64u * (uint32_t)(i))
#define C2V(i)    ((i) < QV ? intr + 64u * (uint32_t)(i) : edges + 64u * (uint32_t)((i) - QV))
    for (int nv = 0; nv < QV; nv++)
        for (int k = 1; k < q65_vdeg[nv]; k++) memcpy(ROW(v2c, q65_v2cm[nv * QMAXVDEG + k]), C2V(nv), 64u * sizeof(float));

    for (int nit = 0; nit < maxiter; nit++) {
        if (poll && poll()) return Q65_ERR_ABORT;
        for (int nc = QV; nc < QC; nc++) {               /* check nodes */
            int ndeg = q65_cdeg[nc];
            const uint8_t *idx = &q65_c2vm[nc * QMAXCDEG];
            if (ndeg == 1) return Q65_ERR_NOCONV;
            for (int k = 0; k < ndeg; k++) k_fwht(ROW(v2c, idx[k]));
            for (int k = 0; k < ndeg; k++) {
                int imsg = idx[k], wmsg = q65_msgw[imsg], first = 1;
                float *dst = C2V(imsg), *out = wmsg ? tmp : dst;
                for (int kk = 0; kk < ndeg; kk++) {
                    if (kk == k) continue;
                    const float *src = ROW(v2c, idx[kk]);
                    if (first) { k_set_scaled(out, src, UNI); first = 0; } else k_mul_assign(out, src);
                }
                out[0] += 1e-7f;
                k_fwht(out);
                if (wmsg) bwdperm(dst, out, &q65_perm[(uint32_t)wmsg * 64u]);
            }
        }
        for (int nv = 0; nv < QV; nv++) {                /* variable nodes */
            int ndeg = q65_vdeg[nv];
            const uint8_t *idx = &q65_v2cm[nv * QMAXVDEG];
            for (int k = 0; k < ndeg; k++) {
                int imsg = idx[k], wmsg = q65_msgw[imsg], first = 1;
                float *dst = ROW(v2c, imsg), *out = wmsg ? tmp : dst;
                for (int kk = 0; kk < ndeg; kk++) {
                    if (kk == k) continue;
                    const float *src = C2V(idx[kk]);
                    if (first) { k_set_scaled(out, src, UNI); first = 0; } else k_mul_assign(out, src);
                }
                if (first) k_fill(out, UNI);
                float sum = seq_sum(out);
                if (!(sum > 0.0f)) k_fill(out, UNI); else k_scale(out, 1.0f / sum);
                if (wmsg) fwdperm(dst, out, &q65_perm[(uint32_t)wmsg * 64u]);
            }
        }
        float totex = 0.0f;                              /* convergence */
        for (int nv = 0; nv < QV; nv++) totex += k_max0(ROW(v2c, nv));
        if (totex > (float)QV - 0.01f) return nit;
    }
    return Q65_ERR_NOCONV;
#undef ROW
#undef C2V
}

int q65_bp_decode(float *intr, float *mem, int max_iters, uint8_t msg[13], uint8_t cw[63], int (*should_abort)(void))
{
    float *v2c = mem, *edges = mem + (uint32_t)QNMSG * 64u;
    uint8_t px[QK], py[QV], crc[2];
    for (uint32_t i = QNUSER * 64u; i < QK * 64u; i++) intr[i] = UNI;      /* the punctured CRC symbols */
    int it = bp_extrinsic(v2c, intr, edges, max_iters, should_abort);
    if (it < 0) return it;
    for (int k = 0; k < QK; k++) {                       /* MAP decision on the information symbols */
        const float *e = v2c + 64 * k, *in = intr + 64 * k;
        float cmax = 0.0f; int imax = -1;
        for (int j = 63; j >= 0; j--) { float v = e[j] * in[j]; if (v >= cmax) { cmax = v; imax = j; } }
        if (imax < 0) return Q65_ERR_NOCONV;
        px[k] = (uint8_t)imax;
    }
#ifdef Q65_TUNABLE
    memcpy(q65_bp_last, px, QK);
#endif
    q65_crc12(px, crc);
    if (crc[0] != px[QNUSER] || crc[1] != px[QNUSER + 1]) return Q65_ERR_CRC;
    q65_qra_encode(px, py);
    memcpy(msg, px, QNUSER);
    memcpy(cw, py, QNUSER);
    memcpy(cw + QNUSER, py + QK, QNC);
    return it;
}

/* ===================================================================================================== decoder */
typedef struct {
    uint32_t nsps, bpt, t_step, bps, min_bin, max_bin;
    float df;
    int ibwa;
} geom_t;

uint32_t q65_nsps(int period_s) { return period_s == 15 ? 1200u : period_s == 30 ? 2400u : period_s == 60 ? 4800u : 0u; }

static int geom_init(geom_t *g, int period_s, int submode)
{
    uint32_t nsps = q65_nsps(period_s);
    if (!nsps || submode < 0 || submode > 4) return -1;
    g->nsps = nsps; g->bpt = 1u << submode; g->t_step = nsps / 8u;
    g->bps = QM * (2u + g->bpt);
    g->df = (float)Q65_FS / (float)nsps;
    if (nsps / 2u < QM + 65u * g->bpt + QM) return -1;
    g->min_bin = QM - g->bpt;                            /* 64 bins of metric window below tone 1 ... */
    g->max_bin = nsps / 2u - QM - 65u * g->bpt;          /* ... and above tone 64 */
    /* the default search range 900 .. 1100 Hz must be usable */
    if ((float)g->min_bin * g->df > 900.0f || (float)g->max_bin * g->df < 1100.0f) return -1;
    g->ibwa = submode == 0 ? 1 : submode == 1 ? 3 : 8;   /* q65_decode.f90 */
    return 0;
}

int q65_supported(int period_s, int submode) { geom_t g; return geom_init(&g, period_s, submode) == 0; }
float q65_f_min(int period_s, int submode) { geom_t g; return geom_init(&g, period_s, submode) ? 0.0f : (float)g.min_bin * g.df; }
float q65_f_max(int period_s, int submode) { geom_t g; return geom_init(&g, period_s, submode) ? 0.0f : (float)g.max_bin * g.df; }

typedef struct { uint32_t fmin_bin, nbins, row_min, row_max_start, last_needed, n_starts, nominal; int empty; } sgeom_t;

/* 0, or -1 for invalid parameters.  sg->empty: nothing to search in a capture of `total` samples. */
static int sync_geom(const geom_t *g, const q65_params_t *p, uint32_t total, sgeom_t *sg)
{
    if (!(p->f_hi > p->f_lo) || !(p->nominal_start_s >= 0.0f) || !(p->dt_early_s >= 0.0f) || !(p->dt_late_s >= 0.0f)) return -1;
    if (p->nominal_start_s > 600.0f || p->dt_early_s > 60.0f || p->dt_late_s > 60.0f) return -1;
    float lo = p->f_lo / g->df, hi = p->f_hi / g->df;
    if (lo < 0.0f) lo = 0.0f;                            /* both clamped: no out-of-range float -> uint32 cast (fuzz finding) */
    if (lo > 1.0e6f) lo = 1.0e6f;
    if (hi < 0.0f) hi = 0.0f;
    if (hi > 1.0e6f) hi = 1.0e6f;
    uint32_t fmin = (uint32_t)lo, fmax = (uint32_t)hi;   /* floor, ceil */
    if ((float)fmax < hi) fmax++;
    if (fmin < g->min_bin) fmin = g->min_bin;
    if (fmax > g->max_bin) fmax = g->max_bin;
    if (fmax < fmin) return -1;
    sg->fmin_bin = fmin; sg->nbins = fmax - fmin + 1u;
    float rows_per_sec = (float)Q65_FS / (float)g->t_step;
    uint32_t early = (uint32_t)dm_iround(p->dt_early_s * rows_per_sec), late = (uint32_t)dm_iround(p->dt_late_s * rows_per_sec);
    sg->nominal = (uint32_t)(p->nominal_start_s * (float)Q65_FS + 0.5f);
    uint32_t nominal_row = sg->nominal / g->t_step;
    uint32_t n_time_total = total >= g->nsps ? (total - g->nsps) / g->t_step + 1u : 0u;
    uint32_t frame_rows = 84u * 8u + 1u;
    uint32_t max_by_frame = n_time_total > frame_rows ? n_time_total - frame_rows : 0u;
    sg->row_min = nominal_row > early ? nominal_row - early : 0u;
    sg->row_max_start = nominal_row + late < max_by_frame ? nominal_row + late : max_by_frame;
    sg->empty = n_time_total < frame_rows || sg->row_max_start < sg->row_min;
    if (sg->empty) { sg->row_max_start = sg->row_min; sg->n_starts = 1u; sg->last_needed = sg->row_min; return 0; }
    sg->n_starts = sg->row_max_start - sg->row_min + 1u;
    sg->last_needed = sg->row_max_start + 84u * 8u;
    return 0;
}

static uint32_t work_floats(const geom_t *g, const sgeom_t *sg, uint32_t *low_out)
{
    uint32_t F = q65_rfft_floats(g->nsps);
    uint32_t low = Q65_BP_FLOATS > F + g->bps ? Q65_BP_FLOATS : F + g->bps;
    if (cfft_floats(g->nsps) + g->bps > low) low = cfft_floats(g->nsps) + g->bps;
    uint32_t need = low + NFADE * BLOCK, sync = F + sg->nbins + sg->n_starts * sg->nbins;
    uint32_t snr = F + 2u * (4u * (10u * g->bpt > 64u ? 10u * g->bpt : 64u) + 1u);
    if (sync > need) need = sync;
    if (snr > need) need = snr;
    if (low_out) *low_out = low;
    return need;
}

uint32_t q65_work_need(const q65_params_t *p, uint32_t nsamples)
{
    geom_t g; sgeom_t sg;
    if (!p || geom_init(&g, p->period_s, p->submode) || sync_geom(&g, p, nsamples, &sg)) return 0;
    return work_floats(&g, &sg, 0) * (uint32_t)sizeof(float);
}

/* one step of the b90 sweep: the Lorentzian weights t / (1 + t) and the Es/No metric degraded for that spread */
typedef struct { int ibw; uint32_t hlen; float es_no_metric; float w[65]; } fade_t;

static void fade_init(fade_t *f, int ibw, float baud)
{
    const float esno = 6.0f * (15.0f / 65.0f) * 1.9054607f;      /* q65_init: Eb/No 2.8 dB, m R */
    float b90 = 1.0f;
    for (int i = 0; i < ibw; i++) b90 *= 1.72f;
    float b = b90 / baud / 0.576f, lb = dm_logf(b);             /* B90 Ts scaled to the QRA64 symbol length */
    int hidx = (int)dm_floorf(lb / dm_logf(1.09f) - 0.499f);
    if (hidx < 0) hidx = 0;
    if (hidx > 63) hidx = 63;
    f->ibw = ibw;
    f->es_no_metric = esno * dm_expf(8.0f * lb / dm_logf(240.0f) * (2.302585093f / 10.0f));
    f->hlen = (uint32_t)(q65_lor_off[hidx + 1] - q65_lor_off[hidx]);
    for (uint32_t k = 0; k < f->hlen; k++) { float t = q65_lor_tap[q65_lor_off[hidx] + k] * f->es_no_metric; f->w[k] = t / (1.0f + t); }
}

/* weighted window sums of one wide row for the 64 tones (the metric without the 1 / noise variance factor) */
static void metric_row(const fade_t *f, const float *row, uint32_t bpt, float *out)
{
    uint32_t hhsz = f->hlen - 1u, hlast = 2u * hhsz;
    const float *w = f->w;
    for (uint32_t k = 0; k < QM; k++) {
        const float *win = row + (QM - hhsz) + k * bpt;
        float acc = 0.0f;
        for (uint32_t j = 0; j < hhsz; j++) acc += w[j] * (win[j] + win[hlast - j]);
        out[k] = acc + w[hhsz] * win[hhsz];
    }
}

static void metric_to_prob(float *r, float noise_var)
{
    float mx = 0.0f, sum = 0.0f;
    for (uint32_t j = 0; j < QM; j++) { r[j] /= noise_var; if (r[j] > mx) mx = r[j]; }
    for (uint32_t j = 0; j < QM; j++) {
        float x = r[j] - mx;
        if (!(x > -85.0f)) x = -85.0f;
        r[j] = dm_expf(x); sum += r[j];
    }
    float inv = sum > 0.0f ? 1.0f / sum : 0.0f;
    for (uint32_t j = 0; j < QM; j++) r[j] *= inv;
    sum = 0.0f;
    for (uint32_t j = 0; j < QM; j++) sum += r[j];
    if (!(sum > 0.0f)) { for (uint32_t j = 0; j < QM; j++) r[j] = UNI; }
    else { inv = 1.0f / sum; for (uint32_t j = 0; j < QM; j++) r[j] *= inv; }
}

typedef struct { uint32_t base_bin, start; float syncpwr, score; uint8_t smooth; int8_t side; } cand_t;

/* knobs (writable on the host with -DQ65_TUNABLE: test/sweep_q65.c) */
#ifdef Q65_TUNABLE
q65_tune_t q65_tune = { Q65_TUNE_DEFAULTS };
q65_trace_t q65_trace;
q65_result_t q65_trace_last[Q65_MAXOUT];
int q65_trace_nlast;
void (*q65_trace_word_fn)(const q65_word_t *w);
#define TR_RESULT(i, r) (q65_trace_last[i] = *(r), q65_trace_nlast = (i) + 1)
#define TR_RESET() (q65_trace_nlast = 0)
#define TUNE q65_tune
#define TR(field, path, n) (q65_trace.field[path] += (uint32_t)(n))
#else
static const q65_tune_t q65_tune_c = { Q65_TUNE_DEFAULTS };
#define TUNE q65_tune_c
#define TR(field, path, n) ((void)0)
#define TR_RESULT(i, r) ((void)0)
#define TR_RESET() ((void)0)
#endif

typedef struct { int ibw, iters, nhard; float plog, gap; } dec_t;

/* how well the channel itself supports a codeword (63 data symbols) under the intrinsics it was decoded from */
static void word_metrics(const float *intr, const uint8_t *cw, dec_t *o)
{
    o->nhard = 0; o->plog = 0.0f; o->gap = 0.0f;
    for (int s = 0; s < NDATA; s++) {
        const float *pr = intr + (uint32_t)q65_intr_row(s) * QM;
        int best = 0;
        for (int j = 1; j < (int)QM; j++) if (pr[j] > pr[best]) best = j;
        float lp = dm_logf(pr[cw[s]] > 1.0e-30f ? pr[cw[s]] : 1.0e-30f), lb = dm_logf(pr[best] > 1.0e-30f ? pr[best] : 1.0e-30f);
        o->nhard += best == (int)cw[s];
        o->plog += lp;
        o->gap += lp - lb;
    }
}


typedef struct {
    const int16_t *pcm; uint32_t total;
    q65_calls_t *calls;             /* hash resolution (may be 0) */
    geom_t g; sgeom_t sg;
    float *W; uint32_t low;
    int (*poll)(void);              /* budget_poll when a budget is set, else the caller's hook (may be 0) */
    uint8_t dpos[NDATA];
} ctx_t;

/* work budget (q65_params_t.max_polls): every poll point counts; when the budget is used up the decode is stopped
 * like an abort.  File scope because the building blocks take a plain int (*)(void) hook; one decode at a time
 * (the period engine's mode lock). */
static struct { int (*user)(void); uint32_t left; uint8_t hit, keep; } q65_budget;
static int budget_poll(void)
{
    if (q65_budget.keep) {                               /* SNR pass of a decode already found: still yields to the */
        if (q65_budget.user) (void)q65_budget.user();    /* caller, but neither the budget nor an abort stops it */
        return 0;
    }
    if (q65_budget.hit) return 1;
    if (q65_budget.left == 0u) { q65_budget.hit = 1; return 1; }
    q65_budget.left--;
    return q65_budget.user ? q65_budget.user() : 0;
}

#define POLL(c) ((c)->poll && (c)->poll())

/* The strongest local maxima over frequency (+- one tone spacing) of the best start per bin are inserted, strongest
 * first, after the n0 candidates already listed, up to nmax in all.  smooth: skip maxima next to a listed candidate.
 * best_si: nbins floats of scratch.  Returns the new count or Q65_ERR_ABORT. */
static int pick_cands(ctx_t *c, const float *comb, float *best_si, float noise_floor, cand_t *cand, int n0, int nmax, int smooth)
{
    const geom_t *g = &c->g; const sgeom_t *sg = &c->sg;
    uint32_t nbins = sg->nbins;
    float *best = c->W + q65_rfft_floats(g->nsps);       /* the row buffer */
    int n = n0;
    if (nmax > Q65_MAXCAND) nmax = Q65_MAXCAND;
    for (uint32_t b = 0; b < nbins; b++) { best[b] = 0.0f; best_si[b] = 0.0f; }
    for (uint32_t si = 0; si < sg->n_starts; si++) {
        const float *d = comb + si * nbins;
        if ((si & 15u) == 15u && POLL(c)) return Q65_ERR_ABORT;
        for (uint32_t b = 0; b < nbins; b++) if (d[b] > best[b]) { best[b] = d[b]; best_si[b] = (float)si; }
    }
    for (uint32_t b = 0; b < nbins; b++) {
        float pwr = best[b];
        if (!(pwr > 0.0f)) continue;
        uint32_t lo = b > g->bpt ? b - g->bpt : 0u, hi = b + g->bpt < nbins - 1u ? b + g->bpt : nbins - 1u;
        int ismax = 1;
        for (uint32_t q = lo; q <= hi && ismax; q++) if (best[q] > pwr) ismax = 0;
        if (!ismax) continue;
        uint32_t bin = sg->fmin_bin + b, start = (sg->row_min + (uint32_t)best_si[b]) * g->t_step;
        if (smooth) {
            int dup = 0;
            for (int q = 0; q < n0; q++)
                if (cand[q].base_bin + 1u >= bin && cand[q].base_bin <= bin + 1u && cand[q].start + 2u * g->t_step >= start && cand[q].start <= start + 2u * g->t_step) dup = 1;
            if (dup) continue;
        }
        int at = n;
        while (at > n0 && pwr > cand[at - 1].syncpwr) at--;
        if (at >= nmax) continue;
        for (int q = n < nmax ? n : nmax - 1; q > at; q--) cand[q] = cand[q - 1];
        float denom = pwr + noise_floor * (float)NSYNC;
        cand[at].base_bin = bin; cand[at].start = start;
        cand[at].syncpwr = pwr;
        cand[at].score = denom > 0.0f ? pwr / denom : 0.0f;
        cand[at].smooth = (uint8_t)smooth;
        {   /* which neighbour bin holds more sync power: the side a signal off the bin grid lies on */
            const float *d = comb + (uint32_t)best_si[b] * nbins;
            cand[at].side = (b + 1u < nbins ? d[b + 1u] : 0.0f) > (b > 0u ? d[b - 1u] : 0.0f) ? 1 : -1;
        }
        if (n < nmax) n++;
    }
    return n;
}

/* one forward pass: sync-tone rows -> comb accumulator -> the strongest candidates.  Returns their count or
 * Q65_ERR_ABORT. */
static int scan_sync(ctx_t *c, cand_t *cand)
{
    const geom_t *g = &c->g; const sgeom_t *sg = &c->sg;
    uint32_t nbins = sg->nbins, F = q65_rfft_floats(g->nsps);
    q65_rfft_t fft;
    float *row = c->W + F, *comb = row + nbins;
    double noise_sum = 0.0; uint32_t noise_rows = 0;
    int rc = rfft_init(&fft, g->nsps, c->W, 0, c->poll);
    if (rc) return rc;
    memset(comb, 0, (size_t)sg->n_starts * nbins * sizeof(float));
    for (uint32_t r = sg->row_min; r <= sg->last_needed; r++) {
        if (POLL(c)) return Q65_ERR_ABORT;
        q65_rfft(&fft, c->pcm + r * g->t_step);
        q65_rfft_powers(&fft, sg->fmin_bin, row, nbins);
        float s = 0.0f;
        for (uint32_t b = 0; b < nbins; b++) s += row[b];
        noise_sum += (double)s; noise_rows++;
        for (int i = 0; i < NSYNC; i++) {
            uint32_t off = (uint32_t)sync_pos[i] * 8u;
            if (r < sg->row_min + off) break;
            uint32_t st = r - off;
            if (st > sg->row_max_start) continue;
            float *d = comb + (st - sg->row_min) * nbins;
            for (uint32_t b = 0; b < nbins; b++) d[b] += row[b];
        }
    }
    float noise_floor = noise_rows ? (float)(noise_sum / ((double)noise_rows * (double)nbins)) : 1.0f;
    int n = pick_cands(c, comb, fft.z, noise_floor, cand, 0, TUNE.ncand, 0);
    if (n < 0) return n;
    /* Doppler-spread signals: the sync tone is smeared over several bins, so the comb is smoothed along frequency
     * as WSJT-X smooths its symbol spectra (q65_symspec: int(0.5 * mode^2) passes of a 1-2-1 filter) and its
     * strongest maxima are tried as well. */
    uint32_t nsmo = g->bpt * g->bpt / 2u;
    if (TUNE.nsmooth > 0 && nsmo > 1u && nbins > 2u) {
        for (uint32_t si = 0; si < sg->n_starts; si++) {
            float *d = comb + si * nbins;
            if (POLL(c)) return Q65_ERR_ABORT;
            for (uint32_t q = 0; q < nsmo; q++) {
                float prev = d[0];
                for (uint32_t b = 1; b + 1u < nbins; b++) { float x = d[b]; d[b] = 0.25f * prev + 0.5f * x + 0.25f * d[b + 1u]; prev = x; }
            }
        }
        n = pick_cands(c, comb, fft.z, noise_floor, cand, n, n + TUNE.nsmooth, 1);
    }
    return n;
}

/* WSJT-X q65_snr: composite tone-aligned power spectrum of the 85 symbols, two guard bands of nsum bins as the
 * baseline, integrated excess power referred to 2500 Hz.  Fallback (window does not fit): decoded tone against the
 * mean of the other 63.  0 or Q65_ERR_ABORT. */
static int snr_pass(ctx_t *c, const cand_t *cd, const uint8_t *cw, float *snr_out)
{
    const geom_t *g = &c->g;
    uint32_t F = q65_rfft_floats(g->nsps), n_freq = g->nsps / 2u;
    uint32_t nsum = 10u * g->bpt, n50 = (uint32_t)dm_iround(50.0f / g->df);
    if (n50 > nsum) nsum = n50;
    if (nsum < 1u) nsum = 1u;
    uint32_t bb = cd->base_bin, ia = bb > 2u * nsum ? bb - 2u * nsum : 0u, ib = bb + 2u * nsum < n_freq - 1u ? bb + 2u * nsum : n_freq - 1u;
    int ok = ib - ia >= 2u * nsum;
    uint32_t width = ok ? ib - ia + 1u : 0u;
    q65_rfft_t fft;
    float *spec = c->W + F, *pw = spec + width, t64[1];
    float xsig = 0.0f, xnoi = 0.0f;
    int rc = rfft_init(&fft, g->nsps, c->W, 0, c->poll);
    if (rc) return rc;
    for (uint32_t i = 0; i < width; i++) spec[i] = 0.0f;
    for (uint32_t sym = 0, si = 0, dk = 0; sym < NSYM; sym++) {
        uint32_t itone = 0;
        if (POLL(c)) return Q65_ERR_ABORT;
        q65_rfft(&fft, c->pcm + cd->start + sym * g->nsps);
        if (si < NSYNC && sync_pos[si] == sym) si++;
        else {
            uint32_t t = cw[dk++];
            float sig = 0.0f, tot = 0.0f;
            for (uint32_t tone = 0; tone < QM; tone++) {
                q65_rfft_powers(&fft, bb + g->bpt + tone * g->bpt, t64, 1u);
                tot += t64[0];
                if (tone == t) sig = t64[0];
            }
            xsig += sig; xnoi += (tot - sig) / 63.0f;
            itone = t + 1u;
        }
        if (ok) {
            uint32_t lo = ia + g->bpt * itone, hi = ib + g->bpt * itone;
            if (hi > n_freq - 1u) hi = n_freq - 1u;
            if (hi >= lo) {
                uint32_t n = hi - lo + 1u;
                q65_rfft_powers(&fft, lo, pw, n);
                for (uint32_t i = 0; i < n; i++) spec[i] += pw[i];
            }
        }
    }
    float bw = 10.0f * dm_log10f(2500.0f / (g->df * (float)g->bpt)), wide = -24.0f;
    if (xnoi > 1.0e-30f) {
        float ratio = xsig / xnoi - 1.0f;
        if (ratio > 0.001f) { wide = 10.0f * dm_log10f(ratio) - bw; if (wide < -24.0f) wide = -24.0f; if (wide > 49.0f) wide = 49.0f; }
    } else if (xsig > 1.0e-30f) wide = 49.0f;
    *snr_out = wide;
    if (!ok) return 0;
    float sum = 0.0f, area = 0.0f;
    for (uint32_t i = 0; i < nsum; i++) sum += spec[i];
    for (uint32_t i = width - nsum; i < width; i++) sum += spec[i];
    float avg = sum / (2.0f * (float)nsum);
    if (!(avg > 0.0f)) return 0;
    for (uint32_t i = nsum; i < width - nsum; i++) area += spec[i] / avg - 1.0f;
    if (!(area > 1.0f)) area = 1.0f;
    *snr_out = 10.0f * dm_log10f(area) - 10.0f * dm_log10f(2500.0f / g->df);
    return 0;
}

/* extraction + b90 sweep of one candidate; shift8 != 0: with the spectrum taken shift8 / 8 bins above the bin grid
 * (complex FFT of the frequency-shifted window).  1: decoded (msg, cw, *ibw, *iters), 0: no decode, Q65_ERR_ABORT. */
/* Acceptance test of a CRC-valid word, the same for every message type: the channel must support the word
 * (plog = sum of ln p over the 63 data symbols).  Measured 2026-12-08 on 51 200 periods near threshold
 * (out/digi/q65_gate.txt): of the wrong codewords BP converges on, 27 % have plog > -192; of the right ones 98.3 %
 * (a refused right word is often found again at another b90 step). */
static int accept_word(const dec_t *o) { return o->plog > TUNE.min_plog; }

static int try_cand(ctx_t *c,const cand_t *cd, int shift8, const fade_t *fades, int nf, int path, uint8_t *msg, uint8_t *cw, char *text, uint32_t cap, dec_t *o)
{
    const geom_t *g = &c->g;
    uint32_t F = shift8 ? cfft_floats(g->nsps) : q65_rfft_floats(g->nsps), bps = g->bps;
    if (cd->base_bin < g->min_bin || cd->base_bin > g->max_bin || cd->start + NSYM * g->nsps > c->total) return 0;
    uint32_t wide = cd->base_bin + g->bpt - QM;
    uint32_t step = (uint32_t)(int32_t)(536870912.0 * (double)shift8 / (double)g->nsps);    /* 2^32 * (shift8 / 8) / nsps */
    q65_rfft_t fft;
    float *row = c->W + F, *blocks = c->W + c->low;
    double raw_sum = 0.0;
    int rc = rfft_init(&fft, g->nsps, c->W, shift8 != 0, c->poll);
    if (rc) return rc;
    for (uint32_t k = 0; k < NDATA; k++) {
        const int16_t *x = c->pcm + cd->start + (uint32_t)c->dpos[k] * g->nsps;
        if (POLL(c)) return Q65_ERR_ABORT;
        if (shift8) {
            cfft_load_shifted(&fft, x, step);
            if (POLL(c)) return Q65_ERR_ABORT;
            fft_stages(&fft); cfft_powers(&fft, wide, row, bps);
        }
        else { q65_rfft(&fft, x); q65_rfft_powers(&fft, wide, row, bps); }
        float s = 0.0f;
        for (uint32_t b = 0; b < bps; b++) s += row[b];
        raw_sum += (double)s;
        if (POLL(c)) return Q65_ERR_ABORT;
        uint32_t r = (uint32_t)q65_intr_row((int)k) * QM;
        for (int bi = 0; bi < nf; bi++) metric_row(&fades[bi], row, g->bpt, blocks + (uint32_t)bi * BLOCK + r);
    }
    float raw_mean = (float)(raw_sum / ((double)bps * (double)NDATA));
    if (!(raw_mean > 0.0f)) return 0;
    for (int bi = 0; bi < nf; bi++) {
        float *intr = blocks + (uint32_t)bi * BLOCK;
        float noise_var = raw_mean / (1.0f + fades[bi].es_no_metric / (float)bps);
        if (POLL(c)) return Q65_ERR_ABORT;
        for (int s = 0; s < NDATA; s++) metric_to_prob(intr + (uint32_t)q65_intr_row(s) * QM, noise_var);
        rc = q65_bp_decode(intr, c->W, TUNE.iters, msg, cw, c->poll);
        if (rc == Q65_ERR_ABORT) return rc;
        TR(bp_runs, path, 1); TR(bp_iters, path, rc >= 0 ? rc : rc == Q65_ERR_CRC ? 1 : TUNE.iters);
        TR(bp_conv, path, rc != Q65_ERR_NOCONV);
#ifdef Q65_TUNABLE
        if (rc == Q65_ERR_CRC && q65_trace_word_fn) {   /* the wrong words: the population the acceptance test must refuse */
            uint8_t y[QV], cw2[NDATA]; dec_t m2; q65_word_t w;
            q65_qra_encode(q65_bp_last, y);
            memcpy(cw2, y, QNUSER); memcpy(cw2 + QNUSER, y + QK, QNC);
            word_metrics(intr, cw2, &m2);
            memset(&w, 0, sizeof w);
            memcpy(w.user, q65_bp_last, QNUSER);
            w.path = path; w.ibw = fades[bi].ibw; w.iters = -1; w.crc_ok = 0;
            w.valid = q65_unpack77(q65_bp_last, c->calls, text, cap) == 0;
            w.nhard = m2.nhard; w.plog = m2.plog; w.gap = m2.gap;
            q65_trace_word_fn(&w);
        }
#endif
        if (rc < 0) continue;
        TR(crc_ok, path, 1);
        o->ibw = fades[bi].ibw; o->iters = rc;
        word_metrics(intr, cw, o);
        int valid = q65_unpack77(msg, c->calls, text, cap) == 0;
#ifdef Q65_TUNABLE
        if (q65_trace_word_fn) {
            q65_word_t w;
            memset(&w, 0, sizeof w);
            memcpy(w.user, msg, QNUSER);
            w.path = path; w.ibw = o->ibw; w.iters = rc; w.crc_ok = 1; w.valid = valid;
            w.nhard = o->nhard; w.plog = o->plog; w.gap = o->gap;
            q65_trace_word_fn(&w);
        }
#endif
        /* CRC-12 passed.  Belief propagation that converges on a wrong codeword passes it once in 4096, and a period
         * runs up to 56 BP attempts (seen: '31RCN 9R7AZD JO81' for 'CQ SP6ABC JO81', Q65-60E at -27 dB, the
         * off-grid retry).  The payload must be a valid 77-bit message (q65_unpack77, every type) and the channel
         * must support the word well enough (q65_accept, the same test for every message type). */
        if (!valid) { TR(rejected, path, 1); continue; }
        if (!accept_word(o)) { TR(implaus, path, 1); continue; }
        return 1;
    }
    return 0;
}

int q65_decode(const int16_t *pcm, uint32_t n, const q65_params_t *p, q65_result_t *out, int maxout,
               void *work, uint32_t work_len, int (*should_abort)(void))
{
    ctx_t c;
    cand_t cand[Q65_MAXCAND];
    fade_t fades[NFADE], ext[NFADE];
    int nout = 0, next;
    if (!pcm || !p || !out || maxout <= 0 || !work || ((uintptr_t)work & 7u)) return Q65_ERR_ARGS;
    if (geom_init(&c.g, p->period_s, p->submode) || sync_geom(&c.g, p, n, &c.sg)) return Q65_ERR_ARGS;
    if (work_floats(&c.g, &c.sg, &c.low) > work_len / sizeof(float)) return Q65_ERR_ARGS;
    TR_RESET();
    if (c.sg.empty) return 0;
    c.pcm = pcm; c.total = n; c.W = (float *)work; c.poll = should_abort; c.calls = p->calls;
    q65_budget.user = should_abort; q65_budget.left = p->max_polls ? p->max_polls : 0xFFFFFFFFu; q65_budget.hit = 0; q65_budget.keep = 0;
    c.poll = budget_poll;
    for (uint32_t sym = 0, si = 0, k = 0; sym < NSYM; sym++) {
        if (si < NSYNC && sync_pos[si] == sym) si++; else c.dpos[k++] = (uint8_t)sym;
    }
    for (int i = 0; i < NFADE; i++) fade_init(&fades[i], c.g.ibwa + i, c.g.df);
    /* Extension of the source's sweep: sub-modes B..E start at ibw = 3 / 8 (b90 = 5 / 77 Hz), tuned for Doppler-spread
     * paths; a signal without spread decodes 2 dB weaker with the narrow steps below ibwa, so the strongest
     * candidates get those as a second set. */
    next = c.g.ibwa - 1 < NFADE ? c.g.ibwa - 1 : NFADE;
    for (int i = 0; i < NFADE; i++) fade_init(&ext[i], 1 + i, c.g.df);

    int nc = scan_sync(&c, cand);
    if (nc < 0) return q65_budget.hit ? 0 : nc;
    uint32_t span = 65u * c.g.bpt;
    uint32_t done[Q65_MAXCAND]; int ndone = 0;
    for (int i = 0; i < nc && nout < maxout; i++) {
        uint8_t msg[QNUSER], cw[NDATA];
        q65_result_t *r = &out[nout];
        int skip = 0, shift8 = 0, path = cand[i].smooth ? Q65_PATH_SMOOTH : Q65_PATH_SRC;
        dec_t dc = { 0, 0, 0, 0.0f, 0.0f };
        for (int q = 0; q < ndone; q++)                  /* inside the band of a signal already decoded */
            if (cand[i].base_bin + span >= done[q] && cand[i].base_bin <= done[q] + span) skip = 1;
        if (skip) continue;
        TR(attempts, path, 1);
        int rc = try_cand(&c, &cand[i], 0, fades, NFADE, path, msg, cw, r->msg, sizeof r->msg, &dc);
        if (rc == 0 && next > 0 && !cand[i].smooth && i < TUNE.ext_cands) {
            path = Q65_PATH_EXT; TR(attempts, path, 1);
            rc = try_cand(&c, &cand[i], 0, ext, next, path, msg, cw, r->msg, sizeof r->msg, &dc);
        }
        if (rc == 0 && !cand[i].smooth && i < TUNE.frac_cands && TUNE.frac8) {     /* off the bin grid: see q65dec.h */
            shift8 = cand[i].side * TUNE.frac8;
            path = Q65_PATH_FRAC; TR(attempts, path, 1);
            rc = try_cand(&c, &cand[i], shift8, ext, NFADE, path, msg, cw, r->msg, sizeof r->msg, &dc);
            if (rc <= 0) shift8 = 0;
        }
        if (rc == Q65_ERR_ABORT) return nout ? nout : q65_budget.hit ? 0 : Q65_ERR_ABORT;
        if (rc <= 0) continue;
        for (int q = 0; q < nout; q++) {                 /* the same text again */
            const char *a = out[q].msg, *b = r->msg;
            while (*a && *a == *b) { a++; b++; }
            if (*a == *b) skip = 1;
        }
        if (skip) continue;
        float snr = 0.0f;
        /* a decode found is never lost: its SNR pass (about 100 polls) runs even after the budget or an abort (review
         * finding); after an abort the caller's hook no longer yields, so that pass then runs in one slice */
        q65_budget.keep = 1;
        int src = snr_pass(&c, &cand[i], cw, &snr);
        q65_budget.keep = 0;
        if (src) return nout ? nout : q65_budget.hit ? 0 : Q65_ERR_ABORT;     /* cannot happen: keep never aborts */
        r->freq_hz = ((float)cand[i].base_bin + 0.125f * (float)shift8) * c.g.df;
        r->dt_s = ((float)cand[i].start - (float)c.sg.nominal) / (float)Q65_FS;
        r->snr_db = snr; r->iters = dc.iters; r->ibw = dc.ibw; r->sync = cand[i].score;
        r->path = (uint8_t)path; r->cand = (uint8_t)i; r->nhard = (uint8_t)dc.nhard; r->plog = dc.plog;
        memcpy(r->user, msg, QNUSER);
        q65_calls_learn(c.calls, msg);                   /* its complete calls resolve later hashes */
        TR(accepted, path, 1); TR_RESULT(nout, r);
        done[ndone++] = cand[i].base_bin;
        nout++;
    }
    return nout;
}
