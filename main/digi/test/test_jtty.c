/* test_jtty.c - JTTY receiver (src/modes/jttydec.c, jttytbcc.c, jttymsg.c, digi_jtty.c).  Usage: test_jtty [name ...] (default: all
 * but the reference / fixture ones).  Host only.
 * Reference values come from WSJT-X v3.2.0-rc1 itself: the source-grammar vectors of lib/jtty/jtty_source_encoding.txt, the tones
 * sjtty prints (tools/ref/jttyref: the upstream encoder built in a container), and the decodes of rjtty (the upstream decoder) of
 * the same sjtty captures (main/digi/tools/jtty_xcheck.sh -> `test_jtty ref <dir>`).
 *   test_jtty ref <dir>       decode every <dir>/<name>.wav (12 kS/s, resampled to 8 kS/s) and compare with <dir>/<name>.ref
 *   test_jtty fixtures <dir>  as ref, and write <dir>/<name>.s16 (8 kS/s) + <name>.dec (ours) for the emulator fixtures */
#include <time.h>
#include <sys/stat.h>
#include <dirent.h>
#include "th.h"
#include "jttydec.h"

static int only(int argc, char **argv, const char *name)
{
    if (argc < 2) return strcmp(name, "ref") && strcmp(name, "fixtures") && strcmp(name, "emufix") && strcmp(name, "sweep");
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], name)) return 1;
    return 0;
}

/* ---- jtty_source_encoding.txt "Representative 34-bit vectors" */
static const struct { uint64_t w; const char *text; int t5, eom; } VEC[] = {
    { 0x026F78D41ull, "CQ K1ABC CQ", 0, 1 },
    { 0x20007B008ull, "599 123", 0, 0 },
    { 0x20007B009ull, "599 123", 0, 1 },
    { 0x2001BA019ull, "599 CA", 0, 1 },
    { 0x00B790D29ull, "599 05 NWT", 0, 1 },
    { 0x082C58029ull, "1D EMA", 0, 1 },
    { 0x204E42D39ull, "599 156 1749", 0, 1 },
    { 0x000000049ull, "AGN?", 0, 1 },
    { 0x04A198049ull, "FN42", 0, 1 },
    { 0x11395558Dull, "HELLO", 1, 1 },
};
static void t_codec(void)
{
    char t[64]; int t5, eom;
    for (unsigned i = 0; i < sizeof VEC / sizeof VEC[0]; i++) {
        int ok = jtty_unpack34(VEC[i].w, t, sizeof t, &t5, &eom);
        CHECK(ok && !strcmp(t, VEC[i].text) && t5 == VEC[i].t5 && eom == VEC[i].eom, "vector %09llx: ok %d '%s' t5 %d eom %d (want '%s')",
              (unsigned long long)VEC[i].w, ok, t, t5, eom, VEC[i].text);
    }
    CHECK(!jtty_unpack34(0x000000001ull, t, sizeof t, 0, 0), "all-zero grammar word taken");
    CHECK(!jtty_unpack34(0x026F78D41ull | 2u, t, sizeof t, 0, 0), "reserved bit set taken");
    CHECK(!jtty_unpack34((0x7ull << 6) | (2u << 2) | 1u, t, sizeof t, 0, 0), "STRUCT30 family 111 taken");
}

/* ---- tones: sjtty "CQ K1ABC CQ" 1500 0.3 0 0 384 1 99 (WSJT-X v3.2.0-rc1) */
static const char *SJTTY_CQ = "02230032131202032033023223100122300300333333201300310213223";
static void t_tones(void)
{
    uint8_t t[JTTY_NDATA]; char s[JTTY_NSYM + 1];
    for (int i = 0; i < JTTY_NSYNC; i++) s[i] = (char)('0' + jtty_sync13[i]);
    jtty_tbcc_encode(0x026F78D41ull, t);
    for (int i = 0; i < JTTY_NDATA; i++) s[JTTY_NSYNC + i] = (char)('0' + t[i]);
    s[JTTY_NSYM] = 0;
    CHECK(!strcmp(s, SJTTY_CQ), "tones\n  got  %s\n  want %s", s, SJTTY_CQ);
}

