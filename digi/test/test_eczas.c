/* test_eczas.c - e-CzasPL decoder: unit tests of the owner's codec (RS, CRC, frame), synthetic IQ end to end
 * (carrier offsets, drift, 8 kS/s, noise only, timing), sweep over C/N0, off-air recordings.
 *   test_eczas                       unit + synthetic tests
 *   test_eczas sweep [seeds] [file]  C/N0 sweep table (default /o/eczas_sweep.txt)
 *   test_eczas wav <file.wav> [offset_hz [rate]]   decode an audio recording (1 kHz tone = carrier)
 */
#include "lft_gen.h"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "digi_lft_ecz_tk.h"

static const double T0 = 0;        /* set in main */
static double g_t0;

/* ---------------------------------------------------------------- unit: codec */
static uint8_t crc8_ref(const uint8_t *bits, int n)     /* poly 0x07, init 0, bit by bit */
{
    uint8_t c = 0;
    for (int i = 0; i < n; i++) {
        int fb = ((c >> 7) & 1) ^ bits[i];
        c = (uint8_t)(c << 1);
        if (fb) c ^= 0x07;
    }
    return c;
}

static void t_codec(void)
{
    th_rng_t r; th_seed(&r, 5);
    /* RS(15,9): up to 3 symbol errors corrected, 4 never "corrected" back to the original */
    for (int trial = 0; trial < 300; trial++) {
        uint8_t cw[15], orig[15], bad[15];
        for (int i = 6; i < 15; i++) cw[i] = (uint8_t)(th_uniform(&r) * 16);
        memset(cw, 0, 6);
        frame_rs_encode(cw);
        memcpy(orig, cw, 15);
        memcpy(bad, cw, 15);
        CHECK(frame_rs_decode(bad) == 0 && !memcmp(bad, orig, 15), "rs clean word");
        for (int ne = 1; ne <= 4; ne++) {
            memcpy(bad, orig, 15);
            int used[15] = { 0 };
            for (int e = 0; e < ne; e++) {
                int p; do p = (int)(th_uniform(&r) * 15); while (used[p]);
                used[p] = 1; bad[p] ^= (uint8_t)(1 + (int)(th_uniform(&r) * 15));
            }
            int rc = frame_rs_decode(bad);
            if (ne <= 3) CHECK(rc == ne && !memcmp(bad, orig, 15), "rs %d errors: rc %d", ne, rc);
            else CHECK(rc < 0 || memcmp(bad, orig, 15) != 0, "rs 4 errors turned into the original?!");
        }
    }
    /* CRC-8 against a bitwise reference; frame round trip */
    for (int trial = 0; trial < 200; trial++) {
        uint8_t b[40];
        for (int i = 0; i < 40; i++) b[i] = th_uniform(&r) < 0.5;
        CHECK(frame_crc8(b) == crc8_ref(b, 40), "crc8 mismatch");
    }
    for (int trial = 0; trial < 100; trial++) {
        uint8_t bits[FRAME_BITS]; frame_info_t fi;
        uint32_t n3 = 281260860u + (uint32_t)(th_uniform(&r) * 1000000);
        uint8_t tz = (uint8_t)(th_uniform(&r) * 4), fl = (uint8_t)(th_uniform(&r) * 32);
        frame_build(n3, tz, fl, bits);
        CHECK(bits[0] == 0 && bits[1] == 1 && bits[16] == 0 && bits[17] == 1 && bits[18] == 1, "preamble bits");
        memset(&fi, 0, sizeof fi);
        CHECK(frame_check_bits(bits, &fi) == 1 && fi.n3 == n3 && fi.tz == tz && fi.ls == (fl & 1) && fi.tzc == ((fl >> 2) & 1), "frame round trip");
        bits[90] ^= 1;                                   /* CRC bit */
        CHECK(frame_check_bits(bits, &fi) == 0, "frame with a wrong CRC accepted");
    }
    /* RS with erasures: 2 erasures + 1 error */
    {
        uint8_t cw[15], orig[15], er[2] = { 3, 11 };
        for (int i = 6; i < 15; i++) cw[i] = (uint8_t)(i * 7 & 15);
        memset(cw, 0, 6); frame_rs_encode(cw); memcpy(orig, cw, 15);
        cw[3] ^= 5; cw[11] ^= 9; cw[8] ^= 2;
        CHECK(frame_rs_decode_erasures(cw, er, 2) >= 0 && !memcmp(cw, orig, 15), "rs erasures");
    }
    /* calendar helpers */
    {
        int y, mo, d, h, mi, s;
        uint32_t t = digi_lf_days2000(2026, 12, 7) * 86400u + 3 * 3600u + 14 * 60u + 5;
        digi_lf_civil(t, &y, &mo, &d, &h, &mi, &s);
        CHECK(y == 2026 && mo == 12 && d == 7 && h == 3 && mi == 14 && s == 5, "civil %d-%d-%d %d:%d:%d", y, mo, d, h, mi, s);
        CHECK(digi_lf_days2000(2000, 3, 1) == 60 && digi_lf_days2000(2001, 1, 1) == 366 && digi_lf_days2000(2100, 3, 1) == digi_lf_days2000(2100, 2, 28) + 1, "days2000");
        digi_lf_civil(digi_lf_days2000(2028, 2, 29) * 86400u + 86399u, &y, &mo, &d, &h, &mi, &s);
        CHECK(y == 2028 && mo == 2 && d == 29 && h == 23 && mi == 59 && s == 59, "leap day");
    }
}

