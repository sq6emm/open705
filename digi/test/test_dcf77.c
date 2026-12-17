/* test_dcf77.c - DCF77 decoder: unit tests (phase-code sequence), synthetic IQ end to end (carrier offsets, drift, clock
 * error, 8 kS/s, summer time, leap second, announcements, noise only), timing accuracy, sweeps, off-air recordings.
 *   test_dcf77                                   unit + synthetic tests
 *   test_dcf77 sweep [seeds] [file]              C/N0 sweep: both paths / amplitude only / phase code only
 *   test_dcf77 c64 <file.c64> <rate> [offset_hz] decode a recording of complex float32 (I,Q) at `rate` (kiwi / ic7610 files: 2000)
 */
#include "lft_gen.h"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

static double g_t0;

static void t_unit(void)
{
    uint8_t c[512];
    char s[64];
    digi_dcf77_prn(c);
    for (int k = 0; k < 35; k++) s[k] = (char)('0' + c[k]);
    s[35] = 0;
    CHECK(!strcmp(s, "00000100011000010011100101010110000"), "prn start %s", s);
    int ones = 0; for (int k = 0; k < 512; k++) ones += c[k];
    CHECK(ones == 256, "prn ones %d", ones);
    /* chips 1..511 form an m-sequence (period 511): circular autocorrelation -1 at every non-zero lag */
    int bad = 0;
    for (int lag = 1; lag < 511; lag++) {
        int acc = 0;
        for (int k = 0; k < 511; k++) acc += (1 - 2 * c[1 + k]) * (1 - 2 * c[1 + (k + lag) % 511]);
        if (acc != -1) bad++;
    }
    CHECK(bad == 0, "m-sequence autocorrelation property fails at %d lags", bad);
    {   /* configuration floats that are not numbers are refused / defaulted (found by test/fuzz_all.c) */
        digi_dcf77_t *dd = malloc(sizeof *dd);
        digi_lf_cfg_t cc = { 0 };
        cc.offset_hz = NAN;       CHECK(digi_dcf77_init(dd, &cc) == DIGI_ERR_ARG, "offset NaN refused");
        cc.offset_hz = INFINITY;  CHECK(digi_dcf77_init(dd, &cc) == DIGI_ERR_ARG, "offset inf refused");
        cc.offset_hz = 0; cc.search_hz = NAN;      CHECK(digi_dcf77_init(dd, &cc) == 0, "search NaN -> default");
        cc.search_hz = INFINITY;  CHECK(digi_dcf77_init(dd, &cc) == 0, "search inf -> clamped");
        /* drop() keeps the pair count; a zeroed instance ignores it */
        static int16_t z[200];
        digi_lf_stats_t st;
        digi_dcf77_feed(dd, z, 100); digi_dcf77_drop(dd, 12345); digi_dcf77_drop(dd, 0); digi_dcf77_feed(dd, z, 7);
        digi_dcf77_drop(dd, 4000000u);                    /* long: the decoder restarts, the count goes on */
        digi_dcf77_stats(dd, &st);
        CHECK(st.in_pairs == 100u + 12345u + 7u + 4000000u, "pairs counted across drops: %llu", (unsigned long long)st.in_pairs);
        int guard = 0; while (digi_dcf77_step(dd, 1000) == DIGI_BUSY && guard < 100000) guard++;
        CHECK(guard < 2000, "catching up after the drops took %d steps", guard);
        digi_dcf77_drop(0, 5);
        free(dd);
    }
    /* the generator's calendar helpers against the decoder's: weekday of 2026-12-07 is Monday */
    CHECK(((digi_lf_days2000(2026, 12, 7) + 5) % 7) + 1 == 1, "weekday");
    /* the time code written by the test generator parses back (parity, BCD) */
    uint8_t x[60]; uint32_t wx = 1;
    int64_t um = (int64_t)digi_lf_days2000(2026, 12, 7) * 1440 + 3 * 60 + 13;      /* minute 03:13 UTC: code for 03:14 UTC = 04:14 CET */
    lft_dcf_bits(x, um, 0, 0, 0, &wx);
    int mn = 0, hr = 0; static const int w[8] = { 1, 2, 4, 8, 10, 20, 40, 80 };
    for (int k = 0; k < 7; k++) mn += x[21 + k] * w[k];
    for (int k = 0; k < 6; k++) hr += x[29 + k] * w[k];
    CHECK(mn == 14 && hr == 4 && x[20] == 1 && x[18] == 1 && x[17] == 0, "time code bits: %d:%d", hr, mn);
    int p = 0; for (int k = 21; k < 28; k++) p ^= x[k];
    CHECK(p == x[28], "parity P1");
}

