/* sweep_pm.c - decode probability of the period modes in AWGN.
 *   sweep_pm <ft8|wspr|jt4a..jt4g|pi4> <snr_db> <trials> <seed> [real12|real48|iq12|real8]
 * Each trial: random message, random frequency (off the bin grid), random time offset, fresh noise, one period at
 * the input rate -> front end -> decoder.  SNR is in 2500 Hz.  Prints one line:
 *   <mode> snr=<x> ok=<n> trials=<n> false=<n> in=<input> ms_per_decode=<x>
 * Environment (tolerance and multi-signal runs): SWEEP_DT=<s> fixed time offset, SWEEP_F=<Hz> fixed tone-0 frequency,
 * SWEEP_NSIG=<n> (FT8) n signals per period with distinct messages, SNR uniform in snr .. snr+SWEEP_SPAN (default 15) dB;
 * ok/trials then count signals.  FT8 only: SWEEP_PROF=<n> decoder profile (cfg.submode), SWEEP_NOISE=1 no signal at all
 * (every decode counts as false), SWEEP_MY=<call> [SWEEP_DX=<call>] a-priori decoding, SWEEP_TOMY=1 messages addressed
 * to SQ6EMM (from K1ABC and others) instead of the general list. */
#include "th.h"

static th_results_t res;
static const char *ft8_msgs[] = { "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RR73", "CQ DX K1ABC FN42", "K1ABC SQ6EMM R-15",
                                  "SQ6EMM K1ABC 73", "TNX BOB 73 GL", "CQ TEST OK2KKW JO60", "G4XYZ/P SP9QRP KO00", "SR6LEG SQ6EMM JO81" };
static const char *ft8_msgs_my[] = { "SQ6EMM K1ABC FN42", "SQ6EMM K1ABC -12", "SQ6EMM K1ABC R-09", "SQ6EMM K1ABC RR73", "SQ6EMM K1ABC 73",
                                     "SQ6EMM DL1XYZ JO62", "CQ K1ABC FN42", "SQ6EMM OK2KKW -17", "SQ6EMM K1ABC RRR", "CQ DX OK2KKW JO60" };
static const char *wspr_msgs[] = { "SP6ABC JO81 30", "K1ABC FN42 37", "DL1XYZ JO62 23", "G4XYZ IO91 10", "SQ6EMM JO81 20", "VK2ABC QF56 33", "JA1XYZ PM95 27", "OK2KKW JO60 13" };
static const char *jt4_msgs[] = { "SR6LEG JO81", "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RRR", "OZ7IGY JO55", "K1ABC SQ6EMM 73", "DB0XYZ JN49", "CQ OK2KKW JO60" };
static const char *pi4_msgs[] = { "SR6LEG", "OZ7IGY", "SQ6EMM/B", "DB0FAI", "OK0EB", "SR5VHX", "GB3VHF", "DL0SHF" };

