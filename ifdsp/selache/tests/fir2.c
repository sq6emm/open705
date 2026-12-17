/* Code-quality probes (not run): the signal-code shapes a compiler should turn into SHARC idioms. */
#define N 32
float co[N], dl[N];
int ia[N], ib[N];

float dot(void)                          /* linear float dot product */
{
    float acc = 0.0f;
    int i;
    for (i = 0; i < N; i++)
        acc += co[i] * dl[i];
    return acc;
}

int idot(void)                           /* linear integer dot product */
{
    int acc = 0, i;
    for (i = 0; i < N; i++)
        acc += ia[i] * ib[i];
    return acc;
}

float dotp(float *c, float *d, int n)    /* pointer walk, run-time count */
{
    float acc = 0.0f;
    while (n-- > 0)
        acc += *c++ * *d++;
    return acc;
}

#ifdef __SELACHE__
float *dp = dl;
float firc(float x)                      /* circular delay line through the builtin */
{
    float acc = 0.0f;
    float *p = dp;
    int i;
    *p = x;
    for (i = 0; i < N; i++) {
        acc += co[i] * *p;
        p = __builtin_circptr(p, 1, dl, N);
    }
    dp = __builtin_circptr(p, 1, dl, N);
    return acc;
}
#endif
