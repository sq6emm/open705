/* sweep_cw.c - character error rate of the CW decoder vs SNR (2500 Hz) and speed.
 * Usage: sweep_cw snr_db wpm trials seed [chars_per_trial=200] [options]
 *   options: jitter=0.2 ratio=3 qsb=10 [qsbhz=0.1] farns=20 wpm2=25 chg=20 (speed change after chg s)
 *            drift=HZ_PER_S [driftt=S (triangle, reverses every S seconds; default 6)] spread=HZ (Doppler spread, FWHM;
 *            SNR = total keyed power in 2500 Hz) chirp=HZ fstep=HZ (at a random time 5..15 s) cgap=0.6 wgap=1.5 bug=1
 *            wide=0 (wideband fallback off) wpmmax=60 tag=TEXT (copied to the output line)
 *            noise=SECONDS ntype=K (no signal: false characters; K as cw_scene_junk in cw_common.h; trials may be 0)
 * Output: cw snr=<x> wpm=<w> chars=<n> correct=<n> cer=<%> false_noise_cpm=<x> [false_chars=<n> noise_s=<s> ntype=<k>]
 * A preamble "VVV VVV DE SP6ABC" precedes every trial and is not scored (free edits inside it). */
#include "cw_common.h"

int main(int argc, char **argv)
{
    if (argc < 5) { fprintf(stderr, "usage: sweep_cw snr_db wpm trials seed [chars] [jitter=] [ratio=] [qsb=] [farns=] [noise=] ... (see the source)\n"); return 1; }
    double snr = atof(argv[1]), wpm = atof(argv[2]);
    int trials = atoi(argv[3]); uint64_t seed = (uint64_t)atoll(argv[4]);
    int nchars = argc > 5 && !strchr(argv[5], '=') ? atoi(argv[5]) : 200;
    double jitter = 0, ratio = 3, qsb = 0, farns = 0, noise_s = 0, wpm2 = 0, chg = 0, qsbhz = 0;
    double drift = 0, driftt = 6, spread = 0, chirp = 0, fstep = 0, cgap = 0, wgap = 0, wpmmax = 0;
    int bug = 0, ntype = 0, wide = 1; const char *tag = "";
    for (int i = 5; i < argc; i++) {
        if (!strncmp(argv[i], "jitter=", 7)) jitter = atof(argv[i] + 7);
        if (!strncmp(argv[i], "ratio=", 6)) ratio = atof(argv[i] + 6);
        if (!strncmp(argv[i], "qsb=", 4)) qsb = atof(argv[i] + 4);
        if (!strncmp(argv[i], "farns=", 6)) farns = atof(argv[i] + 6);
        if (!strncmp(argv[i], "noise=", 6)) noise_s = atof(argv[i] + 6);
        if (!strncmp(argv[i], "wpm2=", 5)) wpm2 = atof(argv[i] + 5);
        if (!strncmp(argv[i], "chg=", 4)) chg = atof(argv[i] + 4);
        if (!strncmp(argv[i], "qsbhz=", 6)) qsbhz = atof(argv[i] + 6);
        if (!strncmp(argv[i], "drift=", 6)) drift = atof(argv[i] + 6);
        if (!strncmp(argv[i], "driftt=", 7)) driftt = atof(argv[i] + 7);
        if (!strncmp(argv[i], "spread=", 7)) spread = atof(argv[i] + 7);
        if (!strncmp(argv[i], "chirp=", 6)) chirp = atof(argv[i] + 6);
        if (!strncmp(argv[i], "fstep=", 6)) fstep = atof(argv[i] + 6);
        if (!strncmp(argv[i], "cgap=", 5)) cgap = atof(argv[i] + 5);
        if (!strncmp(argv[i], "wgap=", 5)) wgap = atof(argv[i] + 5);
        if (!strncmp(argv[i], "bug=", 4)) bug = atoi(argv[i] + 4);
        if (!strncmp(argv[i], "ntype=", 6)) ntype = atoi(argv[i] + 6);
        if (!strncmp(argv[i], "wide=", 5)) wide = atoi(argv[i] + 5);
        if (!strncmp(argv[i], "wpmmax=", 7)) wpmmax = atof(argv[i] + 7);
        if (!strncmp(argv[i], "tag=", 4)) tag = argv[i] + 4;
        if (!strcmp(argv[i], "v=1")) setenv("CW_VERBOSE", "1", 1);
    }
    digi_cw_cfg_t cfg; memset(&cfg, 0, sizeof cfg);
    cfg.wpm_max = (float)wpmmax;
#ifdef DIGI_CW_NO_WIDE
    if (!wide) cfg.flags |= DIGI_CW_NO_WIDE;
#else
    (void)wide;
#endif
    const char *PRE = "VVV VVV DE SP6ABC ";
    long tot = 0, errs = 0;
    cw_log_t *L = malloc(sizeof *L);
    for (int t = 0; t < trials; t++) {
        th_rng_t r; th_scene_t s;
        th_seed(&r, seed * 1000003ull + (uint64_t)t * 7919ull + (uint64_t)(wpm * 10));
        char pay[2048], text[2200];
        cw_rand_text(&r, nchars, pay, sizeof pay);
        snprintf(text, sizeof text, "%s%s", PRE, pay);
        double est = digi_cw_tx_duration(&(digi_cw_txcfg_t){ (float)(wpm2 > 0 && wpm2 < wpm ? wpm2 : wpm), (float)farns, 5, 700, 8000 }, text) * (ratio > 3 ? ratio / 3.0 : 1.0) * (1.0 + jitter) + 4.0;
        est *= (cgap > 1 ? cgap : 1.0) * (wgap > 1 ? wgap : 1.0);
        cw_sig_t g; memset(&g, 0, sizeof g);
        g.wpm = wpm; g.snr_db = snr; g.jitter = jitter; g.ratio = ratio; g.qsb_db = qsb; g.farns = farns;
        g.qsb_hz = qsb > 0 ? (qsbhz > 0 ? qsbhz : 0.05 + 0.15 * th_uniform(&r)) : 0;
        g.wpm2 = wpm2; g.t_change = chg;
        g.f0 = 400.0 + 2300.0 * th_uniform(&r); g.t0 = 0.5 + th_uniform(&r);
        if (drift != 0) {               /* triangular drift around f0, kept inside the search range */
            g.drift = (th_uniform(&r) < 0.5 ? -drift : drift); g.drift_t = driftt;
            double span = fabs(drift) * driftt;
            if (g.drift > 0 && g.f0 + span > 2800.0) g.f0 = 2800.0 - span;
            if (g.drift < 0 && g.f0 - span < 350.0) g.f0 = 350.0 + span;
        }
        if (fstep != 0) { g.fstep_hz = (th_uniform(&r) < 0.5 ? -fstep : fstep); g.fstep_t = 5.0 + 10.0 * th_uniform(&r); }
        g.spread_hz = spread; g.chirp_hz = chirp; g.cgap = cgap; g.wgap = wgap; g.bug = bug;
        if (spread > 0 && g.f0 > 2600.0) g.f0 = 2600.0;
        if (spread > 0 && g.f0 < 500.0) g.f0 = 500.0;
        th_scene_init(&s, 8000.0, g.t0 + est + 4.0, 0, 1000.0);
        cw_synth(&s, &r, text, &g);
        th_scene_noise(&s, &r);
        int16_t *x = th_scene_s16(&s, 0);
        cw_decode(x, s.n, cfg, L, 0, NULL);
        int e = cw_score(L->all, PRE, pay);
        int n = 0; for (const char *q = pay; *q; q++) if (*q != ' ') n++;
        if (e > n) e = n;
        tot += n; errs += e;
        if (getenv("CW_VERBOSE")) printf("# trial %d f=%.0f errs %d\n#  ref: %s\n#  dec: %s\n", t, g.f0, e, pay, L->all);
        free(x); th_scene_free(&s);
    }
    double cpm = -1; int nc = 0;
    if (noise_s > 0) {
        th_rng_t r; th_scene_t s;
        th_seed(&r, seed + 99);
        th_scene_init(&s, 8000.0, noise_s, 0, 1000.0);
        cw_scene_junk(&s, &r, ntype);
        th_scene_noise(&s, &r);
        cw_scene_post(&s, ntype);
        int16_t *x = th_scene_s16(&s, 0);
        cw_decode(x, s.n, cfg, L, 0, NULL);
        for (const char *q = L->all; *q; q++) if (*q != ' ') nc++;
        cpm = nc / (noise_s / 60.0);
        if (getenv("CW_VERBOSE")) printf("# junk %d: '%s'\n", ntype, L->all);
        free(x); th_scene_free(&s);
    }
    printf("cw snr=%g wpm=%g chars=%ld correct=%ld cer=%.2f false_noise_cpm=%.2f", snr, wpm, tot, tot - errs,
           tot ? 100.0 * (double)errs / (double)tot : 0.0, cpm);
    if (noise_s > 0) printf(" false_chars=%d noise_s=%g ntype=%d", nc, noise_s, ntype);
    if (*tag) printf(" tag=%s", tag);
    printf("\n");
    free(L);
    return 0;
}
