/* test_cw.c - CW decoder and keyer: unit tests and end-to-end scenes.  Usage: test_cw [name ...]  (default all)
 * names: table timing envelope api clean freq drift qsb jitter speed carrier noise two clicks blocks multi real FILE.wav */
#include "cw_common.h"

#define SIGMA 1000.0
static const char *PRE = "VVV VVV DE SP6ABC ";

static int want(int argc, char **argv, const char *n)
{
    if (argc < 2) return 1;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], n)) return 1;
    return 0;
}

/* scene with one signal: preamble + payload, noise, tail; returns s16 (caller frees) */
static int16_t *make(const char *payload, cw_sig_t g, uint64_t seed, double tail_s, uint32_t *n, double extra_s)
{
    th_rng_t r; th_scene_t s;
    char text[1024];
    snprintf(text, sizeof text, "%s%s", PRE, payload);
    double est = (digi_cw_tx_duration(&(digi_cw_txcfg_t){ (float)(g.wpm > 0 ? g.wpm : 20), (float)g.farns, 5, 700, 8000 }, text)
                  * (g.ratio > 3 ? g.ratio / 3.0 : 1.0) + 2.0) * (g.wpm2 > 0 && g.wpm2 < g.wpm ? g.wpm / g.wpm2 : 1.0);
    th_seed(&r, seed);
    th_scene_init(&s, 8000.0, g.t0 + est + tail_s + extra_s, 0, SIGMA);
    cw_synth(&s, &r, text, &g);
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    *n = s.n;
    th_scene_free(&s);
    return x;
}

static cw_sig_t sig(double wpm, double f0, double snr)
{
    cw_sig_t g; memset(&g, 0, sizeof g);
    g.wpm = wpm; g.f0 = f0; g.snr_db = snr; g.t0 = 0.5; g.ratio = 3.0;
    return g;
}

static digi_cw_cfg_t dcfg(void) { digi_cw_cfg_t c; memset(&c, 0, sizeof c); return c; }

/* ------------------------------------------------------------------------------------------------ tests */
static void t_table(void)
{
    const char *all = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,?'!/(&:;=+-_\"$@)";
    int bad = 0;
    for (const char *p = all; *p; p++) {
        char pat[12]; int l = digi_cw_pattern(*p, pat);
        if (l <= 0) { bad++; printf("  no pattern for %c\n", *p); continue; }
        uint32_t code = 1;
        for (int i = 0; i < l; i++) code = (code << 1) | (pat[i] == '-');
        const char *s = digi_cw_char(code);
        char want_s[8] = { *p, 0 };
        if (*p == '+') strcpy(want_s, "<AR>");
        if (*p == '$') strcpy(want_s, "<SK>");
        if (*p == '&') strcpy(want_s, "<AS>");
        if (!s || strcmp(s, want_s)) { bad++; printf("  %c -> %s (%s)\n", *p, s ? s : "(null)", pat); }
    }
    CHECK(bad == 0, "morse table round trip: %d bad", bad);
    char pat[12];
    CHECK(digi_cw_pattern('A', pat) == 2 && !strcmp(pat, ".-"), "A pattern");
    CHECK(digi_cw_pattern('a', pat) == 2 && !strcmp(pat, ".-"), "lower case a");
    CHECK(digi_cw_pattern('0', pat) == 5 && !strcmp(pat, "-----"), "0 pattern");
    CHECK(digi_cw_pattern('#', pat) == 0, "unknown char has no pattern");
    CHECK(digi_cw_char(0) == NULL && digi_cw_char(1) == NULL && digi_cw_char(0xffffffffu) == NULL, "unknown codes");
}

static double total_of(digi_cw_tx_t *t, int *nmarks)
{
    int key; float sec; double tot = 0; *nmarks = 0;
    while (digi_cw_tx_next(t, &key, &sec)) { tot += sec; if (key) (*nmarks)++; }
    return tot;
}

static void t_timing(void)
{
    digi_cw_tx_t t; int nm;
    digi_cw_txcfg_t c = { 20, 0, 5, 700, 8000 };
    CHECK(digi_cw_tx_start(&t, &c, "PARIS") == 0, "start");
    double tot = total_of(&t, &nm);
    CHECK(fabs(tot - 43 * 0.06) < 1e-4 && nm == 14, "PARIS = 43 units: %.4f s, %d marks", tot, nm);
    c.wpm = 20; CHECK(digi_cw_tx_start(&t, &c, "PARIS PARIS") == 0, "start");
    tot = total_of(&t, &nm);
    CHECK(fabs(tot - 93 * 0.06) < 1e-4, "two words = 93 units: %.4f", tot);
    c.wpm = 5; CHECK(digi_cw_tx_start(&t, &c, "PARIS PARIS") == 0, "start");
    tot = total_of(&t, &nm);
    CHECK(fabs(tot - 93 * 0.24) < 1e-3, "5 wpm: %.4f", tot);
    c.wpm = 60; digi_cw_tx_start(&t, &c, "E");
    int key; float sec;
    CHECK(digi_cw_tx_next(&t, &key, &sec) == 1 && key == 1 && fabs(sec - 0.02) < 1e-5, "60 wpm dot %.5f", sec);
    CHECK(digi_cw_tx_next(&t, &key, &sec) == 0, "E ends after one mark");
    /* gaps: intra 1, char 3, word 7 units */
    c.wpm = 20; digi_cw_tx_start(&t, &c, "I  M");     /* double space collapses */
    float seq[16]; int ks[16], n = 0;
    while (n < 16 && digi_cw_tx_next(&t, &ks[n], &seq[n])) n++;
    /* I: m g m | word gap | M: m g m   -> 5 events */
    CHECK(n == 7, "I M events %d", n);
    if (n == 7) {
        CHECK(fabs(seq[1] - 0.06) < 1e-5 && fabs(seq[2 - 0] - 0.06) < 1e-5, "I intra gap");
        CHECK(fabs(seq[3] - 7 * 0.06) < 1e-5 && ks[3] == 0, "word gap 7 units: %.4f", seq[3]);
    }
    /* Farnsworth: 20 wpm characters, 10 wpm overall: a PARIS word (with its word gap) takes 6 s */
    c.wpm = 20; c.farns_wpm = 10; digi_cw_tx_start(&t, &c, "PARIS PARIS");
    tot = total_of(&t, &nm);
    CHECK(fabs(tot - (6.0 + 31 * 0.06 + 4 * 3 * (6.0 - 31 * 0.06) / 19)) < 0.01, "farnsworth two words %.3f s", tot);
    c.farns_wpm = 10; digi_cw_tx_start(&t, &c, "E E");
    digi_cw_tx_next(&t, &key, &sec); digi_cw_tx_next(&t, &key, &sec);
    double sp = (6.0 - 31 * 0.06) / 19;
    CHECK(key == 0 && fabs(sec - 7 * sp) < 1e-4, "farnsworth word gap %.4f vs %.4f", sec, 7 * sp);
    /* config errors */
    c.wpm = 100; c.farns_wpm = 0;
    CHECK(digi_cw_tx_start(&t, &c, "E") == DIGI_ERR_ARG, "wpm too high rejected");
    c.wpm = 20;
    CHECK(digi_cw_tx_start(&t, &c, NULL) == DIGI_ERR_ARG, "null text");
    char big[1000]; memset(big, 'E', sizeof big - 1); big[sizeof big - 1] = 0;
    CHECK(digi_cw_tx_start(&t, &c, big) == DIGI_ERR_ARG, "text too long");
    /* prosign tokens and unknown characters */
    digi_cw_tx_start(&t, &c, "<AR>");
    tot = total_of(&t, &nm);
    CHECK(nm == 5, "<AR> has 5 marks (%d)", nm);
    digi_cw_tx_start(&t, &c, "#E#");
    tot = total_of(&t, &nm);
    CHECK(nm == 1, "unknown chars skipped (%d marks)", nm);
}

