/* test_ft8.c - FT8 decoder: sensitivity, false decodes, plausibility classes, profiles, subtraction, edge cases.
 * Usage: test_ft8 [sens|noise|class|unusual|prof|multi|acc|hash|edge|ap ...]   (default: all)
 * Scenes are seeded: the counts below are deterministic on one build; the limits leave a margin to the values
 * measured when the test was written (printed next to each check). */
#include "th.h"
#include "ft8dec.h"
#include "ft8/message.h"

static uint8_t *arena;
static th_results_t res;
static ft8_state_t hst;

static void *get_arena(void) { if (!arena) arena = aligned_alloc(64, (DIGI_FT8_ARENA_REC + 63u) & ~63u); return arena; }

typedef struct { const char *msg; double f0, dt, snr; } tsig_t;

/* one 15 s period at 8 kS/s: signals + noise -> decoder (profile in cfg.submode); results in `res` */
static void run_period(const tsig_t *sg, int nsig, uint64_t seed, int profile, digi_pdec_t *keep)
{
    digi_pdec_t dl, *d = keep ? keep : &dl;
    digi_pcfg_t c = { .submode = profile, .on_result = th_collect, .user = &res };
    th_scene_t s; th_rng_t r; digi_txmsg_t m;
    res.n = 0;
    if (!keep || !keep->pm) { if (digi_ft8_init(d, &c, get_arena(), DIGI_FT8_ARENA_REC)) { CHECK(0, "ft8 init"); return; } }
    th_seed(&r, seed);
    th_scene_init(&s, 8000, 15.0, 0, 2000.0);
    for (int i = 0; i < nsig; i++) {
        if (digi_tx_ft8(&m, sg[i].msg)) { CHECK(0, "encode '%s'", sg[i].msg); continue; }
        th_scene_add(&s, &m, sg[i].f0, 0.5 + sg[i].dt, sg[i].snr);
    }
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    digi_pdec_feed(d, x, s.n);
    digi_pdec_flush(d);
    while (digi_pdec_step(d, 0x7fffffff) == DIGI_BUSY) { }
    free(x);
    th_scene_free(&s);
}

static const char *std_msgs[] = { "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RR73", "CQ DX K1ABC FN42", "K1ABC SQ6EMM R-15",
                                  "SQ6EMM K1ABC 73", "CQ TEST OK2KKW JO60", "SR6LEG SQ6EMM JO81", "OH8XYZ 9A2AA KN15", "W1AW VK2ABC RRR" };

/* decode rate of a seeded set of single signals (random message / frequency / time offset) */
static int rate(double snr, int trials, uint64_t seed0, int profile, int *nfalse)
{
    int ok = 0;
    th_rng_t r; th_seed(&r, seed0);
    for (int t = 0; t < trials; t++) {
        tsig_t g = { std_msgs[(int)(th_uniform(&r) * 10)], 300.0 + th_uniform(&r) * 2400.0, (th_uniform(&r) - 0.5) * 0.6, snr };
        run_period(&g, 1, seed0 * 7919u + (uint64_t)t, profile, 0);
        if (th_find(&res, g.msg) >= 0) ok++;
        for (int i = 0; i < res.n; i++) if (strcmp(res.r[i].text, g.msg)) { (*nfalse)++; printf("  false: '%s' (sent '%s' at %.1f dB)\n", res.r[i].text, g.msg, snr); }
    }
    return ok;
}

static void t_sens(void)
{
    int nf = 0;
    int a = rate(-20.5, 60, 11, 0, &nf);
    printf("  default profile: %d/60 at -20.5 dB\n", a);
    CHECK(a >= 30, "ft8 -20.5 dB: %d/60 decoded, want >= 30 (50 %%)", a);
    int b = rate(-18.0, 30, 12, 0, &nf);
    printf("  default profile: %d/30 at -18 dB\n", b);
    CHECK(b >= 29, "ft8 -18 dB: %d/30", b);
    int e = rate(-25.0, 40, 13, 0, &nf);
    printf("  default profile: %d/40 at -25 dB, false %d\n", e, nf);
    CHECK(nf == 0, "ft8: %d false decodes in the sensitivity sets", nf);
}

