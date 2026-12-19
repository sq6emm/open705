/* rdsdec.c - tools/rdscheck.py's decoder: interleaved int32 (I, Q) pairs at 12 kS/s (the IF-DSP's mode-2 stream as the CPU
 * gets it) from a file -> the firmware's RDS decoder (main/digi/src/modes/digi_rds.c, built with it by rdscheck.py) -> one
 * line per field, key=value, for the checks. Host tool (rza1h-dev gcc), no part of any image. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "digi_rds.h"

static digi_rds_t D;

int main(int argc, char **argv)
{
    FILE *f;
    long nb;
    int32_t *iq;
    const digi_rds_info_t *i;
    if (argc < 2 || !(f = fopen(argv[1], "rb"))) { fprintf(stderr, "usage: rdsdec FILE.i32\n"); return 2; }
    fseek(f, 0, SEEK_END); nb = ftell(f); fseek(f, 0, SEEK_SET);
    iq = malloc((size_t)nb + 8);
    if (fread(iq, 1, (size_t)nb, f) != (size_t)nb) { perror(argv[1]); return 2; }
    fclose(f);
    digi_rds_init(&D, 0, 0);
    for (long k = 0; k < nb / 8; k += 600) digi_rds_feed(&D, iq + 2 * k, (uint32_t)(nb / 8 - k < 600 ? nb / 8 - k : 600));
    i = digi_rds_info(&D);
    printf("pairs=%ld\nsync=%d\nsyncs=%u\nbits=%u\ngroups=%u\nok=%u\nbad=%u\neye=%.1f\n", nb / 8, i->sync, i->syncs, i->bits, i->groups,
           i->blocks_ok, i->blocks_bad, i->eye_db);
    printf("pi=%04X\nhave_pi=%d\npty=%d\ntp=%d\nps=%s\nps_full=%d\nrt=%s\nrt_texts=%u\n", i->pi, i->have_pi, i->pty, i->tp, i->ps,
           i->ps_full, i->rt, i->rt_texts);
    printf("ct=%d %04u-%02u-%02u %02u:%02u %+d\n", i->ct_valid, i->ct_year, i->ct_month, i->ct_day, i->ct_hour, i->ct_min, i->ct_offset);
    return 0;
}