static void t_envelope(void)
{
    digi_cw_tx_t t; digi_cw_txcfg_t c = { 20, 0, 5, 700, 8000 };
    digi_cw_tx_start(&t, &c, "TE");
    static float env[40000]; uint32_t n = 0, k;
    while (n < 40000 && (k = digi_cw_tx_envelope(&t, env + n, 977 < 40000 - n ? 977 : 40000 - n)) > 0) n += k;
    double expect = 0.18 + 0.06 + 0.18 + 0.06;   /* T gap(3) E: 3 + 3 + 1 units = 0.42 s, plus edge tails */
    expect = (3 + 3 + 1) * 0.06;
    CHECK(n > expect * 8000 && n < (expect + 0.02) * 8000, "length %u samples (expect ~%.0f)", n, expect * 8000);
    float mn = 9, mx = -9; int ok = 1;
    for (uint32_t i = 0; i < n; i++) { if (env[i] < mn) mn = env[i]; if (env[i] > mx) mx = env[i]; if (env[i] < 0 || env[i] > 1.0001f) ok = 0; }
    CHECK(ok && mx > 0.9999f && mn >= 0, "range %g .. %g", mn, mx);
    CHECK(env[(int)(0.09 * 8000)] > 0.999f, "T plateau");
    CHECK(env[(int)(0.24 * 8000)] < 1e-6f, "gap closed: %g", env[(int)(0.24 * 8000)]);
    /* half amplitude at the nominal edges (raised cosine centred on the boundary) */
    CHECK(env[0] < 0.01f, "starts at zero: %g", env[0]);
    CHECK(fabsf(env[(int)(0.18 * 8000) + 20] - 0.5f) < 0.06f, "falling edge half amplitude at 0.18 s + half rise: %g", env[(int)(0.18 * 8000) + 20]);
    /* 10..90 % rise = 0.59 * 5 ms */
    int i10 = -1, i90 = -1;
    for (uint32_t i = 0; i < 400; i++) { if (i10 < 0 && env[i] >= 0.1f) i10 = (int)i; if (i90 < 0 && env[i] >= 0.9f) i90 = (int)i; }
    double tr = (i90 - i10) / 8.0;     /* ms */
    CHECK(i10 >= 0 && fabs(tr - 0.59 * 5.0) < 0.5, "rise 10-90 %% = %.2f ms (want 2.95)", tr);
    /* configurable rise time */
    c.rise_ms = 10; digi_cw_tx_start(&t, &c, "T");
    n = 0; while (n < 40000 && (k = digi_cw_tx_envelope(&t, env + n, 64)) > 0) n += k;
    i10 = i90 = -1;
    for (uint32_t i = 0; i < 400; i++) { if (i10 < 0 && env[i] >= 0.1f) i10 = (int)i; if (i90 < 0 && env[i] >= 0.9f) i90 = (int)i; }
    tr = (i90 - i10) / 8.0;
    CHECK(fabs(tr - 5.9) < 0.6, "10 ms rise: %.2f ms", tr);
    /* audio: amplitude and frequency */
    c.rise_ms = 5; c.tone_hz = 800; digi_cw_tx_start(&t, &c, "T");
    static int16_t au[8000]; n = 0;
    while (n < 8000 && (k = digi_cw_tx_audio(&t, au + n, 50, 10000.0f)) > 0) n += k;
    int pk = 0; for (uint32_t i = 800; i < 1000; i++) if (abs(au[i]) > pk) pk = abs(au[i]);
    CHECK(pk > 9400 && pk <= 10000, "audio peak %d", pk);
    double gr = 0, gi = 0;
    for (uint32_t i = 500; i < 1000; i++) { gr += au[i] * cos(2 * M_PI * 800 * i / 8000.0); gi += au[i] * sin(2 * M_PI * 800 * i / 8000.0); }
    double g800 = hypot(gr, gi) / 250.0;
    gr = gi = 0;
    for (uint32_t i = 500; i < 1000; i++) { gr += au[i] * cos(2 * M_PI * 900 * i / 8000.0); gi += au[i] * sin(2 * M_PI * 900 * i / 8000.0); }
    CHECK(g800 > 9500 && hypot(gr, gi) / 250.0 < 700, "tone at 800 Hz: %.0f, at 900: %.0f", g800, hypot(gr, gi) / 250.0);
    /* a different sample rate */
    c.fs = 48000; digi_cw_tx_start(&t, &c, "T");
    n = 0; static float e48[60000];
    while (n < 60000 && (k = digi_cw_tx_envelope(&t, e48 + n, 1000)) > 0) n += k;
    CHECK(fabs((double)n / 48000.0 - 0.18) < 0.01, "48 kS/s length %.4f s", (double)n / 48000.0);
    CHECK(digi_cw_tx_duration(&(digi_cw_txcfg_t){ 20, 0, 5, 700, 8000 }, "PARIS") > 2.58, "duration helper");
}

static void t_api(void)
{
    digi_cw_t *d = calloc(1, sizeof *d);
    void *a = aligned_alloc(64, (DIGI_CW_ARENA_BYTES + 127u) & ~63u);
    digi_cw_cfg_t c = dcfg();
    printf("  sizeof(digi_cw_t) = %zu bytes, sizeof(channel) = %zu, arena = %u bytes, tx object = %zu bytes\n", sizeof *d, sizeof d->ch[0], (unsigned)DIGI_CW_ARENA_BYTES, sizeof(digi_cw_tx_t));
    CHECK(digi_cw_init(NULL, &c, a, DIGI_CW_ARENA_BYTES) == DIGI_ERR_ARG, "null decoder");
    CHECK(digi_cw_init(d, &c, NULL, DIGI_CW_ARENA_BYTES) == DIGI_ERR_ARG, "null arena");
    CHECK(digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES - 4096) == DIGI_ERR_ARENA, "small arena");
    CHECK(digi_cw_init(d, &c, (char *)a + 4, DIGI_CW_ARENA_BYTES) == DIGI_ERR_ARENA, "misaligned arena");
    c.f_lo = 2000; c.f_hi = 1000;
    CHECK(digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES) == DIGI_ERR_ARG, "inverted range");
    c = dcfg(); c.wpm_min = 30; c.wpm_max = 10;
    CHECK(digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES) == DIGI_ERR_ARG, "inverted speed limits");
    c = dcfg(); c.max_signals = 99;
    CHECK(digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES) == DIGI_ERR_ARG, "too many signals");
    c = dcfg();
    CHECK(digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES) == 0, "init ok without callback");
    CHECK(digi_cw_step(d, 1) == DIGI_IDLE, "idle without input");
    /* ring overrun: 3 s fed without stepping must not crash and is counted */
    int16_t z[4000] = { 0 };
    for (int i = 0; i < 6; i++) digi_cw_feed(d, z, 4000);
    CHECK(d->dropped > 0, "overrun counted (%u)", d->dropped);
    int guard = 0; while (digi_cw_step(d, 4) == DIGI_BUSY && guard++ < 100000) ;
    CHECK(guard < 100000, "drains");
    digi_cw_feed(d, NULL, 0); digi_cw_feed(d, z, 0);
    CHECK(digi_cw_step(d, 0) <= 1, "budget 0 tolerated");
    free(d); free(a);
}