static void t_noise(void)
{
    int n = 0;
    for (int t = 0; t < 150; t++) {
        run_period(0, 0, 5000 + (uint64_t)t, 0, 0);
        n += res.n;
        for (int i = 0; i < res.n; i++) printf("  noise seed %d: '%s' snr %.1f\n", 5000 + t, res.r[i].text, res.r[i].snr_db);
    }
    CHECK(n == 0, "ft8: %d decodes in 150 noise-only periods", n);
    /* silence (all zero) and a full-scale square wave: nothing decoded, nothing breaks */
    digi_pdec_t d; digi_pcfg_t c = { .on_result = th_collect, .user = &res };
    int16_t *x = calloc(120000, sizeof *x);
    res.n = 0;
    CHECK(digi_ft8_init(&d, &c, get_arena(), DIGI_FT8_ARENA_REC) == 0, "init");
    digi_pdec_feed(&d, x, 120000); digi_pdec_flush(&d);
    while (digi_pdec_step(&d, 0x7fffffff) == DIGI_BUSY) { }
    CHECK(res.n == 0, "ft8 silence: %d decodes", res.n);
    for (int i = 0; i < 120000; i++) x[i] = (i / 4) & 1 ? 32767 : -32768;
    digi_pdec_feed(&d, x, 120000); digi_pdec_flush(&d);
    while (digi_pdec_step(&d, 0x7fffffff) == DIGI_BUSY) { }
    CHECK(res.n == 0, "ft8 square wave: %d decodes", res.n);
    free(x);
}

static int cls_r(const char *text, int set_r)        /* class of a message; set_r: with the "R" bit before the grid */
{
    ftx_message_t m;
    ftx_message_init(&m);
    if (ftx_message_encode(&m, 0, text) != FTX_MESSAGE_RC_OK) { printf("  cannot encode '%s'\n", text); return -99; }
    if (set_r) m.payload[58 >> 3] |= (uint8_t)(0x80u >> (58 & 7));
    return ft8_msg_class(m.payload, &hst);
}
static int cls(const char *text) { return cls_r(text, 0); }