typedef struct {
    double cn0, f0, off, drift, ppm, fs, seconds;
    int month_july, leap, a1, a2;
    double edge_s, t_start_off, pm_deg, pol;
    uint64_t seed; uint32_t cfgflags; int noise_only;
    double gap, stall_at, stall_len;      /* zero gaps of `gap` s every 30 s (from 5.5 s); the caller stops calling step() */
    double drop_at, drop_len, drop2_at, drop2_len;   /* samples really lost (not fed) and reported with digi_dcf77_drop() */
} scen_t;
typedef struct {
    int n, conf, wrong, n_pm, n_pred;
    double first_s, err_med_us, err_max_us, err_p95_us, cn0; float fqe;
    int minutes, failed; int agree_n; double agree_sum;
} outcome_t;

static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static void run_scen(const scen_t *s, outcome_t *o, lft_fixes_t *keep)
{
    lftgen_t *g = malloc(sizeof *g);
    lft_fixes_t *fx = keep ? keep : malloc(sizeof *fx);
    digi_dcf77_t *dec = aligned_alloc(64, (sizeof *dec + 63) & ~63ul);
    double base = (double)digi_lf_days2000(2026, s->month_july ? 7 : 12, s->month_july ? 15 : 7) * 86400.0 + 3 * 3600.0 + 14 * 60.0 + 23.37;
    if (s->leap) base = (double)digi_lf_days2000(2026, 12, 31) * 86400.0 + 23 * 3600.0 + 55 * 60.0 + 10.37;
    base += s->t_start_off;
    lftgen_init(g, 1, s->fs, s->cn0, s->f0, base, s->seed);
    g->drift = s->drift; g->ppm = s->ppm; g->cest = s->month_july; g->ann_a1 = s->a1; g->ann_a2 = s->a2;
    if (s->edge_s > 0) g->edge_s = s->edge_s;
    if (s->pm_deg > 0) g->pm_deg = s->pm_deg;
    if (s->pol != 0) g->dcf_polarity = (int)s->pol;
    if (s->leap) g->leap_minute = (int64_t)(digi_lf_days2000(2026, 12, 31) * 1440u + 23 * 60 + 59);
    if (s->noise_only) g->A = 0;
    fx->n = 0; fx->nres = 0;
    digi_lf_cfg_t c = { (float)s->off, (uint32_t)s->fs, lft_on_res, fx, lft_on_fix, fx, s->cfgflags, 0 };
    CHECK(digi_dcf77_init(dec, &c) == 0, "init");
    uint32_t blk = (uint32_t)(s->fs / 10);
    int16_t *buf = malloc(blk * 4);
    uint64_t total = (uint64_t)(s->seconds * s->fs);
    int dropped[2] = { 0, 0 };
    for (uint64_t done = 0; done < total; done += blk) {
        for (int q = 0; q < 2; q++) {
            double at = q ? s->drop2_at : s->drop_at, len = q ? s->drop2_len : s->drop_len;
            if (len > 0 && !dropped[q] && (double)done >= at * s->fs) {
                uint32_t np = (uint32_t)(len * s->fs);
                g->n += np; done += np; dropped[q] = 1;           /* the signal goes on, the samples are gone */
                digi_dcf77_drop(dec, np);
            }
        }
        lftgen_block(g, buf, blk);
        {   double tb = (double)done / s->fs;
            if (s->gap > 0) { double ph = fmod(tb, 30.0); if (ph >= 5.5 && ph < 5.5 + s->gap) memset(buf, 0, blk * 4); }
        }
        digi_dcf77_feed(dec, buf, blk);
        if (s->stall_len > 0 && (double)done / s->fs >= s->stall_at && (double)done / s->fs < s->stall_at + s->stall_len) continue;
        fx->now_s = (double)(done + blk) / s->fs;
        int guard = 0;
        while (digi_dcf77_step(dec, 2) == DIGI_BUSY && ++guard < 200) ;
        if (getenv("LFT_DBG") && ((done + blk) % (uint64_t)(s->fs * 10)) == 0) {
            digi_lf_stats_t st; digi_dcf77_stats(dec, &st);
            printf("   t=%5.0f state %d cn0 %.1f fe %+.3f mark %.1f pm %.2f tested %u conf %u failed %u\n", fx->now_s, st.state, st.cn0_dbhz, st.freq_err_hz, st.mark_sigma, st.pm_sigma, st.minutes, st.confirmed, st.failed);
        }
    }
    memset(o, 0, sizeof *o);
    o->first_s = -1;
    double errs[1024]; int ne = 0;
    double spt = s->fs * (1.0 + s->ppm * 1e-6);
    double lbound = s->leap ? (double)(g->leap_minute + 1) * 60.0 : 1e18;
    for (int i = 0; i < fx->n; i++) {
        const digi_lf_fix_t *f = &fx->fx[i];
        double lab = (double)f->utc_s, truth_t = lab + (lab >= lbound ? 1.0 : 0.0);
        double truth = (truth_t - base) * spt;
        double e = ((double)f->sample + f->frac - truth) / s->fs * 1e6;
        if (fabs(e) > 200000.0 || f->tz_hours != (s->month_july ? 2 : 1)) { o->wrong++; if (o->wrong < 4) printf("    WRONG fix: utc %u err %.0f us tz %d\n", f->utc_s, e, f->tz_hours); }
        else if (f->confirmed) { if (ne < 1024) errs[ne++] = e; }
        if (f->confirmed && o->first_s < 0) o->first_s = fx->t_emit[i];
        o->conf += f->confirmed; o->n_pm += (f->flags & DIGI_LF_PM_TIMING) != 0; o->n_pred += (f->flags & DIGI_LF_PREDICTED) != 0;
        if (f->agree != 255) { o->agree_n++; o->agree_sum += f->agree; }
        o->cn0 = f->cn0_dbhz;
    }
    o->n = fx->n;
    if (ne) { qsort(errs, (size_t)ne, sizeof(double), cmpd); o->err_med_us = errs[ne / 2]; o->err_p95_us = errs[(int)(ne * 0.95)]; double m = 0; for (int i = 0; i < ne; i++) if (fabs(errs[i]) > m) m = fabs(errs[i]); o->err_max_us = m; }
    digi_lf_stats_t st; digi_dcf77_stats(dec, &st); o->fqe = st.freq_err_hz; o->minutes = (int)st.minutes; o->failed = (int)st.failed;
    free(buf); free(dec); free(g); if (!keep) free(fx);
}

