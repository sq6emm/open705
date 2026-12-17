/* cap_dec.c - decode a raw s16 8 kS/s capture (out/digi/cap, .raw files, as tools/icount.py feeds to the target image)
 * through the period engine on the host and print every result.  Used to compare the host build (plain-C kernels)
 * with the ARM/NEON image under Unicorn: the texts must be the same.
 *   cap_dec <ft4|ft8|wspr|jt4|pi4> <capture.raw> [submode]
 * Output: one line per result "text|snr|freq|dt", then "rc=<n> results=<n> polls=<n>".  Host only. */
#include "th.h"

static th_results_t res;

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: cap_dec mode capture.raw [submode]\n"); return 2; }
    FILE *f = fopen(argv[2], "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", argv[2]); return 2; }
    static int16_t x[1 << 20];
    uint32_t n = (uint32_t)fread(x, 2, sizeof x / 2, f);
    fclose(f);
    digi_pcfg_t c = { .submode = argc > 3 ? atoi(argv[3]) : 0, .on_result = th_collect, .user = &res };
    static digi_pdec_t d;
    uint32_t bytes = DIGI_JT4_ARENA_REC;
    uint8_t *arena = aligned_alloc(64, (bytes + 63u) & ~63u);
    int rc;
    if (!strcmp(argv[1], "ft4")) rc = digi_ft4_init(&d, &c, arena, bytes);
    else if (!strcmp(argv[1], "ft8")) rc = digi_ft8_init(&d, &c, arena, bytes);
    else if (!strcmp(argv[1], "wspr")) rc = digi_wspr_init(&d, &c, arena, bytes);
    else if (!strcmp(argv[1], "jt4")) rc = digi_jt4_init(&d, &c, arena, bytes);
    else if (!strcmp(argv[1], "pi4")) rc = digi_pi4_init(&d, &c, arena, bytes);
    else { fprintf(stderr, "unknown mode\n"); return 2; }
    if (rc) { fprintf(stderr, "init rc %d\n", rc); return 2; }
    digi_pdec_feed(&d, x, n);
    digi_pdec_flush(&d);
    while (digi_pdec_step(&d, 0x7fffffff) == DIGI_BUSY) { }
    for (int i = 0; i < res.n; i++)
        printf("%s|%+.1f|%.2f|%+.3f\n", res.r[i].text, (double)res.r[i].snr_db, (double)res.r[i].freq_hz, (double)res.r[i].dt_s);
    uint32_t h = 2166136261u;                                /* as test/arm/arm_main.c: on_result */
    for (int i = 0; i < res.n; i++) { for (int k = 0; res.r[i].text[k]; k++) h = (h ^ (uint8_t)res.r[i].text[k]) * 16777619u; h = (h ^ 10u) * 16777619u; }
    printf("rc=%d results=%d polls=%u texts_fnv=%08x\n", d.stats.last_rc, res.n, d.stats.last_polls, res.n ? h : 0);
    free(arena);
    return 0;
}