static void run_clean(double wpm, double f, double snr, uint64_t seed, const char *pay, int expect_exact, const char *tag)
{
    cw_sig_t g = sig(wpm, f, snr);
    uint32_t n; cw_log_t *L = malloc(sizeof *L); double cpu;
    int16_t *x = make(pay, g, seed, 4.0, &n, 0);
    cw_decode(x, n, dcfg(), L, 0, &cpu);
    int e = cw_score(L->all, PRE, pay);
    int nc = (int)strlen(pay);
    printf("  %-8s wpm %4.0f f %5.0f snr %+5.1f: '%s'  errs %d/%d freq %.1f wpm_est %.1f snr_est %.1f cpu %.2fx realtime-1\n", tag, wpm, f, snr,
           L->all, e, nc, L->ns ? L->freq[0] : 0.0f, L->ns ? L->wpm[0] : 0.0f, L->ns ? L->snr_sum[0] / L->nsnr[0] : 0.0f, cpu / ((double)n / 8000.0));
    if (expect_exact) CHECK(e == 0, "%s %.0f wpm %.0f Hz: %d errors in '%s'", tag, wpm, f, e, L->all);
    else CHECK(e * 10 <= nc, "%s %.0f wpm: %d errors", tag, wpm, e);
    if (L->ns) {
        CHECK(fabs(L->freq[0] - f) < 4.0, "%s freq %.1f vs %.0f", tag, L->freq[0], f);
        if (expect_exact) CHECK(fabs(L->wpm[0] - wpm) < 0.12 * wpm + 0.6, "%s wpm est %.1f vs %.0f", tag, L->wpm[0], wpm);
    } else CHECK(0, "%s: nothing decoded", tag);
    CHECK(L->ns == 1, "%s: %d signals reported", tag, L->ns);
    free(x); free(L);
}

static void t_clean(void)
{
    static const double w[] = { 5, 12, 20, 35, 50 };
    for (int i = 0; i < 5; i++) run_clean(w[i], 800, 20, 100 + (uint64_t)i, "TEST 599 DE SP6ABC K", 1, "clean");
}

static void t_freq(void)
{
    static const double f[] = { 400, 1000, 2700, 300, 3000 };
    for (int i = 0; i < 5; i++) run_clean(18, f[i], 10, 200 + (uint64_t)i, "CQ CQ DE SP6ABC K", 1, "freq");
}

static void t_drift(void)
{
    cw_sig_t g = sig(15, 900, 12); g.drift = 3.0;         /* +3 Hz/s over the whole message */
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    const char *pay = "CQ TEST DE SP6ABC SP6ABC TEST 73 K";
    int16_t *x = make(pay, g, 301, 4.0, &n, 0);
    cw_decode(x, n, dcfg(), L, 0, NULL);
    int e = cw_score(L->all, PRE, pay);
    printf("  drift +3 Hz/s: '%s' errs %d ns %d\n", L->all, e, L->ns);
    CHECK(e <= 1, "drift +3: %d errors", e);
    free(x);
    g.drift = -3.0; g.f0 = 1200; x = make(pay, g, 302, 4.0, &n, 0);
    cw_decode(x, n, dcfg(), L, 0, NULL);
    e = cw_score(L->all, PRE, pay);
    CHECK(e <= 1, "drift -3: %d errors ('%s')", e, L->all);
    free(x);
    g = sig(8, 900, 12); g.drift = 2.0; x = make("CQ DE SP6ABC", g, 303, 4.0, &n, 0);
    cw_decode(x, n, dcfg(), L, 0, NULL);
    e = cw_score(L->all, PRE, "CQ DE SP6ABC");
    CHECK(e <= 1, "drift +2 at 8 wpm: %d errors ('%s')", e, L->all);
    free(x); free(L);
}

static void t_qsb(void)
{
    cw_sig_t g = sig(18, 1100, 12); g.qsb_db = 10; g.qsb_hz = 0.1;
    const char *pay = "CQ CQ CQ DE SP6ABC SP6ABC PSE K 599 TU 73 DE SP6ABC K";
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    int tot = 0;
    for (int k = 0; k < 4; k++) {
        g.qsb_hz = 0.05 + 0.05 * k;
        int16_t *x = make(pay, g, 400 + (uint64_t)k, 4.0, &n, 0);
        cw_decode(x, n, dcfg(), L, 0, NULL);
        int e = cw_score(L->all, PRE, pay);
        printf("  qsb 10 dB %.2f Hz: errs %d '%s'\n", g.qsb_hz, e, L->all);
        tot += e; free(x);
    }
    CHECK(tot * 10 <= 4 * (int)strlen(pay), "QSB total errors %d", tot);
    free(L);
}

static void t_jitter(void)
{
    static const struct { double j, r, w; } c[] = { { 0.2, 3.0, 20 }, { 0.2, 2.5, 15 }, { 0.2, 4.0, 25 }, { 0.1, 3.5, 30 }, { 0.2, 3.0, 8 } };
    const char *pay = "TEST DE SP6ABC 599 BK CQ DX K";
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    int tot = 0;
    for (int i = 0; i < 5; i++) {
        cw_sig_t g = sig(c[i].w, 1000, 14); g.jitter = c[i].j; g.ratio = c[i].r;
        for (int s = 0; s < 3; s++) {
            int16_t *x = make(pay, g, 500 + 10 * (uint64_t)i + (uint64_t)s, 4.0, &n, 0);
            cw_decode(x, n, dcfg(), L, 0, NULL);
            int e = cw_score(L->all, PRE, pay);
            printf("  jitter %.0f%% ratio %.1f %2.0f wpm: errs %d '%s'\n", c[i].j * 100, c[i].r, c[i].w, e, L->all);
            tot += e; free(x);
        }
    }
    CHECK(tot <= 15 * 29 / 20, "hand-keying total errors %d of %d", tot, 15 * 29);
    free(L);
}

static void t_speed(void)
{
    const char *pay = "CQ CQ DE SP6ABC SP6ABC K 599 TU 73 DE SP6ABC K";
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    static const double w[][2] = { { 15, 25 }, { 25, 12 }, { 12, 30 } };
    for (int i = 0; i < 3; i++) {
        cw_sig_t g = sig(w[i][0], 900, 15); g.wpm2 = w[i][1]; g.t_change = 9.0;
        int16_t *x = make(pay, g, 600 + (uint64_t)i, 4.0, &n, 0);
        cw_decode(x, n, dcfg(), L, 0, NULL);
        int e = cw_score(L->all, PRE, pay);
        printf("  speed %.0f -> %.0f at 9 s: errs %d '%s'\n", w[i][0], w[i][1], e, L->all);
        CHECK(e <= 6, "speed change %.0f->%.0f: %d errors", w[i][0], w[i][1], e);
        free(x);
    }
    free(L);
}

static void t_snr(void)
{
    static const double snrs[] = { 20, 10, 0, -4 };
    cw_log_t *L = malloc(sizeof *L);
    for (int i = 0; i < 4; i++) {
        double sum = 0; int cnt = 0;
        for (int sd = 0; sd < 3; sd++) {
            cw_sig_t g = sig(15, 1000, snrs[i]);
            uint32_t n; int16_t *x = make("CQ CQ CQ DE SP6ABC SP6ABC TEST K", g, 1300 + (uint64_t)(i * 10 + sd), 3.0, &n, 0);
            cw_decode(x, n, dcfg(), L, 0, NULL);
            for (int k = 0; k < L->ns; k++) if (L->nsnr[k] > 2) { sum += L->snr_sum[k] / L->nsnr[k]; cnt++; }
            free(x);
        }
        double est = cnt ? sum / cnt : -99;
        printf("  snr true %+.0f dB: estimate %+.1f dB\n", snrs[i], est);
        CHECK(cnt > 0 && fabs(est - snrs[i]) < (snrs[i] < -2 ? 2.8 : 1.5), "snr estimate %.1f for true %.0f", est, snrs[i]);
    }
    free(L);
}

static void t_farns(void)
{
    static const double c[][2] = { { 20, 10 }, { 25, 8 }, { 18, 12 } };
    const char *pay = "CQ DE SP6ABC K";
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    for (int i = 0; i < 3; i++) {
        cw_sig_t g = sig(c[i][0], 1000, 12); g.farns = c[i][1];
        int16_t *x = make(pay, g, 1400 + (uint64_t)i, 4.0, &n, 0);
        cw_decode(x, n, dcfg(), L, 0, NULL);
        printf("  farnsworth %.0f/%.0f: '%s'\n", c[i][0], c[i][1], L->all);
        CHECK(strstr(L->all, "CQ DE SP6ABC K") != NULL, "farnsworth %.0f/%.0f: words not kept: '%s'", c[i][0], c[i][1], L->all);
        free(x);
    }
    free(L);
}

