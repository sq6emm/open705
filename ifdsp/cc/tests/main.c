/* Test driver for fir.c and sm.c: runs on the SHARC model (compiled by g21k) and on the host
 * (cc -DHOST), where it prints the result arrays for the comparison. */
#define NS 64

extern float fir(float x);
extern unsigned sm_run(int *in, int n);
extern int sm_state, sm_frames, sm_errors;
extern void extra_run();
extern unsigned ex_out[40];

float fir_out[NS];
unsigned sm_out[16];
int sm_in[320];
int sm_n;
int div_a = -1234567, div_b = 89;     /* in memory: no constant folding */
float cv_f = -2.75f;

static unsigned lcg = 12345u;

static unsigned rnd(void)
{
    lcg = lcg * 1664525u + 1013904223u;
    return lcg;
}

static unsigned mix2(unsigned h, int w)   /* the same hash as sm.c's mix() */
{
    h = (h << 5) ^ (h >> 27) ^ (unsigned)w;
    return h * 31u + 7u;
}

static void put(int w)
{
    sm_in[sm_n++] = w;
}

static void build(void)
{
    int f, k, hdr, len, lw, d;
    unsigned s;

    for (f = 0; f < 12; f++) {
        hdr = (int)((rnd() >> 16) & 0xFF) | 1;
        if (f == 3) hdr &= ~1;                       /* bad header: ST_ERR */
        len = 1 + (int)((rnd() >> 20) % 16u);
        put(0x55);                                   /* noise, ignored in ST_IDLE */
        put(0x7E);
        put(hdr);
        s = mix2(0x1234u, hdr);
        if (!(hdr & 1)) { put(0); continue; }
        lw = len + 17 * (f & 3);
        if (f == 9) lw = 17 * 5;                     /* length 0: ST_ERR */
        put(lw);
        s = mix2(s, lw);
        if (f == 9) { put(1); continue; }
        for (k = 0; k < len; k++) {
            d = (int)(rnd() >> 12) - 300000;         /* signed, both signs */
            put(d);
            s = mix2(s, d);
        }
        put((int)(s & 0xFFFF) ^ (f == 6));           /* frame 6: bad check word */
    }
}

int main()
{
    int i;
    float x;

    for (i = 0; i < NS; i++) {                       /* impulse, then noise in [-1, 1) */
        x = (i == 0) ? 1.0f : (float)((int)(rnd() >> 8) - 8388608) * (1.0f / 8388608.0f);
        if (i >= 1 && i < 12) x = 0.0f;              /* impulse response = the taps */
        fir_out[i] = fir(x);
    }
    build();
    sm_out[0] = sm_run(sm_in, sm_n);
    sm_out[1] = sm_frames;
    sm_out[2] = sm_errors;
    sm_out[3] = sm_state;
    sm_out[4] = sm_n;
    sm_out[5] = div_a / div_b;
    sm_out[6] = div_a % div_b;
    sm_out[7] = (unsigned)div_a / (unsigned)div_b;
    sm_out[8] = (unsigned)div_a % (unsigned)div_b;
    sm_out[9] = div_b / div_a;
    sm_out[10] = (-div_a) % (-div_b);
    sm_out[11] = (int)cv_f;                          /* float -> int truncates: -2 */
    sm_out[12] = (int)(fir_out[20] * 100000.0f);
    sm_out[13] = (int)(-cv_f);
    sm_out[14] = lcg;
    sm_out[15] = 0x600DC0DE;
    extra_run();
#ifdef HOST
    {
        union { float f; unsigned u; } v;
        for (i = 0; i < NS; i++) { v.f = fir_out[i]; printf("fir_out %d %08x %.9g\n", i, v.u, v.f); }
        for (i = 0; i < 16; i++) printf("sm_out %d %08x\n", i, sm_out[i]);
        for (i = 0; i < 40; i++) printf("ex_out %d %08x\n", i, ex_out[i]);
    }
#endif
    return 0x1234;
}
