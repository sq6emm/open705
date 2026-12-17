/* test_ft4.c - FT4 decoder: unit tests of the batch decoder (ft4dec.c) and end-to-end tests through the front end
 * and the period engine (digi_ft4.c).  Usage: test_ft4 [name ...]   (default: all).  Moderate SNR; sweep_ft4 measures
 * the limits.  Host only. */
#include "th.h"
#include "ft4dec.h"
#include "ft8/message.h"
#include "ft8/encode.h"

static uint8_t *arena;
static th_results_t res;
static digi_pcfg_t cfg(float lo, float hi) { digi_pcfg_t c = { .f_lo = lo, .f_hi = hi, .on_result = th_collect, .user = &res }; return c; }
static void *get_arena(uint32_t bytes) { free(arena); arena = aligned_alloc(64, (bytes + 63u) & ~63u); return arena; }

typedef struct { const char *msg; double f0, dt, snr; } sig_t;      /* f0: tone 0, audio Hz; dt: s from nominal */

static void show(const char *tag)
{
    for (int i = 0; i < res.n; i++)
        printf("  %-8s '%s' snr %+.1f f %.2f dt %+.3f q %d\n", tag, res.r[i].text, res.r[i].snr_db, res.r[i].freq_hz, res.r[i].dt_s, res.r[i].quality);
}

/* scene with the signals + noise (sigma 2000), 7.5 s */
static void make_scene(th_scene_t *s, const sig_t *sg, int n, double fs, int iq, uint64_t seed)
{
    th_rng_t r;
    th_seed(&r, seed);
    th_scene_init(s, fs, 7.5, iq, 2000.0);
    for (int i = 0; i < n; i++) {
        digi_txmsg_t m;
        int rc = digi_tx_ft4(&m, sg[i].msg);
        CHECK(rc == 0, "encode '%s' rc %d", sg[i].msg, rc);
        th_scene_add(s, &m, iq ? sg[i].f0 - 1500.0 : sg[i].f0, 0.5 + sg[i].dt, sg[i].snr);
    }
    th_scene_noise(s, &r);
}

/* through the front end and the engine; returns 0 on success */
static digi_pdec_t dec;
static int run_engine(const th_scene_t *s, digi_in_t in, float lo, float hi)
{
    digi_pcfg_t c = cfg(lo, hi);
    res.n = 0;
    int rc = digi_ft4_init(&dec, &c, get_arena(DIGI_FT4_ARENA_REC), DIGI_FT4_ARENA_REC);
    CHECK(rc == 0, "ft4 init rc %d", rc);
    if (rc) return rc;
    th_run(s, in, 0, &dec, 8, 2);
    return 0;
}

static void check_sig(const char *tag, const sig_t *g, double ftol, double dttol, double snrtol)
{
    int i = th_find(&res, g->msg);
    CHECK(i >= 0, "%s: '%s' not decoded (%d results, rc %d)", tag, g->msg, res.n, dec.stats.last_rc);
    if (i < 0) return;
    CHECK(fabs(res.r[i].freq_hz - g->f0) < ftol, "%s: '%s' freq %.2f want %.2f", tag, g->msg, res.r[i].freq_hz, g->f0);
    CHECK(fabs(res.r[i].dt_s - g->dt) < dttol, "%s: '%s' dt %.4f want %.4f", tag, g->msg, res.r[i].dt_s, g->dt);
    if (snrtol > 0) CHECK(fabs(res.r[i].snr_db - g->snr) < snrtol, "%s: '%s' snr %.1f want %.1f", tag, g->msg, res.r[i].snr_db, g->snr);
}

/* ------------------------------------------------------------------------------------------------ direct API */
typedef struct { const int16_t *x; uint32_t n; } buf_t;
static int buf_read(void *ctx, uint32_t start, float *out, uint32_t n)
{
    const buf_t *b = ctx;
    if (start >= b->n) return 0;
    if (n > b->n - start) n = b->n - start;
    for (uint32_t i = 0; i < n; i++) out[i] = (float)b->x[start + i] * (1.0f / 32768.0f);
    return (int)n;
}