/* ---------------------------------------------------------------- scenarios */
typedef struct {
    double cn0, f0, off, drift, ppm, fs, seconds, lvl0;
    int slot_mod, tz, flags, noise_only; uint64_t seed; uint32_t cfgflags;
    double gap, stall_at, stall_len;      /* zero gaps of `gap` s every 30 s (from 5.5 s); the caller stops calling step() */
    double drop_at, drop_len, drop2_at, drop2_len;   /* samples really lost (not fed) and reported with digi_eczas_drop() */
} scen_t;
typedef struct { int n, wrong; double first_s, err_med_us, err_max_us; int confirmed_n; int minimal_state; float fqe; } outcome_t;

static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static void run_scen(const scen_t *s, outcome_t *o, lft_fixes_t *keep)
{
    lftgen_t *g = malloc(sizeof *g);
    lft_fixes_t *fx = keep ? keep : malloc(sizeof *fx);
    digi_eczas_t *dec = aligned_alloc(64, (sizeof *dec + 63) & ~63ul);
    lftgen_init(g, 0, s->fs, s->cn0, s->f0, g_t0, s->seed);
    g->drift = s->drift; g->ppm = s->ppm; g->ecz_slot_mod = s->slot_mod ? s->slot_mod : 1; g->ecz_tz = s->tz; g->ecz_flags = s->flags;
    if (s->lvl0 != 0) g->lvl0_deg = s->lvl0;
    if (s->noise_only) g->A = 0;
    fx->n = 0; fx->nres = 0;
    digi_lf_cfg_t c = { (float)s->off, (uint32_t)s->fs, lft_on_res, fx, lft_on_fix, fx, s->cfgflags, 0 };
    CHECK(digi_eczas_init(dec, &c) == 0, "init");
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
                digi_eczas_drop(dec, np);
            }
        }
        lftgen_block(g, buf, blk);
        {   double tb = (double)done / s->fs;
            if (s->gap > 0) { double ph = fmod(tb, 30.0); if (ph >= 5.5 && ph < 5.5 + s->gap) memset(buf, 0, blk * 4); }
        }
        digi_eczas_feed(dec, buf, blk);
        if (s->stall_len > 0 && (double)done / s->fs >= s->stall_at && (double)done / s->fs < s->stall_at + s->stall_len) continue;
        fx->now_s = (double)(done + blk) / s->fs;
        int guard = 0;
        while (digi_eczas_step(dec, 2) == DIGI_BUSY && ++guard < 100) ;
    }
    memset(o, 0, sizeof *o);
    o->first_s = -1;
    double errs[1024]; int ne = 0;
    double spt = s->fs * (1.0 + s->ppm * 1e-6);
    for (int i = 0; i < fx->n; i++) {
        const digi_lf_fix_t *f = &fx->fx[i];
        double truth = ((double)f->utc_s - g_t0) * spt;
        double e = ((double)f->sample + f->frac - truth) / s->fs * 1e6;
        if (fabs(e) > 100000.0) o->wrong++;
        else if (f->confirmed) { if (ne < 1024) errs[ne++] = e; }
        if (f->confirmed && o->first_s < 0) o->first_s = fx->t_emit[i];
        o->confirmed_n += f->confirmed;
    }
    o->n = fx->n;
    if (ne) { qsort(errs, (size_t)ne, sizeof(double), cmpd); o->err_med_us = errs[ne / 2]; double m = 0; for (int i = 0; i < ne; i++) if (fabs(errs[i]) > m) m = fabs(errs[i]); o->err_max_us = m; }
    digi_lf_stats_t st; digi_eczas_stats(dec, &st); o->fqe = st.freq_err_hz;
    free(buf); free(dec); free(g); if (!keep) free(fx);
}

