/* test_hf.c - host tests of the HF group-3 stream decoders (dec_selcal.c, dec_ale.c, dec_hfdl.c; digi_x.h).
 * Usage: test_hf [name ...] (default: all but the sweeps).  Built by main/digi/src/xstage/hf/build.sh (gcc:13). */
#include "th.h"
#include "digi_x.h"

extern const digi_xmode_t digi_xmode_selcal;
static th_results_t res;
static uint8_t state[256 * 1024] __attribute__((aligned(8)));

static int only(int argc, char **argv, const char *name)
{
    if (argc < 2) return !strstr(name, "sweep");
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], name)) return 1;
    return 0;
}

/* scene -> decoder in 50 ms blocks, step(5 ms) until idle after each */
static uint32_t run_audio(const digi_xmode_t *xm, const th_scene_t *s, int sub, double *cpu_s)
{
    digi_x_cfg_t c; uint32_t clip; double t0;
    int16_t *x = th_scene_s16(s, &clip);
    memset(&c, 0, sizeof c); c.on_result = th_collect; c.user = &res; c.sub = sub;
    res.n = 0;
    CHECK(xm->state_bytes <= sizeof state, "%s state %u", xm->name, xm->state_bytes);
    CHECK(xm->init(state, &c) == 0, "%s init", xm->name);
    t0 = th_now();
    for (uint32_t i = 0; i < s->n; i += 400) {
        uint32_t k = s->n - i < 400 ? s->n - i : 400;
        xm->feed_audio(state, x + i, k);
        for (int g = 0; g < 1000 && xm->step(state, 5000) == DIGI_BUSY; g++) ;
    }
    for (int g = 0; g < 1000 && xm->step(state, 5000) == DIGI_BUSY; g++) ;
    if (cpu_s) *cpu_s = th_now() - t0;
    free(x);
    return clip;
}

