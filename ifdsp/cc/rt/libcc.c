/* Helpers g21k calls for integer division (the SHARC has no divide instruction). Written in C
 * and compiled by g21k itself; no '/' or '%' inside. Semantics: C (truncate toward zero; the
 * remainder has the sign of the dividend). Division by zero returns all ones / the dividend. */

static unsigned udm(unsigned n, unsigned d, unsigned *rem)
{
    unsigned q = 0, r = 0;
    int i;

    for (i = 0; i < 32; i++) {
        r = (r << 1) | (n >> 31);
        n <<= 1;
        q <<= 1;
        if (r >= d) {
            r -= d;
            q |= 1;
        }
    }
    *rem = r;
    return q;
}

unsigned __udivsi3(unsigned n, unsigned d)
{
    unsigned r;
    return udm(n, d, &r);
}

unsigned __umodsi3(unsigned n, unsigned d)
{
    unsigned r;
    udm(n, d, &r);
    return r;
}

int __divsi3(int a, int b)
{
    unsigned r, q;
    q = udm(a < 0 ? -(unsigned)a : (unsigned)a, b < 0 ? -(unsigned)b : (unsigned)b, &r);
    return ((a < 0) != (b < 0)) ? -(int)q : (int)q;
}

int __modsi3(int a, int b)
{
    unsigned r;
    udm(a < 0 ? -(unsigned)a : (unsigned)a, b < 0 ? -(unsigned)b : (unsigned)b, &r);
    return a < 0 ? -(int)r : (int)r;
}
