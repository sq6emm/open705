/* ts2iq.c - a transport-stream file through the DVB-S transmitter (dvbs_tx.c + the RRC shaper) and the test channel (noise,
 * carrier offset +2 % of the symbol rate, clock +20 ppm) to an IQ capture, as the wide IQ stream delivers it (int16 at 192 kS/s or
 * int8 at 384 kS/s). For the DATV picture tests (emu/fw/test_fw_datv.py).  GPL-3.0-or-later.
 *   ts2iq <in.ts> <out.raw> <fs> <symrate> <rate 0..4> <8|16> <Es/N0 dB> <lead s> [<gap start s> <gap s>]
 * lead: null packets before the stream (the receiver locks meanwhile); gap: the carrier is off (noise only) for that long from
 * that time on (lock lost, then found again). Prints the pairs written and the packets sent. */
#include "thd.h"

int main(int argc, char **argv)
{
    if (argc < 9) { fprintf(stderr, "usage: ts2iq in.ts out.raw fs symrate rate bits esn0 lead [gap_start gap_len]\n"); return 2; }
    FILE *fi = fopen(argv[1], "rb"), *fo = fopen(argv[2], "wb");
    double fs = atof(argv[3]), rs = atof(argv[4]), esn0 = atof(argv[7]), lead = atof(argv[8]);
    double g0 = argc > 10 ? atof(argv[9]) : -1, gl = argc > 10 ? atof(argv[10]) : 0;
    int rate = atoi(argv[5]), bits = atoi(argv[6]);
    if (!fi || !fo) { perror("open"); return 1; }
    fseek(fi, 0, SEEK_END); long tsn = ftell(fi) / 188; fseek(fi, 0, SEEK_SET);
    uint8_t *ts = malloc((size_t)tsn * 188);
    if (fread(ts, 188, (size_t)tsn, fi) != (size_t)tsn) { perror("read"); return 1; }
    double ts_rate = rs * 2 * (rate == 0 ? 1.0 / 2 : rate == 1 ? 2.0 / 3 : rate == 2 ? 3.0 / 4 : rate == 3 ? 5.0 / 6 : 7.0 / 8) * 188 / 204 / (188 * 8);
    uint32_t nlead = (uint32_t)(lead * ts_rate), ntail = (uint32_t)(0.3 * ts_rate), npk = nlead + (uint32_t)tsn + ntail;
    double sps = fs / rs;
    uint32_t cap = (uint32_t)((double)npk * 1640 * sps) + 4096, n = 0;
    float *x = malloc(sizeof(float) * 2 * cap);
    dvbs_tx_t tx; dvbs_shaper_t sh; uint8_t pk[188], sym[DVBS_TX_MAXSYM];
    rng_t r = { 4242 * 2654435761u + 88172645463325252ull, 0, 0 };
    dvbs_tx_init(&tx, (dvbs_rate_t)rate);
    dvbs_shaper_init(&sh, fs, rs * (1 + 20e-6), 0.35, 0.3);
    for (uint32_t k = 0; k < npk; k++) {
        if (k < nlead || k >= nlead + (uint32_t)tsn) { memset(pk, 0xFF, 188); pk[0] = 0x47; pk[1] = 0x1F; pk[2] = 0xFF; pk[3] = (uint8_t)(0x10 | (k & 15)); }
        else memcpy(pk, ts + (size_t)(k - nlead) * 188, 188);
        int ns = dvbs_tx_symbols(&tx, pk, sym);
        n += (uint32_t)dvbs_shaper_run(&sh, sym, ns, x + 2 * n, (int)(cap - n));
    }
    double sigma = sqrt(sps / pow(10, esn0 / 10) / 2), w = 2 * M_PI * 0.02 * rs / fs, rms = bits == 8 ? 25 : 2500;
    double a = rms / sqrt(1 + 2 * sigma * sigma), lim = bits == 8 ? 127 : 32767;
    uint32_t i0 = g0 >= 0 ? (uint32_t)(g0 * fs) : 0xFFFFFFFFu, i1 = g0 >= 0 ? (uint32_t)((g0 + gl) * fs) : 0;
    for (uint32_t i = 0; i < n; i++) {
        double on = (i >= i0 && i < i1) ? 0 : 1, ph = w * i, cs = cos(ph), sn = sin(ph);
        double xi = on * (x[2 * i] * cs - x[2 * i + 1] * sn) + sigma * rng_gauss(&r);
        double xq = on * (x[2 * i] * sn + x[2 * i + 1] * cs) + sigma * rng_gauss(&r);
        xi = floor(xi * a + 0.5); xq = floor(xq * a + 0.5);
        xi = xi > lim ? lim : xi < -lim - 1 ? -lim - 1 : xi; xq = xq > lim ? lim : xq < -lim - 1 ? -lim - 1 : xq;
        if (bits == 8) { int8_t b[2] = { (int8_t)xi, (int8_t)xq }; fwrite(b, 1, 2, fo); }
        else { int16_t b[2] = { (int16_t)xi, (int16_t)xq }; fwrite(b, 2, 2, fo); }
    }
    fclose(fo);
    printf("pairs=%u packets=%u (lead %u, stream %ld, tail %u) seconds=%.3f\n", n, npk, nlead, tsn, ntail, n / fs);
    return 0;
}
