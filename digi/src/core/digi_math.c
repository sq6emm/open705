/* SPDX-License-Identifier: MIT
 * digi_math.c - see digi_math.h.
 */
#include "digi_math.h"

void dm_sincos(double x, double *s, double *c)
{
    const double inv_hpi = 0.63661977236758134308;
    const double hpi_hi = 1.57079632673412561417;   /* pi/2 split for the reduction */
    const double hpi_lo = 6.07710050650619224932e-11;
    double kf = x * inv_hpi;
    int k = (int)(kf >= 0 ? kf + 0.5 : kf - 0.5);
    double r = (x - (double)k * hpi_hi) - (double)k * hpi_lo;
    double r2 = r * r;
    double sn = r * (1.0 + r2 * (-1.0 / 6 + r2 * (1.0 / 120 + r2 * (-1.0 / 5040 + r2 * (1.0 / 362880 +
                r2 * (-1.0 / 39916800 + r2 * (1.0 / 6227020800.0)))))));
    double cs = 1.0 + r2 * (-0.5 + r2 * (1.0 / 24 + r2 * (-1.0 / 720 + r2 * (1.0 / 40320 +
                r2 * (-1.0 / 3628800 + r2 * (1.0 / 479001600.0 + r2 * (-1.0 / 87178291200.0)))))));
    switch (k & 3) {
    case 0: *s = sn;  *c = cs;  break;
    case 1: *s = cs;  *c = -sn; break;
    case 2: *s = -sn; *c = -cs; break;
    default: *s = -cs; *c = sn; break;
    }
}

/* sin and cos of r in [-pi/4, pi/4] */
static inline float ksin(float r)
{
    float r2 = r * r;
    return r * (1.0f + r2 * (-1.6666667e-1f + r2 * (8.3333310e-3f + r2 * (-1.9840874e-4f + r2 * 2.7525562e-6f))));
}
static inline float kcos(float r)
{
    float r2 = r * r;
    return 1.0f + r2 * (-0.5f + r2 * (4.1666638e-2f + r2 * (-1.3888378e-3f + r2 * 2.4760495e-5f)));
}

void dm_sincos_u32(uint32_t phase, float *s, float *c)
{
    uint32_t q = (phase + 0x20000000u) >> 30;                       /* nearest quarter turn */
    int32_t rem = (int32_t)(phase - (q << 30));                      /* [-2^29, 2^29) */
    float r = (float)rem * (DM_2PI / 4294967296.0f);
    float sn = ksin(r), cs = kcos(r);
    switch (q & 3u) {
    case 0: *s = sn;  *c = cs;  break;
    case 1: *s = cs;  *c = -sn; break;
    case 2: *s = -sn; *c = -cs; break;
    default: *s = -cs; *c = sn; break;
    }
}

static void sc(float x, float *s, float *c)
{
    float kf = x * 0.636619772f;
    if (!(kf > -1.0e9f && kf < 1.0e9f)) { *s = *c = x - x; return; }   /* NaN / inf -> NaN, |x| > 1.5e9 -> 0: no undefined cast */
    int k = (int)(kf >= 0 ? kf + 0.5f : kf - 0.5f);
    float r = (x - (float)k * 1.5703125f) - (float)k * 4.83826794897e-4f;   /* pi/2 in two parts */
    float sn = ksin(r), cs = kcos(r);
    switch (k & 3) {
    case 0: *s = sn;  *c = cs;  break;
    case 1: *s = cs;  *c = -sn; break;
    case 2: *s = -sn; *c = -cs; break;
    default: *s = -cs; *c = sn; break;
    }
}
float dm_sinf(float x) { float s, c; sc(x, &s, &c); return s; }
float dm_cosf(float x) { float s, c; sc(x, &s, &c); return c; }

float dm_atan2f(float y, float x)
{
    float ax = dm_fabsf(x), ay = dm_fabsf(y), a, r;
    int swap = ay > ax;
    if (ax == 0.0f && ay == 0.0f) return 0.0f;
    a = swap ? ax / ay : ay / ax;                                    /* [0, 1] */
    {   /* atan on [0,1]: reduce by atan(a) = pi/4 + atan((a-1)/(a+1)) when a > tan(pi/8) */
        int red = a > 0.41421356f;
        float t = red ? (a - 1.0f) / (a + 1.0f) : a, t2 = t * t;
        r = t * (1.0f + t2 * (-0.33333310f + t2 * (0.19999069f + t2 * (-0.14205637f + t2 * 0.10266566f))));
        if (red) r += 0.78539816f;
    }
    if (swap) r = 1.57079633f - r;
    if (x < 0.0f) r = DM_PI - r;
    return y < 0.0f ? -r : r;
}

