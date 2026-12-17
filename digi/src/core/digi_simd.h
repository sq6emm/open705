/* SPDX-License-Identifier: MIT
 * digi_simd.h - the vector kernels of the library behind one portable interface: NEON intrinsics on the target
 * (Cortex-A9: VFPv3 + NEON, no fused multiply-add) and plain C everywhere else (-DDIGI_NO_NEON forces plain C).
 *
 * Both variants do the same floating-point operations in the same order: sums are kept in four partial
 * accumulators (the NEON lanes; element i goes to accumulator i mod 4), reduced as (a0 + a2) + (a1 + a3), and the
 * n mod 4 trailing elements are added one by one.  Every product is rounded before it is added (vmla / vmls are
 * not fused on ARMv7, and the library is built with -ffp-contract=off), so the two variants return identical bits
 * for normal numbers.  Stated tolerance (what the tests accept): 1e-6 relative to the sum of magnitudes; the only
 * expected source of a difference is NEON's flush-to-zero for subnormal values (below 1.2e-38).
 * All pointers may be unaligned; n may be any length including 0.
 */
#ifndef DIGI_SIMD_H
#define DIGI_SIMD_H
#include <stdint.h>

#if defined(__ARM_NEON) && !defined(DIGI_NO_NEON)
#include <arm_neon.h>
#define DS_NEON 1
static inline float ds_hsum_(float32x4_t v)
{
    float32x2_t t = vadd_f32(vget_low_f32(v), vget_high_f32(v));
    return vget_lane_f32(vpadd_f32(t, t), 0);
}
#else
#define DS_NEON 0
#endif

/* bit reversal of a 32-bit word (FFT permutation) */
static inline uint32_t ds_rbit(uint32_t x)
{
#if defined(__arm__) && defined(__ARM_ARCH) && __ARM_ARCH >= 7
    uint32_t r;
    __asm__("rbit %0, %1" : "=r"(r) : "r"(x));
    return r;
#else
    x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
    x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
    x = ((x >> 4) & 0x0f0f0f0fu) | ((x & 0x0f0f0f0fu) << 4);
    return __builtin_bswap32(x);
#endif
}

/* sum a[i] b[i]  (FIR / correlation) */
static inline float ds_dot(const float *a, const float *b, uint32_t n)
{
    uint32_t i = 0;
    float s;
#if DS_NEON
    float32x4_t acc = vdupq_n_f32(0.0f);
    for (; i < (n & ~3u); i += 4) acc = vmlaq_f32(acc, vld1q_f32(a + i), vld1q_f32(b + i));
    s = ds_hsum_(acc);
#else
    float c0 = 0.0f, c1 = 0.0f, c2 = 0.0f, c3 = 0.0f;
    for (; i < (n & ~3u); i += 4) { c0 += a[i] * b[i]; c1 += a[i + 1] * b[i + 1]; c2 += a[i + 2] * b[i + 2]; c3 += a[i + 3] * b[i + 3]; }
    s = (c0 + c2) + (c1 + c3);
#endif
    for (; i < n; i++) s += a[i] * b[i];
    return s;
}

/* two FIR sums over the same input: *s1 = sum x[i] h1[i], *s2 = sum x[i] h2[i]
 * (real signal with complex taps, or I and Q with ds_dot2(h, i, q, ...)) */
