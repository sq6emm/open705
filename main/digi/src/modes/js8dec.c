/* SPDX-License-Identifier: GPL-3.0-or-later
 * js8dec.c - JS8 decoder (see js8dec.h).  Own code; the air interface and the LDPC tables follow JS8Call (GPL-3,
 * js8call/js8call a7ff1be0: lib/js8/genjs8.f90, lib/ft8/bpdecode174.f90, JS8.cpp encode / CRC12). */
#include <stdint.h>
#include <string.h>
#include "digi.h"
#include "digi_math.h"
#include "js8dec.h"
#include "js8_tab.h"

const js8_sub_t js8_subs[JS8_NSUB] = {
    { 1280, 500, 15000, 0, "Normal" }, { 800, 200, 10000, 1, "Fast" }, { 400, 100, 6000, 1, "Turbo" }, { 2560, 500, 30000, 1, "Slow" } };
const uint8_t js8_costas[2][3][7] = {
    { { 4, 2, 5, 6, 1, 3, 0 }, { 4, 2, 5, 6, 1, 3, 0 }, { 4, 2, 5, 6, 1, 3, 0 } },
    { { 0, 6, 2, 3, 5, 4, 1 }, { 1, 5, 0, 2, 3, 6, 4 }, { 2, 5, 0, 6, 4, 1, 3 } } };
static const char A72[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-+";

/* ---------------------------------------------------------------------------------------------- payload, CRC, encoder */
static uint16_t crc12(const uint8_t *b, int n)          /* boost::augmented_crc<12, 0xc06> ^ 42 (JS8.cpp CRC12) */
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++)
        for (int k = 7; k >= 0; k--) {
            uint32_t top = (r >> 11) & 1u;
            r = ((r << 1) | ((b[i] >> k) & 1u)) & 0xfffu;
            if (top) r ^= 0xc06u;
        }
    return (uint16_t)(r ^ 42u);
}
static void bytes75(const uint8_t m[87], uint8_t by[11])
{
    memset(by, 0, 11);
    for (int i = 0; i < 75; i++) if (m[i]) by[i / 8] |= (uint8_t)(0x80u >> (i % 8));
}
int js8_pack87(const char frame[12], int bits3, uint8_t m[87])
{
    uint8_t by[11]; uint16_t c;
    for (int i = 0; i < 12; i++) {
        int v = -1;
        for (int k = 0; k < 64; k++) if (A72[k] == frame[i]) { v = k; break; }
        if (v < 0) return -1;
        for (int k = 0; k < 6; k++) m[6 * i + k] = (uint8_t)((v >> (5 - k)) & 1);
    }
    for (int k = 0; k < 3; k++) m[72 + k] = (uint8_t)((bits3 >> (2 - k)) & 1);
    bytes75(m, by);
    c = crc12(by, 11);
    for (int k = 0; k < 12; k++) m[75 + k] = (uint8_t)((c >> (11 - k)) & 1u);
    return 0;
}
int js8_unpack87(const uint8_t m[87], char frame[13], uint8_t *bits3)
{
    uint8_t by[11]; uint16_t c = 0;
    for (int k = 0; k < 12; k++) c = (uint16_t)((c << 1) | m[75 + k]);
    bytes75(m, by);
    if (crc12(by, 11) != c) return 0;
    for (int i = 0; i < 12; i++) {
        int v = 0;
        for (int k = 0; k < 6; k++) v = (v << 1) | m[6 * i + k];
        frame[i] = A72[v];
    }
    frame[12] = 0;
    *bits3 = (uint8_t)((m[72] << 2) | (m[73] << 1) | m[74]);
    return 1;
}
static int gen_bit(int i, int j)
{
    char h = js8_gen[i][j / 4];
    int v = h <= '9' ? h - '0' : h - 'a' + 10;
    return (v >> (3 - j % 4)) & 1;
}
static int data_pos(int j) { return j < 29 ? 7 + j : 43 + (j - 29); }       /* data symbol j -> channel symbol */
void js8_tones(const uint8_t m[87], int costas, uint8_t tones[79])
{
    uint8_t it[174], cw[174];
    for (int i = 0; i < 87; i++) {
        int p = 0;
        for (int j = 0; j < 87; j++) p ^= gen_bit(i, j) & m[j];
        it[i] = (uint8_t)p; it[87 + i] = m[i];
    }
    for (int k = 0; k < 174; k++) cw[js8_colorder[k]] = it[k];
    for (int b = 0; b < 3; b++) for (int i = 0; i < 7; i++) tones[36 * b + i] = js8_costas[costas ? 1 : 0][b][i];
    for (int j = 0; j < 58; j++) tones[data_pos(j)] = (uint8_t)(cw[3 * j] * 4 + cw[3 * j + 1] * 2 + cw[3 * j + 2]);
}