int main(int argc, char **argv)
{
    if (argc < 5) { fprintf(stderr, "usage: sweep_pm mode snr trials seed [input]\n"); return 2; }
    const char *mode = argv[1], *inname = argc > 5 ? argv[5] : "real12";
    double snr = atof(argv[2]);
    int trials = atoi(argv[3]);
    uint64_t seed = strtoull(argv[4], 0, 10);
    digi_in_t in = DIGI_IN_REAL_12K; double fs = 12000; int iq = 0;
    if (!strcmp(inname, "real48")) { in = DIGI_IN_REAL_48K; fs = 48000; }
    else if (!strcmp(inname, "iq12")) { in = DIGI_IN_IQ_12K; iq = 1; }
    else if (!strcmp(inname, "real8")) { in = DIGI_IN_REAL_8K; fs = 8000; }
    int kind = !strcmp(mode, "ft8") ? 0 : !strcmp(mode, "wspr") ? 1 : !strncmp(mode, "jt4", 3) ? 2 : !strcmp(mode, "pi4") ? 3 : -1;
    if (kind < 0) { fprintf(stderr, "unknown mode\n"); return 2; }
    int sub = kind == 2 && mode[3] ? mode[3] - 'a' : 0;
    static const uint32_t arena_bytes[4] = { DIGI_FT8_ARENA_REC, DIGI_WSPR_ARENA_REC, DIGI_JT4_ARENA_REC, DIGI_PI4_ARENA_REC };
    static const double scene_s[4] = { 15.0, 117.0, 54.0, 29.0 };
    uint8_t *arena = aligned_alloc(64, (arena_bytes[kind] + 63u) & ~63u);
    th_rng_t r; th_seed(&r, seed * 1000003u + (uint64_t)(int64_t)(snr * 10.0) + 77u * (uint64_t)kind);
    int ok = 0, nfalse = 0, ntot = 0;
    const char *e_dt = getenv("SWEEP_DT"), *e_f = getenv("SWEEP_F"), *e_n = getenv("SWEEP_NSIG"), *e_sp = getenv("SWEEP_SPAN");
    int nsig = e_n && kind == 0 ? atoi(e_n) : 1;
    double span = e_sp ? atof(e_sp) : 15.0;
    double t_dec = 0;
    const char *e_prof = getenv("SWEEP_PROF"), *e_noise = getenv("SWEEP_NOISE"), *e_my = getenv("SWEEP_MY"), *e_dx = getenv("SWEEP_DX"), *e_tomy = getenv("SWEEP_TOMY");
    if (kind == 0 && e_prof) sub = atoi(e_prof);
    for (int t = 0; t < trials; t++) {
        digi_pdec_t d; digi_txmsg_t m; th_scene_t s;
        digi_pcfg_t c = { .submode = sub, .on_result = th_collect, .user = &res };
        const char *msg; double f0, dt = (th_uniform(&r) - 0.5) * 0.6, t0;
        int rc;
        if (e_dt) dt = atof(e_dt);
        res.n = 0;
        th_scene_init(&s, fs, scene_s[kind], iq, 2000.0);
        if (kind == 0) {
            rc = digi_ft8_init(&d, &c, arena, arena_bytes[kind]);
            msg = (e_tomy ? ft8_msgs_my : ft8_msgs)[(int)(th_uniform(&r) * 10)]; digi_tx_ft8(&m, msg);
            if (rc == 0 && e_my && digi_ft8_set_ap(&d, e_my, e_dx)) { fprintf(stderr, "set_ap failed\n"); return 2; }
            f0 = 300.0 + th_uniform(&r) * 2400.0; t0 = 0.5 + dt;
        } else if (kind == 1) {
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
            f0 = 682.8125 + (th_uniform(&r) - 0.5) * 200.0; t0 = 1.0 + dt;     /* the scene starts 1 s before the minute */
            digi_pdec_set_time(&d, 86400000u - 1000u);
        }
        if (rc) { fprintf(stderr, "init failed %d\n", rc); return 2; }
        if (e_f) f0 = atof(e_f);
        char multi[64][40];
        if (nsig > 1) {                                   /* FT8 scene: nsig distinct stations, slots of 60 Hz + jitter */
            if (nsig > 40) nsig = 40;
            for (int k = 0; k < nsig; k++) {
                static const char *fmt[4] = { "CQ SP%dA%c%c JO81", "DL1XYZ SP%dB%c%c -%02d", "K1ABC SQ%dC%c%c R-%02d", "SP6ABC OK%dD%c%c 73" };
                int q = (int)(th_uniform(&r) * 4), dg = 1 + (int)(th_uniform(&r) * 9), rp = 1 + (int)(th_uniform(&r) * 20);
                char a = (char)('A' + k % 26), b = (char)('A' + (int)(th_uniform(&r) * 26));
                if (q == 1 || q == 2) snprintf(multi[k], sizeof multi[k], fmt[q], dg, a, b, rp); else snprintf(multi[k], sizeof multi[k], fmt[q], dg, a, b);
                if (digi_tx_ft8(&m, multi[k])) { fprintf(stderr, "encode '%s'\n", multi[k]); return 2; }
                double fk = 300.0 + (k + th_uniform(&r) * 0.8) * (2400.0 / nsig);
                th_scene_add(&s, &m, iq ? fk - 1500.0 : fk, 0.5 + (th_uniform(&r) - 0.5) * 1.0, snr + th_uniform(&r) * span);
            }
        } else if (!(kind == 0 && e_noise))
            th_scene_add(&s, &m, iq ? f0 - 1500.0 : f0, t0, snr);
        th_scene_noise(&s, &r);
        /* feed everything, then decode in one go (the slicing is tested in test_core) */
        {
            digi_fe_t fe; uint32_t blk = (uint32_t)(fs / 10.0), ch = iq ? 2u : 1u;
            int16_t *x = th_scene_s16(&s, 0), *o = malloc(sizeof(int16_t) * (blk + 16));
            digi_fe_init(&fe, in, 0, 0);
            for (uint32_t i = 0; i < s.n; i += blk) {
                uint32_t k = s.n - i < blk ? s.n - i : blk;
                digi_pdec_feed(&d, o, digi_fe_run(&fe, x + (size_t)i * ch, k, o));
            }
            digi_pdec_flush(&d);
            double ta = th_now();
            while (digi_pdec_step(&d, 0x7fffffff) == DIGI_BUSY) { }
            t_dec += th_now() - ta;
            free(x); free(o);
        }
        if (nsig > 1) {
            for (int k = 0; k < nsig; k++) { ntot++; if (th_find(&res, multi[k]) >= 0) ok++; }
            for (int i = 0; i < res.n; i++) { int hit = 0; for (int k = 0; k < nsig; k++) if (!strcmp(res.r[i].text, multi[k])) hit = 1;
                if (!hit) { nfalse++; fprintf(stderr, "FALSE ft8 multi: '%s'\n", res.r[i].text); } }
            th_scene_free(&s);
            continue;
        }
        ntot++;
        if (th_find(&res, msg) >= 0 && !(kind == 0 && e_noise)) ok++;
        for (int i = 0; i < res.n; i++) if (strcmp(res.r[i].text, msg) || (kind == 0 && e_noise)) { nfalse++; fprintf(stderr, "FALSE %s snr=%g%s: '%s' (sent '%s') est %.1f dB\n", mode, snr, kind == 0 && e_noise ? " noise-only" : "", res.r[i].text, kind == 0 && e_noise ? "" : msg, res.r[i].snr_db); }
        th_scene_free(&s);
    }
    printf("%s snr=%g ok=%d trials=%d false=%d in=%s ms_per_decode=%.1f\n", mode, snr, ok, ntot, nfalse, inname, 1000.0 * t_dec / trials);
    free(arena);
    return 0;
}