static void t_synth(void)
{
    #define S(...) { __VA_ARGS__ }
    static const struct { const char *name; scen_t s; int check_time; } tab[] = {
        /*            cn0   f0     off   drift ppm fs     secs  jul leap a1 a2 edge tstart pm   pol seed flags noise */
        { "off 0, 50 dB-Hz",        S(50, 0,      0,     0,   0, 12000, 330, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0), 1 },
        { "off -1500",              S(50, -1500, -1500,  0,   0, 12000, 330, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0), 1 },
        { "off +1000.3 (cfg 1000)", S(50, 1000.3, 1000,  0,   0, 12000, 330, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0), 1 },
        { "residual +3.7 Hz",       S(50, 3.7,    0,     0,   0, 12000, 330, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0), 1 },
        { "drift 0.05 Hz/s",        S(50, 500,  500,  0.05,   0, 12000, 330, 0, 0, 0, 0, 0, 0, 0, 0, 5, 0, 0), 1 },
        { "8 kS/s, -700 Hz",        S(50, -700, -700,    0,   0,  8000, 330, 0, 0, 0, 0, 0, 0, 0, 0, 6, 0, 0), 1 },
        { "clock +20 ppm, 45 dB",   S(45, 100,   100,    0,  20, 12000, 420, 0, 0, 0, 0, 0, 0, 0, 0, 7, 0, 0), 1 },
        { "summer time (CEST), A1+A2",S(50, 0,     0,    0,   0, 12000, 330, 1, 0, 1, 1, 0, 0, 0, 0, 8, 0, 0), 1 },
        { "smooth AM edges 1 ms, pol -1",S(50, 0,   0,   0,   0, 12000, 330, 0, 0, 0, 0, 0.001, 0, 0, -1, 9, 0, 0), 1 },
        { "AM path only (NO_PM)",   S(45, 0,      0,     0,   0, 12000, 330, 0, 0, 0, 0, 0, 0, 0, 0, 10, DIGI_LF_NO_PM, 0), 1 },
        { "PM path only (NO_AM)",   S(40, 0,      0,     0,   0, 12000, 330, 0, 0, 0, 0, 0, 0, 0, 0, 11, DIGI_LF_NO_AM, 0), 1 },
        { "2.1 s zero gaps every 30 s",S(45, 0,     0,     0,   0, 12000, 600, 0, 0, 0, 0, 0, 0, 0, 0, 13, 0, 0, 2.1, 0, 0), 0 },
        { "step() stalled 5 s at 100 s",S(45, 0,   0,     0,   0, 12000, 420, 0, 0, 0, 0, 0, 0, 0, 0, 14, 0, 0, 0, 100, 5), 1 },
        { "leap second (Dec 31)",   S(50, 0,      0,     0,   0, 12000, 600, 0, 1, 0, 1, 0, 0, 0, 0, 12, 0, 0), 1 },
        /* lost samples reported with digi_dcf77_drop(): 0.7 s at 100 s and 5 s at 150 s are ridden through, 200 s lost
         * at 300 s restart the decoder; the time stamps stay right throughout */
        { "drop 0.7 s, 5 s, 200 s",  S(50, 0,      0,     0,   0, 12000, 760, 0, 0, 0, 0, 0, 0, 0, 0, 15, 0, 0, 0, 0, 0, 100, 0.7, 300, 200), 1 },
        { "drop 5 s at 150 s",       S(50, 0,      0,     0,   0, 12000, 420, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, 0, 0, 0, 150, 5, 0, 0), 1 },
    };
    for (unsigned k = 0; k < sizeof tab / sizeof tab[0]; k++) {
        if (getenv("LFT_ONLY") && (unsigned)atoi(getenv("LFT_ONLY")) != k) continue;
        outcome_t o; lft_fixes_t *fx = malloc(sizeof *fx);
        scen_t sc = tab[k].s;
        run_scen(&sc, &o, fx);
        printf("  %-30s fixes %2d (conf %2d, pm-timed %2d, predicted %2d)  first %5.0f s  err med %+6.0f p95 %6.0f max %6.0f us  cn0 %4.1f  fe %+.2f Hz  agree %.0f%% wrong %d\n",
               tab[k].name, o.n, o.conf, o.n_pm, o.n_pred, o.first_s, o.err_med_us, o.err_p95_us, o.err_max_us, o.cn0, o.fqe, o.agree_n ? o.agree_sum / o.agree_n : -1.0, o.wrong);
        CHECK(o.wrong == 0, "%s: wrong time", tab[k].name);
        int expect_min = sc.leap ? 5 : 3;
        if (tab[k].check_time) {
        CHECK(o.conf >= expect_min, "%s: only %d confirmed fixes", tab[k].name, o.conf);
        CHECK(o.first_s > 0 && o.first_s < (sc.cfgflags & DIGI_LF_NO_PM ? 260.0 : 220.0), "%s: first fix at %.0f s", tab[k].name, o.first_s);
        }
        double lim = (sc.cfgflags & DIGI_LF_NO_PM) ? 4000.0 : 1000.0;
        if (o.conf) CHECK(o.err_max_us < lim, "%s: timing error up to %.0f us", tab[k].name, o.err_max_us);
        if (!(sc.cfgflags & DIGI_LF_NO_PM) && !(sc.cfgflags & DIGI_LF_NO_AM) && !sc.leap) CHECK(o.err_p95_us < 600.0, "%s: p95 timing %.0f us", tab[k].name, o.err_p95_us);
        double fexp = sc.f0 - sc.off - sc.ppm * 1e-6 * (77500.0 - sc.f0);
        CHECK(fabs(o.fqe - fexp) < 0.2 + 0.05 * 330, "%s: freq err %.3f (expected %.3f)", tab[k].name, o.fqe, fexp);
        if (!strncmp(tab[k].name, "summer", 6)) {
            int ok = 0, cest = 0;
            for (int i = 0; i < fx->n; i++) if (fx->fx[i].confirmed) { ok++; cest += (fx->fx[i].flags & DIGI_LF_DST) != 0; }
            CHECK(ok > 0 && cest == ok, "CEST flag %d of %d", cest, ok);
            int a1 = 0, a2 = 0; for (int i = 0; i < fx->n; i++) { a1 += (fx->fx[i].flags & DIGI_LF_ZONE_ANN) != 0; a2 += (fx->fx[i].flags & DIGI_LF_LEAP_ANN) != 0; }
            CHECK(a1 >= 1 && a2 >= 1, "announcement flags a1 %d a2 %d", a1, a2);
            CHECK(fx->nres >= 1 && strstr(fx->res[0].text, "CEST") && fx->res[0].mode == DIGI_DCF77, "result text '%s'", fx->nres ? fx->res[0].text : "-");
            if (fx->nres) printf("    result: '%s' snr %.1f freq %.2f aux %d\n", fx->res[fx->nres - 1].text, fx->res[fx->nres - 1].snr_db, fx->res[fx->nres - 1].freq_hz, (int)fx->res[fx->nres - 1].aux);
        }
        if (!strncmp(tab[k].name, "off 0", 5) && fx->nres) {
            CHECK(strstr(fx->res[0].text, "CET") && !strstr(fx->res[0].text, "CEST") && !strncmp(fx->res[0].text, "2026-12-07 ", 11), "result text '%s'", fx->res[0].text);
            printf("    result: '%s'\n", fx->res[0].text);
        }
        if (sc.drop2_len > 0) {
            int post = 0;
            for (int i = 0; i < fx->n; i++) if (fx->fx[i].confirmed && fx->t_emit[i] > sc.drop2_at + sc.drop2_len) post++;
            CHECK(post >= 1, "%s: no confirmed fix after the long loss", tab[k].name);
        }
        if (sc.leap) {
            int post = 0;
            for (int i = 0; i < fx->n; i++) if (fx->fx[i].confirmed && fx->fx[i].utc_s >= (uint32_t)((g_t0 * 0) + (digi_lf_days2000(2027, 1, 1) * 86400u))) post++;
            CHECK(post >= 1, "no confirmed fix after the leap second");
        }
        free(fx);
    }
    /* noise only: nothing */
    for (int k = 0; k < 3; k++) {
        scen_t s = { 40, 0, 0, 0, 0, k == 2 ? 8000 : 12000, 600, 0, 0, 0, 0, 0, 0, 0, 0, (uint64_t)(30 + k), DIGI_LF_FIX_UNCONFIRMED, 1, 0, 0, 0 };
        outcome_t o; run_scen(&s, &o, 0);
        printf("  noise only (%d): fixes %d, minutes tested %d\n", k, o.n, o.minutes);
        CHECK(o.n == 0, "noise only produced %d fixes", o.n);
    }
}