static void t_synth(void)
{
    static const struct { const char *name; scen_t s; } tab[] = {
        { "off 0 Hz",          { 60, 0, 0, 0, 0, 12000, 40, 0, 1, 1, 0, 0, 1, 0 } },
        { "off -1500 Hz",      { 60, -1500, -1500, 0, 0, 12000, 40, 0, 1, 1, 0, 0, 2, 0 } },
        { "off +1000.3 (cfg 1000)", { 60, 1000.3, 1000, 0, 0, 12000, 40, 0, 1, 2, 5, 0, 3, 0 } },
        { "residual +13.7 Hz",  { 60, 13.7, 0, 0, 0, 12000, 40, 0, 1, 1, 0, 0, 4, 0 } },
        { "residual -33 Hz",    { 55, -33.0, 0, 0, 0, 12000, 40, 0, 1, 1, 0, 0, 9, 0 } },
        { "drift 0.05 Hz/s",    { 60, 500, 500, 0.05, 0, 12000, 60, 0, 1, 1, 0, 0, 5, 0 } },
        { "8 kS/s, +700 Hz",    { 60, 700, 700, 0, 0, 8000, 40, 0, 1, 1, 0, 0, 6, 0 } },
        { "clock +50 ppm",      { 60, 300, 300, 0, 50, 12000, 60, 0, 1, 1, 0, 0, 7, 0 } },
        { "lvl0 -32 deg, 40 dB",{ 40, 0, 0, 0, 0, 12000, 60, -32, 1, 1, 0, 0, 8, 0 } },
        { "2.1 s zero gaps / 30 s", { 50, 0, 0, 0, 0, 12000, 100, 0, 1, 1, 0, 0, 13, 0, 2.1, 0, 0 } },
        { "step() stalled 5 s at 20 s", { 50, 0, 0, 0, 0, 12000, 80, 0, 1, 1, 0, 0, 14, 0, 0, 20, 5 } },
        /* lost samples reported with digi_eczas_drop(): 0.7 s at 20 s is ridden through, 150 s lost at 60 s restart
         * the decoder; the time stamps stay right throughout */
        { "drop 0.7 s and 150 s",  { 50, 0, 0, 0, 0, 12000, 260, 0, 1, 1, 0, 0, 15, 0, 0, 0, 0, 20, 0.7, 60, 150 } },
        { "drop 4 s at 30 s",      { 50, 0, 0, 0, 0, 12000, 80, 0, 1, 1, 0, 0, 16, 0, 0, 0, 0, 30, 4, 0, 0 } },
    };
    for (unsigned k = 0; k < sizeof tab / sizeof tab[0]; k++) {
        outcome_t o; lft_fixes_t *fx = malloc(sizeof *fx);
        run_scen(&tab[k].s, &o, fx);
        printf("  %-26s fixes %2d confirmed %2d  first %5.1f s  err median %+7.0f us  max %6.0f us  freq err %+.2f Hz  wrong %d\n",
               tab[k].name, o.n, o.confirmed_n, o.first_s, o.err_med_us, o.err_max_us, o.fqe, o.wrong);
        CHECK(o.wrong == 0, "%s: wrong time", tab[k].name);
        CHECK(o.confirmed_n >= 3, "%s: only %d confirmed fixes", tab[k].name, o.confirmed_n);
        CHECK(o.first_s > 0 && o.first_s < 14.0, "%s: first fix at %.1f s", tab[k].name, o.first_s);
        CHECK(o.err_max_us < 3000.0, "%s: timing error up to %.0f us", tab[k].name, o.err_max_us);
        double fexp = tab[k].s.f0 - tab[k].s.off - tab[k].s.ppm * 1e-6 * (225000.0 - tab[k].s.f0);
        CHECK(fabs(o.fqe - fexp) < 1.0 + 0.05 * 60, "%s: freq err %.2f", tab[k].name, o.fqe);
        if (tab[k].s.drop_len > 0) {
            double after = tab[k].s.drop2_len > 0 ? tab[k].s.drop2_at + tab[k].s.drop2_len : tab[k].s.drop_at + tab[k].s.drop_len;
            int post = 0;
            for (int i = 0; i < fx->n; i++) if (fx->fx[i].confirmed && fx->t_emit[i] > after) post++;
            CHECK(post >= 3, "%s: %d confirmed fixes after the loss", tab[k].name, post);
        }
        if (k == 0) {            /* configuration floats that are not numbers (found by test/fuzz_all.c); pair count across drops */
            digi_eczas_t *de = malloc(sizeof *de);
            digi_lf_cfg_t cc = { 0 };
            static int16_t z[200];
            digi_lf_stats_t st;
            cc.offset_hz = NAN;      CHECK(digi_eczas_init(de, &cc) == DIGI_ERR_ARG, "offset NaN refused");
            cc.offset_hz = -INFINITY; CHECK(digi_eczas_init(de, &cc) == DIGI_ERR_ARG, "offset inf refused");
            cc.offset_hz = 0; cc.search_hz = NAN;     CHECK(digi_eczas_init(de, &cc) == 0, "search NaN -> default");
            cc.search_hz = INFINITY; CHECK(digi_eczas_init(de, &cc) == 0, "search inf -> clamped");
            digi_eczas_feed(de, z, 100); digi_eczas_drop(de, 12345); digi_eczas_drop(de, 0); digi_eczas_feed(de, z, 7);
            digi_eczas_drop(de, 4000000u);
            digi_eczas_stats(de, &st);
            CHECK(st.in_pairs == 100u + 12345u + 7u + 4000000u, "pairs counted across drops: %llu", (unsigned long long)st.in_pairs);
            int guard = 0; while (digi_eczas_step(de, 1000) == DIGI_BUSY && guard < 100000) guard++;
            CHECK(guard < 2000, "catching up after the drops took %d steps", guard);
            digi_eczas_drop(0, 5);
            free(de);
        }
        if (k == 2) {            /* flags / text / result of the tz 2 fix */
            int ok = 0;
            for (int i = 0; i < fx->n; i++) if (fx->fx[i].confirmed && fx->fx[i].tz_hours == 2 && (fx->fx[i].flags & DIGI_LF_DST) && (fx->fx[i].flags & DIGI_LF_ZONE_ANN)) ok++;
            CHECK(ok >= 3, "flags DST + zone change not reported (%d)", ok);
            CHECK(fx->nres >= 1 && fx->res[0].mode == DIGI_ECZAS && strstr(fx->res[0].text, "CEST") && strlen(fx->res[0].text) > 20, "result text '%s'", fx->nres ? fx->res[0].text : "-");
            if (fx->nres) printf("    result text: '%s' aux %d snr %.1f f %.2f\n", fx->res[fx->nres - 1].text, (int)fx->res[fx->nres - 1].aux, fx->res[fx->nres - 1].snr_db, fx->res[fx->nres - 1].freq_hz);
        }
        free(fx);
    }
    /* noise only: nothing, in 3 runs of 5 minutes at the two rates; the signal absent */
    for (int k = 0; k < 3; k++) {
        scen_t s = { 40, 0, 0, 0, 0, k == 2 ? 8000 : 12000, 300, 0, 1, 1, 0, 1, (uint64_t)(20 + k), DIGI_LF_FIX_UNCONFIRMED, 0, 0, 0 };
        outcome_t o; run_scen(&s, &o, 0);
        printf("  noise only (%d): fixes %d\n", k, o.n);
        CHECK(o.n == 0, "noise only produced %d fixes", o.n);
    }
    /* a gap: the caller stops stepping for 3 s (ring overrun), the decoder recovers and stays right */
}

