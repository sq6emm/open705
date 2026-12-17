/* same_pm.c - prints every result (text, SNR, frequency, dt) of the WSPR / JT4 / PI4 decoders on the scenes of
 * test/sweep_pm.c (same random sequence: same messages, frequencies, times and noise), so that two builds can be
 * compared line by line (before / after a speed change the output must be the same).  Host only.
 *   same_pm <wspr|jt4a..jt4g|pi4> <snr> <trials> <seed> */
#include "th.h"

static th_results_t res;
static const char *wspr_msgs[] = { "SP6ABC JO81 30", "K1ABC FN42 37", "DL1XYZ JO62 23", "G4XYZ IO91 10", "SQ6EMM JO81 20", "VK2ABC QF56 33", "JA1XYZ PM95 27", "OK2KKW JO60 13" };
static const char *jt4_msgs[] = { "SR6LEG JO81", "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RRR", "OZ7IGY JO55", "K1ABC SQ6EMM 73", "DB0XYZ JN49", "CQ OK2KKW JO60" };
static const char *pi4_msgs[] = { "SR6LEG", "OZ7IGY", "SQ6EMM/B", "DB0FAI", "OK0EB", "SR5VHX", "GB3VHF", "DL0SHF" };

int main(int argc, char **argv)
{
    if (argc < 5) { fprintf(stderr, "usage: same_pm mode snr trials seed\n"); return 2; }
    const char *mode = argv[1];
    double snr = atof(argv[2]);
    int trials = atoi(argv[3]);
    uint64_t seed = strtoull(argv[4], 0, 10);
    int kind = !strcmp(mode, "wspr") ? 1 : !strncmp(mode, "jt4", 3) ? 2 : !strcmp(mode, "pi4") ? 3 : -1;
    if (kind < 0) { fprintf(stderr, "unknown mode\n"); return 2; }
    int sub = kind == 2 && mode[3] ? mode[3] - 'a' : 0;
    static const uint32_t arena_bytes[4] = { 0, DIGI_WSPR_ARENA_REC, DIGI_JT4_ARENA_REC, DIGI_PI4_ARENA_REC };
    static const double scene_s[4] = { 15.0, 117.0, 54.0, 29.0 };
    uint8_t *arena = aligned_alloc(64, (arena_bytes[kind] + 63u) & ~63u);
    th_rng_t r; th_seed(&r, seed * 1000003u + (uint64_t)(int64_t)(snr * 10.0) + 77u * (uint64_t)kind);
    int ok = 0;
    for (int t = 0; t < trials; t++) {
        digi_pdec_t d; digi_txmsg_t m; th_scene_t s;
        digi_pcfg_t c = { .submode = sub, .on_result = th_collect, .user = &res };
        const char *msg; double f0, dt = (th_uniform(&r) - 0.5) * 0.6, t0;
        int rc;
        res.n = 0;
        th_scene_init(&s, 12000.0, scene_s[kind], 0, 2000.0);
        if (kind == 1) {
            rc = digi_wspr_init(&d, &c, arena, arena_bytes[kind]);
            msg = wspr_msgs[(int)(th_uniform(&r) * 8)]; digi_tx_wspr(&m, msg);
            f0 = 1500.0 + (th_uniform(&r) - 0.5) * 200.0 - 1.5 * m.df_hz; t0 = 1.0 + dt;
        } else if (kind == 2) {
            rc = digi_jt4_init(&d, &c, arena, arena_bytes[kind]);
            msg = jt4_msgs[(int)(th_uniform(&r) * 8)]; digi_tx_jt4(&m, msg, sub);
            f0 = 800.0 + th_uniform(&r) * 400.0; t0 = 1.0 + dt;
        } else {
            rc = digi_pi4_init(&d, &c, arena, arena_bytes[kind]);
            msg = pi4_msgs[(int)(th_uniform(&r) * 8)]; digi_tx_pi4(&m, msg);
            f0 = 682.8125 + (th_uniform(&r) - 0.5) * 200.0; t0 = 1.0 + dt;
            digi_pdec_set_time(&d, 86400000u - 1000u);
        }
        if (rc) { fprintf(stderr, "init failed %d\n", rc); return 2; }
        th_scene_add(&s, &m, f0, t0, snr);
        th_scene_noise(&s, &r);
        {
            digi_fe_t fe; uint32_t blk = 1200;
            int16_t *x = th_scene_s16(&s, 0), *o = malloc(sizeof(int16_t) * (blk + 16));
            digi_fe_init(&fe, DIGI_IN_REAL_12K, 0, 0);
            for (uint32_t i = 0; i < s.n; i += blk) {
                uint32_t k = s.n - i < blk ? s.n - i : blk;
                digi_pdec_feed(&d, o, digi_fe_run(&fe, x + (size_t)i, k, o));
            }
            digi_pdec_flush(&d);
            while (digi_pdec_step(&d, 0x7fffffff) == DIGI_BUSY) { }
            free(x); free(o);
        }
        if (th_find(&res, msg) >= 0) ok++;
        for (int i = 0; i < res.n; i++)
            printf("%s snr=%g seed=%llu trial=%d: '%s' %+.1f dB %.3f Hz %+.4f s\n", mode, snr, (unsigned long long)seed, t, res.r[i].text,
                   (double)res.r[i].snr_db, (double)res.r[i].freq_hz, (double)res.r[i].dt_s);
        th_scene_free(&s);
    }
    printf("%s snr=%g seed=%llu ok=%d trials=%d\n", mode, snr, (unsigned long long)seed, ok, trials);
    free(arena);
    return 0;
}