/* ---------------------------------------------------------------------------------------------- belief propagation */
static inline float th2(float x)                         /* tanh(x / 2), Pade-type, |err| < 0.003 */
{
    float y = 0.5f * x;
    if (y > 4.97f) return 1.0f;
    if (y < -4.97f) return -1.0f;
    { float y2 = y * y; return y * (27.0f + y2) / (27.0f + 9.0f * y2); }
}
static inline float atanh2(float x)                      /* 2 atanh(x) (as bpdecode174's platanh, piecewise linear) */
{
    float z = x < 0 ? -x : x, y;
    if (z <= 0.664f) y = z / 0.83f;
    else if (z <= 0.9217f) y = (z - 0.4064f) / 0.322f;
    else if (z <= 0.9951f) y = (z - 0.8378f) / 0.0524f;
    else if (z <= 0.9998f) y = (z - 0.9914f) / 0.0012f;
    else y = 7.0f;
    return 2.0f * (x < 0 ? -y : y);
}
int js8_bp(const float llr[174], int maxit, uint8_t m[87])
{
    float tov[174][3], toc[87][7], zn[174];
    uint8_t cw[174];
    int nclast = 0, ncnt = 0, ncheck = 87;
    memset(tov, 0, sizeof tov);
    for (int it = 0; it <= maxit; it++) {
        for (int n = 0; n < 174; n++) { zn[n] = llr[n] + tov[n][0] + tov[n][1] + tov[n][2]; cw[n] = zn[n] < 0.0f; }
        ncheck = 0;
        for (int i = 0; i < 87; i++) {
            int s = 0;
            for (int k = 0; k < js8_nrw[i]; k++) s ^= cw[js8_Nm[i][k]];
            ncheck += s;
        }
        if (!ncheck) break;
        if (it > 0) {                                    /* bpdecode174's early stop */
            if (ncheck - nclast < 0) ncnt = 0; else ncnt++;
            if (ncnt >= 5 && it >= 10 && ncheck > 15) return ncheck;
        }
        nclast = ncheck;
        if (it == maxit) break;
        for (int i = 0; i < 87; i++) {                   /* bit -> check */
            for (int k = 0; k < js8_nrw[i]; k++) {
                int n = js8_Nm[i][k];
                float t = zn[n];
                for (int s = 0; s < 3; s++) if (js8_Mn[n][s] == i) t -= tov[n][s];
                toc[i][k] = th2(t);
            }
        }
        for (int n = 0; n < 174; n++)                    /* check -> bit */
            for (int s = 0; s < 3; s++) {
                int i = js8_Mn[n][s];
                float p = 1.0f;
                for (int k = 0; k < js8_nrw[i]; k++) if (js8_Nm[i][k] != n) p *= toc[i][k];
                tov[n][s] = atanh2(p);
            }
    }
    for (int j = 0; j < 87; j++) m[j] = cw[js8_colorder[87 + j]];
    return ncheck;
}