static void t_class(void)
{
    /* false decodes seen in the sweeps (out/digi/sweep_false.txt, ft8_false.txt): none may count as plain traffic */
    static const char *bad[] = { "6Y0CIN/R 383SHU/R MJ63", "X02OHA/P 327VUS/P BG13", "QA1ABC SP6ABC JO81",
                                 "SP6ABC 1X1ABC JO81", "SP6ABC A0ABC -10", "SP6ABC 07ABC 73", "785ZFT TL3UMX NG36" };
    static const char *odd[] = { "DF0LFZ 3L1RFQ/R KB11", "G4XYZ/P SP9QRP KO00", "K1ABC/R W9XYZ/R FN42", "TNX BOB 73 GL", "CQ PJ4/K1ABC",
                                 "SP6ABC/P DL1XYZ/P JO62", "CQ SP6ABC/P JO81", "GL ES 73 JOE" };
    static const char *plain[] = { "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RR73", "CQ DX K1ABC FN42", "K1ABC SQ6EMM R-15", "SQ6EMM K1ABC 73",
                                   "A61AB 2E0ABC IO91", "9A2AA Z32AB KN02", "3DA0AB 4X1AB RRR", "CQ TEST OK2KKW JO60", "CQ 123 E21ABC OK03", "T77C P40A 73",
                                   "8P6XX 5B4AB -24", "CQ B1ABC OM89", "M0ABC F5ABC JN18", "CQ POTA N0ABC EN34", "1A0KM C6ABC +05", "QRZ D2ABC", "DE S9AB KJ40" };
    memset(&hst, 0, sizeof hst);
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) { int k = cls(bad[i]); CHECK(k == FT8_CLASS_BAD, "class of '%s' = %d, want bad", bad[i], k); }
    for (unsigned i = 0; i < sizeof odd / sizeof *odd; i++) { int k = cls(odd[i]); CHECK(k == FT8_CLASS_ODD, "class of '%s' = %d, want odd", odd[i], k); }
    for (unsigned i = 0; i < sizeof plain / sizeof *plain; i++) { int k = cls(plain[i]); CHECK(k == FT8_CLASS_PLAIN, "class of '%s' = %d, want plain", plain[i], k); }
    /* "R" + grid (contest exchange) is rare: odd; with an impossible call still bad */
    CHECK(cls_r("W9XYZ K1ABC FN42", 1) == FT8_CLASS_ODD, "R + grid: %d", cls_r("W9XYZ K1ABC FN42", 1));
    CHECK(cls_r("K1ABC/R W9XYZ/R FN42", 1) == FT8_CLASS_ODD, "/R, R + grid: %d", cls_r("K1ABC/R W9XYZ/R FN42", 1));
    CHECK(cls_r("785ZFT TL3UMX NG36", 1) == FT8_CLASS_BAD, "the false decode '785ZFT TL3UMX R NG36'");
    /* undefined message types, telemetry, unresolved hashes, garbage free text */
    uint8_t p[10];
    memset(p, 0x5A, sizeof p); p[9] = (uint8_t)((p[9] & ~0x38) | (6 << 3));     /* i3 = 6 */
    CHECK(ft8_msg_class(p, &hst) == FT8_CLASS_BAD, "i3=6 must be bad");
    p[9] = (uint8_t)((p[9] & ~0x38) | (7 << 3));
    CHECK(ft8_msg_class(p, &hst) == FT8_CLASS_BAD, "i3=7 must be bad");
    p[9] = (uint8_t)((p[9] & ~0x38) | (3 << 3));
    CHECK(ft8_msg_class(p, &hst) == FT8_CLASS_BAD, "i3=3 (RTTY RU: not printable here) must be bad");
    CHECK(ft8_msg_class(p, 0) == FT8_CLASS_BAD, "no state");
    CHECK(ft8_msg_class(0, &hst) == FT8_CLASS_BAD, "null payload");
    memset(p, 0x12, sizeof p); p[8] |= 0x01; p[9] = 0x40;   /* n3 = 5 (bits 71..73 = 101), i3 = 0 */
    CHECK(ft8_msg_class(p, &hst) == FT8_CLASS_ODD, "telemetry: %d", ft8_msg_class(p, &hst));
    CHECK(cls("SP6ABC PJ4/K1ABC RR73") == FT8_CLASS_BAD, "hash that does not resolve: %d", cls("SP6ABC PJ4/K1ABC RR73"));
    CHECK(cls("+./?-.+/?-./+") == FT8_CLASS_BAD, "garbage text: %d", cls("+./?-.+/?-./+"));
    CHECK(cls("X7?Q2/0-PZ.4K") == FT8_CLASS_BAD, "garbage text 2: %d", cls("X7?Q2/0-PZ.4K"));
    /* a call heard before lifts a message to `known` */
    hst.e[3].used = 1; strcpy(hst.e[3].call, "SP6ABC"); hst.e[3].h22 = 0x3FFFFF;
    CHECK(cls("SP6ABC DL1XYZ -07") == FT8_CLASS_KNOWN, "known first call");
    CHECK(cls("CQ SP6ABC JO81") == FT8_CLASS_KNOWN, "known CQ call");
    CHECK(cls("SP6ABC 1X1ABC JO81") == FT8_CLASS_BAD, "a bad call stays bad next to a known one");
    CHECK(cls("G4XYZ/P SP6ABC KO00") == FT8_CLASS_KNOWN, "known call in a /P message");
    CHECK(cls("DL1XYZ SP6ABD RR73") == FT8_CLASS_PLAIN, "similar call is not known");
    memset(&hst, 0, sizeof hst);
}