/* ---------------------------------------------------------------- sweep */
typedef struct { double first_s; int wrong; double err_med; } sw_t;
typedef struct { double cn0; uint32_t flags; double secs; } swc_t;

static void sw_task(int task, void *out, void *ctx)
{
    const swc_t *c = ctx; sw_t *r = out;
    scen_t s = { c->cn0, 0, 0, 0, 0, 12000, c->secs, 0, 0, 0, 0, 0, (double)(task * 1.7), 0, 0, (uint64_t)(5000 + task), c->flags, 0 };
    s.f0 = 1.3; s.off = 0;                    /* a residual of 1.3 Hz */
    outcome_t o; run_scen(&s, &o, 0);
    r->first_s = o.first_s; r->wrong = o.wrong; r->err_med = o.err_med_us;
}

static double cross(const double *x, const double *p, int n, double level)
{
    for (int i = 0; i + 1 < n; i++)
        if (p[i] < level && p[i + 1] >= level) return x[i] + (x[i + 1] - x[i]) * (level - p[i]) / (p[i + 1] - p[i]);
    return p[0] >= level ? x[0] : NAN;
}

static void sweep(int seeds, const char *file)
{
    FILE *f = fopen(file, "w");
    if (!f) f = stdout;
    static const double cn0[] = { 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30, 35, 40 };
    const int ncn = (int)(sizeof cn0 / sizeof cn0[0]);
    static const struct { uint32_t fl; const char *name; } md[] = {
        { 0, "both paths (AM + phase code)" }, { DIGI_LF_NO_PM, "amplitude path only (second marks + AM bits)" },
        { DIGI_LF_NO_AM, "phase-code path only (AM only finds the second mark)" } };
    fprintf(f, "DCF77 sweep: synthetic AWGN, IQ 12 kS/s, carrier 1.3 Hz from the nominal offset, %d runs per row, 900 s each.\n", seeds);
    fprintf(f, "Success = a confirmed minute (two consecutive minutes agree, or expected-frame fit) within the run.  C/N0 in dB-Hz.\n");
    fprintf(f, "wrong = fixes with a wrong time / second start off by > 0.2 s / wrong zone (must be 0).  err = median timing error [us].\n\n");
    int allwrong = 0;
    double x50[3], x90[3];
    for (int m = 0; m < 3; m++) {
        fprintf(f, "%s\n  C/N0  success  median time to first fix [s]  median timing err [us]  wrong\n", md[m].name);
        double succ[32], xs[32];
        for (int i = 0; i < ncn; i++) {
            swc_t c = { cn0[i], md[m].fl, 900.0 };
            sw_t *r = lft_parallel(seeds, sizeof(sw_t), 30, sw_task, &c);
            double ts[256], es[256]; int ok = 0, wr = 0;
            for (int k = 0; k < seeds; k++) { if (r[k].first_s > 0) { es[ok] = fabs(r[k].err_med); ts[ok++] = r[k].first_s; } wr += r[k].wrong; }
            qsort(ts, (size_t)ok, sizeof(double), cmpd); qsort(es, (size_t)ok, sizeof(double), cmpd);
            succ[i] = (double)ok / seeds; xs[i] = cn0[i]; allwrong += wr;
            fprintf(f, "  %4.0f  %5.0f %%  %20.0f %26.0f %12d\n", cn0[i], 100.0 * succ[i], ok ? ts[ok / 2] : -1.0, ok ? es[ok / 2] : -1.0, wr);
            munmap(r, sizeof(sw_t) * (size_t)seeds);
            fflush(f);
        }
        x50[m] = cross(xs, succ, ncn, 0.5); x90[m] = cross(xs, succ, ncn, 0.9);
        fprintf(f, "  C/N0 for 50 %% success: %.1f dB-Hz   for 90 %%: %.1f dB-Hz\n\n", x50[m], x90[m]);
    }
    fprintf(f, "total wrong fixes in the sweep: %d\n", allwrong);
    if (f != stdout) fclose(f);
    printf("sweep done, wrong fixes %d\n", allwrong);
    CHECK(allwrong == 0, "wrong time in the sweep");
}

