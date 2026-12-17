/* SPDX-License-Identifier: MIT
 * digi_math.h - the few math functions the library needs (no libm on the target).
 * Single precision; accuracy noted per function.  dm_sqrtf is the compiler builtin (vsqrt / sqrtss with
 * -fno-math-errno); a weak sqrtf() in digi_math.c covers builds without a hardware square root.
 */
#ifndef DIGI_MATH_H
#define DIGI_MATH_H
#include <stdint.h>

#define DM_PI     3.14159265358979323846f
#define DM_2PI    6.28318530717958647692f

static inline float dm_sqrtf(float x) { return __builtin_sqrtf(x); }
static inline float dm_fabsf(float x) { return __builtin_fabsf(x); }
static inline int   dm_iround(float x) { return (int)(x >= 0.f ? x + 0.5f : x - 0.5f); }
static inline float dm_floorf(float x) { int i = (int)x; return (float)(i - ((float)i > x)); }

float dm_sinf(float x);                 /* radians, |x| < 1e5; abs error < 2e-6 (grows with |x|) */
float dm_cosf(float x);
void  dm_sincos_u32(uint32_t phase, float *s, float *c);   /* phase 2^32 = one turn; abs error < 1e-6 */
float dm_atan2f(float y, float x);      /* radians, abs error < 1e-5 */
float dm_logf(float x);                 /* x > 0 (else -87.3); rel error ~1e-6 */
float dm_log10f(float x);
float dm_expf(float x);                 /* rel error < 1e-6, clamps outside +-87 */
float dm_erff(float x);                 /* abs error < 3e-7 */
float dm_i0f(float x);                  /* modified Bessel I0 (Kaiser window), rel error < 1e-6, |x| < 30 */
float dm_tanhf(float x);

/* double-precision sin/cos for table set-up (abs error ~1e-15) */
void  dm_sincos(double x, double *s, double *c);

/* ---- table-driven variants for inner loops (constant tables in digi_math.c, 2.4 KB of rodata) */
extern const float dm_tab_sincos[256][2];       /* sin, cos of 2 pi i / 256 */
extern const float dm_tab_log2[32][2];          /* 1 / c, log2(c) for c = 1 + (i + 0.5) / 32 */
extern const float dm_tab_exp2[32];             /* 2^(i / 32) */

/* phase 2^32 = one turn; abs error < 3e-7 (nearest table entry + 3rd / 4th order correction, no branches) */
static inline void dm_fast_sincos_u32(uint32_t phase, float *s, float *c)
{
    const uint32_t i = (phase + 0x00800000u) >> 24;
    const float r = (float)(int32_t)(phase - (i << 24)) * (DM_2PI / 4294967296.0f);      /* |r| <= pi / 256 */
    const float r2 = r * r, sr = r * (1.0f - r2 * (1.0f / 6.0f)), cr = 1.0f - r2 * (0.5f - r2 * (1.0f / 24.0f));
    const float *t = dm_tab_sincos[i & 255u];
    *s = t[0] * cr + t[1] * sr; *c = t[1] * cr - t[0] * sr;
}
/* log2 of a positive normal float; abs error < 4e-7 * max(1, |result|) */
static inline float dm_fast_log2f(float x)
{
    union { float f; uint32_t u; } v;
    v.f = x;
    {
        const int e = (int)(v.u >> 23) - 127;
        const float *t = dm_tab_log2[(v.u >> 18) & 31u];
        float r;
        v.u = (v.u & 0x007fffffu) | 0x3f800000u;
        r = v.f * t[0] - 1.0f;                                                           /* |r| < 1 / 64 */
        return ((float)e + t[1]) + r * (1.44269504f + r * (-0.72134752f + r * (0.48089835f - r * 0.36067376f)));
    }
}
static inline float dm_fast_logf(float x) { return dm_fast_log2f(x) * 0.69314718056f; }
/* 2^x, rel error < 3e-7; 0 below -125, clamps above +125 */
static inline float dm_fast_exp2f(float x)
{
    union { float f; uint32_t u; } v;
    if (!(x > -125.0f)) return 0.0f;
    if (x > 125.0f) x = 125.0f;
    {
        const float xs = x * 32.0f;
        const int n = (int)(xs + (xs >= 0.0f ? 0.5f : -0.5f));
        const float r = (x - (float)n * (1.0f / 32.0f)) * 0.69314718056f;                /* |r| <= ln 2 / 64 */
        v.u = (uint32_t)(((n + 4096) >> 5) - 128 + 127) << 23;
        return v.f * dm_tab_exp2[n & 31] * (1.0f + r * (1.0f + r * (0.5f + r * (1.0f / 6.0f))));
    }
}
/* e^x: rel error < 1e-7 * (8 + |x|) (the argument is scaled in single precision); ln: abs error < 2e-7 near 1 */
static inline float dm_fast_expf(float x) { return dm_fast_exp2f(x * 1.44269504089f); }

#endif