/* a false OSD result is a random codeword: its payload is 77 random bits.  The share of random payloads per class is
 * what the plausibility filter removes (out/digi/ft8_false.txt). */
static void t_rand(void)
{
    th_rng_t r; th_seed(&r, 20261208u);
    int n[4] = { 0, 0, 0, 0 }, bad_k = 0;
    const int N = 400000;
    memset(&hst, 0, sizeof hst);
    for (int t = 0; t < N; t++) {
        uint8_t p[10];
        for (int i = 0; i < 10; i++) p[i] = (uint8_t)(th_uniform(&r) * 256.0);
        p[9] &= 0xF8;
        int k = ft8_msg_class(p, &hst);
        if (k < 0 || k > 3) bad_k++;
        if (k >= 0 && k <= 3) n[k]++;
    }
    printf("  random payloads: bad %.2f %%, odd %.2f %%, plain %.2f %%, known %.2f %%\n", 100.0 * n[0] / N, 100.0 * n[1] / N, 100.0 * n[2] / N, 100.0 * n[3] / N);
    CHECK(bad_k == 0, "class out of range: %d", bad_k);
    CHECK(n[0] > N * 75 / 100, "random payloads rejected outright: %d of %d", n[0], N);
    CHECK(n[2] < N * 2 / 100, "random payloads that look plain: %d of %d", n[2], N);
    CHECK(n[3] == 0, "random payloads known with an empty table: %d", n[3]);
}

/* legitimate unusual messages decode when they are not marginal (and noise next to them gives nothing) */
static void t_unusual(void)
{
    static const char *msgs[] = { "G4XYZ/P SP9QRP KO00", "K1ABC/R W9XYZ/R FN42", "TNX BOB 73 GL", "CQ PJ4/K1ABC", "SP6ABC/P DL1XYZ/P JO62",
                                  "CQ POTA N0ABC EN34", "A61AB 2E0ABC IO91", "1A0KM C6ABC +05", "GL ES 73 JOE", "CQ 123 E21ABC OK03" };
    int n = 0, nf = 0;
    for (unsigned i = 0; i < sizeof msgs / sizeof *msgs; i++) {
        tsig_t g = { msgs[i], 700.0 + 211.3 * i, 0.1, -18.0 };
        digi_txmsg_t m;
        CHECK(digi_tx_ft8(&m, msgs[i]) == 0, "encode '%s'", msgs[i]);
        run_period(&g, 1, 900 + i, 0, 0);
        CHECK(res.n == 1 && th_find(&res, msgs[i]) >= 0, "unusual '%s' at -18 dB: %d results%s%s", msgs[i], res.n, res.n ? ", first " : "", res.n ? res.r[0].text : "");
        /* near the threshold they are still decoded (BP needs no plausibility), only the marginal OSD zone is narrower */
        for (int t = 0; t < 6; t++) {
            g.snr = -20.0; g.f0 = 400.0 + 377.7 * t;
            run_period(&g, 1, 9000 + 10 * i + (unsigned)t, 0, 0);
            if (th_find(&res, msgs[i]) >= 0) n++;
            nf += res.n - (th_find(&res, msgs[i]) >= 0);
        }
    }
    printf("  unusual messages at -20 dB: %d/60, false %d\n", n, nf);
    CHECK(n >= 45, "unusual messages at -20 dB: %d/60", n);
    CHECK(nf == 0, "unusual: %d false", nf);
}
static void t_prof(void)
{
    /* every profile decodes a clear signal; the legacy profile is the owner's decoder as copied */
    static const int prof[] = { FT8_PROF_DEFAULT, FT8_PROF_LEGACY, FT8_PROF_FAST, FT8_PROF_DEEP };
    for (unsigned k = 0; k < 4; k++) {
        tsig_t g = { "CQ SP6ABC JO81", 1234.5, 0.2, -14.0 };
        run_period(&g, 1, 77, prof[k], 0);
        int i = th_find(&res, g.msg);
        CHECK(i >= 0 && res.n == 1, "profile %d: %d results", prof[k], res.n);
        if (i >= 0) {
            CHECK(fabs(res.r[i].freq_hz - g.f0) < 1.0, "profile %d freq %.2f", prof[k], res.r[i].freq_hz);
            CHECK(fabs(res.r[i].dt_s - g.dt) < 0.05, "profile %d dt %.3f", prof[k], res.r[i].dt_s);
            CHECK(fabs(res.r[i].snr_db - g.snr) < 2.5, "profile %d snr %.1f", prof[k], res.r[i].snr_db);
        }
    }
    int nf = 0;
    int a = rate(-20.5, 40, 21, FT8_PROF_LEGACY, &nf), b = rate(-20.5, 40, 21, FT8_PROF_DEFAULT, &nf), c = rate(-20.5, 40, 21, FT8_PROF_DEEP, &nf);
    printf("  -20.5 dB, 40 periods: legacy %d, default %d, deep %d\n", a, b, c);
    CHECK(b >= a + 8, "default (%d) must beat legacy (%d) clearly at -20.5 dB", b, a);
    CHECK(c >= b - 2, "deep (%d) not worse than default (%d)", c, b);
    /* an unknown profile number behaves like the default */
    tsig_t g = { "CQ SP6ABC JO81", 1234.5, 0.2, -14.0 };
    run_period(&g, 1, 77, 99, 0);
    CHECK(res.n == 1, "unknown profile: %d results", res.n);
    run_period(&g, 1, 77, -3, 0);
    CHECK(res.n == 1, "negative profile: %d results", res.n);
}