/* ---------------------------------------------------------------------------------------------- spectrogram */
typedef struct {
    uint32_t N, P, Q;            /* N = P Q, P = 5 or 25, Q a power of two */
    digi_fft_t fq;
    const float *w;              /* cos, sin of 2 pi m / N (forward twiddles are cos - i sin) */
} mfft_t;
static void mfft(const mfft_t *f, const float *x, float *z)   /* N real samples -> z = N complex (k1-major: z[k1][k2] = X[k1 + P k2]) */
{
    const uint32_t N = f->N, P = f->P, Q = f->Q;          /* (no division: the A9 has none) */
    for (uint32_t n2 = 0; n2 < Q; n2++) {
        uint32_t mt = 0;                                    /* n2 k1 mod N */
        for (uint32_t k1 = 0; k1 < P; k1++, mt += n2) {
            float re = 0.0f, im = 0.0f;
            uint32_t e = 0;                                 /* n1 k1 mod P */
            if (mt >= N) mt -= N;
            for (uint32_t n1 = 0; n1 < P; n1++) {
                const float *w = f->w + 2u * (Q * e);
                float v = x[Q * n1 + n2];
                re += v * w[0]; im -= v * w[1];
                e += k1; if (e >= P) e -= P;
            }
            {   /* twiddle W_N^(n2 k1) */
                float c = f->w[2 * mt], s = -f->w[2 * mt + 1];
                z[2 * (k1 * Q + n2)] = re * c - im * s; z[2 * (k1 * Q + n2) + 1] = re * s + im * c;
            }
        }
    }
    for (uint32_t k1 = 0; k1 < P; k1++) digi_fft(&f->fq, z + 2 * k1 * Q);
}

typedef struct { int16_t t, f; int16_t score; } cand_t;
#define JS8_MAXC 96
#define FS_NZ_MAX (79 * 16 + 8)        /* the fine stage's sub-block sums (FS_NZ below) */
#define JS8_FINE_MIN 7                 /* sync score (0.5 dB) a candidate needs for the fine stage */
#define JS8_FINE_MAX 32                /* fine-stage runs per period at most (CPU: ~0.25 M instructions each) */
#ifndef JS8_FINE_VAR
#define JS8_FINE_VAR 24.0f             /* LLR variance after normalisation (fine stage) */
#endif
typedef struct {
    uint32_t N, nsps, step, nt, nb, blo;
    uint8_t *wf;                 /* nt x nb, 0.5 dB steps: v = 2 dB - 40 */
    float *noise;                /* per frame: mean noise power per bin (linear, the same scale) */
} spec_t;

static int split(uint32_t N, uint32_t *P, uint32_t *Q)
{
    uint32_t p = 1, q = N;
    while (q % 5u == 0) { q /= 5u; p *= 5u; }
    if (p > 25u || q < 8u || (q & (q - 1u))) return -1;
    *P = p; *Q = q;
    return 0;
}
static uint32_t al8(uint32_t x) { return (x + 7u) & ~7u; }
static void plan_sizes(int sub, uint32_t n, float f_lo, float f_hi, uint32_t *N, uint32_t *nt, uint32_t *nb, uint32_t *blo)
{
    uint32_t nsps = js8_subs[sub].nsps, step = nsps / 2u, bhi;
    float df;
    *N = 2u * nsps; df = 8000.0f / (float)*N;
    *nt = n > nsps ? (n - nsps) / step + 1u : 0u;
    *blo = (uint32_t)(f_lo / df);
    bhi = (uint32_t)(f_hi / df) + 16u;
    if (bhi > *N / 2u) bhi = *N / 2u;
    *nb = bhi > *blo ? bhi - *blo + 1u : 0u;
}
uint32_t js8_work_bytes(int sub, uint32_t n, float f_lo, float f_hi)
{
    uint32_t N, nt, nb, blo;
    if (sub < 0 || sub >= JS8_NSUB) return 0;
    plan_sizes(sub, n, f_lo, f_hi, &N, &nt, &nb, &blo);
    return al8(nt * nb) + al8(4u * nt) + 4u * (2u * N + N + 2u * N + N / 5u) + al8(sizeof(cand_t) * JS8_MAXC) + 8u * FS_NZ_MAX + 64u;
}