static int polls_left;
static int abort_after(void) { return --polls_left < 0; }

static void t_api(void)
{
    static ft4_result_t out[4];
    static uint8_t work[1024] __attribute__((aligned(8)));
    int16_t z[8000] = { 0 };
    buf_t b = { z, 8000 };
    dsrc_t src = { &b, buf_read, 8000, 8000 };
    void *w = aligned_alloc(8, ft4_work_need(52800));
    CHECK(ft4_work_need(52800) < 400u * 1024u, "work need %u", ft4_work_need(52800));
    CHECK(ft4_decode(0, 200, 3000, 0.5f, out, 4, w, ft4_work_need(52800), 0, 0) == FT4_ERR_ARGS, "null src");
    CHECK(ft4_decode(&src, 200, 3000, 0.5f, 0, 4, w, ft4_work_need(52800), 0, 0) == FT4_ERR_ARGS, "null out");
    CHECK(ft4_decode(&src, 200, 3000, 0.5f, out, 0, w, ft4_work_need(52800), 0, 0) == FT4_ERR_ARGS, "maxout 0");
    CHECK(ft4_decode(&src, 200, 3000, 0.5f, out, 4, work, sizeof work, 0, 0) == FT4_ERR_ARGS, "work too small");
    CHECK(ft4_decode(&src, 200, 3000, 0.5f, out, 4, work + 1, sizeof work - 8, 0, 0) == FT4_ERR_ARGS, "misaligned work");
    src.fs = 12000;
    CHECK(ft4_decode(&src, 200, 3000, 0.5f, out, 4, w, ft4_work_need(52800), 0, 0) == FT4_ERR_ARGS, "wrong rate");
    src.fs = 8000;
    CHECK(ft4_decode(&src, 200, 3000, 0.5f, out, 4, w, ft4_work_need(52800), 0, 0) == 0, "silence / short input -> 0 results");
    b.n = 0; src.len = 0;
    CHECK(ft4_decode(&src, 200, 3000, 0.5f, out, 4, w, ft4_work_need(52800), 0, 0) == 0, "empty input -> 0");
    free(w);
}

/* 8 kS/s scene -> dsrc, direct decode */
static int direct(const sig_t *sg, int n, uint64_t seed, int (*ab)(void), ft4_result_t *out, int maxout, ft8_state_t *st)
{
    th_scene_t s;
    make_scene(&s, sg, n, 8000.0, 0, seed);
    uint32_t nout;
    int16_t *x = th_fe(&s, DIGI_IN_REAL_8K, 0, &nout);
    buf_t b = { x, nout };
    dsrc_t src = { &b, buf_read, nout < 52800 ? nout : 52800, 8000 };
    void *w = aligned_alloc(8, ft4_work_need(src.len));
    int rc = ft4_decode(&src, 0, 0, 0.5f, out, maxout, w, ft4_work_need(src.len), ab, st);
    free(w); free(x); th_scene_free(&s);
    return rc;
}

static void t_direct(void)
{
    static ft4_result_t out[8];
    static const sig_t g = { "CQ SP6ABC JO81", 1234.5, 0.12, 0.0 };
    int rc = direct(&g, 1, 11, 0, out, 8, 0);
    CHECK(rc == 1, "direct: %d results", rc);
    if (rc >= 1) {
        printf("  direct '%s' f %.2f dt %+.4f snr %+.1f q %d\n", out[0].msg, out[0].freq_hz, out[0].dt_s, out[0].snr_db, out[0].quality);
        CHECK(!strcmp(out[0].msg, g.msg), "direct text '%s'", out[0].msg);
        CHECK(fabs(out[0].freq_hz - g.f0) < 0.3, "direct freq %.3f", out[0].freq_hz);
        CHECK(fabs(out[0].dt_s - g.dt) < 0.004, "direct dt %.4f", out[0].dt_s);
        CHECK(fabs(out[0].snr_db - g.snr) < 2.0, "direct snr %.1f", out[0].snr_db);
        CHECK(out[0].quality >= 0 && out[0].quality <= 100, "quality %d", out[0].quality);
    }
    /* maxout limits the count */
    static const sig_t two[2] = { { "CQ SP6ABC JO81", 900.0, 0.0, 0.0 }, { "SP6ABC SR6LEG -12", 1900.0, 0.1, -2.0 } };
    CHECK(direct(two, 2, 12, 0, out, 1, 0) == 1, "maxout 1");
    CHECK(direct(two, 2, 12, 0, out, 8, 0) == 2, "two signals direct");
}

