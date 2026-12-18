/* open705 - compare two s16 PCM files (the FreeDV reference comparison, ref_test.sh): one line
 *   samples <a> <b> differ <n> maxdiff <m> snr_db <s>       (snr of b against a; "inf" when identical)
 * exit 0 = identical, 1 = differ, 2 = error. Host tool, o705-c2ref:1. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static short *load(const char *fn, long *n)
{
    FILE *f = fopen(fn, "rb");
    short *b;
    if (!f) return 0;
    fseek(f, 0, SEEK_END); *n = ftell(f) / 2; fseek(f, 0, SEEK_SET);
    b = malloc((size_t)(*n + 1) * 2);
    if (fread(b, 2, (size_t)*n, f) != (size_t)*n) { fclose(f); return 0; }
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    long na, nb, n, d = 0, mx = 0;
    double es = 0, en = 0;
    short *a, *b;
    if (argc < 3 || !(a = load(argv[1], &na)) || !(b = load(argv[2], &nb))) { fprintf(stderr, "usage: pcmcmp a.raw b.raw\n"); return 2; }
    n = na < nb ? na : nb;
    for (long i = 0; i < n; i++) {
        long e = (long)a[i] - b[i];
        if (e) { d++; if (labs(e) > mx) mx = labs(e); }
        es += (double)a[i] * a[i]; en += (double)e * e;
    }
    if (en == 0) printf("samples %ld %ld differ %ld maxdiff %ld snr_db inf\n", na, nb, d, mx);
    else printf("samples %ld %ld differ %ld maxdiff %ld snr_db %.1f\n", na, nb, d, mx, 10 * log10(es / en));
    return na == nb && d == 0 ? 0 : 1;
}