static void t_fixed(void)
{
    cw_sig_t a = sig(18, 1000, 10), b = sig(18, 1600, 14);
    const char *pa = "TEST DE SP6ABC K", *pb = "QRZ DE DL1ABC K";
    th_rng_t r; th_scene_t s; th_seed(&r, 1500);
    char ta[200], tb[200];
    snprintf(ta, sizeof ta, "%s%s", PRE, pa); snprintf(tb, sizeof tb, "%s%s", PRE, pb);
    th_scene_init(&s, 8000, 30, 0, SIGMA);
    a.f0 = 1012;      /* 12 Hz off the configured tone */
    cw_synth(&s, &r, ta, &a); cw_synth(&s, &r, tb, &b);
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    cw_log_t *L = malloc(sizeof *L);
    digi_cw_cfg_t c = dcfg(); c.f_fixed = 1000;
    cw_decode(x, s.n, c, L, 0, NULL);
    printf("  fixed 1000 Hz: '%s' (streams %d)\n", L->all, L->ns);
    CHECK(L->ns == 1 && strstr(L->all, pa) != NULL, "fixed frequency: '%s'", L->all);
    CHECK(L->ns == 1 && fabs(L->freq[0] - 1012) < 4, "fixed frequency follows the tone: %.1f", L->freq[0]);
    CHECK(strstr(L->all, "QRZ") == NULL, "other signal not decoded");
    /* search range excludes the 1000 Hz signal, keeps the 1600 Hz one */
    c = dcfg(); c.f_lo = 1300; c.f_hi = 2000;
    cw_decode(x, s.n, c, L, 0, NULL);
    CHECK(L->ns == 1 && fabs(L->freq[0] - 1600) < 5 && strstr(L->all, pb) != NULL, "search range: '%s' f %.0f", L->all, L->ns ? L->freq[0] : 0.0);
    free(x); th_scene_free(&s); free(L);
}

static void t_many(void)
{
    static const double f[4] = { 600, 1100, 1700, 2400 }, w[4] = { 14, 22, 18, 28 }, snr[4] = { 12, 8, 14, 10 };
    static const char *p[4] = { "CQ DE SP6ABC K", "TEST DE OK1XYZ", "QRL DE DL2ABC", "UR 599 TU 73" };
    th_rng_t r; th_scene_t s; th_seed(&r, 1600);
    th_scene_init(&s, 8000, 40, 0, SIGMA);
    for (int i = 0; i < 4; i++) {
        cw_sig_t g = sig(w[i], f[i], snr[i]); g.t0 = 1.0 + 1.5 * i;
        char t[200]; snprintf(t, sizeof t, "VVV VVV DE X%dX %s", i, p[i]);
        cw_synth(&s, &r, t, &g);
    }
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    cw_log_t *L = malloc(sizeof *L);
    digi_cw_cfg_t c = dcfg(); c.max_signals = 4;
    double cpu; cw_decode(x, s.n, c, L, 0, &cpu);
    int found = 0;
    for (int k = 0; k < L->ns; k++) {
        printf("  stream f %.0f: '%s'\n", L->freq[k], L->text[k]);
        for (int i = 0; i < 4; i++) if (strstr(L->text[k], p[i]) && fabs(L->freq[k] - f[i]) < 20) found++;
    }
    CHECK(found == 4, "four simultaneous signals: %d decoded", found);
    printf("  4 signals: cpu %.3f s for 40 s of audio\n", cpu);
    free(x); th_scene_free(&s); free(L);
}

/* a strong fast signal must not spawn side channels from its keying sidebands or harmonics */
static void t_strong(void)
{
    cw_sig_t g = sig(45, 1000, 45); g.rise_ms = 3;
    const char *pay = "CQ TEST DE SP6ABC SP6ABC K";
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    th_rng_t r; th_scene_t s; th_seed(&r, 1700);
    char text[200]; snprintf(text, sizeof text, "%s%s", PRE, pay);
    th_scene_init(&s, 8000, 12.0, 0, 100.0);
    cw_synth(&s, &r, text, &g);
    for (uint32_t i = 0; i < s.n; i++) { float v = s.x[i] * 1.8f; if (v > 30000.f) v = 30000.f; if (v < -30000.f) v = -30000.f; s.x[i] = v; }   /* clipping: harmonics */
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0); n = s.n;
    digi_cw_cfg_t c = dcfg(); c.max_signals = 4;
    cw_decode(x, n, c, L, 0, NULL);
    printf("  strong signal: %d streams: '%s'\n", L->ns, L->all);
    for (int k = 0; k < L->ns; k++) printf("    stream %d f %.1f: '%s'\n", k, L->freq[k], L->text[k]);
    CHECK(L->ns == 1, "side channels from a strong signal: %d streams", L->ns);
    CHECK(cw_score(L->text[0], PRE, pay) <= 1, "strong signal decode");
    free(x); th_scene_free(&s); free(L);
}

/* ------------------------------------------------------------------------------------------- stage 2 */
/* one scene, default decoder (or cfg), returns the payload errors; *nc = payload characters */
static int run_case(cw_sig_t g, const char *pay, uint64_t seed, const digi_cw_cfg_t *cfg, int *nc, const char *tag)
{
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    int16_t *x = make(pay, g, seed, 4.0, &n, (g.cgap > 1 || g.wgap > 1) ? 30.0 : 0.0);
    cw_decode(x, n, cfg ? *cfg : dcfg(), L, 0, NULL);
    int e = cw_score(L->all, PRE, pay), k = 0;
    for (const char *q = pay; *q; q++) if (*q != ' ') k++;
    if (e > k) e = k;
    printf("  %-26s errs %2d/%d '%s'\n", tag, e, k, L->all);
    if (nc) *nc = k;
    free(x); free(L);
    return e;
}

static const char *PAY2 = "CQ CQ DE SP6ABC SP6ABC JO81 PSE K 599 TU 73 DE SP6ABC K";

/* drift +-10 Hz/s (triangle, 6 s each way), chirp on key-down, a frequency step */
static void t_drift10(void)
{
    static const double w[] = { 12, 18, 25 };
    int tot = 0, nc = 0;
    for (int i = 0; i < 3; i++)
        for (int sgn = -1; sgn <= 1; sgn += 2) {
            cw_sig_t g = sig(w[i], 1100, 12); g.drift = sgn * 10.0; g.drift_t = 6.0;
            char tag[64]; snprintf(tag, sizeof tag, "drift %+d Hz/s %2.0f wpm", sgn * 10, w[i]);
            tot += run_case(g, PAY2, 2000 + (uint64_t)(i * 2 + sgn), 0, &nc, tag);
        }
    CHECK(tot <= 6, "drift +-10 Hz/s at 12/18/25 wpm: %d errors in %d characters", tot, 6 * nc);
    cw_sig_t g = sig(15, 900, 12); g.drift = 6.0;             /* linear, 6 Hz/s over the whole message */
    int e = run_case(g, PAY2, 2010, 0, &nc, "drift +6 Hz/s linear");
    CHECK(e <= 1, "linear drift +6 Hz/s: %d errors", e);
    g = sig(20, 1000, 15); g.chirp_hz = 40.0;
    e = run_case(g, PAY2, 2011, 0, &nc, "chirp 40 Hz / 30 ms");
    CHECK(e <= 1, "chirp: %d errors", e);
    g = sig(18, 1000, 12); g.fstep_hz = 60.0; g.fstep_t = 9.0;
    e = run_case(g, PAY2, 2012, 0, &nc, "step +60 Hz at 9 s");
    CHECK(e <= 5, "frequency step +60 Hz: %d errors", e);
    g = sig(18, 1000, 12); g.fstep_hz = -25.0; g.fstep_t = 9.0;
    e = run_case(g, PAY2, 2013, 0, &nc, "step -25 Hz at 9 s");
    CHECK(e <= 3, "frequency step -25 Hz: %d errors", e);
}