/* ------------------------------------------------------------------------------------------------- SELCAL */
static const char SL[] = "ABCDEFGHJKLMPQRS";
static const double SF[16] = { 312.6, 346.7, 384.6, 426.6, 473.2, 524.8, 582.1, 645.7, 716.1, 794.3, 881.0, 977.2, 1083.9, 1202.3, 1333.5, 1479.1 };
static int li(char c) { const char *p = strchr(SL, c); return p ? (int)(p - SL) : -1; }
/* one call "ABCD" from t0: tones t1 s, gap g s; snr per tone (2500 Hz); fscale: frequency error factor */
static void add_call(th_scene_t *s, const char *code, double t0, double t1, double g, double snr, double fscale)
{
    double a = th_amp(s, snr);
    th_scene_add_tone(s, SF[li(code[0])] * fscale, a, t0, t0 + t1);
    th_scene_add_tone(s, SF[li(code[1])] * fscale, a, t0, t0 + t1);
    th_scene_add_tone(s, SF[li(code[2])] * fscale, a, t0 + t1 + g, t0 + 2 * t1 + g);
    th_scene_add_tone(s, SF[li(code[3])] * fscale, a, t0 + t1 + g, t0 + 2 * t1 + g);
}
static int one_call(const char *code, double t1, double g, double snr, double fscale, uint64_t seed, int verbose)
{
    th_scene_t s; th_rng_t r; char want[16];
    th_seed(&r, seed);
    th_scene_init(&s, 8000.0, 6.0, 0, 1000.0);
    add_call(&s, code, 2.0, t1, g, snr, fscale);
    th_scene_noise(&s, &r);
    run_audio(&digi_xmode_selcal, &s, 0, 0);
    th_scene_free(&s);
    snprintf(want, sizeof want, "SELCAL %c%c-%c%c", code[0], code[1], code[2], code[3]);
    if (verbose) for (int i = 0; i < res.n; i++) printf("    '%s' snr %.1f q %d\n", res.r[i].text, res.r[i].snr_db, res.r[i].quality);
    return res.n == 1 && !strcmp(res.r[0].text, want);
}
static void rand_code(th_rng_t *r, char *c)
{
    int u[16] = { 0 }, k = 0;
    while (k < 4) { int v = (int)(th_uniform(r) * 16); if (!u[v]) { u[v] = 1; c[k++] = SL[v]; } }
    if (c[0] > c[1]) { char t = c[0]; c[0] = c[1]; c[1] = t; }
    if (c[2] > c[3]) { char t = c[2]; c[2] = c[3]; c[3] = t; }
    c[4] = 0;
}
static void t_selcal_codes(void)
{
    static const char *const fixed[] = { "AB-CD", "RS-PQ", "AS-BR", "HJ-KL", "EM-FG", "DQ-CP" };
    th_rng_t r; th_seed(&r, 3);
    int okn = 0, n = 0;
    for (unsigned i = 0; i < sizeof fixed / sizeof fixed[0]; i++) {
        char c[5] = { fixed[i][0], fixed[i][1], fixed[i][3], fixed[i][4], 0 };
        int ok = one_call(c, 1.0, 0.2, 0.0, 1.0, 10 + i, 0); okn += ok; n++;
        CHECK(ok, "code %s: %d lines '%s'", fixed[i], res.n, res.n ? res.r[0].text : "");
    }
    for (int i = 0; i < 40; i++) {
        char c[5]; rand_code(&r, c);
        int ok = one_call(c, 1.0, 0.2, -3.0, 1.0, 100 + i, 0); okn += ok; n++;
        CHECK(ok, "random code %s: %d lines '%s'", c, res.n, res.n ? res.r[0].text : "");
    }
    printf("  selcal codes: %d / %d\n", okn, n);
}
static void t_selcal_tol(void)
{
    static const double T1[3] = { 0.8, 1.0, 1.2 }, G[3] = { 0.1, 0.2, 0.3 }, FS[3] = { 0.985, 1.0, 1.015 };
    int okn = 0, n = 0;
    for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) for (int f = 0; f < 3; f++) {
        int ok = one_call("ARBS", T1[a], G[b], -3.0, FS[f], 7 + a * 9 + b * 3 + f, 0); okn += ok; n++;
        CHECK(ok, "tones %.1f s gap %.1f s freq x%.3f: %d lines '%s'", T1[a], G[b], FS[f], res.n, res.n ? res.r[0].text : "");
        ok = one_call("HJKL", T1[a], G[b], -3.0, FS[f], 70 + a * 9 + b * 3 + f, 0); okn += ok; n++;
        CHECK(ok, "HJ-KL tones %.1f s gap %.1f s freq x%.3f: %d lines", T1[a], G[b], FS[f], res.n);
    }
    printf("  selcal timing / frequency tolerance: %d / %d\n", okn, n);
}
static void t_selcal_hard(void)               /* each tone at -10 dB in 2500 Hz: 8 of 10 (50 % point about -11 dB, sweep) */
{
    th_rng_t r; th_seed(&r, 77); int okn = 0;
    for (int i = 0; i < 10; i++) { char c[5]; rand_code(&r, c); okn += one_call(c, 1.0, 0.2, -10.0, 1.0, 500 + i, 0); }
    printf("  selcal at -10 dB per tone: %d / 10\n", okn);
    CHECK(okn >= 8, "hard: %d of 10", okn);
}
static void t_selcal_sweep(void)
{
    for (double snr = -20.0; snr <= -8.0; snr += 2.0) {
        th_rng_t r; th_seed(&r, 9); int okn = 0;
        for (int i = 0; i < 20; i++) { char c[5]; rand_code(&r, c); okn += one_call(c, 1.0, 0.2, snr, 1.0, 900 + i, 0); }
        printf("sweep selcal %+.0f dB: %d / 20\n", snr, okn);
    }
}
/* speech-like: a glottal pulse train (pitch 90..240 Hz gliding) through three moving formants, syllables 150-300 ms */
static void add_speech(th_scene_t *s, double t0, double t1, double amp, th_rng_t *r)
{
    double f1 = 500, f2 = 1500, f3 = 2500, ph = 0, y[3][2] = { { 0 } };
    uint32_t a = (uint32_t)(t0 * s->fs), b = (uint32_t)(t1 * s->fs);
    double syl = 0, on = 1, pitch = 120;
    for (uint32_t i = a; i < b && i < s->n; i++) {
        double t = i / s->fs, x;
        if (t >= syl) { syl = t + 0.15 + 0.15 * th_uniform(r); on = th_uniform(r) < 0.75; pitch = 90 + 150 * th_uniform(r);
                        f1 = 300 + 600 * th_uniform(r); f2 = 900 + 1500 * th_uniform(r); f3 = 2200 + 800 * th_uniform(r); }
        pitch *= 1.0 + 0.00003 * (th_uniform(r) - 0.5) * 8;
        ph += pitch / s->fs;
        x = (ph >= 1.0) ? (ph -= 1.0, 1.0) : 0.0;
        x = on ? x : 0.02 * th_gauss(r);
        double fr[3] = { f1, f2, f3 }, out = 0;
        for (int k = 0; k < 3; k++) {                         /* two-pole resonators, 80 Hz bandwidth */
            double rr = exp(-M_PI * 80 / s->fs), w = 2 * M_PI * fr[k] / s->fs;
            double v = x + 2 * rr * cos(w) * y[k][0] - rr * rr * y[k][1];
            y[k][1] = y[k][0]; y[k][0] = v; out += v / (k + 1);
        }
        s->x[i] += (float)(amp * out);
    }
}
static void t_selcal_false(void)
{
    th_scene_t s; th_rng_t r; th_seed(&r, 4242);
    th_scene_init(&s, 8000.0, 120.0, 0, 1000.0); th_scene_noise(&s, &r);
    run_audio(&digi_xmode_selcal, &s, 0, 0); th_scene_free(&s);
    CHECK(res.n == 0, "noise 120 s: %d calls ('%s')", res.n, res.n ? res.r[0].text : "");
    th_scene_init(&s, 8000.0, 120.0, 0, 300.0); add_speech(&s, 0.5, 119.5, 2000.0, &r); th_scene_noise(&s, &r);
    run_audio(&digi_xmode_selcal, &s, 0, 0); th_scene_free(&s);
    CHECK(res.n == 0, "speech-like 120 s: %d calls ('%s')", res.n, res.n ? res.r[0].text : "");
    /* half a call only; a pair held 5 s; four tones at once; the same pair twice */
    th_scene_init(&s, 8000.0, 30.0, 0, 1000.0);
    { double a = th_amp(&s, 0.0);
      th_scene_add_tone(&s, SF[0], a, 1.0, 2.0); th_scene_add_tone(&s, SF[5], a, 1.0, 2.0);
      th_scene_add_tone(&s, SF[2], a, 6.0, 11.0); th_scene_add_tone(&s, SF[9], a, 6.0, 11.0);
      th_scene_add_tone(&s, SF[2], a, 11.2, 12.2); th_scene_add_tone(&s, SF[3], a, 11.2, 12.2);
      for (int k = 0; k < 4; k++) th_scene_add_tone(&s, SF[4 * k + 1], a, 15.0, 17.2);
      th_scene_add_tone(&s, SF[6], a, 20.0, 21.0); th_scene_add_tone(&s, SF[7], a, 20.0, 21.0);
      th_scene_add_tone(&s, SF[6], a, 21.2, 22.2); th_scene_add_tone(&s, SF[7], a, 21.2, 22.2); }
    th_scene_noise(&s, &r);
    run_audio(&digi_xmode_selcal, &s, 0, 0); th_scene_free(&s);
    CHECK(res.n == 0, "no-call patterns: %d calls ('%s')", res.n, res.n ? res.r[0].text : "");
}
/* independent check of the test signal: a 1 s DFT per half at every table tone (not the decoder's filters) */
static void t_selcal_xcheck(void)
{
    th_scene_t s; th_rng_t r; th_seed(&r, 1); int bad = 0;
    for (int i = 0; i < 20; i++) {
        char c[5]; rand_code(&r, c);
        th_scene_init(&s, 8000.0, 6.0, 0, 1000.0); add_call(&s, c, 2.0, 1.0, 0.2, 0.0, 1.0); th_scene_noise(&s, &r);
        for (int h = 0; h < 2; h++) {
            double p[16]; int i1 = 0, i2 = 1;
            uint32_t a = (uint32_t)((2.0 + 1.2 * h) * 8000), n = 8000;
            for (int k = 0; k < 16; k++) {
                double re = 0, im = 0;
                for (uint32_t j = 0; j < n; j++) { double w = 2 * M_PI * SF[k] * (a + j) / 8000.0; re += s.x[a + j] * cos(w); im += s.x[a + j] * sin(w); }
                p[k] = re * re + im * im;
            }
            for (int k = 0; k < 16; k++) if (p[k] > p[i1]) i1 = k;
            if (i2 == i1) i2 = 0;
            for (int k = 0; k < 16; k++) if (k != i1 && p[k] > p[i2]) i2 = k;
            char x0 = SL[i1 < i2 ? i1 : i2], x1 = SL[i1 < i2 ? i2 : i1];
            if (x0 != c[2 * h] || x1 != c[2 * h + 1]) bad++;
        }
        run_audio(&digi_xmode_selcal, &s, 0, 0); th_scene_free(&s);
        char want[16]; snprintf(want, sizeof want, "SELCAL %c%c-%c%c", c[0], c[1], c[2], c[3]);
        if (res.n != 1 || strcmp(res.r[0].text, want)) bad++;
    }
    CHECK(bad == 0, "independent DFT classifier / decoder disagree %d times", bad);
}
static void t_selcal_cpu(void)
{
    th_scene_t s; th_rng_t r; double cpu; th_seed(&r, 2);
    th_scene_init(&s, 8000.0, 60.0, 0, 1000.0); th_scene_noise(&s, &r);
    run_audio(&digi_xmode_selcal, &s, 0, &cpu); th_scene_free(&s);
    printf("  selcal: %.1f ms host CPU per s of audio, state %u bytes\n", cpu * 1000.0 / 60.0, digi_xmode_selcal.state_bytes);
}

