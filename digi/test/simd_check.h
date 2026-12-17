/* simd_check.h - self-check of the vector kernels (src/core/digi_simd.h) and of the FFT, shared by the host test
 * (test_core.c: plain-C kernels) and the target image (test/arm/arm_main.c, job "simd": NEON kernels under the
 * ARM emulator, or plain C with -DDIGI_NO_NEON).  Freestanding: no libc, no libm.
 *
 * sc_run() runs every kernel on fixed pseudo-random data and writes one float per check (a kernel result, or a
 * position-weighted checksum of an output array).  sc_expect[] holds the values the plain-C kernels gave on the
 * host (x86-64, gcc 13, printed by `test_core simd-print`).  sc_compare() counts the values that differ by more
 * than the stated tolerance (1e-6 of the reference magnitude) and those that are not bit-identical. */
#ifndef SIMD_CHECK_H
#define SIMD_CHECK_H
#include "digi.h"
#include "digi_simd.h"

#define SC_MAX 64
#define SC_LEN 2048

static uint32_t sc_state;
static float sc_rnd(void)           /* exact in float: a 16-bit integer / 4096, range -8 .. +8 */
{
    sc_state = sc_state * 1664525u + 1013904223u;
    return (float)((int32_t)(sc_state >> 16) - 32768) * (1.0f / 4096.0f);
}
static float sc_sum(const float *a, uint32_t n)     /* position-weighted checksum, plain scalar on every build */
{
    float s = 0.0f;
    for (uint32_t i = 0; i < n; i++) s += a[i] * (1.0f + 0.25f * (float)(i % 7u));
    return s;
}

