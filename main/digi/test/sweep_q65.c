/* sweep_q65.c - Q65 decode probability vs SNR in 2500 Hz (AWGN, optional Doppler spread), real 12 kS/s input through
 * the front end and the period engine.
 *   sweep_q65 <mode> <snr_db> <trials> <seed> [spread_hz]      mode: 15A..15C, 30A..30D, 60A..60E
 *   snr_db <= -100: noise only (counts false decodes).  Prints: q65 mode=<m> spread=<hz> snr=<x> ok=<n> trials=<n> false=<n>
 * Each trial: random message of 8, sync tone 950 .. 1050 Hz (uniform, off the bin grid), dt -0.3 .. +1.0 s, fresh
 * noise.  Search range and time window: the defaults of digi_q65_init (900 .. 1100 Hz).
 * Doppler spread (spread_hz > 0): the transmission is the sum of 32 equal-power paths whose frequency offsets are
 * drawn from a Lorentzian (Cauchy) distribution of full width at half maximum spread_hz (cut at +-4 widths), each
 * with a random carrier phase: Rayleigh-like fading with a Lorentzian Doppler spectrum; the stated SNR is the mean.
 * Environment: SWEEP_VERBOSE=1 lists misses / false decodes, SWEEP_F / SWEEP_DT fix the frequency / dt. */
#include "th.h"
#ifdef Q65_TUNABLE                     /* experiment build (out/digi/q65_tun.sh): knobs from the environment, trace output */
#include "q65dec.h"
#endif

static th_results_t res;
#ifdef Q65_TUNABLE
#include "msg77.h"
/* SWEEP_WORDS=1: one line per codeword belief propagation converged on: right (R) or wrong (W) word, CRC, valid
 * 77-bit message, the acceptance figures (the data of the acceptance test, out/digi/q65_gate.sh) */
static uint8_t truth[13]; static int have_truth; static const char *cur_mode; static double cur_snr;
static void word(const q65_word_t *w)
{
    if (!getenv("SWEEP_WORDS")) return;
    int right = have_truth && !memcmp(w->user, truth, 13);
    printf("  word %c mode=%s snr=%g path=%d ibw=%d crc=%d valid=%d nhard=%d plog=%.2f gap=%.2f\n", right ? 'R' : 'W', cur_mode, cur_snr,
           w->path, w->ibw, w->crc_ok, w->valid, w->nhard, w->plog, w->gap);
}
static void set_truth(const char *msg)
{
    uint8_t b[10];
    have_truth = msg77_pack(msg, b) == 0;
    memset(truth, 0, 13);
    for (int i = 0; i < 77; i++) if ((b[i >> 3] >> (7 - (i & 7))) & 1u) truth[i / 6] |= (uint8_t)(1u << (5 - i % 6));
}
#endif
static const char *msgs[] = {
    "CQ SP6ABC JO81", "SP6ABC SR6LEG -15", "VK7MO K6QPV DM12", "K1ABC W9XYZ RR73",
    "SR6LEG SP6ABC 73", "DE SR6LEG JO81", "W9XYZ K1ABC R-07", "CQ K1ABC FN42" };

