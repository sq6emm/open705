/* multi_ft4.c - several simultaneous FT4 signals: fraction decoded.
 * Usage: multi_ft4 nsig snr_lo snr_hi trials seed [gap_hz]
 *   Each trial: nsig signals, SNR uniform in [snr_lo, snr_hi], random dt -0.4..+0.4 s, random messages.  Without gap_hz
 *   the frequencies are random in 300..2700 Hz (at least 25 Hz apart); with gap_hz the signals are spaced by
 *   exactly that (e.g. 10.42 = half a tone, 20.83 = one tone) around a random centre. */
#include "th.h"

static th_results_t res;
static const char *msgs[] = { "CQ SP6ABC JO81", "SP6ABC SR6LEG R-15", "CQ POTA SP6ABC JO81", "W1AW/P K1ABC RR73", "CQ DX VK2ABC QF56",
    "K1ABC W9XYZ -07", "PA3XYZ K1ABC/R JO22", "TNX 73 GL", "CQ SP6ABC/P JO81", "SR6LEG SP6ABC 73", "CQ TEST K1ABC FN42", "OK1TLM DL1ABC +03" };

int main(int argc, char **argv)
{
    if (argc < 6) { fprintf(stderr, "usage: multi_ft4 nsig snr_lo snr_hi trials seed [gap_hz]\n"); return 2; }
    int ns = atoi(argv[1]), trials = atoi(argv[4]);
    double lo = atof(argv[2]), hi = atof(argv[3]), gap = argc > 6 ? atof(argv[6]) : 0.0;
    uint64_t seed = (uint64_t)atoll(argv[5]);
    int nm = (int)(sizeof msgs / sizeof *msgs), total = 0, found = 0, fals = 0, allok = 0;
    uint32_t bytes = DIGI_FT4_ARENA_REC;
    uint8_t *arena = aligned_alloc(64, (bytes + 63u) & ~63u);
    for (int t = 0; t < trials; t++) {
        th_rng_t r; th_scene_t s; digi_pdec_t d;
        th_seed(&r, seed * 7777ull + (uint64_t)t * 131ull + 3ull);
        int idx[16]; double f[16], snr[16], dt[16];
        digi_pcfg_t c = { .on_result = th_collect, .user = &res };
        res.n = 0;
        digi_ft4_init(&d, &c, arena, bytes);
        th_scene_init(&s, 12000.0, 7.5, 0, 2000.0);
        double f0c = 400.0 + th_uniform(&r) * (2400.0 - gap * ns);
        for (int i = 0; i < ns; i++) {
            digi_txmsg_t m;
            int ok;
            do {                                                  /* distinct messages, frequencies */
                ok = 1; idx[i] = (int)(th_uniform(&r) * nm);
                for (int j = 0; j < i; j++) if (idx[j] == idx[i]) ok = 0;
            } while (!ok);
            do {
                ok = 1; f[i] = gap > 0 ? f0c + gap * i : 300.0 + th_uniform(&r) * 2400.0;
                for (int j = 0; j < i; j++) if (fabs(f[j] - f[i]) < 25.0 && gap <= 0) ok = 0;
            } while (!ok);
            snr[i] = lo + (hi - lo) * th_uniform(&r); dt[i] = -0.4 + 0.8 * th_uniform(&r);
            if (digi_tx_ft4(&m, msgs[idx[i]])) return 2;
            th_scene_add(&s, &m, f[i], 0.5 + dt[i], snr[i]);
        }
        th_scene_noise(&s, &r);
        th_run(&s, DIGI_IN_REAL_12K, 0, &d, 8, 2);
        int nf = 0;
        for (int i = 0; i < ns; i++) {
            int k = th_find(&res, msgs[idx[i]]);
            total++;
            if (k >= 0) { found++; nf++; }
            else if (getenv("MULTI_VERBOSE")) printf("  missed '%s' f %.1f dt %+.2f snr %.1f\n", msgs[idx[i]], f[i], dt[i], snr[i]);
        }
        for (int k = 0; k < res.n; k++) {
            int ok = 0;
            for (int i = 0; i < ns; i++) if (!strcmp(res.r[k].text, msgs[idx[i]])) ok = 1;
            if (!ok) fals++;
        }
        allok += nf == ns;
        th_scene_free(&s);
    }
    printf("multi nsig=%d snr=%g..%g gap=%g: decoded %d/%d (%.1f%%), all %d/%d trials, false=%d\n", ns, lo, hi, gap, found, total, 100.0 * found / total, allok, trials, fals);
    free(arena);
    return 0;
}