/* ---- TBCC on ideal / noisy per-tone correlations */
static uint64_t rnd_word(th_rng_t *r)
{
    for (;;) {                                           /* a valid TEXT5 word: 30 random bits, i2 = 3, reserved 0 */
        uint64_t top = (uint64_t)(th_uniform(r) * 1073741824.0);
        uint64_t w = (top << 4) | (3u << 2) | (th_uniform(r) < 0.5 ? 1u : 0u);
        if (w >> 2) return w;
    }
}
static void t_tbcc(void)
{
    static uint8_t ws[1 << 20];
    th_rng_t r; th_seed(&r, 7);
    CHECK(jtty_tbcc_ws_bytes() <= sizeof ws, "workspace %u", jtty_tbcc_ws_bytes());
    memset(ws, 0, sizeof ws);
    int good = 0, n = 40, rung1 = 0;
    for (int k = 0; k < n; k++) {
        uint64_t w = rnd_word(&r), got = 0; uint8_t t[JTTY_NDATA]; float zc[JTTY_NDATA][4][2], zh[JTTY_NDATA][4][2]; int rg;
        double sig = k < n / 2 ? 0.0 : 0.6;               /* half clean, half at a hard Es/N0 */
        jtty_tbcc_encode(w, t);
        for (int s = 0; s < JTTY_NDATA; s++) for (int q = 0; q < 4; q++) {
            zc[s][q][0] = (float)((q == t[s] ? 1.0 : 0.0) + sig * th_gauss(&r)); zc[s][q][1] = (float)(sig * th_gauss(&r));
            zh[s][q][0] = (float)sqrt(zc[s][q][0] * zc[s][q][0] + zc[s][q][1] * zc[s][q][1]); zh[s][q][1] = 0.0f;
        }
        if (jtty_tbcc_decode((jtty_tbcc_ws_t *)ws, (const float (*)[4][2])zc, (const float (*)[4][2])zh, &got, &rg, 0) == 1 && got == w) good++;
        if (k < n / 2) { CHECK(got == w && rg == 1, "clean word %d: %09llx -> %09llx rung %d", k, (unsigned long long)w, (unsigned long long)got, rg); rung1++; }
    }
    CHECK(good >= n / 2 + n / 4, "TBCC decoded %d of %d", good, n);
    printf("tbcc: %d of %d decoded (half at sigma 0.6)\n", good, n);
    {   /* pure noise: every rung runs, nothing may be accepted (CRC + reserved bit + the all-zero sentinel); host time */
        int fa = 0; clock_t c0 = clock(); float zc[JTTY_NDATA][4][2], zh[JTTY_NDATA][4][2];
        for (int k = 0; k < 50; k++) {
            uint64_t got; int rg;
            for (int s = 0; s < JTTY_NDATA; s++) for (int q = 0; q < 4; q++) {
                zc[s][q][0] = (float)th_gauss(&r); zc[s][q][1] = (float)th_gauss(&r);
                zh[s][q][0] = sqrtf(zc[s][q][0] * zc[s][q][0] + zc[s][q][1] * zc[s][q][1]); zh[s][q][1] = 0.0f;
            }
            fa += jtty_tbcc_decode((jtty_tbcc_ws_t *)ws, (const float (*)[4][2])zc, (const float (*)[4][2])zh, &got, &rg, 0);
        }
        printf("tbcc: noise: %d of 50 accepted, host %.2f ms a decode (4 rungs)\n", fa, 1000.0 * (double)(clock() - c0) / CLOCKS_PER_SEC / 50);
        CHECK(fa <= 1, "noise accepted %d of 50", fa);
    }
}

/* ---- our own transmitter for the end-to-end tests (gen_jttywave at 8 kS/s, nsps 256, BT 2) */
static double gpulse(double b, double t) { double c = M_PI * sqrt(2.0 / log(2.0)); return 0.5 * (erf(c * b * (t + 0.5)) - erf(c * b * (t - 0.5))); }
static void add_jtty(float *x, uint32_t nx, const uint64_t *words, int nw, double f0, double t0, double amp)
{
    const int nsps = JTTY_NSPS8, nsym = nw * JTTY_NSYM;
    int *tones = malloc(sizeof(int) * nsym);
    double *dphi = calloc((size_t)(nsym + 2) * nsps, sizeof(double)), *pulse = malloc(sizeof(double) * 3 * nsps), ph = 0.0;
    for (int f = 0; f < nw; f++) {
        uint8_t t[JTTY_NDATA];
        jtty_tbcc_encode(words[f], t);
        for (int i = 0; i < JTTY_NSYNC; i++) tones[f * JTTY_NSYM + i] = jtty_sync13[i];
        for (int i = 0; i < JTTY_NDATA; i++) tones[f * JTTY_NSYM + JTTY_NSYNC + i] = t[i];
    }
    for (int i = 1; i <= 3 * nsps; i++) pulse[i - 1] = gpulse(2.0, (i - 1.5 * nsps) / nsps);
    double pk = 2 * M_PI / nsps;
    for (int j = 0; j < nsym; j++) for (int i = 0; i < 3 * nsps; i++) dphi[j * nsps + i] += pk * pulse[i] * tones[j];
    for (int i = 0; i < 2 * nsps; i++) dphi[i] += pk * tones[0] * pulse[nsps + i];
    for (int i = 0; i < 2 * nsps; i++) dphi[nsym * nsps + i] += pk * tones[nsym - 1] * pulse[i];
    uint32_t s0 = (uint32_t)(t0 * 8000.0 + 0.5);
    int nr = nsps / 8;
    for (int k = 0; k < nsym * nsps; k++) {
        double a = amp;
        if (k < nr) a *= (1 - cos(2 * M_PI * k / (2.0 * nr))) / 2;
        if (k >= nsym * nsps - nr) a *= (1 + cos(2 * M_PI * (k - (nsym * nsps - nr)) / (2.0 * nr))) / 2;
        if (s0 + k < nx) x[s0 + k] += (float)(a * sin(ph));
        ph = fmod(ph + dphi[nsps + k] + 2 * M_PI * f0 / 8000.0, 2 * M_PI);
    }
    free(tones); free(dphi); free(pulse);
}