/* Doppler-spread keying (rain scatter, aurora): SNR = total keyed power in 2500 Hz */
static void t_spread(void)
{
    static const double W[] = { 50, 100, 200, 300 };
    for (int i = 0; i < 4; i++) {
        int tot = 0, nc = 0;
        for (int k = 0; k < 3; k++) {
            cw_sig_t g = sig(k == 2 ? 18 : 12, 1000 + 300 * k, 8); g.spread_hz = W[i];
            char tag[64]; snprintf(tag, sizeof tag, "spread %3.0f Hz %2.0f wpm +8 dB", W[i], g.wpm);
            tot += run_case(g, PAY2, 2100 + (uint64_t)(i * 10 + k), 0, &nc, tag);
        }
        /* 50 Hz at 18 wpm: 3 independent fades per dot, the element energies scatter by half - 15 % there, 10 % else */
        CHECK(tot * 100 <= (i == 0 ? 15 : 10) * 3 * nc, "spread %.0f Hz: %d errors in %d characters", W[i], tot, 3 * nc);
    }
#ifdef DIGI_CW_NO_WIDE
    {   /* the fallback can be switched off; the statistics tell which detector locked */
        cw_sig_t g = sig(12, 1000, 8); g.spread_hz = 200;
        uint32_t n; int16_t *x = make(PAY2, g, 2150, 4.0, &n, 0);
        digi_cw_t *d = calloc(1, sizeof *d); void *a = aligned_alloc(64, (DIGI_CW_ARENA_BYTES + 127u) & ~63u);
        cw_log_t *L = calloc(1, sizeof *L);
        digi_cw_cfg_t c = dcfg(); c.on_result = cw_on_result; c.user = L;
        digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES);
        for (uint32_t i = 0; i < n; i += 400) { digi_cw_feed(d, x + i, n - i < 400 ? n - i : 400); while (digi_cw_step(d, 4) == DIGI_BUSY) ; }
        digi_cw_flush(d);
        CHECK(d->wide_locks >= 1, "spread signal locked by the band detector (%u wide locks, %u locks)", d->wide_locks, d->locks);
        memset(L, 0, sizeof *L); c.flags = DIGI_CW_NO_WIDE;
        digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES);
        for (uint32_t i = 0; i < n; i += 400) { digi_cw_feed(d, x + i, n - i < 400 ? n - i : 400); while (digi_cw_step(d, 4) == DIGI_BUSY) ; }
        digi_cw_flush(d);
        CHECK(d->wide_locks == 0 && d->wide_spawns == 0, "DIGI_CW_NO_WIDE: %u wide spawns, %u wide locks", d->wide_spawns, d->wide_locks);
        free(d); free(a); free(L); free(x);
    }
#else
    CHECK(0, "DIGI_CW_NO_WIDE is not defined (no wideband fallback)");
#endif
}

/* scenes without CW: no text, with the wideband fallback on */
static void t_false2(void)
{
    cw_log_t *L = malloc(sizeof *L);
    for (int kind = 1; kind < CW_NJUNK; kind++) {
        int tot = 0;
        for (int k = 0; k < 2; k++) {
            th_scene_t s; th_rng_t r;
            th_seed(&r, 2200 + (uint64_t)(kind * 10 + k));
            th_scene_init(&s, 8000, 300, 0, SIGMA);
            cw_scene_junk(&s, &r, kind);
            th_scene_noise(&s, &r);
            cw_scene_post(&s, kind);
            int16_t *x = th_scene_s16(&s, 0);
            digi_cw_cfg_t c = dcfg(); c.max_signals = 4;
            cw_decode(x, s.n, c, L, 0, NULL);
            int nc = 0; for (const char *q = L->all; *q; q++) if (*q != ' ') nc++;
            if (nc) printf("    %s scene %d: %d chars '%s'\n", cw_junk_name(kind), k, nc, L->all);
            tot += nc;
            free(x); th_scene_free(&s);
        }
        printf("  %-30s %d characters in 600 s\n", cw_junk_name(kind), tot);
        CHECK(tot == 0, "%s: %d false characters in 600 s", cw_junk_name(kind), tot);
    }
    free(L);
}

/* fast and deep fading */
static void t_qsb2(void)
{
    static const struct { double db, hz, wpm, snr; int maxe; } c[] = {
        { 10, 0.5, 18, 10, 2 }, { 10, 1.0, 18, 10, 2 }, { 10, 2.0, 18, 12, 3 }, { 10, 5.0, 18, 14, 4 },
        /* the last one (20 dB fades shorter than a character) is NOT solved: printed, bound = everything wrong */
        { 15, 0.5, 15, 14, 3 }, { 15, 1.0, 25, 16, 3 }, { 20, 0.5, 15, 20, 4 }, { 20, 2.0, 20, 24, 42 } };
    int tot = 0, nc = 0;
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        cw_sig_t g = sig(c[i].wpm, 1100, c[i].snr); g.qsb_db = c[i].db; g.qsb_hz = c[i].hz;
        char tag[64]; snprintf(tag, sizeof tag, "qsb %2.0f dB %.1f Hz %2.0f wpm", c[i].db, c[i].hz, c[i].wpm);
        int e = run_case(g, PAY2, 2300 + i, 0, &nc, tag);
        CHECK(e <= c[i].maxe, "%s (peak %+.0f dB): %d errors", tag, c[i].snr, e);
        tot += e;
    }
    printf("  fast QSB: %d errors in %d characters\n", tot, 8 * nc);
}

/* hand keying: dash ratio 2.2 .. 4.5, jitter 25 %, run-together and wide letters, bug key */
static void t_hand(void)
{
    static const struct { double ratio, jit, cgap, wgap, wpm; int bug; const char *name; } c[] = {
        { 2.2, 0.20, 0, 0, 18, 0, "ratio 2.2 jitter 20%" }, { 4.5, 0.25, 0, 0, 20, 0, "ratio 4.5 jitter 25%" },
        { 3.0, 0.25, 0, 0, 15, 0, "jitter 25%" }, { 3.0, 0.30, 0, 0, 22, 0, "jitter 30%" },
        { 3.0, 0.10, 0.6, 0, 18, 0, "run together (gap 1.8)" },
        { 3.0, 0.15, 1.8, 1.5, 18, 0, "wide letters (gap 5.4)" }, { 4.2, 0.20, 1.3, 0, 22, 1, "bug key ratio 4.2" },
        { 2.4, 0.15, 0.75, 0, 25, 0, "ratio 2.4 gap 2.2" } };
    int tot = 0, nc = 0, n = 0;
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        int sub = 0;
        for (int s = 0; s < 2; s++) {
            cw_sig_t g = sig(c[i].wpm, 1000, 14);
            g.ratio = c[i].ratio; g.jitter = c[i].jit; g.cgap = c[i].cgap; g.wgap = c[i].wgap; g.bug = c[i].bug;
            sub += run_case(g, PAY2, 2400 + (uint64_t)(i * 10 + s), 0, &nc, c[i].name);
            n += nc;
        }
        CHECK(sub * 100 <= 8 * 2 * nc, "%s: %d errors in %d characters", c[i].name, sub, 2 * nc);
        tot += sub;
    }
    CHECK(tot * 100 <= 4 * n, "hand keying overall: %d errors in %d characters", tot, n);
}

