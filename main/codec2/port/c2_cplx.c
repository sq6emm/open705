/* open705 - cabsf / cargf of the codec2 port (target, and the host "musl" variant of the reference comparison) */
/* ---- complex: as glibc 2.36 (cabsf = hypotf in double, one rounding; cargf = atan2f) */
float atan2f(float, float);
float cabsf(float _Complex z)
{
    double x = __builtin_crealf(z), y = __builtin_cimagf(z);
    if (__builtin_isinf(x) || __builtin_isinf(y)) return __builtin_inff();
    return (float)__builtin_sqrt(x * x + y * y);
}
float cargf(float _Complex z) { return atan2f(__builtin_cimagf(z), __builtin_crealf(z)); }