/* ---------------------------------------------------------------- sweep */
typedef struct { double first_s; int wrong, n; } sw_t;
typedef struct { double cn0; int mod; int seeds; double secs; double fs; } swc_t;

static void sw_task(int task, void *out, void *ctx)
{
    const swc_t *c = ctx; sw_t *r = out;
    scen_t s = { c->cn0, 7.3, 0, 0, 0, c->fs, c->secs, 0, c->mod, 1, 0, 0, (uint64_t)(1000 + task), 0 };
    outcome_t o; run_scen(&s, &o, 0);
    r->first_s = o.first_s; r->wrong = o.wrong; r->n = o.confirmed_n;
}

static double cross(const double *x, const double *p, int n, double level)   /* x ascending C/N0, p success rate */
{
    for (int i = 0; i + 1 < n; i++)
        if (p[i] < level && p[i + 1] >= level) return x[i] + (x[i + 1] - x[i]) * (level - p[i]) / (p[i + 1] - p[i]);
    return p[0] >= level ? x[0] : NAN;
}

static void sweep(int seeds, const char *file)
{
    FILE *f = fopen(file, "w");
    if (!f) f = stdout;
    static const double cn0[] = { 24, 26, 28, 30, 32, 34, 36, 38, 40, 44, 50 };
    const int ncn = (int)(sizeof cn0 / sizeof cn0[0]);
    static const struct { int mod; const char *name; } ms[] = { { 1, "a time frame in every 3 s slot" }, { 4, "a time frame in every 4th slot (12 s)" } };
    fprintf(f, "e-CzasPL sweep: synthetic AWGN, IQ 12 kS/s, carrier +7.3 Hz from the nominal offset, %d runs per row, 180 s each.\n", seeds);
    fprintf(f, "Success = a confirmed fix (three agreeing frames) within the run.  C/N0 in dB-Hz (SNR in 2500 Hz = C/N0 - 34 dB).\n");
    fprintf(f, "wrong = fixes whose time or second start was off by > 0.1 s (must be 0).\n\n");
    int allwrong = 0;
    for (int m = 0; m < 2; m++) {
        fprintf(f, "%s\n  C/N0  success  median first fix [s]  wrong\n", ms[m].name);
        double succ[32], xs[32];
        for (int i = 0; i < ncn; i++) {
            swc_t c = { cn0[i], ms[m].mod, seeds, 180.0, 12000 };
            sw_t *r = lft_parallel(seeds, sizeof(sw_t), 24, sw_task, &c);
            double ts[256]; int ok = 0, wr = 0;
            for (int k = 0; k < seeds; k++) { if (r[k].first_s > 0) ts[ok++] = r[k].first_s; wr += r[k].wrong; }
            qsort(ts, (size_t)ok, sizeof(double), cmpd);
            succ[i] = (double)ok / seeds; xs[i] = cn0[i]; allwrong += wr;
            fprintf(f, "  %4.0f  %5.0f %%  %10.1f %20d\n", cn0[i], 100.0 * succ[i], ok ? ts[ok / 2] : -1.0, wr);
            munmap(r, sizeof(sw_t) * (size_t)seeds);
        }
        fprintf(f, "  C/N0 for 50 %% success: %.1f dB-Hz   for 90 %%: %.1f dB-Hz\n\n", cross(xs, succ, ncn, 0.5), cross(xs, succ, ncn, 0.9));
    }
    fprintf(f, "total wrong fixes in the sweep: %d\n", allwrong);
    if (f != stdout) { fclose(f); }
    printf("sweep done, wrong fixes %d\n", allwrong);
    CHECK(allwrong == 0, "wrong time in the sweep");
}

