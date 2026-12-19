/* open705 main/h264/compat (GPL-3.0-or-later): libm declarations. The decoder path itself uses no floating point; what the
 * option / expression code of libavutil references is implemented (simply, not to the last ulp) in main/h264/vlibc.c. */
#ifndef VD_MATH_H
#define VD_MATH_H
#define INFINITY  __builtin_inff()
#define NAN       __builtin_nanf("")
#define HUGE_VAL  __builtin_huge_val()
#define HUGE_VALF __builtin_huge_valf()
#define M_PI      3.14159265358979323846
#define M_E       2.7182818284590452354
#define M_LN2     0.69314718055994530942
#define M_LN10    2.30258509299404568402
#define M_SQRT2   1.41421356237309504880
#define M_SQRT1_2 0.70710678118654752440
#define M_LOG2_10 3.32192809488736234787
#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4
#define isnan(x)    __builtin_isnan(x)
#define isinf(x)    __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x)  __builtin_signbit(x)
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
double fabs(double x); float fabsf(float x);
double floor(double x); float floorf(float x);
double ceil(double x); float ceilf(float x);
long lround(double x); long long llround(double x);
double sqrt(double x); float sqrtf(float x);
double tan(double x); float tanf(float x);
double asin(double x); double acos(double x);
double sinh(double x); double cosh(double x); double tanh(double x);
double fmod(double x, double y); float fmodf(float x, float y);
double frexp(double x, int *e);
double fmin(double x, double y); double fmax(double x, double y);
float fminf(float x, float y); float fmaxf(float x, float y);
double modf(double x, double *ip);
/* (atanf, atan2f, powf, cbrt, copysign, cosf, erf, expf, exp2, hypot, ldexpf, llrint, log2, log10f, sinf, rint, lrint, round,
 * trunc and their float forms: libavutil/libm.h defines them from these) */
double exp(double x); double log(double x); float logf(float x); double log10(double x); double pow(double x, double y);
double sin(double x); double cos(double x); double atan(double x); double atan2(double y, double x);
double ldexp(double x, int e); double scalbn(double x, int e);
#endif
