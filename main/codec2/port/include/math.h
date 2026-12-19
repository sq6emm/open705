/* open705 - freestanding <math.h> for the codec2 port (main/codec2, docs/FREEDV.md): declarations only; the target's
 * functions are port/c2_libm.c (musl 1.2.5 derived, MIT). The host build of the port uses the system <math.h> instead. */
#ifndef C2P_MATH_H
#define C2P_MATH_H
typedef float float_t;
typedef double double_t;
#define M_PI        3.14159265358979323846
#define M_PI_2      1.57079632679489661923
#define M_SQRT2     1.41421356237309504880
#define M_LN10      2.30258509299404568402
#define M_E         2.7182818284590452354
#define NAN         (__builtin_nanf(""))
#define INFINITY    (__builtin_inff())
#define HUGE_VAL    (__builtin_huge_val())
#define HUGE_VALF   (__builtin_huge_valf())
#define isnan(x)    __builtin_isnan(x)
#define isinf(x)    __builtin_isinf_sign(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x)  __builtin_signbit(x)
float sinf(float), cosf(float), tanf(float), asinf(float), acosf(float), atanf(float), atan2f(float, float);
float expf(float), exp2f(float), logf(float), log2f(float), log10f(float), powf(float, float), sqrtf(float), hypotf(float, float);
float floorf(float), ceilf(float), roundf(float), truncf(float), fabsf(float), fmodf(float, float), tanhf(float), exp10f(float);
long  lroundf(float);
void  sincosf(float, float *, float *);
double sin(double), cos(double), tan(double), atan(double), atan2(double, double), exp(double), log(double), log10(double),
       pow(double, double), sqrt(double), floor(double), ceil(double), round(double), trunc(double), fabs(double), fmod(double, double);
#endif