static void t_abort(void)
{
    static ft4_result_t out[8];
    static const sig_t two[2] = { { "CQ SP6ABC JO81", 900.0, 0.0, -3.0 }, { "SP6ABC SR6LEG -12", 1900.0, 0.1, -5.0 } };
    polls_left = 0;
    int rc = direct(two, 2, 13, abort_after, out, 8, 0);
    CHECK(rc == FT4_ERR_ABORT || rc >= 0, "abort at first poll terminates (rc %d)", rc);
    CHECK(rc <= 0, "abort at first poll: nothing decoded (rc %d)", rc);
    int last = -9;
    for (int k = 1; k < 200; k *= 3) {
        polls_left = k * 20;
        rc = direct(two, 2, 13, abort_after, out, 8, 0);
        CHECK(rc >= FT4_ERR_ABORT && rc <= 2, "abort after %d polls rc %d", k * 20, rc);
        CHECK(rc >= last || rc == FT4_ERR_ABORT, "monotonic");
        if (rc >= 0) last = rc;
    }
    /* through the engine: digi_pdec_abort during the decode */
    th_scene_t s;
    make_scene(&s, two, 2, 12000.0, 0, 14);
    digi_pcfg_t c = cfg(0, 0);
    res.n = 0;
    CHECK(digi_ft4_init(&dec, &c, get_arena(DIGI_FT4_ARENA_REC), DIGI_FT4_ARENA_REC) == 0, "init");
    {
        digi_fe_t fe; uint32_t blk = 600, ch = 1;
        int16_t *x = th_scene_s16(&s, 0), o[1024];
        digi_fe_init(&fe, DIGI_IN_REAL_12K, 0, 0.0f);
        for (uint32_t i = 0; i < s.n; i += blk) {
            uint32_t k = s.n - i < blk ? s.n - i : blk;
            digi_pdec_feed(&dec, o, digi_fe_run(&fe, x + (size_t)i * ch, k, o));
        }
        int n = 0, guard = 0;
        while (digi_pdec_step(&dec, 1) == DIGI_BUSY && guard++ < 100000) if (++n == 3) digi_pdec_abort(&dec);
        CHECK(guard < 100000, "engine: aborted decode terminates");
        CHECK(dec.stats.aborted == 1, "engine: aborted count %u", dec.stats.aborted);
        free(x);
    }
    th_scene_free(&s);
}

static void t_input(digi_in_t in, double fs, int iq, const char *name)
{
    th_scene_t s;
    static const sig_t g = { "CQ SP6ABC JO81", 1200.0, 0.3, -10.0 };
    make_scene(&s, &g, 1, fs, iq, 100 + (uint64_t)in);
    run_engine(&s, in, 0, 0);
    show(name);
    check_sig(name, &g, 0.5, 0.012, 2.5);
    CHECK(res.n == 1, "%s: %d results", name, res.n);
    CHECK(dec.nslots == 2, "%s: slots %d", name, dec.nslots);
    CHECK(dec.stats.stack_peak > 0 && dec.stats.stack_peak < DIGI_STACK_BYTES - 4096, "%s: stack %u", name, dec.stats.stack_peak);
    printf("  %s: polls %u stack %u rc %d\n", name, dec.stats.last_polls, dec.stats.stack_peak, dec.stats.last_rc);
    th_scene_free(&s);
}

