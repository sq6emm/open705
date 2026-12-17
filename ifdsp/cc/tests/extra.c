/* Test (c): a sweep over other constructs control code uses; every result goes to ex_out[] and
 * is compared word for word with the host. */
struct pt { int x, y, z; float w; };

unsigned ex_out[40];
static struct pt ga = { 3, -4, 5, 1.5f }, gb;
static int tab[6] = { 7, -3, 12, 100, -55, 9 };
static int tb2[6] = { 2, 5, -1, 3, 4, -6 };
static char *msg = "hello, sharc";
int (*ex_fp)(int);
float ex_fa = 7.25f, ex_fb = -3.0f;
unsigned ex_u = 0xC0000001u;

static int twice(int v) { return 2 * v; }
static int thrice(int v) { return 3 * v; }
static int mac(int *a, int *b, int n) { int s = 0, i; for (i = 0; i < n; i++) s += a[i] * b[i]; return s; }
static int bits(unsigned v) { return ((v >> 3) & 0x1F) | (v & 0x80 ? 0x100 : 0); }
static int sat(int v) { if (v > 1000) v = 1000; if (v < -1000) v = -1000; return v; }
static int strl(char *s) { int n = 0; while (*s++) n++; return n; }
static int shv(int a, int n) { return (a << n) | (a >> (n + 1)); }
static unsigned shu(unsigned a, int n) { return a >> n; }
static float fdiv(float a, float b) { return a / b; }
static int fcmp(float a, float b) { return (a < b) | ((a >= b) << 1) | ((a == b) << 2); }
static unsigned ubf(float a) { union { float f; unsigned u; } v; v.f = a; return v.u; }
static int rec(int n) { return n <= 1 ? 1 : n * rec(n - 1); }
static int many(int a, int b, int c, int d, int e, int f) { return a - 2 * b + 3 * c - 4 * d + 5 * e - 6 * f; }
static int agc(int level, int target, int gain)       /* control-loop style integer logic */
{
    int err = target - level;
    if (err > 64) err = 64;
    if (err < -64) err = -64;
    gain += (err * 3) >> 4;
    if (gain < 0) gain = 0;
    if (gain > 4095) gain = 4095;
    return gain;
}

void extra_run()
{
    int i, g;
    unsigned *o = ex_out;

    gb = ga;                                   /* structure copy */
    gb.y += gb.x * gb.z;
    *o++ = gb.x; *o++ = gb.y; *o++ = gb.z; *o++ = ubf(gb.w * 2.0f);
    *o++ = mac(tab, tb2, 6);
    *o++ = bits(0x1234ABCDu); *o++ = bits(0x55u);
    *o++ = sat(123456); *o++ = sat(-123456); *o++ = sat(-7);
    *o++ = strl(msg); *o++ = msg[4];
    *o++ = shv(0x12345, 7); *o++ = shv(-0x12345, 3); *o++ = shu(ex_u, 5);
    ex_fp = twice;  *o++ = ex_fp(21);
    ex_fp = thrice; *o++ = ex_fp(-21);
    *o++ = ubf(fdiv(ex_fa, ex_fb)); *o++ = ubf(fdiv(1.0f, 3.0f));
    *o++ = fcmp(ex_fa, ex_fb); *o++ = fcmp(ex_fb, ex_fa); *o++ = fcmp(ex_fa, ex_fa);
    *o++ = ubf((float)ex_u);                   /* unsigned -> float */
    *o++ = (unsigned)(ex_fa * 1000.0f);        /* float -> unsigned */
    *o++ = (int)(ex_fb * 0.3f);                /* -0.9 -> 0 */
    *o++ = rec(10);
    *o++ = many(1, 2, 3, 4, 5, 6);             /* arguments 4.. go on the stack */
    g = 100;
    for (i = 0; i < 40; i++) g = agc(g * 5 - i * 37, 1800, g);
    *o++ = g;
    *o++ = ubf(-ex_fa); *o++ = ubf(ex_fa - ex_fb * ex_fa);
    *o++ = (ex_u > 5u) + 2 * ((int)ex_u > 5);  /* unsigned / signed compare */
    *o++ = 0xE0D0E0D0u;
}
