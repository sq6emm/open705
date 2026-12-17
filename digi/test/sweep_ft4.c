/* sweep_ft4.c - FT4 decode probability vs SNR in 2500 Hz (AWGN), real 12 kS/s input through the front end and the
 * period engine.   Usage: sweep_ft4 snr_db trials seed      snr_db <= -100: noise only (counts false decodes)
 * Prints: ft4 snr=<x> ok=<n> trials=<n> false=<n>
 * Each trial: random message of 11, random tone-0 frequency 300..2700 Hz (off the bin grid), dt -0.3..+0.3 s, fresh noise. */
#include "th.h"
#include "ft4dec.h"

static th_results_t res;
static const char *msgs[] = {
    "CQ SP6ABC JO81", "SP6ABC SR6LEG R-15", "CQ POTA SP6ABC JO81", "W1AW/P K1ABC RR73",
    "CQ DX VK2ABC QF56", "K1ABC W9XYZ -07", "PA3XYZ K1ABC/R JO22", "TNX 73 GL", "CQ SP6ABC/P JO81",
    "SR6LEG SP6ABC 73", "CQ TEST K1ABC FN42" };

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: sweep_ft4 snr_db trials seed\n"); return 2; }
    double snr = atof(argv[1]);
    int trials = atoi(argv[2]), ok = 0, fals = 0, nm = (int)(sizeof msgs / sizeof *msgs);
    uint64_t seed = (uint64_t)atoll(argv[3]);
#ifdef FT4_TUNABLE
    {   /* FT4T="smin=3.8,rmin=5.5,..." overrides the decoder knobs (host tuning builds only) */
        const char *e = getenv("FT4T");
        while (e && *e) {
            char k[16]; double v; int n = 0;
            if (sscanf(e, "%15[a-z_0-9]=%lf%n", k, &v, &n) < 2) break;
            if (!strcmp(k, "smin")) ft4_tune.smin = (float)v; else if (!strcmp(k, "rmin")) ft4_tune.rmin = (float)v;
            else if (!strcmp(k, "scale")) ft4_tune.scale = (float)v; else if (!strcmp(k, "bp")) ft4_tune.bp_iters = (int)v;
            else if (!strcmp(k, "osd")) ft4_tune.osd = (int)v; else if (!strcmp(k, "nt")) ft4_tune.osd_nt = (int)v;
            else if (!strcmp(k, "nhmax")) ft4_tune.nhmax = (int)v; else if (!strcmp(k, "sets")) ft4_tune.sets = (int)v;
            else if (!strcmp(k, "skipf")) ft4_tune.skipf = (float)v; else if (!strcmp(k, "skipt")) ft4_tune.skipt = (float)v;
            else if (!strcmp(k, "snr_off")) ft4_tune.snr_off = (float)v; else if (!strcmp(k, "snr_min")) ft4_tune.snr_min = (float)v; else if (!strcmp(k, "lse")) ft4_tune.lse = (int)v; else if (!strcmp(k, "kscale")) ft4_tune.kscale = (float)v; else if (!strcmp(k, "gate_nh")) ft4_tune.gate_nh = (int)v; else if (!strcmp(k, "gate_r")) ft4_tune.gate_r = (float)v; else if (!strcmp(k, "gate_snr")) ft4_tune.gate_snr = (float)v; else if (!strcmp(k, "nlobe")) ft4_tune.nlobe = (int)v;
            else if (!strcmp(k, "osd_sets")) ft4_tune.osd_sets = (int)v; else if (!strcmp(k, "bp_lobes")) ft4_tune.bp_lobes = (int)v;
            else if (!strcmp(k, "bail_it")) ft4_tune.bail_it = (int)v; else if (!strcmp(k, "bail_nc")) ft4_tune.bail_nc = (int)v;
            else if (!strcmp(k, "nsync")) ft4_tune.nsync_min = (int)v; else if (!strcmp(k, "fstep")) ft4_tune.fstep = (int)v;
            else if (!strcmp(k, "norepeat")) ft4_tune.norepeat = (int)v;
            else { fprintf(stderr, "unknown knob %s\n", k); return 2; }
            e += n; if (*e == ',') e++;
        }
    }