static void t_multi(void)
{
    th_scene_t s;
    /* two separate signals */
    static const sig_t two[2] = { { "CQ SP6ABC JO81", 800.0, -0.2, -8.0 }, { "SP6ABC SR6LEG RR73", 2100.3, 0.25, -10.0 } };
    make_scene(&s, two, 2, 12000.0, 0, 201);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("two");
    for (int i = 0; i < 2; i++) check_sig("two", &two[i], 0.5, 0.012, 3.0);
    CHECK(res.n == 2, "two: %d results", res.n);
    th_scene_free(&s);
    /* five signals, different levels, two of them close in time and 60 Hz apart */
    static const sig_t five[5] = {
        { "CQ SP6ABC JO81", 500.0, 0.0, -6.0 }, { "SP6ABC SR6LEG -07", 560.0, 0.05, -9.0 }, { "CQ DX OK1TLM JN79", 1300.7, -0.3, -12.0 },
        { "TNX 73 GL", 2000.0, 0.4, -7.0 }, { "W1AW K1ABC FN42", 2650.4, -0.1, -11.0 } };
    make_scene(&s, five, 5, 12000.0, 0, 202);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("five");
    for (int i = 0; i < 5; i++) check_sig("five", &five[i], 0.5, 0.012, 3.5);
    CHECK(res.n == 5, "five: %d results", res.n);
    th_scene_free(&s);
    /* half a tone apart (10.42 Hz), overlapping in time: the weaker one is found after the stronger is subtracted */
    static const sig_t half[2] = { { "CQ SP6ABC JO81", 1500.0, 0.0, -6.0 }, { "SP6ABC SR6LEG -12", 1510.42, 0.06, -12.0 } };
    make_scene(&s, half, 2, 12000.0, 0, 203);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("half");
    for (int i = 0; i < 2; i++) check_sig("half", &half[i], 0.5, 0.015, 0);
    CHECK(res.n == 2, "half: %d results", res.n);
    th_scene_free(&s);
}

static void t_dt(void)
{
    static const double dts[] = { -0.8, -0.4, 0.0, 0.4, 0.8 };
    for (unsigned k = 0; k < sizeof dts / sizeof *dts; k++) {
        th_scene_t s;
        sig_t g = { "CQ SP6ABC JO81", 1000.0 + 37.3 * k, dts[k], -9.0 };
        make_scene(&s, &g, 1, 12000.0, 0, 300 + k);
        run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
        char tag[32]; snprintf(tag, sizeof tag, "dt%+.1f", dts[k]);
        show(tag);
        check_sig(tag, &g, 0.5, 0.012, 3.0);
        th_scene_free(&s);
    }
}

static void t_edges(void)
{
    static const double fs_[] = { 200.0, 205.5, 3000.0, 2994.7 };
    for (unsigned k = 0; k < 4; k++) {
        th_scene_t s;
        sig_t g = { "CQ SP6ABC JO81", fs_[k], 0.05, -8.0 };
        make_scene(&s, &g, 1, 12000.0, 0, 400 + k);
        run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
        char tag[32]; snprintf(tag, sizeof tag, "f%.0f", fs_[k]);
        show(tag);
        check_sig(tag, &g, 0.6, 0.012, 3.0);
        th_scene_free(&s);
    }
    /* search range: a signal outside [lo, hi] is not reported */
    th_scene_t s;
    sig_t g = { "CQ SP6ABC JO81", 2000.0, 0.0, -6.0 };
    make_scene(&s, &g, 1, 12000.0, 0, 410);
    run_engine(&s, DIGI_IN_REAL_12K, 500, 1500);
    CHECK(res.n == 0, "outside the search range: %d results", res.n);
    run_engine(&s, DIGI_IN_REAL_12K, 1500, 2500);
    CHECK(res.n == 1, "inside a narrow search range: %d results", res.n);
    th_scene_free(&s);
}