/* ---- the receiver on a buffer */
typedef struct { char text[96]; float f, snr, t; int nfr, complete; } line_t;
typedef struct { line_t l[64]; int n; } lines_t;
static void on_line(void *u, const char *text, float f, float snr, float t, int nfr, int complete)
{
    lines_t *L = (lines_t *)u;
    if (L->n < 64) { line_t *l = &L->l[L->n++]; snprintf(l->text, sizeof l->text, "%s", text); l->f = f; l->snr = snr; l->t = t; l->nfr = nfr; l->complete = complete; }
}
static void *rxmem;
static double run_rx(const int16_t *pcm, uint32_t n, lines_t *L, float f0, int *nsteps)
{
    jtty_cfg_t c; memset(&c, 0, sizeof c);
    c.f0 = f0; c.on_line = on_line; c.user = L;
    if (!rxmem) rxmem = malloc(jtty_rx_bytes());
    memset(L, 0, sizeof *L);
    jtty_rx_t *rx = (jtty_rx_t *)rxmem;
    CHECK(jtty_rx_init(rx, &c) == 0, "init");
    double cpu = 0.0; int ns = 0;
    uint32_t next = JTTY_CHUNKD;
    for (uint32_t i = 0; i < n; i += 400) {
        uint32_t k = n - i < 400 ? n - i : 400;
        jtty_rx_feed(rx, pcm + i, k);
        while (jtty_rx_pos(rx) >= next) {
            clock_t a = clock();
            jtty_rx_step(rx, next, 0);
            cpu += (double)(clock() - a) / CLOCKS_PER_SEC; ns++;
            next += JTTY_STEPD;
        }
    }
    jtty_rx_flush(rx);
    if (nsteps) *nsteps = ns;
    return cpu;
}
static int16_t *to_s16(const float *x, uint32_t n)
{
    int16_t *o = malloc(n * sizeof *o);
    for (uint32_t i = 0; i < n; i++) { double v = x[i] * 32767.0; o[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : lrint(v)); }
    return o;
}
static int has_line(const lines_t *L, const char *t, int complete)
{
    for (int i = 0; i < L->n; i++) if (!strcmp(L->l[i].text, t) && (complete < 0 || L->l[i].complete == complete)) return i;
    return -1;
}
/* noise of RMS sigma; amplitude of a sine for snr_db in 2500 Hz (8 kS/s) */
static double noise_sigma = 0.05;
static double amp_for(double snr_db) { return sqrt(2.0 * noise_sigma * noise_sigma * 2500.0 / 4000.0 * pow(10.0, snr_db / 10.0)); }
static float *scene(uint32_t n, th_rng_t *r, int noise)
{
    float *x = calloc(n, sizeof *x);
    if (noise) for (uint32_t i = 0; i < n; i++) x[i] = (float)(noise_sigma * th_gauss(r));
    return x;
}

