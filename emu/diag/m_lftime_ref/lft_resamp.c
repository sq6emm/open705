/* open705 module m_lftime - host tool: raw s16le mono resampled by a windowed sinc (for the reference e-CzasPL
 * simulator, which takes 10 kHz, from the 8 kHz recordings):  lft_resamp in.raw out.raw FS_IN FS_OUT [peak]
 * peak > 0: scaled so that the largest sample is `peak` (the reference's tools/wav2raw.py does that with 20000). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv)
{
    FILE *fi, *fo;
    long n, m, i;
    short *x;
    double *y, fsi, fso, fc, pk = 0, mx = 0;
    const int H = 24;
    if (argc < 5) return 2;
    fi = fopen(argv[1], "rb"); fo = fopen(argv[2], "wb");
    if (!fi || !fo) return 2;
    fsi = atof(argv[3]); fso = atof(argv[4]);
    if (argc > 5) pk = atof(argv[5]);
    fseek(fi, 0, SEEK_END); n = ftell(fi) / 2; fseek(fi, 0, SEEK_SET);
    x = malloc((size_t)n * 2); y = malloc(sizeof(double) * (size_t)((double)n * fso / fsi + 2));
    if (fread(x, 2, (size_t)n, fi) != (size_t)n) return 2;
    m = (long)((double)n * fso / fsi);
    fc = (fso < fsi ? fso : fsi) / fsi * 0.5 * 0.94;       /* cutoff, cycles per input sample */
    for (i = 0; i < m; i++) {
        double t = (double)i * fsi / fso, s = 0;
        long k0 = (long)floor(t), k;
        for (k = k0 - H + 1; k <= k0 + H; k++) {
            double d = t - (double)k, w, h;
            if (k < 0 || k >= n) continue;
            w = 0.5 + 0.5 * cos(M_PI * d / H);
            h = fabs(d) < 1e-9 ? 2 * fc : sin(2 * M_PI * fc * d) / (M_PI * d);
            s += x[k] * h * w;
        }
        y[i] = s;
        if (fabs(s) > mx) mx = fabs(s);
    }
    for (i = 0; i < m; i++) {
        double v = pk > 0 && mx > 0 ? y[i] / mx * pk : y[i];
        short o = (short)(v > 32767 ? 32767 : v < -32768 ? -32768 : lrint(v));
        fwrite(&o, 2, 1, fo);
    }
    fclose(fo);
    return 0;
}