static void t_messages(void)
{
    static const char *msgs[] = { "CQ SP6ABC JO81", "SP6ABC SR6LEG R-15", "CQ POTA SP6ABC JO81", "TNX 73 GL", "W1AW/P K1ABC RR73", "CQ DX VK2ABC QF56" };
    for (unsigned k = 0; k < sizeof msgs / sizeof *msgs; k++) {
        th_scene_t s;
        sig_t g = { msgs[k], 600.0 + 250.0 * k, 0.1, -9.0 };
        make_scene(&s, &g, 1, 12000.0, 0, 500 + k);
        run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
        check_sig("msg", &g, 0.5, 0.012, 3.0);
        CHECK(res.n == 1, "msg '%s': %d results", msgs[k], res.n);
        th_scene_free(&s);
    }
}

static void t_noise(void)
{
    int total = 0;
    for (int k = 0; k < 12; k++) {
        th_scene_t s; th_rng_t r;
        th_seed(&r, 900 + k);
        th_scene_init(&s, 12000, 7.5, 0, 2000.0);
        th_scene_noise(&s, &r);
        run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
        total += res.n;
        th_scene_free(&s);
    }
    CHECK(total == 0, "noise only: %d false decodes in 12 periods", total);
}

/* two consecutive periods through one instance: the second period is decoded too, hash state survives */
static void t_periods(void)
{
    th_scene_t s;
    static const sig_t g = { "CQ SP6ABC JO81", 1700.0, 0.0, -8.0 };
    make_scene(&s, &g, 1, 12000.0, 0, 600);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    CHECK(res.n == 1, "period 1: %d", res.n);
    res.n = 0;
    uint32_t n0 = dec.stats.decoded;
    th_run(&s, DIGI_IN_REAL_12K, 0, &dec, 8, 2);
    CHECK(res.n == 1 && dec.stats.decoded == n0 + 1, "period 2: %d", res.n);
    th_scene_free(&s);
}


/* accuracy of frequency / dt / SNR over random scenes at -12 dB (rms), the decoder's estimation blocks */
static void t_accuracy(void)
{
    double sf = 0, st = 0, ss = 0; int n = 0;
    for (int k = 0; k < 24; k++) {
        th_scene_t s; th_rng_t r;
        th_seed(&r, 7000 + k);
        sig_t g = { "CQ SP6ABC JO81", 300.0 + th_uniform(&r) * 2400.0, -0.3 + 0.6 * th_uniform(&r), -12.0 };
        make_scene(&s, &g, 1, 12000.0, 0, 7100 + k);
        run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
        int i = th_find(&res, g.msg);
        if (i >= 0) {
            sf += (res.r[i].freq_hz - g.f0) * (res.r[i].freq_hz - g.f0);
            st += (res.r[i].dt_s - g.dt) * (res.r[i].dt_s - g.dt);
            ss += (res.r[i].snr_db - g.snr) * (res.r[i].snr_db - g.snr);
            n++;
        }
        th_scene_free(&s);
    }
    CHECK(n == 24, "accuracy: %d of 24 decoded at -12 dB", n);
    if (n) {
        printf("  accuracy at -12 dB: rms freq %.4f Hz, rms dt %.2f ms (incl. front-end delay), rms snr %.2f dB\n", sqrt(sf / n), 1e3 * sqrt(st / n), sqrt(ss / n));
        CHECK(sqrt(sf / n) < 0.05, "rms freq error %.4f", sqrt(sf / n));
        CHECK(sqrt(st / n) < 0.004, "rms dt error %.4f", sqrt(st / n));
        CHECK(sqrt(ss / n) < 1.5, "rms snr error %.2f", sqrt(ss / n));
    }
}

