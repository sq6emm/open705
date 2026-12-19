/* open705 product firmware - helpers of the continuous decoders (dg_dec.h): float math without libm, a radix-2 FFT, the
 * keyboard-text line assembler. GPL-3. Built for the target (softfp + NEON) and for the host tests (dg/test/). */
#include <stdint.h>
#include <string.h>
#include "dg_dec.h"

void (*dd_debug)(const char *fmt, ...);

static float wrap_pi(float x)
{
    const float tp = 2.0f * DEC_PI;
    if (x > DEC_PI || x < -DEC_PI) { int k = (int)(x / tp + (x < 0 ? -0.5f : 0.5f)); x -= (float)k * tp; }
    if (x > DEC_PI) x -= tp; else if (x < -DEC_PI) x += tp;
    return x;
}
float dd_sinf(float x)
{
    float s = 1.0f, x2, r;
    x = wrap_pi(x);
    if (x < 0) { x = -x; s = -1.0f; }
    if (x > DEC_PI * 0.5f) x = DEC_PI - x;                 /* 0 .. pi/2 */
    x2 = x * x;                                             /* Taylor to x^11: error < 6e-8 on [0, pi/2] */
    r = x * (1.0f + x2 * (-1.0f / 6 + x2 * (1.0f / 120 + x2 * (-1.0f / 5040 + x2 * (1.0f / 362880 + x2 * (-1.0f / 39916800))))));
    return s * r;
}
float dd_cosf(float x) { return dd_sinf(x + DEC_PI * 0.5f); }
float dd_sqrtf(float x) { return x > 0 ? __builtin_sqrtf(x) : 0.0f; }
float dd_atan2f(float y, float x)
{
    float ax = dd_absf(x), ay = dd_absf(y), a, s, r;
    if (ax == 0 && ay == 0) return 0;
    a = ax > ay ? ay / ax : ax / ay;                        /* 0..1 */
    s = a * a;                                              /* minimax, |err| < 1e-5 */
    r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = DEC_PI * 0.5f - r;
    if (x < 0) r = DEC_PI - r;
    return y < 0 ? -r : r;
}
float dd_log10f(float x)
{
    union { float f; uint32_t u; } v = { x };
    int e;
    float m, t, l2;
    if (x <= 0) return -38.0f;
    e = (int)((v.u >> 23) & 0xFF) - 127;
    v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;                /* 1 <= m < 2 */
    m = v.f;
    if (m > 1.41421356f) { m *= 0.5f; e++; }
    t = (m - 1.0f) / (m + 1.0f);                            /* ln m = 2 atanh t */
    l2 = 2.0f * t * (1.0f + t * t * (1.0f / 3 + t * t * (1.0f / 5 + t * t * (1.0f / 7 + t * t / 9))));
    return ((float)e * 0.69314718f + l2) * 0.43429448f;
}
float dd_expf(float x)
{
    union { float f; uint32_t u; } v;
    float t, p;
    int k;
    if (x > 87.0f) x = 87.0f;
    if (x < -87.0f) return 0.0f;
    t = x * 1.44269504f;                                    /* 2^t */
    k = (int)(t < 0 ? t - 1.0f : t);
    t -= (float)k;                                          /* 0 <= t < 1 */
    t *= 0.69314718f;                                       /* e^t, t < ln 2 */
    p = 1.0f + t * (1.0f + t * (0.5f + t * (1.0f / 6 + t * (1.0f / 24 + t * (1.0f / 120 + t / 720)))));
    v.u = (uint32_t)(k + 127) << 23;
    return p * v.f;
}

void dd_fft_tw(float *tw, int n)                            /* cos / sin of -2 pi k / n, k < n / 2 */
{
    for (int k = 0; k < n / 2; k++) { float a = -2.0f * DEC_PI * (float)k / (float)n; tw[2 * k] = dd_cosf(a); tw[2 * k + 1] = dd_sinf(a); }
}
void dd_fft(float *z, int n, const float *tw)
{
    int i, j, k, m, len;
    for (i = 1, j = 0; i < n; i++) {                        /* bit reversal */
        int b = n >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) { float t = z[2 * i]; z[2 * i] = z[2 * j]; z[2 * j] = t; t = z[2 * i + 1]; z[2 * i + 1] = z[2 * j + 1]; z[2 * j + 1] = t; }
    }
    for (len = 2; len <= n; len <<= 1) {
        int half = len >> 1, step = n / len;
        for (i = 0; i < n; i += len)
            for (k = 0, m = 0; k < half; k++, m += step) {
                float wr = tw[2 * m], wi = tw[2 * m + 1];
                float *a = z + 2 * (i + k), *b = z + 2 * (i + k + half);
                float br = b[0] * wr - b[1] * wi, bi = b[0] * wi + b[1] * wr;
                b[0] = a[0] - br; b[1] = a[1] - bi; a[0] += br; a[1] += bi;
            }
    }
}

/* ---- text lines */
void dd_text_init(struct dd_text *t, uint32_t idle_samples) { memset(t, 0, sizeof *t); t->idle_max = idle_samples; }
void dd_text_flush(struct dd_text *t, const struct dec_io *io)
{
    while (t->n && t->b[t->n - 1] == ' ') t->n--;
    if (t->n) { t->b[t->n] = 0; io->emit(io->user, t->b, t->freq, t->snr, t->quality, 0); }
    t->n = 0; t->idle = 0;
}
void dd_text_put(struct dd_text *t, const struct dec_io *io, int ch, float freq, float snr, int quality)
{
    t->freq = freq; t->snr = snr; t->quality = quality; t->idle = 0;
    if (ch == '\r' || ch == '\n') { dd_text_flush(t, io); return; }
    if (ch == 8) { if (t->n) t->n--; return; }
    if (ch == '\t') ch = ' ';
    if (ch < 32 || ch > 126) return;
    if (ch == ' ' && !t->n) return;
    if (t->n == (int)sizeof t->b - 1) {                     /* full: break at the last space */
        int s = t->n - 1, k;
        while (s > 8 && t->b[s] != ' ') s--;
        if (t->b[s] == ' ') {
            char rest[40]; int r = t->n - s - 1;
            memcpy(rest, t->b + s + 1, (size_t)r);
            t->n = s; dd_text_flush(t, io);
            for (k = 0; k < r; k++) t->b[k] = rest[k];
            t->n = r;
        } else dd_text_flush(t, io);
    }
    t->b[t->n++] = (char)ch;
}
void dd_text_tick(struct dd_text *t, const struct dec_io *io, uint32_t nsamples)
{
    if (!t->n) return;
    t->idle += nsamples;
    if (t->idle_max && t->idle >= t->idle_max) dd_text_flush(t, io);
}
