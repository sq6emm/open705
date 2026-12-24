/* open705 - what the RADE harness needs beyond the codec2 port's libc / libm (tools/rade/arm).
 * Opus's vocoders call the double exp / pow / log a few times a frame (gains, not the networks); the harness takes the float
 * versions (results differ from the host's in the last bits there - one reason the comparison with the host is a tolerance check).
 * tanhf: rade_c's tanh limiter (rade_dsp.h rade_tanh_limit, a few calls a modem frame). */
#include <math.h>
#include <stdio.h>
double exp(double x) { return (double)expf((float)x); }
double log(double x) { return (double)logf((float)x); }
double pow(double x, double y) { return (double)powf((float)x, (float)y); }
double sin(double x) { return (double)sinf((float)x); }          /* (V2 rade_rx_v2.c corr_rot: double sin / cos) */
double cos(double x) { return (double)cosf((float)x); }
float tanhf(float x)
{
    if (x > 9.f) return 1.f;
    if (x < -9.f) return -1.f;
    float e = expf(2.f * x);
    return (e - 1.f) / (e + 1.f);
}
int fputc(int c, FILE *f) { (void)f; return c; }