/* ------------------------------------------------------------------------------------------------- ALE 2G */
extern const digi_xmode_t digi_xmode_ale;
uint32_t ale_golay_check(uint32_t d);
/* the test's own Golay encoder: polynomial long division (generator 0xAE3 = x^11+x^9+x^7+x^6+x^5+x+1), even parity as LSB */
static uint32_t t_golay(uint32_t d)
{
    uint32_t r = d << 11;                                         /* d(x) x^11 */
    for (int i = 22; i >= 11; i--) if (r & (1u << i)) r ^= 0xAE3u << (i - 11);
    uint32_t w = __builtin_popcount(d) + __builtin_popcount(r);
    return (r << 1) | (w & 1u);
}
enum { A_DATA = 0, A_THRU, A_TO, A_TWAS, A_FROM, A_TIS, A_CMD, A_REP };
static uint32_t aw(int pre, const char *c) { return (uint32_t)pre << 21 | (uint32_t)c[0] << 14 | (uint32_t)c[1] << 7 | (uint32_t)c[2]; }
/* words -> 8-FSK continuous phase at 8 kS/s; tone k = 750 + 250 k + df */
static void add_ale(th_scene_t *s, const uint32_t *w, int nw, double t0, double snr, double df, th_rng_t *r, int flips)
{
    double a = th_amp(s, snr), ph = 0;
    uint32_t pos = (uint32_t)(t0 * 8000.0);
    for (int i = 0; i < nw; i++) {
        uint32_t A = w[i] >> 12, B = w[i] & 0xFFFu, Ac = A << 12 | t_golay(A), Bc = (B << 12 | t_golay(B)) ^ 0xFFFu;
        uint8_t b49[49], b[147];
        for (int j = 0; j < 24; j++) { b49[2 * j] = (Ac >> (23 - j)) & 1u; b49[2 * j + 1] = (Bc >> (23 - j)) & 1u; }
        b49[48] = 0;
        for (int j = 0; j < 147; j++) b[j] = b49[j % 49];
        for (int f = 0; f < flips; f++) { int j = (int)(th_uniform(r) * 147); b[j] ^= 1; }   /* channel bit errors */
        for (int k = 0; k < 49; k++) {
            int tone = b[3 * k] << 2 | b[3 * k + 1] << 1 | b[3 * k + 2];
            double f = 750.0 + 250.0 * tone + df;
            for (int n = 0; n < 64; n++, pos++) { ph += 2 * M_PI * f / 8000.0; if (pos < s->n) s->x[pos] += (float)(a * sin(ph)); }
        }
    }
}
static int ale_run(const uint32_t *w, int nw, double snr, double df, uint64_t seed, int flips, double t0)
{
    th_scene_t s; th_rng_t r; th_seed(&r, seed);
    th_scene_init(&s, 8000.0, t0 + nw * 0.392 + 2.5, 0, 1000.0);
    add_ale(&s, w, nw, t0, snr, df, &r, flips);
    th_scene_noise(&s, &r);
    run_audio(&digi_xmode_ale, &s, 0, 0);
    th_scene_free(&s);
    return res.n;
}
static uint32_t W_SOUND[8], W_CALL[9], W_AMD[6];
static void ale_msgs(void)
{
    for (int k = 0; k < 2; k++) { W_SOUND[4 * k] = aw(A_TWAS, "SQ6"); W_SOUND[4 * k + 1] = aw(A_DATA, "EMM"); W_SOUND[4 * k + 2] = aw(A_REP, "SQ6"); W_SOUND[4 * k + 3] = aw(A_DATA, "EMM"); }
    for (int k = 0; k < 6; k++) W_CALL[k] = aw(A_TO, "ABC");
    W_CALL[6] = aw(A_TO, "ABC"); W_CALL[7] = aw(A_TIS, "XY1"); W_CALL[8] = aw(A_DATA, "2@@");
    W_AMD[0] = aw(A_TO, "ABC"); W_AMD[1] = aw(A_CMD, "AMD"); W_AMD[2] = aw(A_DATA, " HE"); W_AMD[3] = aw(A_DATA, "LLO"); W_AMD[4] = aw(A_TIS, "XYZ"); W_AMD[5] = aw(A_TIS, "XYZ");
}
static const char *const A_WANT[3] = { "ALE TWAS SQ6EMM", "ALE TO ABC TIS XY12", "ALE TO ABC CMD AMD HELLO TIS XYZ" };
static int ale_case(int m, double snr, double df, uint64_t seed, int flips, int verbose)
{
    const uint32_t *w = m == 0 ? W_SOUND : m == 1 ? W_CALL : W_AMD; int nw = m == 0 ? 8 : m == 1 ? 9 : 6;
    ale_run(w, nw, snr, df, seed, flips, 1.0 + 0.0137 * (seed % 17));
    if (verbose) for (int i = 0; i < res.n; i++) printf("    '%s' snr %.1f q %d words %d\n", res.r[i].text, res.r[i].snr_db, res.r[i].quality, (int)res.r[i].aux);
    return res.n == 1 && !strcmp(res.r[0].text, A_WANT[m]);
}
static void t_ale_golay(void)
{
    /* gr-ale (GPL-3, LinuxALE heritage) decode_ff_impl.cc encode_table[] starts 0x000, 0x5C7, 0xB8D */
    CHECK(ale_golay_check(0) == 0 && ale_golay_check(1) == 0x5C7 && ale_golay_check(2) == 0xB8D, "golay table %03X %03X", ale_golay_check(1), ale_golay_check(2));
    int bad = 0;
    for (uint32_t d = 0; d < 4096; d++) if (ale_golay_check(d) != t_golay(d)) bad++;
    CHECK(bad == 0, "decoder / test Golay encoders differ for %d words", bad);
    int dmin = 24;                                                /* minimum distance 8 */
    for (uint32_t d = 1; d < 4096; d++) { int w = __builtin_popcount(d) + __builtin_popcount(t_golay(d)); if (w < dmin) dmin = w; }
    CHECK(dmin == 8, "Golay(24,12) minimum weight %d", dmin);
}
static void t_ale_msgs(void)
{
    int okn = 0, n = 0;
    ale_msgs();
    for (int m = 0; m < 3; m++) for (int k = 0; k < 4; k++) {
        double df = (k - 1.5) * 8.0;                              /* +-12 Hz mistuning */
        int ok = ale_case(m, 0.0, df, 20 + 7 * m + k, 0, 0); okn += ok; n++;
        if (!ok) ale_case(m, 0.0, df, 20 + 7 * m + k, 0, 1);
        CHECK(ok, "ALE %s (df %+.0f Hz): %d lines '%s'", A_WANT[m], df, res.n, res.n ? res.r[0].text : "");
    }
    for (int m = 0; m < 3; m++) {                                 /* 6 random channel bit errors per word: voting + Golay */
        int ok = ale_case(m, 10.0, 0.0, 300 + m, 6, 0); okn += ok; n++;
        CHECK(ok, "ALE %s with bit errors: %d lines '%s'", A_WANT[m], res.n, res.n ? res.r[0].text : "");
    }
    printf("  ale messages: %d / %d\n", okn, n);
}
static void t_ale_hard(void)                                      /* -4 dB in 2500 Hz: 8 of 10 whole frames (sweep: 40 % at -6 dB) */
{
    int okn = 0; ale_msgs();
    for (int k = 0; k < 10; k++) okn += ale_case(k % 3, -4.0, 0.0, 700 + k, 0, 0);
    printf("  ale at -4 dB: %d / 10\n", okn);
    CHECK(okn >= 8, "ale hard: %d of 10", okn);
}
static void t_ale_sweep(void)
{
    ale_msgs();
    for (double snr = -14.0; snr <= -2.0; snr += 2.0) {
        int okn = 0;
        for (int k = 0; k < 15; k++) okn += ale_case(k % 3, snr, 0.0, 900 + k, 0, 0);
        printf("sweep ale %+.0f dB: %d / 15\n", snr, okn);
    }
}
static void t_ale_false(void)
{
    th_scene_t s; th_rng_t r; th_seed(&r, 31337);
    th_scene_init(&s, 8000.0, 180.0, 0, 1000.0); th_scene_noise(&s, &r);
    run_audio(&digi_xmode_ale, &s, 0, 0); th_scene_free(&s);
    CHECK(res.n == 0, "ale on noise 180 s: %d lines ('%s')", res.n, res.n ? res.r[0].text : "");
    th_scene_init(&s, 8000.0, 120.0, 0, 300.0); add_speech(&s, 0.5, 119.5, 2000.0, &r); th_scene_noise(&s, &r);
    run_audio(&digi_xmode_ale, &s, 0, 0); th_scene_free(&s);
    CHECK(res.n == 0, "ale on speech-like 120 s: %d lines ('%s')", res.n, res.n ? res.r[0].text : "");
}
static void t_ale_cpu(void)
{
    th_scene_t s; th_rng_t r; double cpu; th_seed(&r, 5);
    th_scene_init(&s, 8000.0, 60.0, 0, 1000.0); th_scene_noise(&s, &r);
    run_audio(&digi_xmode_ale, &s, 0, &cpu); th_scene_free(&s);
    printf("  ale: %.1f ms host CPU per s of audio, state %u bytes\n", cpu * 1000.0 / 60.0, digi_xmode_ale.state_bytes);
}

