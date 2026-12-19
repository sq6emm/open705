/* open705 - freestanding <complex.h> for the codec2 port (C99 complex float; the functions are port/c2_libm.c) */
#ifndef C2P_COMPLEX_H
#define C2P_COMPLEX_H
#define complex _Complex
#define _Complex_I (__extension__ 1.0iF)
#define I _Complex_I
#define crealf(z) __builtin_crealf(z)
#define cimagf(z) __builtin_cimagf(z)
#define conjf(z)  __builtin_conjf(z)
#define creal(z)  __builtin_creal(z)
#define cimag(z)  __builtin_cimag(z)
float cabsf(float _Complex), cargf(float _Complex);
float _Complex cexpf(float _Complex);
#endif