static void t_e2e(void)
{
    th_rng_t r; th_seed(&r, 11);
    const uint32_t n = 8000u * 12u;
    float *x = scene(n, &r, 1);
    const uint64_t m1[2] = { 0x026F78D40ull, 0x20007B009ull };   /* "CQ K1ABC CQ" (more) + "599 123" (EOM) */
    const uint64_t m2[1] = { 0x11395558Dull };                  /* TEXT5 "HELLO" (EOM) */
    const uint64_t m3[1] = { 0x082C58029ull };                  /* "1D EMA" */
    add_jtty(x, n, m1, 2, 1500.0, 1.3, amp_for(-5.0));
    add_jtty(x, n, m2, 1, 1300.0, 2.05, amp_for(-8.0));
    add_jtty(x, n, m3, 1, 1700.0, 6.4, amp_for(-10.0));
    int16_t *pcm = to_s16(x, n);
    lines_t L; int ns;
    double cpu = run_rx(pcm, n, &L, 1500.0f, &ns);
    for (int i = 0; i < L.n; i++) printf("  line '%s' f %.1f snr %.1f t %.3f frames %d complete %d\n", L.l[i].text, L.l[i].f, L.l[i].snr, L.l[i].t, L.l[i].nfr, L.l[i].complete);
    int a = has_line(&L, "CQ K1ABC CQ 599 123", 1), b = has_line(&L, "HELLO", 1), c = has_line(&L, "1D EMA", 1);
    CHECK(a >= 0, "CQ K1ABC CQ 599 123 missing");
    CHECK(b >= 0, "HELLO missing");
    CHECK(c >= 0, "1D EMA missing");
    if (a >= 0) CHECK(fabsf(L.l[a].f - 1500.0f) < 1.5f && fabsf(L.l[a].t - 1.3f) < 0.02f && fabsf(L.l[a].snr + 5.0f) < 2.5f, "CQ: f %.2f t %.3f snr %.1f", L.l[a].f, L.l[a].t, L.l[a].snr);
    if (b >= 0) CHECK(fabsf(L.l[b].f - 1300.0f) < 1.5f && fabsf(L.l[b].t - 2.05f) < 0.02f, "HELLO: f %.2f t %.3f", L.l[b].f, L.l[b].t);
    CHECK(L.n == 3, "%d lines", L.n);
    printf("e2e: %d steps, host CPU %.1f ms a step\n", ns, 1000.0 * cpu / ns);
    free(x); free(pcm);
}

static void t_noise(void)
{
    th_rng_t r; th_seed(&r, 23);
    const uint32_t n = 8000u * 120u;
    float *x = scene(n, &r, 1);
    int16_t *pcm = to_s16(x, n);
    lines_t L; int ns;
    run_rx(pcm, n, &L, 1500.0f, &ns);
    for (int i = 0; i < L.n; i++) printf("  false '%s' f %.1f\n", L.l[i].text, L.l[i].f);
    CHECK(L.n == 0, "%d false decodes in 120 s of noise", L.n);
    free(x); free(pcm);
}

/* hard SNR: 20 single-frame transmissions per SNR (fresh noise each) */
static void t_hard(void)
{
    th_rng_t r; th_seed(&r, 31);
    const double snrs[] = { -12.0, -15.0, -17.0 };
    const int need[] = { 20, 14, 0 };
    for (unsigned s = 0; s < 3; s++) {
        int got = 0;
        for (int k = 0; k < 20; k++) {
            const uint32_t n = 8000u * 5u;
            float *x = scene(n, &r, 1);
            const uint64_t w[1] = { 0x026F78D41ull };
            add_jtty(x, n, w, 1, 1500.0 + 4.0 * th_uniform(&r) - 2.0, 0.3 + 0.2 * th_uniform(&r), amp_for(snrs[s]));
            int16_t *pcm = to_s16(x, n);
            lines_t L;
            run_rx(pcm, n, &L, 1500.0f, 0);
            got += has_line(&L, "CQ K1ABC CQ", 1) >= 0;
            free(x); free(pcm);
        }
        printf("hard: SNR %.0f dB: %d / 20\n", snrs[s], got);
        CHECK(got >= need[s], "SNR %.0f: %d / 20 (need %d)", snrs[s], got, need[s]);
    }
}

