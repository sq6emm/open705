/* iq2ts.c - decode an IQ capture with the DVB-S receiver (dvbs_rx.c) on the host and write the transport stream: the reference for
 * the firmware's run of the same capture (emu/fw/test_fw_datv.py).  GPL-3.0-or-later.
 *   iq2ts <in.raw> <out.ts> <fs> <symrate> <rate 0..5> <8|16> [chunk pairs, 0 = random 4..1024]
 * (the firmware feeds the receiver whatever the wide stream has: a chunk argument checks that the result does not depend on it)
 * Prints the lock flags and the packet count every 0.25 s of the capture, then the totals. */
#include "thd.h"

static FILE *fo; static uint32_t npk, nbad;
static void cb(void *u, const uint8_t *ts, int c) { (void)u; fwrite(ts, 1, 188, fo); npk++; if (c < 0) nbad++; }

int main(int argc, char **argv)
{
    if (argc < 7) { fprintf(stderr, "usage: iq2ts in.raw out.ts fs symrate rate bits\n"); return 2; }
    FILE *fi = fopen(argv[1], "rb"); fo = fopen(argv[2], "wb");
    uint32_t fs = (uint32_t)atoi(argv[3]), rs = (uint32_t)atoi(argv[4]); int rate = atoi(argv[5]), bits = atoi(argv[6]);
    static dvbs_rx_t rx; dvbs_stats_t st;
    if (!fi || !fo) { perror("open"); return 1; }
    if (dvbs_rx_init(&rx, fs, rs, (dvbs_rate_t)rate, cb, 0)) { fprintf(stderr, "bad rates\n"); return 1; }
    uint32_t step = fs / 4, t = 0;
    int16_t *b16 = malloc(4u * step); int8_t *b8 = malloc(2u * step);
    for (;;) {
        size_t n = bits == 8 ? fread(b8, 2, step, fi) : fread(b16, 4, step, fi);
        if (!n) break;
        for (size_t i = 0; i < n;) {
            size_t c = argc > 7 ? (atoi(argv[7]) > 0 ? (size_t)atoi(argv[7]) : 4u * (1u + (size_t)(rand() % 256))) : n;
            if (c > n - i) c = n - i;
            if (bits == 8) dvbs_rx_s8(&rx, b8 + 2 * i, (uint32_t)c); else dvbs_rx_s16(&rx, b16 + 2 * i, (uint32_t)c);
            i += c;
        }
        t++; dvbs_rx_stats(&rx, &st);
        printf("t=%.2f lock=%c%c%c%c packets=%u bad=%u mer=%.1f relocks=%u\n", t * 0.25, st.lock & 1 ? 'T' : '-', st.lock & 2 ? 'C' : '-', st.lock & 4 ? 'S' : '-', st.lock & 8 ? 'P' : '-',
               npk, nbad, st.mer_db, st.relocks);
    }
    fclose(fo);
    printf("packets=%u uncorrectable=%u\n", npk, nbad);
    return 0;
}