/* ---------------------------------------------------------------- stress and CPU */
static void stress(int seeds)
{
    static const double cn0[] = { 26, 28, 30, 32 };
    int wrong = 0, runs = 0, ok = 0;
    for (unsigned i = 0; i < 4; i++) {
        swc_t c = { cn0[i], 1, seeds, 180.0, 12000 };
        sw_t *r = lft_parallel(seeds, sizeof(sw_t), 30, sw_task, &c);
        int w = 0, o = 0; for (int k = 0; k < seeds; k++) { w += r[k].wrong; o += r[k].first_s > 0; }
        printf("  %2.0f dB-Hz: %d runs, %d with a fix, %d wrong fixes\n", cn0[i], seeds, o, w);
        wrong += w; runs += seeds; ok += o; munmap(r, sizeof(sw_t) * (size_t)seeds);
    }
    printf("stress: %d runs of 180 s, %d with a fix, %d wrong fixes\n", runs, ok, wrong);
    CHECK(wrong == 0, "wrong fixes in the stress run");
}

static void bench(void)
{
    enum { SECS = 120 };
    lftgen_t *g = malloc(sizeof *g);
    digi_eczas_t *dec = aligned_alloc(64, (sizeof *dec + 63) & ~63ul);
    lft_fixes_t *fx = malloc(sizeof *fx);
    int16_t *sig = malloc((size_t)SECS * 12000 * 4);
    lftgen_init(g, 0, 12000, 35, 0, g_t0, 77);
    lftgen_block(g, sig, SECS * 12000);
    fx->n = fx->nres = 0;
    digi_lf_cfg_t c = { 0, 12000, lft_on_res, fx, lft_on_fix, fx, 0, 0 };
    digi_eczas_init(dec, &c);
    double tf = 0, ts = 0, worst = 0;
    for (int blk = 0; blk < SECS * 10; blk++) {
        double a = th_now(); digi_eczas_feed(dec, sig + (size_t)blk * 2400, 1200); double b = th_now();
        tf += b - a;
        while (digi_eczas_step(dec, 1) == DIGI_BUSY) { double e = th_now(); if (e - b > worst) worst = e - b; ts += e - b; b = e; }
        { double e = th_now(); if (e - b > worst) worst = e - b; ts += e - b; }
    }
    printf("bench e-CzasPL (x86-64, gcc -O2, 1 core): %d s of signal: feed %.1f us/s, step %.1f us/s of signal, longest step(1) slice %.0f us, fixes %d\n",
           SECS, tf / SECS * 1e6, ts / SECS * 1e6, worst * 1e6, fx->n);
    free(sig); free(g); free(dec); free(fx);
}