/* ---- the period-engine glue (digi_jtty.c): arena, a 472 ms step, results with the UTC of the message start */
static void t_pdec(void)
{
    th_rng_t r; th_seed(&r, 41);
    const uint32_t n = 8000u * 23u;
    float *x = scene(n, &r, 1);
    const uint64_t m1[2] = { 0x026F78D40ull, 0x20007B009ull };
    const uint64_t n28 = 0x026F78D41ull >> 6;                       /* K1ABC: "TU NOW K1ABC" = i2 1, n2 1 */
    const uint64_t m3[4] = { (n28 << 6) | (1u << 4) | (1u << 2), 0x204E42D38ull, 0x082C58028ull, 0x026F78D41ull };
    add_jtty(x, n, m3, 4, 1500.0, 13.0, amp_for(-6.0));
    const uint64_t m2[3] = { 0x11395558Cull, 0x11395558Cull, 0x11395558Dull };   /* HELLOHELLOHELLO: 3 frames */
    add_jtty(x, n, m1, 2, 1495.0, 2.2, amp_for(-8.0));
    add_jtty(x, n, m2, 3, 1650.0, 5.0, amp_for(-6.0));
    int16_t *pcm = to_s16(x, n);
    static digi_pdec_t d;
    static th_results_t res;
    uint32_t bytes = DIGI_JTTY_ARENA_MIN;
    void *arena = malloc(bytes);
    digi_pcfg_t c; memset(&c, 0, sizeof c);
    c.on_result = th_collect; c.user = &res;
    memset(&res, 0, sizeof res);
    printf("pdec: receiver %u bytes (priv), arena %u\n", digi_jtty_priv_bytes(), bytes);
    int rc = digi_jtty_init(&d, &c, arena, bytes);
    CHECK(rc == 0, "digi_jtty_init %d", rc);
    CHECK(digi_jtty_init(&d, &c, arena, bytes - 100u * 1024u) != 0, "a too small arena taken");
    rc = digi_jtty_init(&d, &c, arena, bytes);
    printf("pdec: arena used %u of %u\n", digi_pdec_stats(&d)->arena_used, bytes);
    digi_pdec_set_time(&d, 12u * 3600000u + 1000u);                /* 12:00:01.000 */
    for (uint32_t i = 0; i < n; i += 400) {
        digi_pdec_feed(&d, pcm + i, n - i < 400 ? n - i : 400);
        for (int k = 0; k < 4; k++) digi_pdec_step(&d, 20000);
    }
    for (int k = 0; k < 200 && digi_pdec_step(&d, 20000) != DIGI_IDLE; k++) { }
    for (int i = 0; i < res.n; i++)
        printf("  result '%s' t_ms %u f %.1f snr %.1f q %d aux %d frames %d\n", res.r[i].text, res.r[i].t_ms, res.r[i].freq_hz, res.r[i].snr_db,
               res.r[i].quality, (int)res.r[i].aux, res.r[i].flags);
    int a = th_find(&res, "CQ K1ABC CQ 599 123"), b = th_find(&res, "HELLOHELLOHELLO");
    CHECK(a >= 0 && b >= 0, "results missing (%d %d)", a, b);
    if (a >= 0) CHECK(abs((int)res.r[a].t_ms - (int)(12u * 3600000u + 1000u + 2200u)) <= 20 && res.r[a].quality == 100 && res.r[a].mode == DIGI_JTTY,
                      "CQ t_ms %u q %d", res.r[a].t_ms, res.r[a].quality);
    if (b >= 0) CHECK(abs((int)res.r[b].t_ms - (int)(12u * 3600000u + 1000u + 5000u)) <= 20 && res.r[b].flags == 3, "HELLO t_ms %u frames %d", res.r[b].t_ms, res.r[b].flags);
    const digi_pstats_t *st = digi_pdec_stats(&d);
    printf("pdec: periods %u skipped %u aborted %u stack peak %u, last decode %u polls\n", st->periods, st->skipped, st->aborted, st->stack_peak, st->last_polls);
    CHECK(st->skipped == 0 && st->aborted == 0 && st->stack_faults == 0 && st->guard_faults == 0, "engine stats");
    {   /* "TU NOW K1ABC 599 156 1749 1D EMA CQ K1ABC CQ" (44 characters): two results, the second aux 1 */
        int c3 = -1;
        for (int i = 0; i + 1 < res.n; i++)
            if (!strncmp(res.r[i].text, "TU NOW K1ABC", 12) && res.r[i + 1].aux == 1) {
                char j[96]; snprintf(j, sizeof j, "%s %s", res.r[i].text, res.r[i + 1].text);
                if (!strcmp(j, "TU NOW K1ABC 599 156 1749 1D EMA CQ K1ABC CQ") && strlen(res.r[i].text) <= 39) c3 = i;
            }
        CHECK(c3 >= 0 && res.r[c3].flags == 4, "the long message in two results");
    }
    CHECK(res.n == 4, "%d results", res.n);
    CHECK(digi_jtty_lost(&d) == 0, "lost steps %u", digi_jtty_lost(&d));
    {   /* a starved engine (step() every 0.5 s, 2 ms of budget): the engine drops captures, the receiver runs the missed search
         * steps from its history - the same results, no step lost */
        static th_results_t res2;
        uint32_t polls = 0;
        memset(&res2, 0, sizeof res2);
        c.user = &res2;
        CHECK(digi_jtty_init(&d, &c, arena, bytes) == 0, "re-init");
        digi_pdec_set_time(&d, 12u * 3600000u + 1000u);
        for (uint32_t i = 0; i < n; i += 400) {
            digi_pdec_feed(&d, pcm + i, n - i < 400 ? n - i : 400);
            if ((i / 400u) % 10u == 9u) for (int k = 0; k < 40; k++) { digi_pdec_step(&d, 2000); polls++; }
        }
        for (int k = 0; k < 4000 && digi_pdec_step(&d, 2000) != DIGI_IDLE; k++) { }
        for (int i = 0; i < res.n; i++) CHECK(th_find(&res2, res.r[i].text) >= 0, "starved: '%s' missing", res.r[i].text);
        printf("pdec: starved: %d results, skipped %u, lost %u\n", res2.n, digi_pdec_stats(&d)->skipped, digi_jtty_lost(&d));
        CHECK(res2.n == res.n && digi_jtty_lost(&d) == 0, "starved: %d results, lost %u", res2.n, digi_jtty_lost(&d));
    }
    free(arena); free(x); free(pcm);
}