/* a strong signal 12 Hz from a weak one: the weak one is only found after the strong one is subtracted */
static void t_subtract(void)
{
    th_scene_t s;
    static const sig_t g[2] = { { "CQ SP6ABC JO81", 1800.0, 0.0, -2.0 }, { "SP6ABC SR6LEG -12", 1812.0, 0.05, -15.0 } };
    make_scene(&s, g, 2, 12000.0, 0, 800);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("strong+weak");
    for (int i = 0; i < 2; i++) check_sig("strong+weak", &g[i], 0.3, 0.012, 0);
    th_scene_free(&s);
}

/* stage 2 (speed work) regression: a failed candidate is skipped in later passes unless a signal was subtracted
 * near it, so every weak signal hidden under a strong one (12 .. 60 Hz away, several places in the band) must
 * still come out; a mixed scene keeps its frequency / time / SNR accuracy; the abort hook is polled densely. */
static void t_stage2(void)
{
    th_scene_t s;
    static const sig_t g[8] = {
        { "CQ SP6ABC JO81", 500.0, 0.00, -3.0 },    { "SP6ABC SR6LEG -12", 512.0, 0.04, -15.0 },
        { "CQ DL1XYZ JO62", 1100.0, -0.10, -2.0 },  { "DL1XYZ K1ABC FN42", 1135.0, 0.10, -14.0 },
        { "CQ OK2KKW JO60", 1800.0, 0.15, -4.0 },   { "OK2KKW G4XYZ IO91", 1740.0, -0.05, -14.5 },
        { "CQ SQ6EMM JO81", 2500.0, 0.05, -1.0 },   { "SQ6EMM OZ7IGY 73", 2478.0, -0.15, -13.0 },
    };
    make_scene(&s, g, 8, 12000.0, 0, 4242);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("pairs");
    for (int i = 0; i < 8; i++) check_sig("pairs", &g[i], 0.3, 0.012, 0);
    CHECK(res.n == 8, "pairs: %d results (want 8, no false decode)", res.n);
    CHECK(dec.stats.last_polls >= 250, "pairs: only %u polls of the abort hook", dec.stats.last_polls);
    th_scene_free(&s);

    static const sig_t m[6] = {
        { "CQ SP6ABC JO81", 420.0, -0.20, -6.0 },   { "SP6ABC DL1XYZ -07", 877.3, 0.25, -8.0 },
        { "DL1XYZ SP6ABC R-09", 1333.3, 0.00, -10.0 }, { "CQ DX K1ABC FN42", 1790.6, 0.12, -12.0 },
        { "K1ABC SQ6EMM RR73", 2210.9, -0.08, -13.0 }, { "CQ OZ7IGY JO55", 2666.1, 0.18, -14.0 },
    };
    make_scene(&s, m, 6, 12000.0, 0, 4243);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("mixed");
    for (int i = 0; i < 6; i++) check_sig("mixed", &m[i], 0.3, 0.012, 2.5);
    CHECK(res.n == 6, "mixed: %d results (want 6)", res.n);
    th_scene_free(&s);
}

/* callsign hash table: decoding a standard message stores its calls in the caller's ft8_state_t (the encoder of the
 * vendored ft8_lib cannot pack "<CALL>" forms, so the lookup side is exercised by the library tests of ft8_lib) */
static void t_hash(void)
{
    static ft4_result_t out[4];
    static ft8_state_t st;
    static const sig_t g = { "CQ SP6ABC JO81", 1500.0, 0.0, -4.0 };
    memset(&st, 0, sizeof st);
    CHECK(direct(&g, 1, 810, 0, out, 4, &st) == 1, "hash: decode with a table");
    int found = 0;
    for (int i = 0; i < FT8_HASH_SLOTS; i++) if (st.e[i].used && !strcmp(st.e[i].call, "SP6ABC")) found = 1;
    CHECK(found && st.n >= 1, "hash: SP6ABC stored (%u entries)", st.n);
    uint32_t n1 = st.n;
    CHECK(direct(&g, 1, 811, 0, out, 4, &st) == 1 && st.n == n1, "hash: second period keeps the entries (%u)", st.n);
    CHECK(direct(&g, 1, 812, 0, out, 4, 0) == 1, "hash: decode without a table");
}


