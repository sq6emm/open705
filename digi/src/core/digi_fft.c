/* SPDX-License-Identifier: MIT
 * digi_fft.c - power-of-two FFT: complex in place (forward / inverse), real forward / inverse (packed, via a
 * half-size complex FFT) and real power spectrum.
 *
 * Decimation in time: bit reversal (RBIT on the target), one pass without twiddles (radix 2 when log2 n is odd,
 * radix 4 otherwise), then radix-4 passes (ds_fft_r4 in digi_simd.h: NEON, four butterflies per iteration, or the
 * same arithmetic in plain C).  The caller's table of n floats holds, for every block length L = n, n/2, ... 8, the
 * L/4 twiddles exp(-2 pi i k / L) in sequence (at float offset n - L), so every pass reads its twiddles with unit
 * stride; the squares and cubes a radix-4 butterfly needs are formed in the kernel.  The same table therefore
 * serves all smaller sizes, and its first block (L = n) is the untangling table of the real transforms.
 */
#include "digi.h"
#include "digi_math.h"
#include "digi_simd.h"

int digi_fft_init(digi_fft_t *f, uint32_t n, float *tab)
{
    if (!f || !tab || n < 8 || n > 65536 || (n & (n - 1))) return DIGI_ERR_ARG;
    for (uint32_t L = n; L >= 8; L >>= 1) {
        float *t = tab + (n - L);
        for (uint32_t k = 0; k < L / 4; k++) {
            double s, c;
            dm_sincos(6.283185307179586477 * (double)k / (double)L, &s, &c);
            t[2 * k] = (float)c; t[2 * k + 1] = (float)-s;
        }
    }
    tab[n - 4] = tab[n - 3] = tab[n - 2] = tab[n - 1] = 0.0f;
    f->n = n; f->tab = tab;
    return 0;
}

int digi_fft_sub(const digi_fft_t *f, uint32_t n, digi_fft_t *sub)
{
    if (!f || !sub || !f->tab || n < 8 || n > f->n || (n & (n - 1))) return DIGI_ERR_ARG;
    sub->n = n; sub->tab = f->tab + (f->n - n);
    return 0;
}

static void fft_passes(const float *t, uint32_t m, float *z);

/* forward FFT of m complex points (m: power of two >= 2); t: the table of a size-m plan (unused for m < 8) */
static void fft_core(const float *t, uint32_t m, float *z)
{
    const uint32_t lg = (uint32_t)__builtin_ctz(m), sh = 32u - lg;
    for (uint32_t i = 1; i + 1 < m; i++) {
        const uint32_t j = ds_rbit(i) >> sh;
        if (i < j) {
            const float tr = z[2 * i], ti = z[2 * i + 1];
            z[2 * i] = z[2 * j]; z[2 * i + 1] = z[2 * j + 1];
            z[2 * j] = tr; z[2 * j + 1] = ti;
        }
    }
    fft_passes(t, m, z);
}

/* the passes alone: z holds the input in bit-reversed order */
static void fft_passes(const float *t, uint32_t m, float *z)
{
    const uint32_t lg = (uint32_t)__builtin_ctz(m);
    uint32_t L;
    if (m < 8) {                                 /* m = 2 or 4 (only as the half size of a real transform) */
        if (m == 4) ds_fft_first4(z, 1);
        else { const float ar = z[0], ai = z[1], br = z[2], bi = z[3]; z[0] = ar + br; z[1] = ai + bi; z[2] = ar - br; z[3] = ai - bi; }
        return;
    }
    if (lg & 1u) { ds_fft_first8(z, t + (m - 8), m >> 3); L = 32; }     /* radix 2, then radix 4 with q = 2 */
    else { ds_fft_first4(z, m >> 2); L = 16; }
    for (; L <= m; L <<= 2) {
        const float *w = t + (m - L);
        const uint32_t q = L >> 2;
        for (uint32_t b = 0; b < m; b += L) ds_fft_r4(z + 2 * b, w, q);
    }
}

void digi_fft(const digi_fft_t *f, float *z) { fft_core(f->tab, f->n, z); }

/* the same for input the caller already stored in bit-reversed order (z[2 r(i)], z[2 r(i) + 1] = point i; r = the
 * bit reversal of log2 n bits): a zero-padded window is loaded straight into place and no permutation pass is needed */
void digi_fft_br(const digi_fft_t *f, float *z) { fft_passes(f->tab, f->n, z); }

void digi_ifft(const digi_fft_t *f, float *z)
{
    const uint32_t n = f->n;
    for (uint32_t i = 0; i < n; i++) z[2 * i + 1] = -z[2 * i + 1];
    fft_core(f->tab, n, z);
    for (uint32_t i = 0; i < n; i++) z[2 * i + 1] = -z[2 * i + 1];
}

/* Real transforms: z[i] = x[2i] + j x[2i+1], Z = FFT_m(z), m = n/2.  With A = Z[k], B = Z[m-k], w = exp(-2 pi i k / n):
 *   E = (A + conj B) / 2, D = (A - conj B) / 2, P = w D:   X[k] = E - j P,   X[m-k] = conj(E) - j conj(P). */