/* ---- WSJT-X captures (sjtty) and their rjtty decodes */
static float *resample_12k_8k(const int16_t *x, uint32_t n, uint32_t *nout)
{
    /* up 2, low pass at 3.6 kHz (24 kS/s, 241-tap Blackman sinc), down 3 */
    enum { NT = 241 };
    static double h[NT]; static int init;
    if (!init) {
        double s = 0;
        for (int i = 0; i < NT; i++) {
            double t = i - (NT - 1) / 2.0, w = 0.42 - 0.5 * cos(2 * M_PI * i / (NT - 1)) + 0.08 * cos(4 * M_PI * i / (NT - 1));
            double a = 2 * M_PI * 3600.0 / 24000.0 * t;
            h[i] = w * (t == 0 ? 1.0 : sin(a) / a); s += h[i];
        }
        for (int i = 0; i < NT; i++) h[i] *= 2.0 / s;
        init = 1;
    }
    uint32_t m = n * 2 / 3;
    float *y = malloc(m * sizeof *y);
    for (uint32_t k = 0; k < m; k++) {
        double acc = 0;
        int64_t c = (int64_t)k * 3 + (NT - 1) / 2;           /* centre the filter (no delay) */
        for (int i = 0; i < NT; i++) {
            int64_t u = c - i;
            if (u < 0 || (u & 1) || (u >> 1) >= (int64_t)n) continue;
            acc += h[i] * x[u >> 1];
        }
        y[k] = (float)(acc / 32768.0);
    }
    *nout = m;
    return y;
}
static void t_ref(const char *dir, int write)
{
    DIR *d = opendir(dir);
    int files = 0, agree = 0, ref_msgs = 0, our_msgs = 0, both = 0;
    double cpu = 0; int steps = 0;
    if (!d) { printf("ref: no directory %s (run main/digi/tools/jtty_xcheck.sh)\n", dir); return; }
    struct dirent *e;
    char names[400][64]; int nn = 0;
    while ((e = readdir(d)) && nn < 400) {
        size_t l = strlen(e->d_name);
        if (l > 4 && !strcmp(e->d_name + l - 4, ".wav")) { snprintf(names[nn], 64, "%.*s", (int)(l - 4), e->d_name); nn++; }
    }
    closedir(d);
    qsort(names, (size_t)nn, 64, (int (*)(const void *, const void *))strcmp);
    for (int f = 0; f < nn; f++) {
        char p[512], refs[16][96]; int nref = 0;
        uint32_t rate, n, n8;
        snprintf(p, sizeof p, "%s/%.60s.wav", dir, names[f]);
        int16_t *w = th_wav_read(p, &rate, &n);
        if (!w || rate != 12000) { printf("ref: %s: not 12 kS/s\n", p); free(w); continue; }
        float *y = resample_12k_8k(w, n, &n8);
        int16_t *pcm = to_s16(y, n8);
        lines_t L; int ns;
        cpu += run_rx(pcm, n8, &L, 1500.0f, &ns); steps += ns;
        snprintf(p, sizeof p, "%s/%.60s.ref", dir, names[f]);
        FILE *fr = fopen(p, "r");
        if (fr) {                                             /* rjtty lines "f1  text": the last text per message = complete */
            char ln[256];
            while (fgets(ln, sizeof ln, fr) && nref < 16) {
                char *t = ln; int fi;
                if (sscanf(ln, "%d", &fi) != 1) continue;
                while (*t == ' ') t++;
                while (*t && *t != ' ') t++;
                while (*t == ' ') t++;
                t[strcspn(t, "\r\n")] = 0;
                int k = (int)strlen(t); while (k && t[k - 1] == ' ') t[--k] = 0;
                /* a progressive update replaces the earlier text of the same message (a prefix of it) */
                int rep = -1;
                for (int q = 0; q < nref; q++) if (!strncmp(t, refs[q], strlen(refs[q]))) rep = q;
                if (rep >= 0) snprintf(refs[rep], 96, "%s", t); else snprintf(refs[nref++], 96, "%s", t);
            }
            fclose(fr);
        }
        int ok = 1;
        for (int q = 0; q < nref; q++) { ref_msgs++; if (has_line(&L, refs[q], -1) >= 0) both++; else ok = 0; }
        for (int i = 0; i < L.n; i++) {
            int found = 0;
            our_msgs++;
            for (int q = 0; q < nref; q++) if (!strcmp(refs[q], L.l[i].text)) found = 1;
            if (!found) { ok = 0; printf("ref: %s: ours only '%s' (complete %d)\n", names[f], L.l[i].text, L.l[i].complete); }
        }
        for (int q = 0; q < nref; q++) if (has_line(&L, refs[q], -1) < 0) printf("ref: %s: rjtty only '%s'\n", names[f], refs[q]);
        agree += ok; files++;
        if (write) {
            snprintf(p, sizeof p, "%s/%.60s.s16", dir, names[f]);
            FILE *fo = fopen(p, "wb"); if (fo) { fwrite(pcm, 2, n8, fo); fclose(fo); }
            snprintf(p, sizeof p, "%s/%.60s.dec", dir, names[f]);
            fo = fopen(p, "w");
            if (fo) { for (int i = 0; i < L.n; i++) fprintf(fo, "%.1f %.1f %.3f %d %d |%s|\n", L.l[i].f, L.l[i].snr, L.l[i].t, L.l[i].nfr, L.l[i].complete, L.l[i].text); fclose(fo); }
        }
        free(w); free(y); free(pcm);
    }
    printf("ref: %d files, %d agree; rjtty messages %d, ours %d, in both %d; host CPU %.2f ms a step\n", files, agree, ref_msgs, our_msgs, both,
           steps ? 1000.0 * cpu / steps : 0.0);
    printf("ref: steps %d, windows %u, sync surfaces %u, TBCC decodes %u (accepted at rung 1 %u, 2 %u, 4 symbols %u, half symbols %u), shadowed %u\n", steps,
           jtty_stats[5], jtty_stats[6], jtty_stats[0], jtty_stats[1], jtty_stats[2], jtty_stats[3], jtty_stats[4], jtty_stats[7]);
    CHECK(files > 0, "no captures");
}