int main(int argc, char **argv)
{
    if (argc < 5 || strlen(argv[1]) != 3) { fprintf(stderr, "usage: sweep_q65 mode snr_db trials seed [spread_hz]\n"); return 2; }
    int period = (argv[1][0] - '0') * 10 + (argv[1][1] - '0'), sub = argv[1][2] - 'A';
    double snr = atof(argv[2]), spread = argc > 5 ? atof(argv[5]) : 0.0;
    int trials = atoi(argv[3]), ok = 0, fals = 0, nm = (int)(sizeof msgs / sizeof *msgs);
    uint64_t seed = (uint64_t)atoll(argv[4]);
    uint32_t bytes = DIGI_Q65_ARENA_REC_P(period);
    uint8_t *arena = aligned_alloc(64, (bytes + 63u) & ~63u);
    double sumerr = 0; int nerr = 0;
#ifdef Q65_TUNABLE
    {
        static const char *kn[] = { "Q65_NCAND", "Q65_NSMOOTH", "Q65_EXT", "Q65_ITERS", "Q65_FRAC", "Q65_FRAC8" };
        int *kv[] = { &q65_tune.ncand, &q65_tune.nsmooth, &q65_tune.ext_cands, &q65_tune.iters, &q65_tune.frac_cands, &q65_tune.frac8 };
        for (int k = 0; k < 6; k++) if (getenv(kn[k])) *kv[k] = atoi(getenv(kn[k]));
        if (getenv("Q65_MINPLOG")) q65_tune.min_plog = (float)atof(getenv("Q65_MINPLOG"));
        q65_trace_word_fn = word;
        cur_mode = argv[1]; cur_snr = snr;
    }
#endif
    for (int t = 0; t < trials; t++) {
        th_rng_t r; th_scene_t s; digi_pdec_t d; digi_txmsg_t m; digi_pcfg_t c;
        th_seed(&r, seed * 1000003ull + (uint64_t)t * 7919ull + 17ull + (uint64_t)(period * 8 + sub) * 104729ull);
        int mi = (int)(th_uniform(&r) * nm);
        double f0 = 950.0 + th_uniform(&r) * 100.0, dt = -0.3 + 1.3 * th_uniform(&r);
        if (getenv("SWEEP_F")) f0 = atof(getenv("SWEEP_F"));
        if (getenv("SWEEP_DT")) dt = atof(getenv("SWEEP_DT"));
#ifdef Q65_TUNABLE
        if (snr > -100.0) set_truth(msgs[mi]); else have_truth = 0;
#endif
        memset(&c, 0, sizeof c);
        c.submode = sub; c.period_s = period; c.on_result = th_collect; c.user = &res;
        res.n = 0;
        if (digi_q65_init(&d, &c, arena, bytes)) { fprintf(stderr, "init failed (mode %s)\n", argv[1]); return 2; }
        th_scene_init(&s, 12000.0, period, 0, 2000.0);
        if (snr > -100.0) {
            if (digi_tx_q65(&m, msgs[mi], period, sub)) { fprintf(stderr, "encode '%s' failed\n", msgs[mi]); return 2; }
            double t0 = m.start_ms / 1000.0 + dt;
            if (spread > 0.0) {
                for (int k = 0; k < 32; k++) {
                    double u, x;
                    do { u = th_uniform(&r); x = 0.5 * spread * tan(M_PI * (u - 0.5)); } while (fabs(x) > 4.0 * spread);
                    /* a start offset of up to one carrier cycle = a random phase */
                    th_scene_add(&s, &m, f0 + x, t0 + th_uniform(&r) / f0, snr - 10.0 * log10(32.0));
                }
            } else th_scene_add(&s, &m, f0, t0, snr);
        }
        th_scene_noise(&s, &r);
        th_run(&s, DIGI_IN_REAL_12K, 0, &d, 64, 2);
        int found = 0;
        for (int i = 0; i < res.n; i++) {
            if (snr > -100.0 && !strcmp(res.r[i].text, msgs[mi])) {
                if (!found) { sumerr += res.r[i].snr_db - snr; nerr++; }
                found = 1;
                if (getenv("SWEEP_ERR")) printf("  err df %+.3f ddt %+.4f dsnr %+.1f ibw %d\n", res.r[i].freq_hz - f0, res.r[i].dt_s - dt, res.r[i].snr_db - snr, (int)res.r[i].aux);
            }
            else { fals++; if (getenv("SWEEP_VERBOSE")) printf("  false/other: '%s' f %.1f dt %+.2f snr %+.1f (sent '%s')\n", res.r[i].text, res.r[i].freq_hz, res.r[i].dt_s, res.r[i].snr_db, snr > -100.0 ? msgs[mi] : "-"); }
        }
#ifdef Q65_TUNABLE
        if (getenv("SWEEP_TRACE"))                          /* one line per delivered text: which attempt, how well supported */
            for (int i = 0; i < q65_trace_nlast && i < res.n; i++) {
                const q65_result_t *q = &q65_trace_last[i];
                printf("  dec %s mode=%s snr=%g seed=%llu trial=%d path=%d cand=%d ibw=%d iters=%d nhard=%d plog=%.1f sync=%.3f rsnr=%.1f df=%+.2f '%s'\n",
                       snr > -100.0 && !strcmp(q->msg, msgs[mi]) ? "TRUE " : "FALSE", argv[1], snr, (unsigned long long)seed, t, q->path, q->cand,
                       q->ibw, q->iters, q->nhard, q->plog, q->sync, q->snr_db, q->freq_hz - f0, q->msg);
                if (getenv("SWEEP_SYMS")) { printf("      user symbols:"); for (int k = 0; k < 13; k++) printf(" %d", q->user[k]); printf("\n"); }
            }
#endif
        ok += found;
        if (getenv("SWEEP_VERBOSE") && !found && snr > -100.0) printf("  miss trial %d: '%s' f %.1f dt %+.2f\n", t, msgs[mi], f0, dt);
        th_scene_free(&s);
    }
    printf("q65 mode=%s spread=%g snr=%g ok=%d trials=%d false=%d snr_err=%.2f\n", argv[1], spread, snr, ok, trials, fals, nerr ? sumerr / nerr : 0.0);
#ifdef Q65_TUNABLE
    if (getenv("SWEEP_TRACE"))
        for (int p = 0; p < 4; p++)
            printf("  cls mode=%s snr=%g path=%d attempts=%u bp_runs=%u bp_iters=%u crc_tests=%u crc_ok=%u rejected=%u implaus=%u accepted=%u\n", argv[1], snr, p,
                   q65_trace.attempts[p], q65_trace.bp_runs[p], q65_trace.bp_iters[p], q65_trace.bp_conv[p], q65_trace.crc_ok[p], q65_trace.rejected[p],
                   q65_trace.implaus[p], q65_trace.accepted[p]);
#endif
    free(arena);
    return 0;
}