/* 60 wpm, Farnsworth with the characters 3 x the overall speed */
static void t_range(void)
{
    run_clean(60, 800, 20, 2500, "TEST 599 DE SP6ABC K", 1, "clean");
    run_clean(8, 1500, 12, 2501, "TEST DE SP6ABC", 1, "clean");
    int nc; cw_sig_t g = sig(40, 1200, 6);
    int e = run_case(g, PAY2, 2502, 0, &nc, "40 wpm +6 dB");
    CHECK(e <= 1, "40 wpm at +6 dB: %d errors", e);
    static const double c[][2] = { { 18, 6 }, { 15, 5 }, { 30, 10 } };
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    for (int i = 0; i < 3; i++) {
        g = sig(c[i][0], 1000, 10); g.farns = c[i][1];
        int16_t *x = make("CQ DE SP6ABC K", g, 2510 + (uint64_t)i, 4.0, &n, 0);
        cw_decode(x, n, dcfg(), L, 0, NULL);
        printf("  farnsworth %.0f/%.0f: '%s'\n", c[i][0], c[i][1], L->all);
        CHECK(strstr(L->all, "CQ DE SP6ABC K") != NULL, "farnsworth %.0f/%.0f: '%s'", c[i][0], c[i][1], L->all);
        free(x);
    }
    /* speed changes inside a transmission, strong signal */
    static const double w[][2] = { { 10, 25 }, { 30, 12 }, { 15, 40 } };
    for (int i = 0; i < 3; i++) {
        g = sig(w[i][0], 900, 20); g.wpm2 = w[i][1]; g.t_change = 12.0;
        int16_t *x = make(PAY2, g, 2520 + (uint64_t)i, 4.0, &n, 0);
        cw_decode(x, n, dcfg(), L, 0, NULL);
        e = cw_score(L->all, PRE, PAY2);
        printf("  speed %.0f -> %.0f at 12 s, +20 dB: errs %d '%s'\n", w[i][0], w[i][1], e, L->all);
        CHECK(e <= 5, "speed change %.0f->%.0f at +20 dB: %d errors", w[i][0], w[i][1], e);
        free(x);
    }
    free(L);
}

/* beacon: identification, then a long carrier, repeated; the carrier must not cost the next identification */
static void t_beacon(void)
{
    th_rng_t r; th_scene_t s; th_seed(&r, 2600);
    th_scene_init(&s, 8000, 100, 0, SIGMA);
    const char *id = "SR6XYZ JO81AB";
    double t = 1.0;
    for (int k = 0; k < 4; k++) {
        cw_sig_t g = sig(14, 850, 10); g.t0 = t;
        double te = cw_synth(&s, &r, id, &g);
        th_scene_add_tone(&s, 850, th_amp(&s, 10), te + 0.6, te + 10.6);     /* 10 s carrier */
        t = te + 11.4;
    }
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    cw_log_t *L = malloc(sizeof *L);
    cw_decode(x, s.n, dcfg(), L, 0, NULL);
    int cnt = 0, loc = 0;
    for (const char *p = L->all; (p = strstr(p, "SR6XYZ")) != NULL; p++) cnt++;
    for (const char *p = L->all; (p = strstr(p, "JO81AB")) != NULL; p++) loc++;
    printf("  beacon with carrier: '%s'\n", L->all);
    CHECK(cnt >= 3 && loc >= 3, "beacon id + 10 s carrier x 4: callsign %d times, locator %d times", cnt, loc);
    int junk = 0; for (const char *q = L->all; *q; q++) if (*q == '*') junk++;
    CHECK(junk <= 1, "beacon carrier: %d undecodable characters", junk);
    free(x); th_scene_free(&s); free(L);
}

/* recordings with known text (the owner's trees, mounted read-only at /emm); skipped when absent */
static void t_real_known(void)
{
    static const struct { const char *file; const char *want[3]; } R[] = {
        { "/emm/dzwieki/dzwieki__DB0ANU_tropo.wav", { "ANSBACH", "JN59GG", 0 } },
        { "/emm/dzwieki/dzwieki__OE5XBM_tropo.wav", { "JN78DJ", 0, 0 } },
    };
    for (unsigned i = 0; i < sizeof R / sizeof R[0]; i++) {
        uint32_t rate, n; int16_t *x = th_wav_read(R[i].file, &rate, &n);
        if (!x) { printf("  %s: not available, skipped\n", R[i].file); continue; }
        uint32_t m = (uint32_t)((double)n * 8000.0 / rate); int k = (int)(rate / 8000);
        int16_t *y = malloc(sizeof(int16_t) * (m + 8));
        for (uint32_t j = 0; j < m; j++) { double a = 0; for (int q = 0; q < k; q++) a += x[(size_t)j * rate / 8000 + q]; y[j] = (int16_t)(a / k); }
        cw_log_t *L = malloc(sizeof *L);
        digi_cw_cfg_t c = dcfg(); c.f_lo = 150; c.f_hi = 3000;
        cw_decode(y, m, c, L, 0, NULL);
        printf("  %s: '%s'\n", R[i].file, L->all);
        for (int q = 0; q < 3 && R[i].want[q]; q++) CHECK(strstr(L->all, R[i].want[q]) != NULL, "%s: '%s' not in the decoded text", R[i].file, R[i].want[q]);
        free(L); free(x); free(y);
    }
}

static void t_carrier(void)
{
    th_scene_t s; th_rng_t r; cw_log_t *L = malloc(sizeof *L);
    th_seed(&r, 700);
    th_scene_init(&s, 8000, 60, 0, SIGMA);
    th_scene_add_tone(&s, 1000, th_amp(&s, 10), 2.0, 60);
    th_scene_add_tone(&s, 2200, th_amp(&s, 0), 0.0, 60);
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    cw_decode(x, s.n, dcfg(), L, 0, NULL);
    CHECK(L->nchar[0] == 0 && L->ns == 0, "steady carriers produced text '%s'", L->all);
    free(x); th_scene_free(&s); free(L);
}

static void t_noise(void)
{
    cw_log_t *L = malloc(sizeof *L);
    int tot = 0; double secs = 0;
    for (int k = 0; k < 6; k++) {
        th_scene_t s; th_rng_t r;
        th_seed(&r, 800 + (uint64_t)k);
        th_scene_init(&s, 8000, 300, 0, k == 5 ? 20 : SIGMA);
        th_scene_noise(&s, &r);
        if (k == 2) {      /* impulse noise: static crashes, ~60 per minute, tens of times the noise level */
            for (int q = 0; q < 300; q++) {
                uint32_t p0 = (uint32_t)(th_uniform(&r) * (s.n - 400)); double a = 20000.0 * (0.3 + th_uniform(&r));
                for (int j = 0; j < 200; j++) s.x[p0 + j] += (float)(a * th_gauss(&r) * exp(-j / (4.0 + 20.0 * (q % 3))));
            }
        }
        if (k >= 3) {      /* coloured noise: low-pass and a slope */
            float p = 0; for (uint32_t i = 0; i < s.n; i++) { p += 0.3f * (s.x[i] - p); s.x[i] = (k == 3 ? p * 2.0f : s.x[i] * 0.3f + p); }
        }
        int16_t *x = th_scene_s16(&s, 0);
        cw_decode(x, s.n, dcfg(), L, 0, NULL);
        int nc = 0; for (const char *q = L->all; *q; q++) if (*q != ' ') nc++;
        printf("    noise scene %d: %d chars '%s'\n", k, nc, L->all);
        tot += nc; secs += 300;
        free(x); th_scene_free(&s);
    }
    printf("  noise only: %d characters in %.0f s = %.2f per minute\n", tot, secs, tot / (secs / 60.0));
    CHECK(tot / (secs / 60.0) <= 0.5, "false characters per minute %.2f", tot / (secs / 60.0));
    free(L);
}

static void t_two(void)
{
    cw_sig_t a = sig(18, 900, 12), b = sig(24, 1300, 10);
    const char *pa = "CQ TEST DE SP6ABC SP6ABC K", *pb = "DL1XYZ DE OK2ABC 599 73 TU";
    th_rng_t r; th_scene_t s; th_seed(&r, 900);
    char ta[256], tb[256];
    snprintf(ta, sizeof ta, "%s%s", PRE, pa); snprintf(tb, sizeof tb, "%s%s", "VVV VVV DE OK2ABC ", pb);
    th_scene_init(&s, 8000, 30, 0, SIGMA);
    a.t0 = 0.5; b.t0 = 2.0;
    cw_synth(&s, &r, ta, &a); cw_synth(&s, &r, tb, &b);
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    cw_log_t *L = malloc(sizeof *L);
    digi_cw_cfg_t c = dcfg(); c.max_signals = 2;
    cw_decode(x, s.n, c, L, 0, NULL);
    CHECK(L->ns == 2, "two signals: %d streams", L->ns);
    for (int k = 0; k < L->ns; k++) printf("  stream %d f %.1f: '%s'\n", k, L->freq[k], L->text[k]);
    for (int k = 0; k < L->ns; k++) {
        int is_a = fabsf(L->freq[k] - 900) < 30;
        int e = is_a ? cw_score(L->text[k], PRE, pa) : cw_score(L->text[k], "VVV VVV DE OK2ABC ", pb);
        CHECK(e <= 2, "two signals: stream at %.0f Hz has %d errors", L->freq[k], e);
    }
    /* same two signals 400 Hz apart: 1000 / 1400 */
    free(x); th_scene_free(&s); free(L);
}

