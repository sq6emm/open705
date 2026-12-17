/* gen_capture2.c - captures of the stream modes for tools/icount.sh.
 *   gen_capture2 cw <out.raw>      8 kS/s real, 60 s: two CW signals (20 and 30 wpm) at +3 dB in 2500 Hz
 *   gen_capture2 dcf77|eczas <out.raw>   12 kS/s IQ, 40 s at 35 dB-Hz, carrier 100 Hz above the centre */
#include "th.h"
#include "digi_cw.h"
#include "digi_lftime.h"
#include "cw_common.h"
#include "lft_gen.h"

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    int16_t *x; uint32_t n;
    if (!strcmp(argv[1], "cw")) {
        th_scene_t s; th_rng_t r; th_seed(&r, 5);
        th_scene_init(&s, 8000, 60.0, 0, 1500.0);
        cw_sig_t a = { .wpm = 20, .f0 = 700, .snr_db = 3, .t0 = 1.0 }, b = { .wpm = 30, .f0 = 1500, .snr_db = 3, .t0 = 2.0 };
        cw_synth(&s, &r, "CQ CQ DE SP6ABC SP6ABC K CQ CQ DE SP6ABC SP6ABC PSE K TEST 12345 67890", &a);
        cw_synth(&s, &r, "VVV DE SR6LEG JO81 VVV DE SR6LEG JO81 VVV DE SR6LEG JO81 VVV DE SR6LEG JO81 VVV DE SR6LEG JO81 AR", &b);
        th_scene_noise(&s, &r);
        x = th_scene_s16(&s, 0); n = s.n;
    } else {
        lftgen_t g; n = 2u * 12000u * 40u;
        lftgen_init(&g, !strcmp(argv[1], "dcf77"), 12000.0, 35.0, 100.0, 12345678.25, 9);
        x = malloc(sizeof(int16_t) * n);
        lftgen_block(&g, x, n / 2);
    }
    FILE *f = fopen(argv[2], "wb");
    if (!f || fwrite(x, 2, n, f) != n) return 1;
    fclose(f);
    printf("%s: %u s16\n", argv[2], n);
    return 0;
}
