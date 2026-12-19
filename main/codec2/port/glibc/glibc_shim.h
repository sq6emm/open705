/* open705 - what glibc 2.36's internal headers give the ported files of port/glibc (LGPL-2.1, COPYING.LIB): sinf, cosf, exp10f
 * (ARM optimized-routines code as glibc carries it) and log10f, atan2f, atanf, acosf (Sun fdlibm as glibc carries it).
 * Force-included (-include) for those files only; inc/ holds empty stand-ins for the internal headers they name. The renames
 * below give the functions their public names directly, none of glibc's alias / errno-wrapper machinery (the wrappers only set
 * errno; the values are the __ieee754_* ones).
 * Why glibc's and not musl's: upstream codec2's reference run (the host, Debian 12) uses glibc 2.36's libm; the same algorithms
 * here give the same floats (docs/FREEDV.md "Reference comparison": with musl's sinf / cosf / log10f / atan2f the target's
 * 1600 modulator and 700D / 700E speech differed from upstream in the last bits). */
#ifndef GLIBC_SHIM_H
#define GLIBC_SHIM_H
#include <stdint.h>
#define SINF sinf
#define COSF cosf
#define __exp10f exp10f
#define __ieee754_log10f log10f
#define __ieee754_logf logf
#define __ieee754_atan2f atan2f
#define __atanf atanf
#define __ieee754_acosf acosf
#define __glibc_likely(c)   __builtin_expect(!!(c), 1)
#define __glibc_unlikely(c) __builtin_expect(!!(c), 0)
#define attribute_hidden
#define math_narrow_eval(x) (x)
#define math_force_eval(x) do { __typeof(x) __v = (x); __asm__ __volatile__("" : : "m"(__v)); } while (0)
#define math_check_force_underflow(x) do { } while (0)
#define libm_alias_finite(a, b)
#define libm_alias_float(a, b)
#define HIGH_ORDER_BIT_IS_SET_FOR_SNAN 0
#define WANT_ERRNO_UFLOW 0
#define FIX_INT_FP_CONVERT_ZERO 0
#define GET_FLOAT_WORD(i, d) do { union { float f; uint32_t w; } __u; __u.f = (d); (i) = __u.w; } while (0)
#define SET_FLOAT_WORD(d, i) do { union { float f; uint32_t w; } __u; __u.w = (uint32_t)(i); (d) = __u.f; } while (0)
float __math_oflowf(uint32_t), __math_uflowf(uint32_t), __math_invalidf(float), logf(float), atanf(float), sqrtf(float);
#endif