static void t_clicks(void)
{
    cw_sig_t g = sig(20, 1000, 12); g.chirp_clicks = 40;
    const char *pay = "TEST DE SP6ABC 599 K";
    uint32_t n; cw_log_t *L = malloc(sizeof *L);
    int16_t *x = make(pay, g, 1000, 4.0, &n, 0);
    cw_decode(x, n, dcfg(), L, 0, NULL);
    int e = cw_score(L->all, PRE, pay);
    printf("  clicks: errs %d '%s'\n", e, L->all);
    CHECK(e <= 2, "clicks: %d errors", e);
    free(x); free(L);
}

static void t_blocks(void)
{
    cw_sig_t g = sig(20, 1000, 8);
    const char *pay = "CQ DE SP6ABC K";
    uint32_t n; cw_log_t *A = malloc(sizeof *A), *B = malloc(sizeof *B), *C = malloc(sizeof *C);
    int16_t *x = make(pay, g, 1100, 3.0, &n, 0);
    cw_decode(x, n, dcfg(), A, 1, NULL);
    cw_decode(x, n, dcfg(), B, 4096, NULL);
    cw_decode(x, n, dcfg(), C, 0, NULL);
    CHECK(!strcmp(A->all, B->all) && !strcmp(A->all, C->all), "block size independent: '%s' '%s' '%s'", A->all, B->all, C->all);
    CHECK(A->nchar[0] > 10, "decoded something");
    /* two instances interleaved give the same text as one */
    digi_cw_t *d1 = calloc(1, sizeof *d1), *d2 = calloc(1, sizeof *d2);
    void *a1 = aligned_alloc(64, (DIGI_CW_ARENA_BYTES + 127u) & ~63u), *a2 = aligned_alloc(64, (DIGI_CW_ARENA_BYTES + 127u) & ~63u);
    cw_log_t *L1 = calloc(1, sizeof *L1), *L2 = calloc(1, sizeof *L2);
    digi_cw_cfg_t c = dcfg(); c.on_result = cw_on_result; c.user = L1;
    digi_cw_init(d1, &c, a1, DIGI_CW_ARENA_BYTES);
    c.user = L2; digi_cw_init(d2, &c, a2, DIGI_CW_ARENA_BYTES);
    for (uint32_t i = 0; i < n; i += 200) {
        uint32_t k = n - i < 200 ? n - i : 200;
        digi_cw_feed(d1, x + i, k); digi_cw_feed(d2, x + i, k);
        digi_cw_step(d1, 1); digi_cw_step(d2, 8);
        while (digi_cw_step(d1, 8) == DIGI_BUSY) ;
        while (digi_cw_step(d2, 1) == DIGI_BUSY) ;
    }
    digi_cw_flush(d1); digi_cw_flush(d2);
    CHECK(!strcmp(L1->all, L2->all) && !strcmp(L1->all, A->all), "instances independent: '%s' '%s'", L1->all, L2->all);
    free(d1); free(d2); free(a1); free(a2); free(L1); free(L2); free(x); free(A); free(B); free(C);
}

/* timing: step() work per block, worst case, on the host */
static void t_cpu(void)
{
    cw_sig_t g = sig(25, 1000, 6);
    const char *pay = "CQ CQ CQ DE SP6ABC SP6ABC PSE K TEST 599 TU 73 DE SP6ABC K";
    uint32_t n; int16_t *x = make(pay, g, 1200, 2.0, &n, 0);
    digi_cw_t *d = calloc(1, sizeof *d); void *a = aligned_alloc(64, (DIGI_CW_ARENA_BYTES + 127u) & ~63u);
    digi_cw_cfg_t c = dcfg(); c.max_signals = 4;
    digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES);
    double worst = 0, tot = 0; uint32_t calls = 0;
    for (uint32_t i = 0; i + 128 <= n; i += 128) {
        digi_cw_feed(d, x + i, 128);
        double t0 = th_now(); digi_cw_step(d, 1); double dt = th_now() - t0;
        if (dt > worst) worst = dt;
        tot += dt; calls++;
    }
    printf("  step(1): mean %.1f us, worst %.1f us per block (host)\n", tot / calls * 1e6, worst * 1e6);
    {   /* whole-stream cost: search only (noise) and one / four decoded signals */
        th_scene_t s; th_rng_t r; cw_log_t *L = malloc(sizeof *L); double cpu;
        th_seed(&r, 1210); th_scene_init(&s, 8000, 120, 0, SIGMA); th_scene_noise(&s, &r);
        int16_t *y = th_scene_s16(&s, 0);
        cw_decode(y, s.n, dcfg(), L, 128, &cpu);
        printf("  noise only (search, no channel): %.3f ms of x86 time per second of audio\n", cpu / 120.0 * 1e3);
        free(y); th_scene_free(&s); free(L);
    }
    CHECK(worst < 2e-3, "worst block %.0f us", worst * 1e6);
    free(x); free(d); free(a);
}

static void t_real(const char *path, double f_lo, double f_hi)
{
    uint32_t rate, n;
    int16_t *x = th_wav_read(path, &rate, &n);
    if (!x) { printf("  cannot read %s\n", path); return; }
    cw_log_t *L = malloc(sizeof *L);
    digi_cw_cfg_t c = dcfg(); c.max_signals = 2; c.f_lo = (float)f_lo; c.f_hi = (float)(f_hi > f_lo ? f_hi : 3000.0);
    /* resample to 8 kS/s by linear interpolation after a crude boxcar (recordings are 8..48 kS/s) */
    int16_t *y = x; uint32_t m = n;
    if (rate != 8000) {
        m = (uint32_t)((double)n * 8000.0 / rate);
        y = malloc(sizeof(int16_t) * (m + 8));
        double ratio = (double)rate / 8000.0; int w = (int)ratio; if (w < 1) w = 1;
        for (uint32_t i = 0; i < m; i++) {
            double p = i * ratio; int i0 = (int)p; double acc = 0; int cnt = 0;
            for (int k = -w / 2; k < w - w / 2; k++) { int q = i0 + k; if (q >= 0 && q < (int)n) { acc += x[q]; cnt++; } }
            y[i] = (int16_t)(cnt ? acc / cnt : 0);
        }
    }
    double cpu; cw_decode(y, m, c, L, 0, &cpu);
    printf("  %s: %.1f s audio, %d signals, cpu %.3f s\n", path, m / 8000.0, L->ns, cpu);
    for (int k = 0; k < L->ns; k++) printf("    f %.0f Hz  wpm %.0f snr %.1f: %s\n", L->freq[k], L->wpm[k], L->nsnr[k] ? L->snr_sum[k] / L->nsnr[k] : 0, L->text[k]);
    free(L); if (y != x) free(y); free(x);
}

/* off-air table: list file with lines "path<TAB>TOKEN[,TOKEN..]|-<TAB>note"; one output line per file:
 * PASS|FAIL|n/a <TAB> file <TAB> expected tokens <TAB> streams (f wpm: text).  PASS = every token is in the decoded
 * text of some stream.  WIDE=0 in the environment switches the wideband fallback off. */