/* ---------------------------------------------------------------- stress (wrong-time count) and CPU */
static void stress(int seeds)
{
    static const double cn0[] = { 12, 14, 16, 18 };
    static const uint32_t fl[] = { 0, DIGI_LF_NO_PM, DIGI_LF_NO_AM };
    int wrong = 0, runs = 0, ok = 0;
    for (int m = 0; m < 3; m++) for (unsigned i = 0; i < 4; i++) {
        swc_t c = { cn0[i], fl[m], 900.0 };
        sw_t *r = lft_parallel(seeds, sizeof(sw_t), 30, sw_task, &c);
        int w = 0, o = 0; for (int k = 0; k < seeds; k++) { w += r[k].wrong; o += r[k].first_s > 0; }
        printf("  mode %d  %2.0f dB-Hz: %d runs, %d with a fix, %d wrong fixes\n", m, cn0[i], seeds, o, w);
        wrong += w; runs += seeds; ok += o; munmap(r, sizeof(sw_t) * (size_t)seeds);
    }
    printf("stress: %d runs of 900 s, %d with a fix, %d wrong fixes\n", runs, ok, wrong);
    CHECK(wrong == 0, "wrong fixes in the stress run");
}

static void bench(void)
{
    enum { SECS = 600 };
    lftgen_t *g = malloc(sizeof *g);
    digi_dcf77_t *dec = aligned_alloc(64, (sizeof *dec + 63) & ~63ul);
    lft_fixes_t *fx = malloc(sizeof *fx);
    double base = (double)digi_lf_days2000(2026, 12, 7) * 86400.0 + 3 * 3600.0 + 14 * 60.0 + 23.37;
    int16_t *sig = malloc((size_t)SECS * 12000 * 4);
    lftgen_init(g, 1, 12000, 40, 0, base, 77);
    lftgen_block(g, sig, SECS * 12000);
    fx->n = fx->nres = 0;
    digi_lf_cfg_t c = { 0, 12000, lft_on_res, fx, lft_on_fix, fx, 0, 0 };
    digi_dcf77_init(dec, &c);
    double tf = 0, ts = 0, worst = 0;
    for (int blk = 0; blk < SECS * 10; blk++) {
        double a = th_now(); digi_dcf77_feed(dec, sig + (size_t)blk * 2400, 1200); double b = th_now();
        tf += b - a;
        while (digi_dcf77_step(dec, 1) == DIGI_BUSY) { double e = th_now(); if (e - b > worst) worst = e - b; ts += e - b; b = e; }
        { double e = th_now(); if (e - b > worst) worst = e - b; ts += e - b; }
    }
    printf("bench DCF77 (x86-64, gcc -O2, 1 core): %.0f s of signal: feed %.1f us/s, step %.1f us/s of signal, longest step(1) slice %.0f us, fixes %d\n",
           (double)SECS, tf / SECS * 1e6, ts / SECS * 1e6, worst * 1e6, fx->n);
    free(sig); free(g); free(dec); free(fx);
}