void digi_rfft(const digi_fft_t *f, float *x)
{
    const uint32_t n = f->n, m = n >> 1;
    const float *w = f->tab;
    fft_core(f->tab + m, m, x);
    { const float a = x[0], b = x[1]; x[0] = a + b; x[1] = a - b; }
    for (uint32_t k = 1; k < m / 2; k++) {
        const uint32_t k2 = m - k;
        const float ar = x[2 * k], ai = x[2 * k + 1], br = x[2 * k2], bi = x[2 * k2 + 1];
        const float er = 0.5f * (ar + br), ei = 0.5f * (ai - bi), dr = 0.5f * (ar - br), di = 0.5f * (ai + bi);
        const float wr = w[2 * k], wi = w[2 * k + 1];
        const float pr = wr * dr - wi * di, pi = wr * di + wi * dr;
        x[2 * k] = er + pi; x[2 * k + 1] = ei - pr;
        x[2 * k2] = er - pi; x[2 * k2 + 1] = -ei - pr;
    }
    x[m + 1] = -x[m + 1];
}

void digi_irfft(const digi_fft_t *f, float *x)
{
    const uint32_t n = f->n, m = n >> 1;
    const float *w = f->tab;
    const float sc = 1.0f / (float)m, hs = 0.5f * sc;
    /* Z[k] from X (scaled by 1/m, conjugated for the forward core) */
    { const float a = x[0], b = x[1]; x[0] = hs * (a + b); x[1] = -hs * (a - b); }
    for (uint32_t k = 1; k < m / 2; k++) {
        const uint32_t k2 = m - k;
        const float ur = x[2 * k], ui = x[2 * k + 1], vr = x[2 * k2], vi = x[2 * k2 + 1];
        const float er = hs * (ur + vr), ei = hs * (ui - vi), pr = -hs * (ui + vi), pi = hs * (ur - vr);
        const float wr = w[2 * k], wi = w[2 * k + 1];
        const float dr = wr * pr + wi * pi, di = wr * pi - wi * pr;
        x[2 * k] = er + dr; x[2 * k + 1] = -(ei + di);
        x[2 * k2] = er - dr; x[2 * k2 + 1] = ei - di;
    }
    x[m] = sc * x[m]; x[m + 1] = sc * x[m + 1];             /* Z[m/2] = conj X[m/2], conjugated again */
    fft_core(f->tab + m, m, x);
    for (uint32_t i = 0; i < m; i++) x[2 * i + 1] = -x[2 * i + 1];
}

void digi_rfft_power(const digi_fft_t *f, float *x, float *p)
{
    const uint32_t n = f->n, m = n >> 1;
    const float *w = f->tab;
    uint32_t k = 1;
    fft_core(f->tab + m, m, x);
    p[0] = (x[0] + x[1]) * (x[0] + x[1]);
    p[m] = (x[0] - x[1]) * (x[0] - x[1]);
#if DS_NEON
    {
        const float32x4_t half = vdupq_n_f32(0.5f);
        for (; k + 4 <= m / 2; k += 4) {
            const float32x4x2_t A = vld2q_f32(x + 2 * k), Bq = vld2q_f32(x + 2 * (m - k - 3)), W = vld2q_f32(w + 2 * k);
            float32x4_t br = vrev64q_f32(Bq.val[0]), bi = vrev64q_f32(Bq.val[1]);
            float32x4_t er, ei, dr, di, pr, pi, xr, xi, yr, yi, py;
            br = vextq_f32(br, br, 2); bi = vextq_f32(bi, bi, 2);
            er = vmulq_f32(half, vaddq_f32(A.val[0], br)); ei = vmulq_f32(half, vsubq_f32(A.val[1], bi));
            dr = vmulq_f32(half, vsubq_f32(A.val[0], br)); di = vmulq_f32(half, vaddq_f32(A.val[1], bi));
            pr = vmlsq_f32(vmulq_f32(W.val[0], dr), W.val[1], di); pi = vmlaq_f32(vmulq_f32(W.val[0], di), W.val[1], dr);
            xr = vaddq_f32(er, pi); xi = vsubq_f32(ei, pr); yr = vsubq_f32(er, pi); yi = vaddq_f32(ei, pr);
            vst1q_f32(p + k, vmlaq_f32(vmulq_f32(xr, xr), xi, xi));
            py = vrev64q_f32(vmlaq_f32(vmulq_f32(yr, yr), yi, yi));
            vst1q_f32(p + (m - k - 3), vextq_f32(py, py, 2));
        }
    }
#endif
    for (; k < m / 2; k++) {
        const uint32_t k2 = m - k;
        const float ar = x[2 * k], ai = x[2 * k + 1], br = x[2 * k2], bi = x[2 * k2 + 1];
        const float er = 0.5f * (ar + br), ei = 0.5f * (ai - bi), dr = 0.5f * (ar - br), di = 0.5f * (ai + bi);
        const float wr = w[2 * k], wi = w[2 * k + 1];
        const float pr = wr * dr - wi * di, pi = wr * di + wi * dr;
        const float xr = er + pi, xi = ei - pr, yr = er - pi, yi = ei + pr;
        p[k] = xr * xr + xi * xi;
        p[k2] = yr * yr + yi * yi;
    }
    p[m / 2] = x[m] * x[m] + x[m + 1] * x[m + 1];
}