#endif
    uint32_t bytes = DIGI_FT4_ARENA_REC;
    uint8_t *arena = aligned_alloc(64, (bytes + 63u) & ~63u);
    for (int t = 0; t < trials; t++) {
        if (getenv("SWEEP_ONLY") && atoi(getenv("SWEEP_ONLY")) != t) continue;
        th_rng_t r; th_scene_t s; digi_pdec_t d; digi_txmsg_t m;
        th_seed(&r, seed * 1000003ull + (uint64_t)t * 7919ull + 17ull);
        int mi = (int)(th_uniform(&r) * nm);
        double f0 = 300.0 + th_uniform(&r) * 2400.0, dt = -0.3 + 0.6 * th_uniform(&r);
        digi_pcfg_t c = { .on_result = th_collect, .user = &res };
        res.n = 0;
        if (digi_ft4_init(&d, &c, arena, bytes)) { fprintf(stderr, "init failed\n"); return 2; }
        th_scene_init(&s, 12000.0, 7.5, 0, 2000.0);
        if (snr > -100.0) {
            if (digi_tx_ft4(&m, msgs[mi])) { fprintf(stderr, "encode '%s' failed\n", msgs[mi]); return 2; }
            th_scene_add(&s, &m, f0, 0.5 + dt, snr);
        }
        th_scene_noise(&s, &r);
        th_run(&s, DIGI_IN_REAL_12K, 0, &d, 8, 2);
        int found = 0;
        for (int i = 0; i < res.n; i++) {
            if (snr > -100.0 && !strcmp(res.r[i].text, msgs[mi])) {
                found = 1;
                if (getenv("SWEEP_ERR")) printf("  err df %+.3f ddt %+.4f dsnr %+.1f\n", res.r[i].freq_hz - f0, res.r[i].dt_s - dt, res.r[i].snr_db - snr);
            }
            else { fals++; if (getenv("SWEEP_VERBOSE")) printf("  false/other: '%s' f %.1f dt %+.2f (sent '%s')\n", res.r[i].text, res.r[i].freq_hz, res.r[i].dt_s, snr > -100.0 ? msgs[mi] : "-"); }
        }
        ok += found;
        if (getenv("SWEEP_VERBOSE") && !found && snr > -100.0) printf("  miss trial %d: '%s' f %.1f dt %+.2f\n", t, msgs[mi], f0, dt);
        th_scene_free(&s);
    }
    printf("ft4 snr=%g ok=%d trials=%d false=%d\n", snr, ok, trials, fals);
#ifdef FT4_TUNABLE
    if (getenv("SWEEP_STATS")) {     /* decoder counters of this run, one line on stderr (sum them with out/digi/ft4_pstat.sh) */
        fprintf(stderr, "stat %u %u %u %u %u %u %u %u %u", ft4_stat.cands, ft4_stat.repeats, ft4_stat.s1pass, ft4_stat.gated, ft4_stat.bp, ft4_stat.bp_iters,
                ft4_stat.osd, ft4_stat.dec, ft4_stat.dec_osd);
        for (int i = 0; i < 17; i++) fprintf(stderr, " %u", ft4_stat.nsync_fail[i]);
        for (int i = 0; i < 17; i++) fprintf(stderr, " %u", ft4_stat.nsync_ok[i]);
        for (int i = 0; i < 5; i++) fprintf(stderr, " %u", ft4_stat.lobe_ok[i]);
        for (int i = 0; i < 3; i++) fprintf(stderr, " %u", ft4_stat.set_ok[i]);
        fprintf(stderr, "\n");
    }
#endif
    free(arena);
    return 0;
}