/* ---------------------------------------------------------------- timing accuracy vs C/N0 */
static void accuracy(int seeds)
{
    static const double cn0[] = { 20, 25, 30, 35, 40, 50 };
    printf("timing error of confirmed fixes (both paths, %d runs x 600 s, residual 1.3 Hz):\n  C/N0  pm-timed  median |err| [us]  p95 [us]  max [us]\n", seeds);
    for (unsigned i = 0; i < sizeof cn0 / sizeof cn0[0]; i++) {
        double all[4096]; int na = 0, npm = 0, nf = 0;
        for (int sd = 0; sd < seeds; sd++) {
            scen_t s = { cn0[i], 1.3, 0, 0, 0, 12000, 600, 0, 0, 0, 0, 0, sd * 2.3, 0, 0, (uint64_t)(9000 + sd), 0, 0 };
            lft_fixes_t *fx = malloc(sizeof *fx); outcome_t o;
            run_scen(&s, &o, fx);
            double base = (double)digi_lf_days2000(2026, 12, 7) * 86400.0 + 3 * 3600.0 + 14 * 60.0 + 23.37 + s.t_start_off;
            for (int k = 0; k < fx->n; k++) if (fx->fx[k].confirmed && na < 4096) {
                all[na++] = fabs(((double)fx->fx[k].sample + fx->fx[k].frac - ((double)fx->fx[k].utc_s - base) * 12000.0) / 12000.0 * 1e6);
                nf++; npm += (fx->fx[k].flags & DIGI_LF_PM_TIMING) != 0;
            }
            free(fx);
        }
        qsort(all, (size_t)na, sizeof(double), cmpd);
        printf("  %4.0f  %7.0f%%  %14.0f %12.0f %9.0f\n", cn0[i], nf ? 100.0 * npm / nf : 0.0, na ? all[na / 2] : -1, na ? all[(int)(na * 0.95)] : -1, na ? all[na - 1] : -1);
    }
}

