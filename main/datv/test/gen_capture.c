/* gen_capture.c - write an IQ capture of the DVB-S test stream for tools/icount.sh and decode it on the host, so the
 * target run can be compared (FNV-1a over all delivered packets).  GPL-3.0-or-later.
 *   gen_capture <out.raw> <fs> <symrate> <rate 0..4> <8|16> <Es/N0 dB> <packets>
 * prints: pairs, packets delivered on the host, the hash.  Carrier offset +5 % of the symbol rate, clock +20 ppm. */
#include "thd.h"

static uint32_t hash = 2166136261u, npk, nun;
static void cb(void *u, const uint8_t *ts, int c)
{
    (void)u;
    if (!npk) hash = 2166136261u;
    for (int i = 0; i < 188; i++) hash = (hash ^ ts[i]) * 16777619u;
    npk++; if (c < 0) nun++;
}

int main(int argc, char **argv)
{
    if (argc < 8) { fprintf(stderr, "usage: gen_capture out.raw fs symrate rate bits esn0 packets\n"); return 2; }
    chan_t c = { atof(argv[2]), atof(argv[3]), (dvbs_rate_t)atoi(argv[4]), (uint32_t)atoi(argv[7]), atof(argv[6]), 0.05, 20, atoi(argv[5]), atoi(argv[5]) == 8 ? 25 : 2500, 0, 4242 };
    uint32_t n; int16_t *x = chan_make(&c, &n);
    static dvbs_rx_t rx;
    FILE *f = fopen(argv[1], "wb");
    if (!f) { perror(argv[1]); return 1; }
    dvbs_rx_init(&rx, (uint32_t)c.fs, (uint32_t)c.rs, c.rate, cb, 0);
    if (c.bits == 8) {
        int8_t *b = malloc(2 * n);
        for (uint32_t i = 0; i < 2 * n; i++) b[i] = (int8_t)x[i];
        fwrite(b, 2, n, f);
        for (uint32_t i = 0; i < n; i += 4800) dvbs_rx_s8(&rx, b + 2 * i, n - i < 4800 ? n - i : 4800);
    } else {
        fwrite(x, 4, n, f);
        for (uint32_t i = 0; i < n; i += 4800) dvbs_rx_s16(&rx, x + 2 * i, n - i < 4800 ? n - i : 4800);
    }
    fclose(f);
    printf("pairs=%u packets=%u uncorrectable=%u hash=%08x\n", n, npk, nun, hash);
    return 0;
}