/* buf: 6 * SC_LEN floats of scratch, tab: SC_LEN floats; returns the number of values written to out[SC_MAX] */
static int sc_run(float *out, float *buf, float *tab)
{
    float *a = buf, *b = buf + SC_LEN, *c = buf + 2 * SC_LEN, *d = buf + 3 * SC_LEN, *e = buf + 4 * SC_LEN;   /* e: 2 * SC_LEN */
    static int16_t ia[256], ib[256];
    int n = 0;
    sc_state = 12345u;
    for (uint32_t i = 0; i < SC_LEN; i++) { a[i] = sc_rnd(); b[i] = sc_rnd(); c[i] = sc_rnd(); d[i] = sc_rnd(); }
    for (uint32_t i = 0; i < 256; i++) { ia[i] = (int16_t)(sc_rnd() * 4000.0f); ib[i] = (int16_t)(sc_rnd() * 4000.0f); }
    out[n++] = (float)(ds_rbit(0x12345678u) >> 8);
    out[n++] = ds_dot(a, b, 129);
    out[n++] = ds_dot(a + 3, b + 1, 7);
    out[n++] = ds_dot(a, b, 0);
    ds_dot2(a + 5, b, c, 129, &out[n], &out[n + 1]); n += 2;
    ds_dot2(a, c + 1, d + 2, 360, &out[n], &out[n + 1]); n += 2;
    ds_cdot(a, b, c, d, 16, &out[n], &out[n + 1]); n += 2;
    ds_cdot(a + 1, b + 2, c + 3, d + 4, 37, &out[n], &out[n + 1]); n += 2;
    {
        const float *pr[4] = { a + 10, a + 31, a + 52, a + 73 }, *pi[4] = { b + 11, b + 30, b + 55, b + 70 };
        ds_cdot4x4(pr, pi, c + 5, d + 6, &out[n], &out[n + 1]); n += 2;
    }
    ds_cdotc(a, b, c, d, 64, &out[n], &out[n + 1]); n += 2;
    ds_cdotc(a + 7, b, c + 1, d, 3, &out[n], &out[n + 1]); n += 2;
    ds_cdotc_s16(ia, ib, c, d, 256, &out[n], &out[n + 1]); n += 2;
    ds_cdotc_s16(ia + 1, ib + 3, c, d, 13, &out[n], &out[n + 1]); n += 2;
    ds_power(a, e, 63); out[n++] = sc_sum(e, 63);
    for (uint32_t i = 0; i < 64; i++) e[i] = c[i];
    ds_power_acc(a, e, 64); ds_power_acc(b, e, 61); out[n++] = sc_sum(e, 64);
    ds_mul(a, b, e, 67); out[n++] = sc_sum(e, 67);
    ds_win_iq16(ia, ib, a, e, 45); out[n++] = sc_sum(e, 90);
    ds_norm2_off(a, b, 0.75f, -1.5f, e, 19); out[n++] = sc_sum(e, 19);
    {   /* four phasor tables by recurrence, then 16-bit I/Q against them */
        const float cd[4] = { 0.99975586f, 0.99804688f, 0.9453125f, -0.5f }, sd[4] = { 0.022094727f, -0.0625f, 0.326171875f, 0.866027832f };
        float si[4] = { 0.0f, 0.5f, -1.0f, 2.0f }, sq[4] = { 0.0f, 0.0f, 0.25f, -3.0f };
        ds_rot4(e, e + 1024, cd, sd, 256); out[n++] = sc_sum(e, 1024); out[n++] = sc_sum(e + 1024, 1024);
        ds_corr4_s16(ia, ib, e, e + 1024, 256, si, sq);
        ds_corr4_s16(ia + 5, ib + 9, e + 8, e + 1024 + 8, 7, si, sq);
        for (int m = 0; m < 4; m++) { out[n++] = si[m]; out[n++] = sq[m]; }
    }
    out[n++] = ds_max(a, 33);
    out[n++] = ds_max(b + 9, 3);
    out[n++] = ds_max(c, 256);
    {   /* one radix-4 pass, 16 butterflies, twiddles of the size-64 table */
        digi_fft_t f;
        digi_fft_init(&f, 64, tab);
        for (uint32_t i = 0; i < 128; i++) e[i] = a[i + 100];
        ds_fft_r4(e, f.tab, 16); out[n++] = sc_sum(e, 128);
        for (uint32_t i = 0; i < 24; i++) e[i] = b[i + 50];
        ds_fft_r4(e, f.tab, 3); out[n++] = sc_sum(e, 24);
    }
    for (uint32_t m = 8; m <= SC_LEN; m *= 2) {              /* complex FFT, every size */
        digi_fft_t f;
        digi_fft_init(&f, m, tab);
        for (uint32_t i = 0; i < 2 * m; i++) e[i] = i < SC_LEN ? a[i] : b[i - SC_LEN];
        digi_fft(&f, e); out[n++] = sc_sum(e, 2 * m);
    }
    {
        digi_fft_t f, g;
        digi_fft_init(&f, 1024, tab);
        for (uint32_t i = 0; i < 2048; i++) e[i] = c[i];
        digi_ifft(&f, e); out[n++] = sc_sum(e, 2048);
        for (uint32_t i = 0; i < 1024; i++) e[i] = d[i];
        digi_rfft(&f, e); out[n++] = sc_sum(e, 1024);
        digi_irfft(&f, e); out[n++] = sc_sum(e, 1024);
        for (uint32_t i = 0; i < 1024; i++) e[i] = b[i];
        digi_rfft_power(&f, e, e + 1100); out[n++] = sc_sum(e + 1100, 513);
        digi_fft_sub(&f, 128, &g);
        for (uint32_t i = 0; i < 128; i++) e[i] = a[i + 300];
        digi_rfft_power(&g, e, e + 200); out[n++] = sc_sum(e + 200, 65);
    }
    return n;
}

static const float sc_expect[] = {
#include "simd_expect.inc"
};
#define SC_NEXPECT ((int)(sizeof sc_expect / sizeof sc_expect[0]))

/* returns the number of values outside the tolerance; *inexact = values that are not bit-identical */
static int sc_compare(const float *out, int n, int *inexact)
{
    int bad = 0, ne = 0;
    if (n != SC_NEXPECT) return n > SC_NEXPECT ? n : SC_NEXPECT;
    for (int i = 0; i < n; i++) {
        float df = out[i] - sc_expect[i], ref = sc_expect[i] < 0 ? -sc_expect[i] : sc_expect[i];
        if (df < 0) df = -df;
        if (out[i] != sc_expect[i]) ne++;
        if (!(df <= 1e-6f * ref + 1e-6f)) bad++;       /* the checksums are sums of magnitude ~ the value itself */
    }
    if (inexact) *inexact = ne;
    return bad;
}
#endif
