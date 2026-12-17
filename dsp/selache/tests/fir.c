/* Test (a): FIR, float taps, float delay line, circular index by hand. */
#define NTAPS 8

float taps[NTAPS] = { 0.0625f, -0.125f, 0.25f, 0.5f, 0.5f, 0.25f, -0.125f, 0.0625f };
float dline[NTAPS];
int   dpos;

float fir(float x)
{
    float acc = 0.0f;
    int   i, k;

    dline[dpos] = x;
    k = dpos;
    for (i = 0; i < NTAPS; i++) {
        acc += taps[i] * dline[k];
        if (--k < 0)
            k = NTAPS - 1;
    }
    if (++dpos >= NTAPS)
        dpos = 0;
    return acc;
}