static void t_multi(void)
{
    /* 12 stations, three of them weak and overlapped by a strong one: needs the subtraction */
    tsig_t g[12];
    static char txt[12][40];
    th_rng_t r; th_seed(&r, 31);
    for (int i = 0; i < 9; i++) {
        snprintf(txt[i], sizeof txt[i], "CQ SP%dK%c%c JO81", 1 + i, 'A' + i, 'B' + i);
        g[i] = (tsig_t){ txt[i], 400.0 + 250.0 * i + th_uniform(&r) * 20.0, (th_uniform(&r) - 0.5) * 0.8, -2.0 - th_uniform(&r) * 10.0 };
    }
    for (int i = 9; i < 12; i++) {
        snprintf(txt[i], sizeof txt[i], "DL%dXYZ OK%dAB%c -1%d", i - 8, i - 7, 'A' + i, i - 9);
        g[i] = (tsig_t){ txt[i], g[(i - 9) * 3].f0 + 14.0 + 3.0 * (i - 9), g[(i - 9) * 3].dt + 0.21, -15.0 };
        g[(i - 9) * 3].snr = 0.0;
    }
    run_period(g, 12, 32, 0, 0);
    int ok = 0, okw = 0;
    for (int i = 0; i < 12; i++) { int k = th_find(&res, g[i].msg); if (k >= 0) { ok++; if (i >= 9) okw++; } else printf("  missed '%s' (%.1f dB at %.1f Hz)\n", g[i].msg, g[i].snr, g[i].f0); }
    printf("  multi: %d/12 decoded (%d/3 of the overlapped), %d results\n", ok, okw, res.n);
    CHECK(ok >= 11, "multi: %d of 12", ok);
    CHECK(okw >= 2, "multi: %d of 3 overlapped weak signals", okw);
    CHECK(res.n == ok, "multi: %d results for %d signals (duplicates or false decodes)", res.n, ok);
    for (int i = 0; i < 12; i++) {
        int k = th_find(&res, g[i].msg);
        if (k < 0) continue;
        CHECK(fabs(res.r[k].freq_hz - g[i].f0) < 1.5, "multi '%s' freq %.2f (%.2f)", g[i].msg, res.r[k].freq_hz, g[i].f0);
        CHECK(fabs(res.r[k].dt_s - g[i].dt) < 0.06, "multi '%s' dt %.3f (%.3f)", g[i].msg, res.r[k].dt_s, g[i].dt);
    }
    /* the same message twice (two stations calling the same thing) is reported once */
    tsig_t h[2] = { { "CQ SP6ABC JO81", 800, 0.0, -8 }, { "CQ SP6ABC JO81", 1900, 0.3, -9 } };
    run_period(h, 2, 33, 0, 0);
    CHECK(res.n == 1, "duplicate message: %d results", res.n);
}