/* hashed call: "<SP6ABC> PJ4/K1ABC RR73" is packed with a test hash interface (digi_tx_ft4 passes none); a decoder that
 * heard "CQ SP6ABC JO81" first resolves the hash, one that did not prints "<...>" */
static bool th_lookup(ftx_callsign_hash_type_t t, uint32_t h, char *call) { (void)t; (void)h; strcpy(call, "SP6ABC"); return true; }
static void th_save(const char *call, uint32_t n22) { (void)call; (void)n22; }
static void t_hash_resolve(void)
{
    static ftx_callsign_hash_interface_t hi = { th_lookup, th_save };
    ftx_message_t fm;
    digi_txmsg_t m;
    th_scene_t s; th_rng_t r;
    ftx_message_init(&fm);
    if (ftx_message_encode_nonstd(&fm, &hi, "SP6ABC", "PJ4/K1ABC", "RR73") != FTX_MESSAGE_RC_OK) { printf("  hash: cannot pack\n"); return; }
    memset(&m, 0, sizeof m);
    ft4_encode(fm.payload, m.tones);
    m.mode = DIGI_FT4; m.nsym = 105; m.ntones = 4; m.sym_s = 0.048; m.df_hz = 12000.0 / 576.0; m.bt = 1.0f; m.ramp_s = 0.048f;
    m.period_ms = 7500; m.start_ms = 500;
    th_seed(&r, 840);
    th_scene_init(&s, 12000.0, 7.5, 0, 2000.0);
    th_scene_add(&s, &m, 1700.0, 0.5, -6.0);
    th_scene_noise(&s, &r);
    /* decoder that has not heard SP6ABC */
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("hash0");
    CHECK(res.n == 1 && !strcmp(res.r[0].text, "<...> PJ4/K1ABC RR73"), "hash unknown: '%s'", res.n ? res.r[0].text : "-");
    /* the same instance heard "CQ SP6ABC JO81" in the previous period */
    static const sig_t g1 = { "CQ SP6ABC JO81", 1500.0, 0.0, -6.0 };
    th_scene_t s1;
    make_scene(&s1, &g1, 1, 12000.0, 0, 841);
    run_engine(&s1, DIGI_IN_REAL_12K, 0, 0);
    CHECK(res.n == 1, "hash: first period %d", res.n);
    res.n = 0;
    th_run(&s, DIGI_IN_REAL_12K, 0, &dec, 8, 2);
    show("hash1");
    CHECK(res.n == 1 && !strcmp(res.r[0].text, "<SP6ABC> PJ4/K1ABC RR73"), "hash known: '%s'", res.n ? res.r[0].text : "-");
    th_scene_free(&s); th_scene_free(&s1);
}

/* a strong carrier next to a weak signal, and digital silence / full-scale square wave: no crash, no false decode */
static void t_robust(void)
{
    th_scene_t s; th_rng_t r;
    static const sig_t g = { "CQ SP6ABC JO81", 1100.0, 0.1, -9.0 };
    make_scene(&s, &g, 1, 12000.0, 0, 850);
    th_scene_add_tone(&s, 1000.0, th_amp(&s, 15.0), 0.0, 7.5);        /* 24 dB above the FT4 signal, 100 Hz away */
    th_scene_add_tone(&s, 2200.0, th_amp(&s, 20.0), 1.0, 5.0);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("carrier");
    check_sig("carrier", &g, 0.5, 0.012, 0);          /* the SNR estimate is biased by the carrier leakage */
    CHECK(res.n == 1, "carrier: %d results", res.n);
    th_scene_free(&s);
    th_scene_init(&s, 12000.0, 7.5, 0, 0.0);                 /* digital silence */
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    CHECK(res.n == 0, "silence: %d results", res.n);
    th_scene_free(&s);
    th_scene_init(&s, 12000.0, 7.5, 0, 0.0);                 /* clipped square wave */
    for (uint32_t i = 0; i < s.n; i++) s.x[i] = (i / 37) & 1 ? 30000.0f : -30000.0f;
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    CHECK(res.n == 0, "square wave: %d results", res.n);
    th_scene_free(&s);
    th_seed(&r, 860);
    th_scene_init(&s, 12000.0, 7.5, 0, 12000.0);             /* loud noise, nearly clipping */
    th_scene_noise(&s, &r);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    CHECK(res.n == 0, "loud noise: %d results", res.n);
    th_scene_free(&s);
}

