/* open705 tools/cwnn/bench: the classic CW decoder (main/digi digi_cw, the firmware's configuration: everything 0) on a
 * raw s16 8 kS/s file; one line per result: "t_s freq_hz wpm text" (spaces in the text written as '_' so that the
 * driver can join words).  Built by tools/cwnn/bench/build.sh (gcc:13 container). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "digi.h"
#include "digi_cw.h"

static double now_s;
static void on_res(void *u, const digi_result_t *r)
{
    char t[64]; size_t i;
    (void)u;
    for (i = 0; r->text[i] && i < sizeof t - 1; i++) t[i] = r->text[i] == ' ' ? '_' : r->text[i];
    t[i] = 0;
    printf("%.2f %.1f %d %s\n", now_s, r->freq_hz, (int)r->aux, t);
}

int main(int argc, char **argv)
{
    FILE *f; static int16_t buf[128]; size_t n; uint64_t tot = 0;
    digi_cw_t *d = calloc(1, sizeof *d);
    void *a = aligned_alloc(64, (DIGI_CW_ARENA_BYTES + 127u) & ~63u);
    digi_cw_cfg_t c;
    if (argc < 2 || !(f = fopen(argv[1], "rb"))) { fprintf(stderr, "usage: cw_classic file.s16\n"); return 2; }
    memset(&c, 0, sizeof c);
    c.on_result = on_res;
    if (digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES)) return 3;
    while ((n = fread(buf, 2, 128, f)) > 0) {
        digi_cw_feed(d, buf, (uint32_t)n); tot += n; now_s = tot / 8000.0;
        while (digi_cw_step(d, 4) == DIGI_BUSY) ;
    }
    memset(buf, 0, sizeof buf);
    for (int k = 0; k < 8000 * 3 / 128; k++) { digi_cw_feed(d, buf, 128); tot += 128; now_s = tot / 8000.0; while (digi_cw_step(d, 4) == DIGI_BUSY) ; }
    digi_cw_flush(d);
    return 0;
}