static void t_acc(void)
{
    static const double snrs[] = { 10.0, 0.0, -10.0, -16.0, -19.0 };
    static const double fs[] = { 203.0, 951.7, 1500.0, 2222.2, 2994.0 };
    static const double dts[] = { -1.9, -0.4, 0.0, 0.73, 2.3 };
    for (int i = 0; i < 5; i++) {
        tsig_t g = { "K1ABC SQ6EMM R-15", fs[i], dts[i], snrs[i] };
        run_period(&g, 1, 300 + i, 0, 0);
        int k = th_find(&res, g.msg);
        CHECK(k >= 0, "acc %d (snr %.0f f %.1f dt %.2f): not decoded", i, snrs[i], fs[i], dts[i]);
        if (k < 0) continue;
        printf("  acc: snr %+.0f -> %+.1f, f %.1f -> %.2f, dt %+.2f -> %+.3f\n", snrs[i], res.r[k].snr_db, fs[i], res.r[k].freq_hz, dts[i], res.r[k].dt_s);
        CHECK(fabs(res.r[k].freq_hz - fs[i]) < 0.8, "acc %d freq %.2f", i, res.r[k].freq_hz);
        CHECK(fabs(res.r[k].dt_s - dts[i]) < 0.04, "acc %d dt %.3f", i, res.r[k].dt_s);
        CHECK(fabs(res.r[k].snr_db - snrs[i]) < 2.5, "acc %d snr %.1f", i, res.r[k].snr_db);
        CHECK(res.n == 1, "acc %d: %d results", i, res.n);
    }
}

static void t_hash(void)
{
    /* a call is heard in full, then referenced by its hash in the next period (answer to a non-standard call) */
    digi_pdec_t d; memset(&d, 0, sizeof d);
    tsig_t a = { "CQ PJ4/K1ABC", 1000, 0.0, -10 }, b = { "SP6ABC PJ4/K1ABC RR73", 1400, 0.1, -10 };
    digi_txmsg_t m;
    CHECK(digi_tx_ft8(&m, b.msg) == 0, "encode '%s'", b.msg);
    run_period(&a, 1, 41, 0, &d);
    CHECK(th_find(&res, a.msg) >= 0, "CQ: %d results", res.n);
    run_period(&b, 1, 42, 0, &d);
    CHECK(res.n == 1, "hashed: %d results", res.n);
    if (res.n == 1) { printf("  hashed call decoded as '%s'\n", res.r[0].text); CHECK(strstr(res.r[0].text, "SP6ABC") != 0 && strstr(res.r[0].text, "PJ4/K1ABC") != 0, "hash not resolved: '%s'", res.r[0].text); }
    /* without the earlier period the call is unknown */
    run_period(&b, 1, 42, 0, 0);
    CHECK(res.n == 1 && strstr(res.r[0].text, "<...>") != 0, "unresolved hash: %d results '%s'", res.n, res.n ? res.r[0].text : "");
    /* a marginal decode does not enter the table: decode a weak new call by OSD only ... covered by the class
     * tests (ft8_msg_class) and the false-decode sweeps; here: the table survives a noise-only period */
    run_period(0, 0, 43, 0, &d);
    run_period(&b, 1, 44, 0, &d);
    CHECK(res.n == 1 && strstr(res.r[0].text, "SP6ABC") != 0, "table kept across periods: '%s'", res.n ? res.r[0].text : "");
}

