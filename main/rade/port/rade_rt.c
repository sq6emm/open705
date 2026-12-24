/* open705 - what the vendored RADE / Opus code needs beyond the codec2 port's freestanding libc / libm (main/rade/rade.mk).
 * GPL-3.0-or-later.
 * Opus's vocoders call the double exp / pow / log a few times a frame (gains, not the networks) and rade_c's V2 receiver the double
 * sin / cos; these take the float versions (a last-bit difference against a host build there). tanhf: rade_c's tanh limiter
 * (rade_dsp.h rade_tanh_limit). */
#include <math.h>
#include <stdio.h>
double exp(double x) { return (double)expf((float)x); }
double log(double x) { return (double)logf((float)x); }
double pow(double x, double y) { return (double)powf((float)x, (float)y); }
double sin(double x) { return (double)sinf((float)x); }
double cos(double x) { return (double)cosf((float)x); }
float tanhf(float x)
{
    float e;
    if (x > 9.f) return 1.f;
    if (x < -9.f) return -1.f;
    e = expf(2.f * x);
    return (e - 1.f) / (e + 1.f);
}
int fputc(int c, FILE *f) { (void)f; return c; }