/* ---------------------------------------------------------------- off-air audio (1 kHz tone) */
static void wav_run(const char *path, double off, double rate_in, int conj)
{
    uint32_t rate, n;
    int16_t *x = th_wav_read(path, &rate, &n);
    if (!x) { printf("cannot read %s\n", path); return; }
    (void)rate_in;
    if (rate == 48000) {                       /* 6:1 mean (the tone is at 1 kHz) */
        for (uint32_t i = 0; i + 6 <= n; i += 6) { int s = 0; for (int k = 0; k < 6; k++) s += x[i + k]; x[i / 6] = (int16_t)(s / 6); }
        n /= 6; rate = 8000;
    }
    /* audio -> analytic IQ at 8 kS/s: Hilbert by a 63-tap windowed FIR, delay compensated by delaying I */
    enum { NT = 63 };
    static double h[NT];
    for (int k = 0; k < NT; k++) { int m = k - NT / 2; h[k] = (m & 1) ? 2.0 / (M_PI * m) * (0.54 + 0.46 * cos(M_PI * m / (NT / 2 + 1))) : 0.0; }
    int16_t *iq = malloc((size_t)n * 4);
    for (uint32_t i = 0; i < n; i++) {
        double q = 0;
        for (int k = 0; k < NT; k++) { long j = (long)i - (k - NT / 2); if (j >= 0 && j < (long)n) q += h[k] * x[j]; }
        iq[2 * i] = x[i]; iq[2 * i + 1] = (int16_t)floor((conj ? -q : q) + 0.5);
    }
    lft_fixes_t *fx = malloc(sizeof *fx);
    digi_eczas_t *dec = aligned_alloc(64, (sizeof *dec + 63) & ~63ul);
    digi_lf_cfg_t c = { (float)off, rate, lft_on_res, fx, lft_on_fix, fx, DIGI_LF_FIX_UNCONFIRMED, 0 };
    fx->n = fx->nres = 0;
    CHECK(digi_eczas_init(dec, &c) == 0, "init");
    for (uint32_t i = 0; i < n; i += 800) {
        uint32_t k = n - i < 800 ? n - i : 800;
        digi_eczas_feed(dec, iq + 2 * i, k);
        while (digi_eczas_step(dec, 2) == DIGI_BUSY) ;
    }
    digi_lf_stats_t st; digi_eczas_stats(dec, &st);
    printf("  %s: %.1f s, %d fixes (%d confirmed), cn0 %.1f freq err %+.2f Hz, frames ok %u bad %u\n", path, (double)n / rate, fx->n,
           fx->nres, st.cn0_dbhz, st.freq_err_hz, st.minutes, st.failed);
    for (int i = 0; i < fx->n && i < 14; i++) {
        char t[48]; lft_zone_text(t, fx->fx[i].utc_s, "");
        printf("    %s  start at %.3f s  conf %d  acc %.0f us  tz %d flags %02x\n", t, ((double)fx->fx[i].sample + fx->fx[i].frac) / rate, fx->fx[i].confirmed, fx->fx[i].accuracy_us, fx->fx[i].tz_hours, fx->fx[i].flags);
    }
    free(iq); free(x); free(fx); free(dec);
}

int main(int argc, char **argv)
{
    g_t0 = (double)digi_lf_days2000(2026, 12, 7) * 86400.0 + 3 * 3600.0 + 14 * 60.0 + 23.37;
    (void)T0;
    if (argc >= 2 && !strcmp(argv[1], "sweep")) { sweep(argc > 2 ? atoi(argv[2]) : 20, argc > 3 ? argv[3] : "/o/eczas_sweep.txt"); return th_summary("eczas sweep"); }
    if (argc >= 2 && !strcmp(argv[1], "stress")) { stress(argc > 2 ? atoi(argv[2]) : 100); return th_summary("eczas stress"); }
    if (argc >= 2 && !strcmp(argv[1], "bench")) { bench(); return 0; }
    if (argc >= 3 && !strcmp(argv[1], "wav")) { wav_run(argv[2], argc > 3 ? atof(argv[3]) : 1000.0, 0, argc > 4 ? atoi(argv[4]) : 0); return th_summary("eczas wav"); }
    printf("codec / calendar unit tests\n"); t_codec();
    printf("synthetic IQ\n"); t_synth();
    return th_summary("eczas");
}