/* arena sizes of digi.h: the minimum works with one slot, one byte less is refused */
static void t_arena(void)
{
    th_scene_t s;
    static const sig_t g = { "CQ SP6ABC JO81", 1500.0, 0.1, -8.0 };
    digi_pcfg_t c = cfg(0, 0);
    make_scene(&s, &g, 1, 12000.0, 0, 820);
    res.n = 0;
    CHECK(digi_ft4_init(&dec, &c, get_arena(DIGI_FT4_ARENA_MIN), DIGI_FT4_ARENA_MIN - 1024u) == DIGI_ERR_ARENA, "arena min - 1 KB refused");
    CHECK(digi_ft4_init(&dec, &c, get_arena(DIGI_FT4_ARENA_MIN), DIGI_FT4_ARENA_MIN) == 0, "arena min accepted");
    CHECK(dec.nslots == 1, "one slot at the minimum arena (%d)", dec.nslots);
    th_run(&s, DIGI_IN_REAL_12K, 0, &dec, 8, 2);
    CHECK(res.n == 1, "decode with the minimum arena: %d", res.n);
    CHECK(digi_ft4_init(&dec, &c, get_arena(DIGI_FT4_ARENA_REC), DIGI_FT4_ARENA_REC) == 0 && dec.nslots == 2, "recommended arena: two slots");
    CHECK(DIGI_FT4_ARENA_REC - DIGI_FT4_ARENA_MIN < 110000u, "REC - MIN is one slot (%u)", DIGI_FT4_ARENA_REC - DIGI_FT4_ARENA_MIN);
    th_scene_free(&s);
}

/* a signal that starts before the capture (first symbols lost) still decodes through the LDPC code */
static void t_early(void)
{
    th_scene_t s;
    static const sig_t g = { "CQ SP6ABC JO81", 1500.0, -0.95, -4.0 };
    make_scene(&s, &g, 1, 12000.0, 0, 830);
    run_engine(&s, DIGI_IN_REAL_12K, 0, 0);
    show("early");
    check_sig("early", &g, 0.5, 0.012, 0);
    th_scene_free(&s);
}

int main(int argc, char **argv)
{
    int all = argc < 2;
#define WANT(name) (all || ({ int w_ = 0; for (int i_ = 1; i_ < argc; i_++) if (!strcmp(argv[i_], name)) w_ = 1; w_; }))
    if (WANT("api")) t_api();
    if (WANT("direct")) t_direct();
    if (WANT("real12")) t_input(DIGI_IN_REAL_12K, 12000, 0, "real12k");
    if (WANT("iq12")) t_input(DIGI_IN_IQ_12K, 12000, 1, "iq12k");
    if (WANT("real8")) t_input(DIGI_IN_REAL_8K, 8000, 0, "real8k");
    if (WANT("multi")) t_multi();
    if (WANT("dt")) t_dt();
    if (WANT("edges")) t_edges();
    if (WANT("messages")) t_messages();
    if (WANT("noise")) t_noise();
    if (WANT("periods")) t_periods();
    if (WANT("accuracy")) t_accuracy();
    if (WANT("subtract")) t_subtract();
    if (WANT("stage2")) t_stage2();
    if (WANT("hash")) { t_hash(); t_hash_resolve(); }
    if (WANT("arena")) t_arena();
    if (WANT("robust")) t_robust();
    if (WANT("early")) t_early();
    if (WANT("abort")) t_abort();
    free(arena);
    return th_summary("test_ft4");
}