/* ---- emulator fixtures (emu/fw/test_fw_jtty.py): two 8 kS/s streams + their host decodes, in <dir> (out/digi/jtty)
 *   emu_jtty_own: our transmitter, 4 messages (1 .. 3 frames; channels 0 / 1 / 2; -6 .. -14 dB)
 *   emu_jtty_ref: three WSJT-X sjtty captures of jtty_xcheck.sh in a row (their rjtty decodes listed as REF lines) */
static void write_fix(const char *dir, const char *name, const int16_t *pcm, uint32_t n, const char *refs)
{
    char p[512]; lines_t L; int ns;
    run_rx(pcm, n, &L, 1500.0f, &ns);
    snprintf(p, sizeof p, "%s/%s.s16", dir, name);
    FILE *f = fopen(p, "wb"); if (f) { fwrite(pcm, 2, n, f); fclose(f); }
    snprintf(p, sizeof p, "%s/%s.dec", dir, name);
    f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < L.n; i++) fprintf(f, "DEC %.1f %.1f %.3f %d %d |%s|\n", L.l[i].f, L.l[i].snr, L.l[i].t, L.l[i].nfr, L.l[i].complete, L.l[i].text);
    if (refs) fputs(refs, f);
    fclose(f);
    printf("emufix: %s: %u samples, %d host decodes\n", name, n, L.n);
}
static void t_emufix(const char *dir)
{
    th_rng_t r; th_seed(&r, 53);
    {
        const uint32_t n = 8000u * 16u;
        float *x = scene(n, &r, 1);
        const uint64_t m1[2] = { 0x026F78D40ull, 0x20007B009ull }, m2[3] = { 0x11395558Cull, 0x11395558Cull, 0x11395558Dull };
        const uint64_t m3[1] = { 0x082C58029ull }, m4[1] = { 0x04A198049ull };
        add_jtty(x, n, m1, 2, 1500.0, 0.8, amp_for(-8.0));
        add_jtty(x, n, m2, 3, 1300.0, 5.0, amp_for(-10.0));
        add_jtty(x, n, m3, 1, 1700.0, 6.1, amp_for(-14.0));
        add_jtty(x, n, m4, 1, 1500.0, 11.0, amp_for(-6.0));
        int16_t *pcm = to_s16(x, n);
        write_fix(dir, "emu_jtty_own", pcm, n, 0);
        free(x); free(pcm);
        x = scene(n, &r, 1); pcm = to_s16(x, n);           /* (noise only: the CPU floor) */
        write_fix(dir, "emu_jtty_noise", pcm, n, 0);
        free(x); free(pcm);
    }
    {
        static const char *parts[3] = { "snr13_000001", "ch1snr14_000002", "snr15_000003" };
        int16_t *all = 0; uint32_t na = 0;
        char refs[2048] = "", p[512];
        for (int k = 0; k < 3; k++) {
            uint32_t rate, n, n8;
            snprintf(p, sizeof p, "%s/%s.wav", dir, parts[k]);
            int16_t *w = th_wav_read(p, &rate, &n);
            if (!w) { printf("emufix: %s missing (run jtty_xcheck.sh)\n", p); CHECK(0, "emufix input"); return; }
            float *y = resample_12k_8k(w, n, &n8);
            int16_t *pcm = to_s16(y, n8);
            all = realloc(all, (na + n8) * sizeof *all);
            memcpy(all + na, pcm, n8 * sizeof *pcm);
            snprintf(p, sizeof p, "%s/%s.ref", dir, parts[k]);
            FILE *fr = fopen(p, "r");
            if (fr) {
                char ln[256], last[256] = "";
                while (fgets(ln, sizeof ln, fr)) { ln[strcspn(ln, "\r\n")] = 0; if (ln[0]) snprintf(last, sizeof last, "%s", ln); }
                fclose(fr);
                if (last[0]) { size_t m = strlen(refs); snprintf(refs + m, sizeof refs - m, "REF %.3f %s\n", na / 8000.0, last); }
            }
            na += n8;
            free(w); free(y); free(pcm);
        }
        write_fix(dir, "emu_jtty_ref", all, na, refs);
        free(all);
    }
}