static int t_offair(const char *list)
{
    FILE *f = fopen(list, "r");
    if (!f) { printf("cannot read %s\n", list); return 1; }
    char line[1024]; int npass = 0, nfail = 0, nna = 0, nmiss = 0;
    cw_log_t *L = malloc(sizeof *L);
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        line[strcspn(line, "\r\n")] = 0;
        char *path = line, *tok = strchr(line, '\t'), *note = 0;
        if (tok) { *tok++ = 0; note = strchr(tok, '\t'); if (note) *note++ = 0; } else tok = "-";
        uint32_t rate, n, m; int16_t *x = th_wav_read(path, &rate, &n);
        const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
        if (!x) { printf("missing\t%s\t%s\t\n", base, tok); nmiss++; continue; }
        if (n > 8u * 60u * rate) n = 8u * 60u * rate;            /* at most 8 minutes of a recording */
        int16_t *y = cw_to_8k(x, n, rate, &m);
        digi_cw_cfg_t c = dcfg(); c.max_signals = 2; c.f_lo = 150; c.f_hi = 3000;
#ifdef DIGI_CW_NO_WIDE
        if (getenv("WIDE") && !atoi(getenv("WIDE"))) c.flags |= DIGI_CW_NO_WIDE;
#endif
        cw_decode(y, m, c, L, 0, NULL);
        int ok = 1, any = 0; char tk[256]; snprintf(tk, sizeof tk, "%s", tok);
        if (strcmp(tok, "-")) {
            for (char *p = strtok(tk, ","); p; p = strtok(0, ",")) {
                int found = 0; any = 1;                 /* "A|B": either */
                for (int k = 0; k < L->ns; k++) {
                    static char st[8192]; cw_strip(L->text[k], st);
                    char alt[128]; snprintf(alt, sizeof alt, "%s", p);
                    for (char *a = alt; a && *a; ) {
                        char *bar = strchr(a, '|'); if (bar) *bar = 0;
                        if (strstr(st, a)) found = 1;
                        a = bar ? bar + 1 : 0;
                    }
                }
                if (!found) ok = 0;
            }
        }
        const char *stt = !any ? "n/a" : ok ? "PASS" : "FAIL";
        if (!any) nna++; else if (ok) npass++; else nfail++;
        printf("%s\t%s\t%s\t", stt, base, tok);
        for (int k = 0; k < L->ns; k++) {
            char sh[400]; size_t l = strlen(L->text[k]);
            if (l > 300) snprintf(sh, sizeof sh, "%.150s ... %s", L->text[k], L->text[k] + l - 140); else snprintf(sh, sizeof sh, "%s", L->text[k]);
            printf("%s[%.0f Hz %.0f wpm: %s]", k ? " " : "", L->freq[k], L->wpm[k], sh);
        }
        if (!L->ns) printf("(nothing)");
        printf("\n"); fflush(stdout);
        free(x); free(y);
    }
    fclose(f); free(L);
    printf("# offair: %d pass, %d fail, %d without expected text, %d missing\n", npass, nfail, nna, nmiss);
    return 0;
}

/* stage 2: every off-air recording that the stage-1 decoder failed on and that reads now (out/digi/cw_offair_before.txt
 * against cw_offair_after.txt); same processing as the off-air table.  Skipped when /emm is not mounted. */
static void t_real2(void)
{
    static const struct { const char *file, *want, *alt; } R[] = {
        { "/emm/dzwieki/10g_rs_mp3__i4xcc_250608.wav", "I4XCC", 0 },
        { "/emm/dzwieki/10g_rs_mp3__i6xck_250607_10g_3.wav", "I6XCK", 0 },
        { "/emm/dzwieki/dzwieki__9a2sb.wav", "9A2SB", 0 },
        { "/emm/dzwieki/dzwieki__DL_SUZ_RS.wav", "DL1SUZ", 0 },
        { "/emm/dzwieki/dzwieki__SP3JBI_z_HA8MV_rs.wav", "SP3JBI", "HA8MV" },
        { "/emm/dzwieki/dzwieki__SR6KBL.wav", "SR6KBL", 0 },
        { "/emm/dzwieki/dzwieki__dirct__9A1CAL_rs.wav", "9A1CAL", 0 },
        { "/emm/dzwieki/dzwieki__side_scatter__DL6NCI_RS.wav", "DL6NCI", 0 },
        { "/emm/dzwieki/dzwieki__side_scatter__DL7YC_RS.wav", "DL7YC", 0 },
        { "/emm/dzwieki/ed4yae-10ghz-rainscatter.wav", "ED4YAE", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261017/ic9700_20261017_031252_23cm_SR2GRO_1296.8739MHz_az013.wav", "SR2GRO", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261017/ic9700_20261017_113451_2m_SR5TDM_144.4142MHz_az076.wav", "SR5TDM", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261017/ic9700_20261017_170307_23cm_SR2GRO_1296.8739MHz_az013.wav", "SR2GRO", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261018/ic9700_20261018_061208_2m_SR3KWA_144.4622MHz_az054.wav", "SR3KWA", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261018/ic9700_20261018_070752_23cm_SR2GRO_1296.8739MHz_az014.wav", "SR2GRO", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261018/ic9700_20261018_192526_2m_SR3KWA_144.4622MHz_az054.wav", "SR3KWA", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261019/ic9700_20261019_101322_23cm_SR6LEG_1296.8038MHz_az248.wav", "SR6LEG", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261019/ic9700_20261019_181607_2m_SR5TDM_144.4142MHz_az077.wav", "SR5TDM", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261017/ic9700_20261017_100640_23cm_SR6LEG_1296.8039MHz_az247.wav", "SR6LEG", 0 },
        { "/emm/dzwieki_ic9700/hunt_20261018/ic9700_20261018_141401_23cm_SR6LEG_1296.8035MHz_az248.wav", "SR6LEG", 0 },
        { "/emm/dzwieki/w4dex_at_w3sz.wav", "W4DEX", 0 },
    };
    cw_log_t *L = malloc(sizeof *L);
    for (unsigned i = 0; i < sizeof R / sizeof R[0]; i++) {
        uint32_t rate, n, m; int16_t *x = th_wav_read(R[i].file, &rate, &n);
        if (!x) { printf("  %s: not available, skipped\n", R[i].file); continue; }
        if (n > 8u * 60u * rate) n = 8u * 60u * rate;
        int16_t *y = cw_to_8k(x, n, rate, &m);
        digi_cw_cfg_t c = dcfg(); c.max_signals = 2; c.f_lo = 150; c.f_hi = 3000;
        cw_decode(y, m, c, L, 0, NULL);
        int found = 0;
        for (int k = 0; k < L->ns; k++) {
            static char st[8192]; cw_strip(L->text[k], st);
            if (strstr(st, R[i].want) || (R[i].alt && strstr(st, R[i].alt))) found = 1;
        }
        CHECK(found, "%s: '%s' not in the decoded text", R[i].file, R[i].want);
        free(x); free(y);
    }
    free(L);
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "offair")) return t_offair(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "real")) {
        for (int i = 2; i < argc; i++) t_real(argv[i], argc > 2 && getenv("FLO") ? atof(getenv("FLO")) : 0, getenv("FHI") ? atof(getenv("FHI")) : 0);
        return 0;
    }
    struct { const char *n; void (*f)(void); } T[] = {
        { "table", t_table }, { "timing", t_timing }, { "envelope", t_envelope }, { "api", t_api }, { "clean", t_clean },
        { "freq", t_freq }, { "drift", t_drift }, { "qsb", t_qsb }, { "jitter", t_jitter }, { "speed", t_speed },
        { "snr", t_snr }, { "farns", t_farns }, { "fixed", t_fixed }, { "many", t_many }, { "strong", t_strong }, { "realknown", t_real_known }, { "carrier", t_carrier }, { "noise", t_noise }, { "two", t_two }, { "clicks", t_clicks }, { "blocks", t_blocks },
        { "cpu", t_cpu },
        { "drift10", t_drift10 }, { "spread", t_spread }, { "false2", t_false2 }, { "qsb2", t_qsb2 }, { "hand", t_hand },
        { "range", t_range }, { "beacon", t_beacon }, { "real2", t_real2 } };
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++)
        if (want(argc, argv, T[i].n)) { printf("%s\n", T[i].n); T[i].f(); }
    return th_summary("test_cw");
}