static float db_of(float p) { return p > 1e-20f ? 3.01029996f * dm_fast_log2f(p) : -200.0f; }
static uint8_t q8(float db) { int v = (int)(2.0f * db) - 40; return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
static float lin_of(int v) { return dm_expf(((float)v + 40.0f) * (0.05f * 2.30258509f)); }   /* 10^((v + 40) / 20) */

static int build_spec(spec_t *sp, const mfft_t *f, const int16_t *pcm, uint32_t n, float *x, float *z, int (*ab)(void))
{
    const uint32_t N = sp->N, half = sp->nsps / 2u;
    const float norm = 1.0f / dm_sqrtf(0.375f * (float)N);       /* sum of Hann^2 = 3 N / 8: noise per bin = sigma^2 */
    uint32_t hist[256];
    for (uint32_t t = 0; t < sp->nt; t++) {
        int32_t s0 = (int32_t)(t * sp->step) - (int32_t)half;
        uint8_t *row = sp->wf + t * sp->nb;
        for (uint32_t i = 0; i < N; i++) {
            int32_t k = s0 + (int32_t)i;
            float w = (0.5f - 0.5f * f->w[2 * i]) * norm;
            x[i] = (k >= 0 && (uint32_t)k < n) ? w * (float)pcm[k] : 0.0f;
        }
        mfft(f, x, z);
        memset(hist, 0, sizeof hist);
        for (uint32_t b = 0, k1 = sp->blo % f->P, k2 = sp->blo / f->P; b < sp->nb; b++) {
            const float *c = z + 2u * (k1 * f->Q + k2);
            uint8_t v = q8(db_of(c[0] * c[0] + c[1] * c[1]));
            row[b] = v; hist[v]++;
            if (++k1 == f->P) { k1 = 0; k2++; }
        }
        {   /* noise: the median bin of the row / ln 2 (exponential distribution) */
            uint32_t acc = 0, v = 0;
            while (v < 255u && (acc += hist[v]) < sp->nb / 2u) v++;
            sp->noise[t] = lin_of((int)v) / 0.6931f;
        }
        if (ab && ab()) return -1;
    }
    return 0;
}

static int sync_score(const spec_t *sp, int costas, int t, int f)
{
    int acc = 0, cnt = 0;
    for (int b = 0; b < 3; b++)
        for (int i = 0; i < 7; i++) {
            int tf = t + 2 * (36 * b + i), c = js8_costas[costas][b][i], o = 0;
            const uint8_t *row;
            if (tf < 0 || tf >= (int)sp->nt) continue;
            row = sp->wf + (uint32_t)tf * sp->nb + (uint32_t)f;
            for (int j = 0; j < 8; j++) if (j != c) o += row[2 * j];
            acc += 7 * row[2 * c] - o; cnt += 7;
        }
    return cnt >= 7 * 14 ? acc / cnt : -999;
}

/* ---- fine stage: the candidate mixed to baseband (centre = tone 3.5) and summed over sixteenths of a symbol (z), then per
 * symbol a 16-point DFT at the 8 tones (rectangular window over exactly one symbol: orthogonal tones).  Searched: time in
 * sixteenths +-1/4 symbol around the coarse start, frequency in eighths of a tone +-1/4 tone; the best Costas power ratio wins. */
#define FS_SUB  16
#define FS_TOFF 4                               /* sixteenths searched each side */
#define FS_NZ   (79 * FS_SUB + 2 * FS_TOFF)
static float fs_w[5][8][2 * FS_SUB];           /* e^{-j 2 pi (k - 3.5 + d / 8) m / 16}, d = -2 .. 2 */
static int fs_w_ok;
static void fs_tables(void)
{
    if (fs_w_ok) return;
    for (int d = 0; d < 5; d++)
        for (int k = 0; k < 8; k++)
            for (int m = 0; m < FS_SUB; m++) {
                double s, c;
                dm_sincos(-6.283185307179586 * ((double)k - 3.5 + (double)(d - 2) / 8.0) * (double)m / FS_SUB, &s, &c);
                fs_w[d][k][2 * m] = (float)c; fs_w[d][k][2 * m + 1] = (float)s;
            }
    fs_w_ok = 1;
}
static void fs_sym(const float *z, int d, float a[8])           /* |X_k| of one symbol (z: its 16 sub-block sums) */
{
    for (int k = 0; k < 8; k++) {
        const float *w = fs_w[d][k];
        float re = 0.0f, im = 0.0f;
        for (int m = 0; m < FS_SUB; m++) {
            float zr = z[2 * m], zi = z[2 * m + 1], wr = w[2 * m], wi = w[2 * m + 1];
            re += zr * wr - zi * wi; im += zr * wi + zi * wr;
        }
        a[k] = re * re + im * im;
    }
}
/* returns 0 and llr[174] / the refined start (samples) and tone-0 frequency; z: FS_NZ complex */
static int fine_llr(int sub, const int16_t *pcm, uint32_t n, int32_t s_start, float f0, float *z, float llr[174], int32_t *s_out, float *f_out)
{
    const js8_sub_t *S = &js8_subs[sub];
    const uint32_t L = S->nsps / FS_SUB;
    const float baud = 8000.0f / (float)S->nsps, fc = f0 + 3.5f * baud;
    uint32_t ph = 0, inc = (uint32_t)(int64_t)(fc / 8000.0f * 4294967296.0f);
    int32_t s0 = s_start - FS_TOFF * (int32_t)L;
    int best_o = FS_TOFF, best_d = 2;
    float best = -1.0f, a[8], v[174];
    fs_tables();
    ph = (uint32_t)((int64_t)s0 * (int64_t)inc);
    {
        float rs, rc;
        dm_fast_sincos_u32(inc, &rs, &rc);                  /* per-sample rotation e^{+j w}; the mix is x e^{-j w n} */
        for (int m = 0; m < FS_NZ; m++, ph += inc * L) {
            float re = 0.0f, im = 0.0f, s, c;
            int32_t k = s0 + m * (int32_t)L;
            dm_fast_sincos_u32(ph, &s, &c);
            for (uint32_t i = 0; i < L; i++, k++) {
                float t;
                if (k >= 0 && (uint32_t)k < n) { float x = (float)pcm[k]; re += x * c; im -= x * s; }
                t = c * rc - s * rs; s = s * rc + c * rs; c = t;
            }
            z[2 * m] = re; z[2 * m + 1] = im;
        }
    }
    for (int o = 0; o <= 2 * FS_TOFF; o++)
        for (int d = 0; d < 5; d++) {
            float sy = 0.0f, tot = 1e-9f;
            for (int b = 0; b < 3; b++)
                for (int i = 0; i < 7; i++) {
                    int s = 36 * b + i;
                    fs_sym(z + 2 * (o + FS_SUB * s), d, a);
                    sy += a[js8_costas[S->costas][b][i]];
                    for (int k = 0; k < 8; k++) tot += a[k];
                }
            if (sy / tot > best) { best = sy / tot; best_o = o; best_d = d; }
        }
    {
        float mean = 0.0f, var = 0.0f, g;
        for (int j = 0; j < 58; j++) {
            fs_sym(z + 2 * (best_o + FS_SUB * data_pos(j)), best_d, a);
            for (int k = 0; k < 8; k++) a[k] = dm_sqrtf(a[k]);
            for (int b = 0; b < 3; b++) {
                float m0 = 0.0f, m1 = 0.0f;
                for (int k = 0; k < 8; k++) { if ((k >> (2 - b)) & 1) { if (a[k] > m1) m1 = a[k]; } else if (a[k] > m0) m0 = a[k]; }
                v[3 * j + b] = m0 - m1;
            }
        }
        for (int i = 0; i < 174; i++) { mean += v[i]; var += v[i] * v[i]; }
        mean /= 174.0f; var = var / 174.0f - mean * mean;
        if (!(var > 0.0f)) return -1;
        g = dm_sqrtf(JS8_FINE_VAR / var);
        for (int i = 0; i < 174; i++) llr[i] = v[i] * g;
    }
    *s_out = s0 + best_o * (int32_t)L;
    *f_out = f0 + (float)(best_d - 2) * baud / 8.0f;
    return 0;
}

int js8_decode(int sub, const int16_t *pcm, uint32_t n, float f_lo, float f_hi, js8_result_t *out, int maxout,
               void *work, uint32_t work_bytes, int (*should_abort)(void))
{
    const js8_sub_t *S;
    spec_t sp; mfft_t f;
    uint8_t *p = (uint8_t *)work;
    float *x, *z, *w, *ftab;
    cand_t *cd; int nc = 0, nout = 0, costas;
    float *zf;
    int tmin, tmax, fmax;
    float df, start_s;
    if (sub < 0 || sub >= JS8_NSUB || !pcm || !out || !work || ((uintptr_t)work & 7u)) return -1;
    if (work_bytes < js8_work_bytes(sub, n, f_lo, f_hi)) return -1;
    S = &js8_subs[sub]; costas = S->costas;
    sp.nsps = S->nsps; sp.step = S->nsps / 2u;
    plan_sizes(sub, n, f_lo, f_hi, &sp.N, &sp.nt, &sp.nb, &sp.blo);
    if (sp.nt < 60u || sp.nb < 20u) return 0;
    f.N = sp.N;
    if (split(f.N, &f.P, &f.Q)) return -1;
    sp.wf = p;            p += al8(sp.nt * sp.nb);
    sp.noise = (float *)p; p += al8(4u * sp.nt);
    x = (float *)p;       p += 4u * f.N;
    z = (float *)p;       p += 8u * f.N;
    w = (float *)p;       p += 8u * f.N;
    ftab = (float *)p;    p += 4u * (f.N / 5u);
    cd = (cand_t *)(((uintptr_t)p + 7u) & ~(uintptr_t)7u);
    zf = (float *)(cd + JS8_MAXC);
    for (uint32_t i = 0; i < f.N; i++) { double s, c; dm_sincos(6.283185307179586 * (double)i / (double)f.N, &s, &c); w[2 * i] = (float)c; w[2 * i + 1] = (float)s; }
    f.w = w;
    if (digi_fft_init(&f.fq, f.Q, ftab)) return -1;
    if (build_spec(&sp, &f, pcm, n, x, z, should_abort)) return 0;

    /* sync search: start times start_s - 1.0 .. start_s + 2.0 s (frames of half a symbol), every half-tone bin */
    df = 8000.0f / (float)sp.N; start_s = (float)S->start_ms / 1000.0f;
    tmin = (int)((start_s - 1.0f) * 8000.0f / (float)sp.step) - 1;
    tmax = (int)((start_s + 2.0f) * 8000.0f / (float)sp.step) + 1;
    fmax = (int)sp.nb - 15;
    {
        int fhi = (int)((f_hi / df) + 0.5f) - (int)sp.blo;
        if (fhi < fmax) fmax = fhi;
    }
    for (int t = tmin; t <= tmax; t++) {
        for (int fb = 0; fb <= fmax; fb++) {
            int s = sync_score(&sp, costas, t, fb), k;
            if (s < 6) continue;
            if (nc == JS8_MAXC && s <= cd[nc - 1].score) continue;
            /* local maximum over t +-1, f +-1 */
            if (sync_score(&sp, costas, t - 1, fb) > s || sync_score(&sp, costas, t + 1, fb) > s ||
                (fb > 0 && sync_score(&sp, costas, t, fb - 1) > s) || (fb < fmax && sync_score(&sp, costas, t, fb + 1) >= s)) continue;
            k = nc < JS8_MAXC ? nc++ : nc - 1;
            while (k > 0 && cd[k - 1].score < s) { cd[k] = cd[k - 1]; k--; }
            cd[k].t = (int16_t)t; cd[k].f = (int16_t)fb; cd[k].score = (int16_t)s;
        }
        if (should_abort && should_abort()) return 0;
    }

    int16_t dfb[64], dt_[64]; int nfine = 0;
    if (maxout > 64) maxout = 64;
    for (int c = 0; c < nc && nout < maxout; c++) {
        float llr[174], var = 0.0f, mean = 0.0f;
        uint8_t m[87], tones[79], bits3;
        char frame[13];
        int t = cd[c].t, fb = cd[c].f, dup = 0;
        for (int r = 0; r < nout && !dup; r++)              /* inside a decoded signal (its sidelobes / partial Costas matches) */
            dup = fb > dfb[r] - 16 && fb < dfb[r] + 16 && t > dt_[r] - 8 && t < dt_[r] + 8;
        if (dup) continue;
        for (int j = 0; j < 58; j++) {
            int tf = t + 2 * data_pos(j);
            if (tf < 0 || tf >= (int)sp.nt) { llr[3 * j] = llr[3 * j + 1] = llr[3 * j + 2] = 0.0f; continue; }
            const uint8_t *row = sp.wf + (uint32_t)tf * sp.nb + (uint32_t)fb;
            for (int b = 0; b < 3; b++) {
                int m0 = -1, m1 = -1;
                for (int k = 0; k < 8; k++) {
                    int v = row[2 * k];
                    if ((k >> (2 - b)) & 1) { if (v > m1) m1 = v; } else if (v > m0) m0 = v;
                }
                llr[3 * j + b] = (float)(m0 - m1);
            }
        }
        for (int i = 0; i < 174; i++) { mean += llr[i]; var += llr[i] * llr[i]; }
        mean /= 174.0f; var = var / 174.0f - mean * mean;
        if (var > 0.0f) { float g = dm_sqrtf(24.0f / var); for (int i = 0; i < 174; i++) llr[i] *= g; }
        int32_t s_at = t * (int32_t)sp.step; float f_at = (float)(sp.blo + (uint32_t)fb) * df;
        if (js8_bp(llr, 30, m) != 0 || !js8_unpack87(m, frame, &bits3)) {
            int ok = 0;
            if (should_abort && should_abort()) break;
            if (cd[c].score < JS8_FINE_MIN || nfine >= JS8_FINE_MAX) continue;
            nfine++;
            if (!fine_llr(sub, pcm, n, s_at, f_at, zf, llr, &s_at, &f_at)) ok = js8_bp(llr, 30, m) == 0 && js8_unpack87(m, frame, &bits3);
            if (should_abort && should_abort()) break;
            if (!ok) continue;
        }
        for (int r = 0; r < nout; r++) if (!strcmp(out[r].frame, frame) && out[r].bits3 == bits3) { dup = 1; break; }
        if (dup) continue;
        if (nout < 64) { dfb[nout] = (int16_t)fb; dt_[nout] = (int16_t)t; }
        {   /* SNR from the decoded tones: 4.8 Ps / (N Pn) in 2500 Hz (Hann over 2 symbols; +1.74 dB for the window's share of a symbol) */
            js8_result_t *r = &out[nout++];
            float ps = 0.0f, pn = 0.0f, snr; int cnt = 0;
            js8_tones(m, costas, tones);
            for (int s = 0; s < 79; s++) {
                int tf = t + 2 * s;
                if (tf < 0 || tf >= (int)sp.nt) continue;
                ps += lin_of(sp.wf[(uint32_t)tf * sp.nb + (uint32_t)fb + 2u * tones[s]]); pn += sp.noise[tf]; cnt++;
            }
            ps /= (float)cnt; pn /= (float)cnt;
            snr = ps > pn ? 10.0f * dm_log10f(4.8f * (ps - pn) / ((float)sp.N * pn)) + 1.74f : -30.0f;
            if (snr < -30.0f) snr = -30.0f;
            memcpy(r->frame, frame, 13); r->bits3 = bits3;
            js8_unpack_text(frame, bits3, r->text, (int)sizeof r->text);
            r->freq_hz = f_at;
            r->dt_s = (float)s_at / 8000.0f - start_s;
            r->snr_db = snr; r->score = cd[c].score;
        }
        if (should_abort && should_abort()) break;
    }
    return nout;
}