/* ---------------------------------------------------------------- recordings (complex float32 interleaved) */
static void c64_run(const char *path, double rate, double off, double start_utc)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { printf("cannot open %s\n", path); return; }
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    uint32_t n = (uint32_t)(sz / 8);
    float *x = malloc((size_t)n * 8);
    if (fread(x, 8, n, fp) != n) { printf("short read\n"); fclose(fp); return; }
    fclose(fp);
    /* resample to 12 kS/s by zero-order-hold interpolation (the front end's boxcar then smooths): 2000 -> 12000 */
    uint32_t up = (uint32_t)(12000.0 / rate + 0.5);
    double pk = 0; for (uint32_t i = 0; i < n * 2 && i < 2000000; i++) if (fabs(x[i]) > pk) pk = fabs(x[i]);
    double sc = 8000.0 / (pk > 0 ? pk : 1);
    lft_fixes_t *fx = malloc(sizeof *fx);
    digi_dcf77_t *dec = aligned_alloc(64, (sizeof *dec + 63) & ~63ul);
    digi_lf_cfg_t c = { (float)off, 12000, lft_on_res, fx, lft_on_fix, fx, DIGI_LF_FIX_UNCONFIRMED, 0 };
    fx->n = fx->nres = 0;
    CHECK(digi_dcf77_init(dec, &c) == 0, "init");
    int16_t buf[2 * 1200];
    uint32_t bi = 0;
    double t0 = th_now();
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t u = 0; u < up; u++) {
            buf[2 * bi] = (int16_t)floor(x[2 * i] * sc + 0.5); buf[2 * bi + 1] = (int16_t)floor(x[2 * i + 1] * sc + 0.5);
            if (++bi == 1200) {
                digi_dcf77_feed(dec, buf, bi); bi = 0; fx->now_s = (double)i / rate;
                while (digi_dcf77_step(dec, 4) == DIGI_BUSY) ;
            }
        }
    }
    double cpu = th_now() - t0;
    digi_lf_stats_t st; digi_dcf77_stats(dec, &st);
    printf("  %s: %.0f s of signal, cpu %.2f s; state %d cn0 %.1f dB-Hz freq err %+.3f Hz mark z %.1f pm ratio %.1f; minutes tested %u confirmed %u failed %u\n",
           path, (double)n / rate, cpu, st.state, st.cn0_dbhz, st.freq_err_hz, st.mark_sigma, st.pm_sigma, st.minutes, st.confirmed, st.failed);
    for (int i = 0; i < fx->n; i++) {
        char t[48]; lft_zone_text(t, fx->fx[i].utc_s, "");
        double sec = ((double)fx->fx[i].sample + fx->fx[i].frac) / 12000.0;
        printf("    %s conf %d  t=%7.3f s  (%s)  pm %d pred %d acc %.0f us  agree %d%%\n", t, fx->fx[i].confirmed, sec,
               start_utc > 0 ? "" : "", (fx->fx[i].flags & DIGI_LF_PM_TIMING) != 0, (fx->fx[i].flags & DIGI_LF_PREDICTED) != 0, fx->fx[i].accuracy_us, fx->fx[i].agree);
        if (i > 25) { printf("    ...\n"); break; }
    }
    if (start_utc > 0) {            /* offset of each second start from the stated UTC start of the file: modulo 1 s */
        double e[256]; int ne = 0;
        for (int i = 0; i < fx->n && ne < 256; i++) {
            double sec = ((double)fx->fx[i].sample + fx->fx[i].frac) / 12000.0;
            double truth = (double)fx->fx[i].utc_s - start_utc;
            e[ne++] = (sec - truth) * 1000.0;
        }
        if (ne) { qsort(e, (size_t)ne, sizeof(double), cmpd); printf("  second start minus file start UTC (ms): median %+.2f  min %+.2f  max %+.2f over %d fixes\n", e[ne / 2], e[0], e[ne - 1], ne); }
        int nc = 0, nw = 0;
        for (int i = 0; i < fx->n; i++) if (fx->fx[i].confirmed) { nc++; double sec = ((double)fx->fx[i].sample + fx->fx[i].frac) / 12000.0; if (fabs(sec - ((double)fx->fx[i].utc_s - start_utc)) > 0.5) nw++; }
        printf("SUMMARY %s conf %d wrong %d cn0 %.1f state %d\n", path, nc, nw, st.cn0_dbhz, st.state);
        CHECK(nw == 0, "wrong time in %s", path);
    }
    free(x); free(fx); free(dec);
}

int main(int argc, char **argv)
{
    g_t0 = (double)digi_lf_days2000(2026, 12, 7) * 86400.0;
    if (argc >= 2 && !strcmp(argv[1], "sweep")) { sweep(argc > 2 ? atoi(argv[2]) : 20, argc > 3 ? argv[3] : "/o/dcf77_sweep.txt"); return th_summary("dcf77 sweep"); }
    if (argc >= 2 && !strcmp(argv[1], "stress")) { stress(argc > 2 ? atoi(argv[2]) : 100); return th_summary("dcf77 stress"); }
    if (argc >= 2 && !strcmp(argv[1], "bench")) { bench(); return 0; }
    if (argc >= 2 && !strcmp(argv[1], "accuracy")) { accuracy(argc > 2 ? atoi(argv[2]) : 8); return 0; }
    if (argc >= 4 && !strcmp(argv[1], "c64")) {
        c64_run(argv[2], atof(argv[3]), argc > 4 ? atof(argv[4]) : 0.0, argc > 5 ? atof(argv[5]) : 0.0);
        return th_summary("dcf77 c64");
    }
    printf("unit tests\n"); t_unit();
    printf("synthetic IQ\n"); t_synth();
    return th_summary("dcf77");
}