/* ------------------------------------------------------------------------------------------------- HFDL building blocks */
void hfdl_conv_encode(const uint8_t *in, uint32_t n, uint8_t *out);
uint32_t hfdl_viterbi_work(uint32_t n);
int32_t hfdl_viterbi(const int16_t *soft, uint32_t n, int end_zero, uint8_t *out, void *work, uint32_t work_bytes);
static void t_hfdl_viterbi(void)
{
    enum { N = 1000 };
    static uint8_t in[N + 6], cw[2 * (N + 6)], out[N + 6]; static int16_t soft[2 * (N + 6)];
    static uint8_t work[(N + 6) * 64 + 1024] __attribute__((aligned(8)));
    th_rng_t r; th_seed(&r, 99);
    /* known vector: a single 1 gives the generator taps 133 / 171 octal interleaved */
    memset(in, 0, sizeof in); in[0] = 1; hfdl_conv_encode(in, 7, cw);
    /* taps 133 / 171 octal with the newest bit as the LSB of the register (so the impulse response is the taps LSB first);
     * NOT yet checked against dumphfdl / ARINC 635 (the reference could not be fetched): the opposite tap order is a one-line change */
    { static const uint8_t g0[7] = { 1, 1, 0, 1, 1, 0, 1 }, g1[7] = { 1, 0, 0, 1, 1, 1, 1 }; int ok = 1;
      for (int i = 0; i < 7; i++) ok &= cw[2 * i] == g0[i] && cw[2 * i + 1] == g1[i];
      CHECK(ok, "impulse response of the K=7 code"); }
    for (int snr = 0; snr < 3; snr++) {
        double ebn0 = 2.0 + 1.5 * snr, sig = sqrt(1.0 / (2.0 * 0.5 * pow(10.0, ebn0 / 10.0)));   /* rate 1/2, unit energy per coded bit */
        long err = 0, raw = 0, bits = 0;
        for (int blk = 0; blk < 20; blk++) {
            for (int i = 0; i < N; i++) in[i] = th_uniform(&r) < 0.5;
            for (int i = N; i < N + 6; i++) in[i] = 0;
            hfdl_conv_encode(in, N + 6, cw);
            for (int i = 0; i < 2 * (N + 6); i++) { double y = (cw[i] ? -1.0 : 1.0) + sig * th_gauss(&r); raw += (y < 0) != cw[i]; double q = y * 40.0; soft[i] = (int16_t)(q > 127 ? 127 : q < -127 ? -127 : q); }
            CHECK(hfdl_viterbi(soft, N + 6, 1, out, work, sizeof work) >= 0, "viterbi rc");
            for (int i = 0; i < N; i++) err += out[i] != in[i];
            bits += N;
        }
        printf("  hfdl viterbi Eb/N0 %.1f dB: coded-bit errors %.4f, decoded BER %.5f\n", ebn0, (double)raw / (2.0 * bits), (double)err / bits);
        if (ebn0 >= 4.9) CHECK((double)err / bits < 1e-3, "BER %.5f at %.1f dB", (double)err / bits, ebn0);
    }
}

int main(int argc, char **argv)
{
    if (only(argc, argv, "hfdl_viterbi")) t_hfdl_viterbi();
    if (only(argc, argv, "ale_golay")) t_ale_golay();
    if (only(argc, argv, "ale_msgs")) t_ale_msgs();
    if (only(argc, argv, "ale_hard")) t_ale_hard();
    if (only(argc, argv, "ale_false")) t_ale_false();
    if (only(argc, argv, "ale_cpu")) t_ale_cpu();
    if (only(argc, argv, "ale_sweep")) t_ale_sweep();
    if (only(argc, argv, "selcal_codes")) t_selcal_codes();
    if (only(argc, argv, "selcal_tol")) t_selcal_tol();
    if (only(argc, argv, "selcal_hard")) t_selcal_hard();
    if (only(argc, argv, "selcal_false")) t_selcal_false();
    if (only(argc, argv, "selcal_xcheck")) t_selcal_xcheck();
    if (only(argc, argv, "selcal_cpu")) t_selcal_cpu();
    if (only(argc, argv, "selcal_sweep")) t_selcal_sweep();
    return th_summary("test_hf");
}