static inline void ds_dot2(const float *x, const float *h1, const float *h2, uint32_t n, float *s1, float *s2)
{
    uint32_t i = 0;
    float p, q;
#if DS_NEON
    float32x4_t a1 = vdupq_n_f32(0.0f), a2 = vdupq_n_f32(0.0f);
    for (; i < (n & ~3u); i += 4) {
        const float32x4_t v = vld1q_f32(x + i);
        a1 = vmlaq_f32(a1, v, vld1q_f32(h1 + i));
        a2 = vmlaq_f32(a2, v, vld1q_f32(h2 + i));
    }
    p = ds_hsum_(a1); q = ds_hsum_(a2);
#else
    float c[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, d[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (; i < (n & ~3u); i += 4)
        for (int l = 0; l < 4; l++) { c[l] += x[i + l] * h1[i + l]; d[l] += x[i + l] * h2[i + l]; }
    p = (c[0] + c[2]) + (c[1] + c[3]); q = (d[0] + d[2]) + (d[1] + d[3]);
#endif
    for (; i < n; i++) { p += x[i] * h1[i]; q += x[i] * h2[i]; }
    *s1 = p; *s2 = q;
}

/* complex dot product, split format: sum (ar + j ai)(br + j bi) */
static inline void ds_cdot(const float *ar, const float *ai, const float *br, const float *bi, uint32_t n, float *sr, float *si)
{
    uint32_t i = 0;
    float p, q;
#if DS_NEON
    float32x4_t xr = vdupq_n_f32(0.0f), xi = vdupq_n_f32(0.0f);
    for (; i < (n & ~3u); i += 4) {
        const float32x4_t a = vld1q_f32(ar + i), b = vld1q_f32(ai + i), c = vld1q_f32(br + i), d = vld1q_f32(bi + i);
        xr = vmlaq_f32(xr, a, c); xr = vmlsq_f32(xr, b, d);
        xi = vmlaq_f32(xi, a, d); xi = vmlaq_f32(xi, b, c);
    }
    p = ds_hsum_(xr); q = ds_hsum_(xi);
#else
    float c[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, d[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (; i < (n & ~3u); i += 4)
        for (int l = 0; l < 4; l++) {
            c[l] += ar[i + l] * br[i + l]; c[l] -= ai[i + l] * bi[i + l];
            d[l] += ar[i + l] * bi[i + l]; d[l] += ai[i + l] * br[i + l];
        }
    p = (c[0] + c[2]) + (c[1] + c[3]); q = (d[0] + d[2]) + (d[1] + d[3]);
#endif
    for (; i < n; i++) { p += ar[i] * br[i]; p -= ai[i] * bi[i]; q += ar[i] * bi[i]; q += ai[i] * br[i]; }
    *sr = p; *si = q;
}

/* 16-term complex dot product whose first operand is four separate 4-vectors:
 * sum over k < 4, m < 4 of (ar[k][m] + j ai[k][m]) (br[4k + m] + j bi[4k + m]) */
static inline void ds_cdot4x4(const float *const ar[4], const float *const ai[4], const float *br, const float *bi, float *sr, float *si)
{
#if DS_NEON
    float32x4_t xr = vdupq_n_f32(0.0f), xi = vdupq_n_f32(0.0f);
    for (int k = 0; k < 4; k++) {
        const float32x4_t a = vld1q_f32(ar[k]), b = vld1q_f32(ai[k]), c = vld1q_f32(br + 4 * k), d = vld1q_f32(bi + 4 * k);
        xr = vmlaq_f32(xr, a, c); xr = vmlsq_f32(xr, b, d);
        xi = vmlaq_f32(xi, a, d); xi = vmlaq_f32(xi, b, c);
    }
    *sr = ds_hsum_(xr); *si = ds_hsum_(xi);
#else
    float c[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, d[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (int k = 0; k < 4; k++)
        for (int l = 0; l < 4; l++) {
            c[l] += ar[k][l] * br[4 * k + l]; c[l] -= ai[k][l] * bi[4 * k + l];
            d[l] += ar[k][l] * bi[4 * k + l]; d[l] += ai[k][l] * br[4 * k + l];
        }
    *sr = (c[0] + c[2]) + (c[1] + c[3]); *si = (d[0] + d[2]) + (d[1] + d[3]);
#endif
}

/* complex correlation, split format: sum (ar + j ai) conj(br + j bi) */
static inline void ds_cdotc(const float *ar, const float *ai, const float *br, const float *bi, uint32_t n, float *sr, float *si)
{
    uint32_t i = 0;
    float p, q;
#if DS_NEON
    float32x4_t xr = vdupq_n_f32(0.0f), xi = vdupq_n_f32(0.0f);
    for (; i < (n & ~3u); i += 4) {
        const float32x4_t a = vld1q_f32(ar + i), b = vld1q_f32(ai + i), c = vld1q_f32(br + i), d = vld1q_f32(bi + i);
        xr = vmlaq_f32(xr, a, c); xr = vmlaq_f32(xr, b, d);
        xi = vmlaq_f32(xi, b, c); xi = vmlsq_f32(xi, a, d);
    }
    p = ds_hsum_(xr); q = ds_hsum_(xi);
#else
    float c[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, d[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (; i < (n & ~3u); i += 4)
        for (int l = 0; l < 4; l++) {
            c[l] += ar[i + l] * br[i + l]; c[l] += ai[i + l] * bi[i + l];
            d[l] += ai[i + l] * br[i + l]; d[l] -= ar[i + l] * bi[i + l];
        }
    p = (c[0] + c[2]) + (c[1] + c[3]); q = (d[0] + d[2]) + (d[1] + d[3]);
#endif
    for (; i < n; i++) { p += ar[i] * br[i]; p += ai[i] * bi[i]; q += ai[i] * br[i]; q -= ar[i] * bi[i]; }
    *sr = p; *si = q;
}

/* the same with 16-bit I/Q input (WSPR's 375 S/s capture): sum (id + j qd) conj(c + j s) */
static inline void ds_cdotc_s16(const int16_t *id, const int16_t *qd, const float *c, const float *s, uint32_t n, float *sr, float *si)
{
    uint32_t i = 0;
    float p, q;
#if DS_NEON
    float32x4_t xr = vdupq_n_f32(0.0f), xi = vdupq_n_f32(0.0f);
    for (; i < (n & ~3u); i += 4) {
        const float32x4_t a = vcvtq_f32_s32(vmovl_s16(vld1_s16(id + i))), b = vcvtq_f32_s32(vmovl_s16(vld1_s16(qd + i)));
        const float32x4_t cc = vld1q_f32(c + i), d = vld1q_f32(s + i);
        xr = vmlaq_f32(xr, a, cc); xr = vmlaq_f32(xr, b, d);
        xi = vmlaq_f32(xi, b, cc); xi = vmlsq_f32(xi, a, d);
    }
    p = ds_hsum_(xr); q = ds_hsum_(xi);
#else
    float cc[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, d[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    for (; i < (n & ~3u); i += 4)
        for (int l = 0; l < 4; l++) {
            const float a = (float)id[i + l], b = (float)qd[i + l];
            cc[l] += a * c[i + l]; cc[l] += b * s[i + l];
            d[l] += b * c[i + l]; d[l] -= a * s[i + l];
        }
    p = (cc[0] + cc[2]) + (cc[1] + cc[3]); q = (d[0] + d[2]) + (d[1] + d[3]);
#endif
    for (; i < n; i++) { const float a = (float)id[i], b = (float)qd[i]; p += a * c[i]; p += b * s[i]; q += b * c[i]; q -= a * s[i]; }
    *sr = p; *si = q;
}

/* power spectrum of interleaved complex data: p[k] = re^2 + im^2 */
static inline void ds_power(const float *z, float *p, uint32_t n)
{
    uint32_t k = 0;
#if DS_NEON
    for (; k < (n & ~3u); k += 4) {
        const float32x4x2_t v = vld2q_f32(z + 2 * k);
        vst1q_f32(p + k, vmlaq_f32(vmulq_f32(v.val[0], v.val[0]), v.val[1], v.val[1]));
    }
#endif
    for (; k < n; k++) { float t = z[2 * k] * z[2 * k]; t += z[2 * k + 1] * z[2 * k + 1]; p[k] = t; }
}

/* accumulated power spectrum: p[k] += re^2 + im^2 (interleaved input) */
static inline void ds_power_acc(const float *z, float *p, uint32_t n)
{
    uint32_t k = 0;
#if DS_NEON
    for (; k < (n & ~3u); k += 4) {
        const float32x4x2_t v = vld2q_f32(z + 2 * k);
        vst1q_f32(p + k, vaddq_f32(vld1q_f32(p + k), vmlaq_f32(vmulq_f32(v.val[0], v.val[0]), v.val[1], v.val[1])));
    }
#endif
    for (; k < n; k++) { float t = z[2 * k] * z[2 * k]; t += z[2 * k + 1] * z[2 * k + 1]; p[k] += t; }
}

/* out[i] = a[i] b[i]  (windowing) */
static inline void ds_mul(const float *a, const float *b, float *out, uint32_t n)
{
    uint32_t i = 0;
#if DS_NEON
    for (; i < (n & ~3u); i += 4) vst1q_f32(out + i, vmulq_f32(vld1q_f32(a + i), vld1q_f32(b + i)));
#endif
    for (; i < n; i++) out[i] = a[i] * b[i];
}

/* windowed 16-bit I/Q to interleaved complex: z[2i] = id[i] w[i], z[2i+1] = qd[i] w[i] */
static inline void ds_win_iq16(const int16_t *id, const int16_t *qd, const float *w, float *z, uint32_t n)
{
    uint32_t i = 0;
#if DS_NEON
    for (; i < (n & ~3u); i += 4) {
        const float32x4_t ww = vld1q_f32(w + i);
        float32x4x2_t v;
        v.val[0] = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vld1_s16(id + i))), ww);
        v.val[1] = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vld1_s16(qd + i))), ww);
        vst2q_f32(z + 2 * i, v);
    }
#endif
    for (; i < n; i++) { z[2 * i] = (float)id[i] * w[i]; z[2 * i + 1] = (float)qd[i] * w[i]; }
}

/* out[i] = (vr[i] + br)^2 + (vi[i] + bi)^2  (squared magnitude of a set of complex values plus a common offset) */
static inline void ds_norm2_off(const float *vr, const float *vi, float br, float bi, float *out, uint32_t n)
{
    uint32_t i = 0;
#if DS_NEON
    const float32x4_t ob = vdupq_n_f32(br), oi = vdupq_n_f32(bi);
    for (; i < (n & ~3u); i += 4) {
        const float32x4_t a = vaddq_f32(vld1q_f32(vr + i), ob), b = vaddq_f32(vld1q_f32(vi + i), oi);
        vst1q_f32(out + i, vmlaq_f32(vmulq_f32(a, a), b, b));
    }
#endif
    for (; i < n; i++) { const float a = vr[i] + br, b = vi[i] + bi; float t = a * a; t += b * b; out[i] = t; }
}

/* largest element (n >= 1) */
static inline float ds_max(const float *a, uint32_t n)
{
    uint32_t i = 0;
    float m = a[0];
#if DS_NEON
    if (n >= 4) {
        float32x4_t v = vld1q_f32(a);
        float32x2_t t;
        for (i = 4; i < (n & ~3u); i += 4) v = vmaxq_f32(v, vld1q_f32(a + i));
        t = vmax_f32(vget_low_f32(v), vget_high_f32(v));
        m = vget_lane_f32(vpmax_f32(t, t), 0);
    }
#endif
    for (; i < n; i++) if (a[i] > m) m = a[i];
    return m;
}

/* One radix-4 FFT pass (decimation in time, forward) over one block of 4 q interleaved complex points:
 * z = [a | b | c | d] (q points each), w = q twiddles (re, im) of exp(-2 pi i k / (4 q)).
 *   t1 = w^2 b, t2 = w c, t3 = w^3 d;  A = (a + t1) + (t2 + t3), C = (a + t1) - (t2 + t3),
 *   B = (a - t1) - j (t2 - t3),  D = (a - t1) + j (t2 - t3);  w^2 and w^3 are formed from w.  q >= 1. */
static inline void ds_fft_r4(float *z, const float *w, uint32_t q)
{
    uint32_t k = 0;
    float *pa = z, *pb = z + 2 * q, *pc = z + 4 * q, *pd = z + 6 * q;
#if DS_NEON
    for (; k < (q & ~3u); k += 4) {
        const float32x4x2_t W = vld2q_f32(w + 2 * k);
        float32x4x2_t a = vld2q_f32(pa + 2 * k), b = vld2q_f32(pb + 2 * k), c = vld2q_f32(pc + 2 * k), d = vld2q_f32(pd + 2 * k);
        const float32x4_t wr = W.val[0], wi = W.val[1];
        const float32x4_t w2r = vmlsq_f32(vmulq_f32(wr, wr), wi, wi), wri = vmulq_f32(wr, wi), w2i = vaddq_f32(wri, wri);
        const float32x4_t w3r = vmlsq_f32(vmulq_f32(w2r, wr), w2i, wi), w3i = vmlaq_f32(vmulq_f32(w2r, wi), w2i, wr);
        const float32x4_t t1r = vmlsq_f32(vmulq_f32(b.val[0], w2r), b.val[1], w2i), t1i = vmlaq_f32(vmulq_f32(b.val[0], w2i), b.val[1], w2r);
        const float32x4_t t2r = vmlsq_f32(vmulq_f32(c.val[0], wr), c.val[1], wi), t2i = vmlaq_f32(vmulq_f32(c.val[0], wi), c.val[1], wr);
        const float32x4_t t3r = vmlsq_f32(vmulq_f32(d.val[0], w3r), d.val[1], w3i), t3i = vmlaq_f32(vmulq_f32(d.val[0], w3i), d.val[1], w3r);
        const float32x4_t s0r = vaddq_f32(a.val[0], t1r), s0i = vaddq_f32(a.val[1], t1i);
        const float32x4_t s1r = vsubq_f32(a.val[0], t1r), s1i = vsubq_f32(a.val[1], t1i);
        const float32x4_t s2r = vaddq_f32(t2r, t3r), s2i = vaddq_f32(t2i, t3i);
        const float32x4_t s3r = vsubq_f32(t2r, t3r), s3i = vsubq_f32(t2i, t3i);
        a.val[0] = vaddq_f32(s0r, s2r); a.val[1] = vaddq_f32(s0i, s2i);
        c.val[0] = vsubq_f32(s0r, s2r); c.val[1] = vsubq_f32(s0i, s2i);
        b.val[0] = vaddq_f32(s1r, s3i); b.val[1] = vsubq_f32(s1i, s3r);
        d.val[0] = vsubq_f32(s1r, s3i); d.val[1] = vaddq_f32(s1i, s3r);
        vst2q_f32(pa + 2 * k, a); vst2q_f32(pb + 2 * k, b); vst2q_f32(pc + 2 * k, c); vst2q_f32(pd + 2 * k, d);
    }
#endif
    for (; k < q; k++) {
        const float wr = w[2 * k], wi = w[2 * k + 1];
        const float w2r = wr * wr - wi * wi, wri = wr * wi, w2i = wri + wri;
        const float w3r = w2r * wr - w2i * wi, w3i = w2r * wi + w2i * wr;
        const float ar = pa[2 * k], ai = pa[2 * k + 1], br = pb[2 * k], bi = pb[2 * k + 1];
        const float cr = pc[2 * k], ci = pc[2 * k + 1], dr = pd[2 * k], di = pd[2 * k + 1];
        const float t1r = br * w2r - bi * w2i, t1i = br * w2i + bi * w2r;
        const float t2r = cr * wr - ci * wi, t2i = cr * wi + ci * wr;
        const float t3r = dr * w3r - di * w3i, t3i = dr * w3i + di * w3r;
        const float s0r = ar + t1r, s0i = ai + t1i, s1r = ar - t1r, s1i = ai - t1i;
        const float s2r = t2r + t3r, s2i = t2i + t3i, s3r = t2r - t3r, s3i = t2i - t3i;
        pa[2 * k] = s0r + s2r; pa[2 * k + 1] = s0i + s2i;
        pc[2 * k] = s0r - s2r; pc[2 * k + 1] = s0i - s2i;
        pb[2 * k] = s1r + s3i; pb[2 * k + 1] = s1i - s3r;
        pd[2 * k] = s1r - s3i; pd[2 * k + 1] = s1i + s3r;
    }
}

/* The first pass of an FFT whose log2 size is even: radix 4 without twiddles over nblk blocks of 4 interleaved
 * complex points (bit-reversed input). */
static inline void ds_fft_first4(float *z, uint32_t nblk)
{
    for (uint32_t b = 0; b < nblk; b++) {
        float *p = z + 8 * b;
#if DS_NEON
        const float32x4_t v0 = vld1q_f32(p), v1 = vld1q_f32(p + 4);
        const float32x2_t s0 = vadd_f32(vget_low_f32(v0), vget_high_f32(v0)), s1 = vsub_f32(vget_low_f32(v0), vget_high_f32(v0));
        const float32x2_t s2 = vadd_f32(vget_low_f32(v1), vget_high_f32(v1)), s3 = vsub_f32(vget_low_f32(v1), vget_high_f32(v1));
        const float32x2_t r = vrev64_f32(s3);                                            /* (s3i, s3r) */
        const float32x2_t t = vset_lane_f32(-vget_lane_f32(r, 1), r, 1);                  /* (s3i, -s3r) */
        vst1q_f32(p, vcombine_f32(vadd_f32(s0, s2), vadd_f32(s1, t)));
        vst1q_f32(p + 4, vcombine_f32(vsub_f32(s0, s2), vsub_f32(s1, t)));
#else
        const float s0r = p[0] + p[2], s0i = p[1] + p[3], s1r = p[0] - p[2], s1i = p[1] - p[3];
        const float s2r = p[4] + p[6], s2i = p[5] + p[7], s3r = p[4] - p[6], s3i = p[5] - p[7];
        p[0] = s0r + s2r; p[1] = s0i + s2i; p[4] = s0r - s2r; p[5] = s0i - s2i;
        p[2] = s1r + s3i; p[3] = s1i - s3r; p[6] = s1r - s3i; p[7] = s1i + s3r;
#endif
    }
}

/* The first two passes of an FFT whose log2 size is odd, fused: over nblk blocks of 8 interleaved complex points
 * (bit-reversed input), a radix-2 pass without twiddles followed by ds_fft_r4 with q = 2 (w: its two twiddles,
 * 1 and exp(-2 pi i / 8)).  Same arithmetic as those two passes; the NEON variant takes two blocks per step. */
static inline void ds_fft_first8(float *z, const float *w, uint32_t nblk)
{
    uint32_t b = 0;
#if DS_NEON
    {
        const float32x4_t wv = vld1q_f32(w);
        const float32x4x2_t W = vuzpq_f32(wv, wv);
        const float32x4_t wr = W.val[0], wi = W.val[1];
        const float32x4_t w2r = vmlsq_f32(vmulq_f32(wr, wr), wi, wi), wri = vmulq_f32(wr, wi), w2i = vaddq_f32(wri, wri);
        const float32x4_t w3r = vmlsq_f32(vmulq_f32(w2r, wr), w2i, wi), w3i = vmlaq_f32(vmulq_f32(w2r, wi), w2i, wr);
        for (; b < (nblk & ~1u); b += 2) {
            float *p = z + 16 * b;
            float32x4_t y[8];
            for (int i = 0; i < 8; i++) {
                const float32x4_t x = vld1q_f32(p + 4 * i);
                y[i] = vcombine_f32(vadd_f32(vget_low_f32(x), vget_high_f32(x)), vsub_f32(vget_low_f32(x), vget_high_f32(x)));
            }
            const float32x4x2_t a = vuzpq_f32(y[0], y[4]), bb = vuzpq_f32(y[1], y[5]), c = vuzpq_f32(y[2], y[6]), d = vuzpq_f32(y[3], y[7]);
            const float32x4_t t1r = vmlsq_f32(vmulq_f32(bb.val[0], w2r), bb.val[1], w2i), t1i = vmlaq_f32(vmulq_f32(bb.val[0], w2i), bb.val[1], w2r);
            const float32x4_t t2r = vmlsq_f32(vmulq_f32(c.val[0], wr), c.val[1], wi), t2i = vmlaq_f32(vmulq_f32(c.val[0], wi), c.val[1], wr);
            const float32x4_t t3r = vmlsq_f32(vmulq_f32(d.val[0], w3r), d.val[1], w3i), t3i = vmlaq_f32(vmulq_f32(d.val[0], w3i), d.val[1], w3r);
            const float32x4_t s0r = vaddq_f32(a.val[0], t1r), s0i = vaddq_f32(a.val[1], t1i);
            const float32x4_t s1r = vsubq_f32(a.val[0], t1r), s1i = vsubq_f32(a.val[1], t1i);
            const float32x4_t s2r = vaddq_f32(t2r, t3r), s2i = vaddq_f32(t2i, t3i);
            const float32x4_t s3r = vsubq_f32(t2r, t3r), s3i = vsubq_f32(t2i, t3i);
            const float32x4x2_t oa = vzipq_f32(vaddq_f32(s0r, s2r), vaddq_f32(s0i, s2i));
            const float32x4x2_t oc = vzipq_f32(vsubq_f32(s0r, s2r), vsubq_f32(s0i, s2i));
            const float32x4x2_t ob = vzipq_f32(vaddq_f32(s1r, s3i), vsubq_f32(s1i, s3r));
            const float32x4x2_t od = vzipq_f32(vsubq_f32(s1r, s3i), vaddq_f32(s1i, s3r));
            vst1q_f32(p, oa.val[0]); vst1q_f32(p + 16, oa.val[1]);
            vst1q_f32(p + 4, ob.val[0]); vst1q_f32(p + 20, ob.val[1]);
            vst1q_f32(p + 8, oc.val[0]); vst1q_f32(p + 24, oc.val[1]);
            vst1q_f32(p + 12, od.val[0]); vst1q_f32(p + 28, od.val[1]);
        }
    }
#endif
    for (; b < nblk; b++) {
        float *p = z + 16 * b;
        for (int i = 0; i < 16; i += 4) {
            const float ar = p[i], ai = p[i + 1], br = p[i + 2], bi = p[i + 3];
            p[i] = ar + br; p[i + 1] = ai + bi; p[i + 2] = ar - br; p[i + 3] = ai - bi;
        }
        ds_fft_r4(p, w, 2);
    }
}

/* Four phasor tables at once (one per lane, e.g. the four tones of a 4-FSK symbol), by the recurrence
 *   c[0] = 1, s[0] = 0;  c[j] = c[j-1] cd - s[j-1] sd,  s[j] = c[j-1] sd + s[j-1] cd
 * c4[4 j + m], s4[4 j + m]: sample j of table m; cd[m], sd[m]: cos / sin of the phase step of table m.
 * Each lane does exactly the scalar recurrence (same operations, same order), so the result is the same bits. */
static inline void ds_rot4(float *c4, float *s4, const float *cd, const float *sd, uint32_t n)
{
    if (n == 0) return;
#if DS_NEON
    const float32x4_t vc = vld1q_f32(cd), vs = vld1q_f32(sd);
    float32x4_t c = vdupq_n_f32(1.0f), s = vdupq_n_f32(0.0f);
    vst1q_f32(c4, c); vst1q_f32(s4, s);
    for (uint32_t j = 1; j < n; j++) {
        const float32x4_t cn = vmlsq_f32(vmulq_f32(c, vc), s, vs);
        s = vmlaq_f32(vmulq_f32(c, vs), s, vc); c = cn;
        vst1q_f32(c4 + 4 * j, c); vst1q_f32(s4 + 4 * j, s);
    }
#else
    for (int m = 0; m < 4; m++) { c4[m] = 1.0f; s4[m] = 0.0f; }
    for (uint32_t j = 1; j < n; j++)
        for (int m = 0; m < 4; m++) {
            const float c = c4[4 * j - 4 + m], s = s4[4 * j - 4 + m];
            c4[4 * j + m] = c * cd[m] - s * sd[m]; s4[4 * j + m] = c * sd[m] + s * cd[m];
        }
#endif
}

/* 16-bit I/Q against four phasor tables (layout of ds_rot4), sample by sample in order:
 *   ai[m] += id[j] c4[4j+m] + qd[j] s4[4j+m],   aq[m] += qd[j] c4[4j+m] - id[j] s4[4j+m]
 * (sum of (id + j qd) conj(c + j s) per table; ai / aq are read and updated).  The lanes are the tables, not
 * partial sums, so each sum is accumulated in sample order exactly as a scalar loop does. */
static inline void ds_corr4_s16(const int16_t *id, const int16_t *qd, const float *c4, const float *s4, uint32_t n, float *ai, float *aq)
{
#if DS_NEON
    float32x4_t xi = vld1q_f32(ai), xq = vld1q_f32(aq);
    for (uint32_t j = 0; j < n; j++) {
        const float32x4_t a = vdupq_n_f32((float)id[j]), b = vdupq_n_f32((float)qd[j]);
        const float32x4_t c = vld1q_f32(c4 + 4 * j), s = vld1q_f32(s4 + 4 * j);
        xi = vaddq_f32(xi, vmlaq_f32(vmulq_f32(a, c), b, s));
        xq = vaddq_f32(xq, vmlsq_f32(vmulq_f32(b, c), a, s));
    }
    vst1q_f32(ai, xi); vst1q_f32(aq, xq);
#else
    for (uint32_t j = 0; j < n; j++) {
        const float a = (float)id[j], b = (float)qd[j];
        for (int m = 0; m < 4; m++) {
            ai[m] += a * c4[4 * j + m] + b * s4[4 * j + m];
            aq[m] += b * c4[4 * j + m] - a * s4[4 * j + m];
        }
    }
#endif
}

#endif