static int abort_after, abort_polls;
static int abort_cb(void) { return ++abort_polls > abort_after; }
static uint32_t mem_len;                  /* samples behind ctx: short reads at the end, as the dsrc_t contract says */
static int mem_read(void *ctx, uint32_t start, float *out, uint32_t n)
{
    const int16_t *x = ctx;
    if (start >= mem_len) return 0;
    if (n > mem_len - start) n = mem_len - start;
    for (uint32_t i = 0; i < n; i++) out[i] = (float)x[start + i] * (1.0f / 32768.0f);
    return (int)n;
}

static void t_edge(void)
{
    /* direct calls of the decoder: argument errors, the source-only (legacy) path, abort, short captures */
    static ft8_result_t out[32];
    void *work = aligned_alloc(64, 512 * 1024);
    th_scene_t s; th_rng_t r; digi_txmsg_t m;
    th_seed(&r, 5); th_scene_init(&s, 8000, 14.6, 0, 2000.0);
    digi_tx_ft8(&m, "CQ SP6ABC JO81"); th_scene_add(&s, &m, 1500.0, 0.5, -12.0); th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0), *y = malloc(sizeof(int16_t) * s.n);
    dsrc_t src = { y, mem_read, s.n, 8000 };
    mem_len = s.n;
    ft8_ext_t ext = { y, FT8_PROF_DEFAULT, 0, 0 };
    memcpy(y, x, sizeof(int16_t) * s.n);
    CHECK(ft8_decode_ex(0, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, &ext) == FT8_ERR_ARGS, "null src");
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, 0, 32, work, 512 * 1024, 0, 0, &ext) == FT8_ERR_ARGS, "null out");
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 0, work, 512 * 1024, 0, 0, &ext) == FT8_ERR_ARGS, "maxout 0");
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 1000, 0, 0, &ext) == FT8_ERR_ARGS, "tiny work");
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, (char *)work + 1, 400 * 1024, 0, 0, &ext) == FT8_ERR_ARGS, "misaligned work");
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, &ext) == 1, "default profile, direct call");
    CHECK(!strcmp(out[0].msg, "CQ SP6ABC JO81"), "text '%s'", out[0].msg);
    /* the default profile subtracts in place: the signal is gone from the caller's buffer afterwards */
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, &ext) == 0, "second decode of the residual finds nothing");
    /* no writable buffer (ext = 0 or pcm = 0): the owner's streaming path */
    memcpy(y, x, sizeof(int16_t) * s.n);
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, 0) == 1, "ext = 0");
    ext.pcm = 0;
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, &ext) == 1, "pcm = 0");
    CHECK(ft8_decode(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0) == 1, "ft8_decode (owner's entry)");
    CHECK(memcmp(x, y, sizeof(int16_t) * s.n) == 0, "source-only paths must not write the capture");
    /* a work area of the legacy size still works with a writable buffer (falls back to what fits) */
    ext.pcm = y;
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 240 * 1024, 0, 0, &ext) >= 0, "small work area must not fail");
    memcpy(y, x, sizeof(int16_t) * s.n);
    /* abort at every stage: returns, never more than one result, no crash */
    int worst = 0;
    for (abort_after = 0; abort_after < 4000; abort_after += 37) {
        memcpy(y, x, sizeof(int16_t) * s.n);
        abort_polls = 0;
        int rc = ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, abort_cb, 0, &ext);
        if (!(rc == FT8_ERR_ABORT || rc == 0 || rc == 1)) worst++;
    }
    CHECK(worst == 0, "abort: %d bad return codes", worst);
    /* captures shorter than a signal */
    memcpy(y, x, sizeof(int16_t) * s.n);
    src.len = 8000 * 4;
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, &ext) == 0, "4 s capture");
    src.len = 0;
    CHECK(ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, &ext) == 0, "empty capture");
    /* a signal cut off at the end of the capture (starts 2.3 s late) and one that started before it */
    free(x); th_scene_free(&s);
    th_scene_init(&s, 8000, 14.6, 0, 2000.0);
    digi_tx_ft8(&m, "CQ SP6ABC JO81"); th_scene_add(&s, &m, 1500.0, 0.5 + 2.3, -8.0);
    digi_tx_ft8(&m, "SQ6EMM K1ABC 73"); th_scene_add(&s, &m, 900.0, 0.5 - 1.6, -8.0);
    th_scene_noise(&s, &r);
    x = th_scene_s16(&s, 0); memcpy(y, x, sizeof(int16_t) * s.n);
    src.len = s.n;
    int n = ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, &ext);
    CHECK(n == 2, "truncated signals: %d decodes", n);
    /* clipped input (20 dB over full scale) still decodes a strong signal */
    for (uint32_t i = 0; i < s.n; i++) { int v = x[i] * 10; y[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
    n = ft8_decode_ex(&src, 200, 3000, 0.5f, out, 32, work, 512 * 1024, 0, 0, &ext);
    CHECK(n >= 1, "clipped: %d decodes", n);
    free(x); free(y); free(work); th_scene_free(&s);
}

static void t_ap(void)
{
    /* a-priori decoding is off unless calls are configured; with them, a weak message to my call gains */
    int nf = 0, a = 0, b = 0;
    th_rng_t r; th_seed(&r, 61);
    for (int t = 0; t < 40; t++) {
        tsig_t g = { "SQ6EMM K1ABC -12", 300.0 + th_uniform(&r) * 2400.0, (th_uniform(&r) - 0.5) * 0.6, -21.5 };
        digi_pdec_t d; memset(&d, 0, sizeof d);
        run_period(&g, 1, 6100 + (uint64_t)t, 0, 0);
        if (th_find(&res, g.msg) >= 0) a++;
        nf += res.n - (th_find(&res, g.msg) >= 0);
        digi_pcfg_t c = { .on_result = th_collect, .user = &res };
        CHECK(digi_ft8_init(&d, &c, get_arena(), DIGI_FT8_ARENA_REC) == 0, "init");
        CHECK(digi_ft8_set_ap(&d, "SQ6EMM", "K1ABC") == 0, "set_ap");
        run_period(&g, 1, 6100 + (uint64_t)t, 0, &d);
        if (th_find(&res, g.msg) >= 0) b++;
        nf += res.n - (th_find(&res, g.msg) >= 0);
    }
    printf("  -21.5 dB to my call: %d/40 without AP, %d/40 with AP (mycall + dxcall), false %d\n", a, b, nf);
    CHECK(b >= a + 6, "AP gain: %d -> %d", a, b);
    CHECK(nf == 0, "AP: %d false", nf);
    digi_pdec_t d; digi_pcfg_t c = { .on_result = th_collect, .user = &res };
    digi_ft8_init(&d, &c, get_arena(), DIGI_FT8_ARENA_REC);
    CHECK(digi_ft8_set_ap(&d, "NOT A CALL AT ALL", 0) != 0, "bad mycall rejected");
    CHECK(digi_ft8_set_ap(&d, 0, 0) == 0, "AP off");
    CHECK(digi_ft8_set_ap(0, "SQ6EMM", 0) != 0, "null instance");
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*fn)(void); } T[] = {
        { "class", t_class }, { "rand", t_rand }, { "prof", t_prof }, { "sens", t_sens }, { "noise", t_noise }, { "unusual", t_unusual },
        { "multi", t_multi }, { "acc", t_acc }, { "hash", t_hash }, { "edge", t_edge }, { "ap", t_ap } };
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++) {
        int run = argc < 2;
        for (int a = 1; a < argc; a++) if (!strcmp(argv[a], T[i].name)) run = 1;
        if (!run) continue;
        printf("== %s\n", T[i].name);
        T[i].fn();
    }
    free(arena);
    return th_summary("test_ft8");
}