int main(int argc, char **argv)
{
    if (only(argc, argv, "codec")) t_codec();
    if (only(argc, argv, "tones")) t_tones();
    if (only(argc, argv, "tbcc")) t_tbcc();
    if (only(argc, argv, "e2e")) t_e2e();
    if (only(argc, argv, "noise")) t_noise();
    if (only(argc, argv, "hard")) t_hard();
    if (only(argc, argv, "pdec")) t_pdec();
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "ref")) t_ref(argv[i + 1], 0);
        if (!strcmp(argv[i], "fixtures")) t_ref(argv[i + 1], 1);
        if (!strcmp(argv[i], "emufix")) t_emufix(argv[i + 1]);
        if (!strcmp(argv[i], "s16")) {                     /* decode an 8 kS/s s16 file: lines + CPU + the counters */
            FILE *f = fopen(argv[i + 1], "rb");
            static int16_t buf[8000 * 600];
            uint32_t n = f ? (uint32_t)fread(buf, 2, sizeof buf / 2, f) : 0;
            lines_t L; int ns;
            if (f) fclose(f);
            memset(jtty_stats, 0, sizeof jtty_stats);
            double cpu = run_rx(buf, n, &L, 1500.0f, &ns);
            for (int k = 0; k < L.n; k++) printf("  %.1f %.1f %.3f %d %d |%s|\n", L.l[k].f, L.l[k].snr, L.l[k].t, L.l[k].nfr, L.l[k].complete, L.l[k].text);
            printf("s16: %u samples, %d steps, %.2f ms a step; windows %u, surfaces %u, TBCC %u (ok %u %u %u %u)\n", n, ns, ns ? 1000.0 * cpu / ns : 0.0,
                   jtty_stats[5], jtty_stats[6], jtty_stats[0], jtty_stats[1], jtty_stats[2], jtty_stats[3], jtty_stats[4]);
        }
    }
    free(rxmem);
    return th_summary("test_jtty");
}