float dm_logf(float x)
{
    union { float f; uint32_t u; } v;
    int e;
    float m, t, t2, ln;
    if (!(x > 0.0f)) return -87.3f;
    v.f = x;
    e = (int)((v.u >> 23) & 0xffu) - 127;
    if (e == -127) { v.f = x * 8388608.0f; e = (int)((v.u >> 23) & 0xffu) - 127 - 23; }   /* subnormal */
    v.u = (v.u & 0x007fffffu) | 0x3f800000u;
    m = v.f;
    if (m > 1.41421356f) { m *= 0.5f; e++; }
    t = (m - 1.0f) / (m + 1.0f); t2 = t * t;
    ln = 2.0f * t * (1.0f + t2 * (1.0f / 3 + t2 * (1.0f / 5 + t2 * (1.0f / 7 + t2 * (1.0f / 9)))));
    return ln + (float)e * 0.69314718056f;
}
float dm_log10f(float x) { return dm_logf(x) * 0.43429448190f; }

float dm_expf(float x)
{
    union { float f; uint32_t u; } v;
    int k;
    float r, p;
    if (x != x) return x;                                            /* NaN: no undefined cast (fuzz finding) */
    if (x > 87.0f) x = 87.0f;
    if (x < -87.0f) return 0.0f;
    k = (int)(x * 1.44269504f + (x >= 0 ? 0.5f : -0.5f));
    r = (x - (float)k * 0.693145752f) - (float)k * 1.42860677e-6f;   /* |r| <= ln2/2 */
    p = 1.0f + r * (1.0f + r * (0.5f + r * (1.6666667e-1f + r * (4.1666668e-2f + r * (8.3333338e-3f + r * (1.3888889e-3f + r * 1.9841270e-4f))))));
    v.u = (uint32_t)(k + 127) << 23;
    return p * v.f;
}

float dm_tanhf(float x)
{
    float e;
    if (x > 9.0f) return 1.0f;
    if (x < -9.0f) return -1.0f;
    e = dm_expf(2.0f * x);
    return (e - 1.0f) / (e + 1.0f);
}

float dm_erff(float x)
{
    /* Abramowitz & Stegun 7.1.26 refined: erf(x) = 1 - (a1 t + ... + a5 t^5) exp(-x^2), t = 1/(1+p x); 1.5e-7 */
    float ax = dm_fabsf(x), t, y;
    if (ax > 4.0f) return x > 0 ? 1.0f : -1.0f;
    if (ax < 0.5f) {                                                 /* Maclaurin near 0 (keeps relative accuracy) */
        float x2 = x * x;
        return 1.1283791671f * x * (1.0f + x2 * (-1.0f / 3 + x2 * (1.0f / 10 + x2 * (-1.0f / 42 + x2 * (1.0f / 216 - x2 / 1320)))));
    }
    t = 1.0f / (1.0f + 0.3275911f * ax);
    y = 1.0f - (((((1.061405429f * t - 1.453152027f) * t) + 1.421413741f) * t - 0.284496736f) * t + 0.254829592f) * t * dm_expf(-ax * ax);
    return x > 0 ? y : -y;
}

float dm_i0f(float x)
{
    float q = 0.25f * x * x, term = 1.0f, sum = 1.0f;
    for (int k = 1; k < 60; k++) {
        term *= q / ((float)k * (float)k);
        sum += term;
        if (term < sum * 1e-8f) break;
    }
    return sum;
}

/* Builds without a hardware square root (-mfloat-abi=soft) turn __builtin_sqrtf into a call. */
__attribute__((weak)) float sqrtf(float x)
{
    union { float f; uint32_t u; } v;
    float y;
    if (!(x > 0.0f)) return 0.0f;
    v.f = x;
    v.u = 0x1fbd1df5u + (v.u >> 1);                                  /* initial guess */
    y = v.f;
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    return y;
}

#include "digi_math_tab.inc"
