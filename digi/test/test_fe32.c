/* test_fe32.c - front end for the IF-DSP's 32-bit IQ streams (ifdsp/CONTRACT.md 6.3): scaling, pass band, image and
 * alias rejection, side-band sense, group delay, block-floating gain, clipping, 16 / 32-bit equivalence, the s16
 * converter for the LF time decoders, FT8 end to end at three input levels.
 * Usage: test_fe32 [unit] [ft8]   (default: both) */
#include "th.h"

#define FS32 2147483648.0                       /* full scale of the 32-bit stream */

static int32_t sat32(double v) { v = floor(v + 0.5); return v > 2147483647.0 ? 2147483647 : v < -2147483648.0 ? (int32_t)(-2147483647 - 1) : (int32_t)v; }

/* scene (float, any unit) * k -> int32 pairs I, Q.  48 kS/s scenes are what stream modes 1 / 3 carry: 24-bit samples
 * left-justified, and the low byte holds a tag (here: a counter), which the front end has to ignore. */
static int32_t *scene32(const th_scene_t *s, double k)
{
    uint32_t n = 2u * s->n;
    int32_t *o = malloc(sizeof *o * n);
    if (s->fs == 48000.0) for (uint32_t i = 0; i < n; i++) o[i] = (int32_t)((uint32_t)sat32((double)s->x[i] * k / 256.0) << 8 | ((i / 2u + (i & 1u) * 0x55u) & 0xFFu));
    else for (uint32_t i = 0; i < n; i++) o[i] = sat32((double)s->x[i] * k);
    return o;
}

/* run a whole int32 buffer through an initialised front end in blocks of blk frames */
static int16_t *run32(digi_fe_t *fe, const int32_t *x, uint32_t n, uint32_t blk, uint32_t *nout)
{
    int16_t *o = malloc(sizeof *o * (digi_fe_max_out(fe, n) + 2u * (n / blk + 2u)));
    uint32_t no = 0;
    for (uint32_t i = 0; i < n; i += blk) no += digi_fe_run32(fe, x + 2u * (size_t)i, n - i < blk ? n - i : blk, o + no);
    *nout = no;
    return o;
}

static digi_fe32_cfg_t fixed(float center, int e) { digi_fe32_cfg_t c = { center, 0.0f, 0, DIGI_AGC_FIXED, (int8_t)e }; return c; }

/* complex amplitude of the component at f in an 8 kS/s buffer, samples a .. n-500 */
static double tone_cplx(const int16_t *x, uint32_t n, double f, uint32_t a, double *ph)
{
    double sr = 0, si = 0; uint32_t m = 0;
    for (uint32_t i = a; i + 500 < n; i++, m++) { double p = 2 * M_PI * f * i / 8000.0; sr += x[i] * cos(p); si -= x[i] * sin(p); }
    if (ph) *ph = atan2(si, sr);
    return 2.0 * hypot(sr, si) / (m ? m : 1);
}
static double tone_amp(const int16_t *x, uint32_t n, double f) { return tone_cplx(x, n, f, 2000, 0); }
static double rms16(const int16_t *x, uint32_t a, uint32_t b) { double s = 0; for (uint32_t i = a; i < b; i++) s += (double)x[i] * x[i]; return sqrt(s / (b - a)); }

/* one complex tone (amplitude amp of full scale, IQ offset f) through a front end; returns the output */
static int16_t *tone_run(digi_in_t in, const digi_fe32_cfg_t *c, double f, double amp, double secs, uint32_t *no, digi_fe_t *fe_out)
{
    th_scene_t s; digi_fe_t fe;
    double fs = in == DIGI_IN_IQ32_48K ? 48000.0 : 12000.0;
    th_scene_init(&s, fs, secs, 1, 0);
    th_scene_add_tone(&s, f, amp, 0, secs);
    int32_t *x = scene32(&s, FS32);
    if (digi_fe_init32(&fe, in, c)) { printf("init32 failed\n"); exit(2); }
    int16_t *o = run32(&fe, x, s.n, (uint32_t)(fs / 20.0), no);
    if (fe_out) *fe_out = fe;
    free(x); th_scene_free(&s);
    return o;
}

static const struct { digi_in_t in; const char *name; double fs; } INP[2] = { { DIGI_IN_IQ32_12K, "iq32_12k", 12000 }, { DIGI_IN_IQ32_48K, "iq32_48k", 48000 } };

static void t_args(void)
{
    digi_fe_t fe; int16_t o[64]; int32_t x[32] = { 0 }; int16_t x16[32] = { 0 };
    digi_fe32_cfg_t c = fixed(1500, 0);
    CHECK(digi_fe_init32(&fe, DIGI_IN_IQ_12K, &c) == DIGI_ERR_ARG, "init32 refuses a 16-bit input type");
    CHECK(digi_fe_init32(0, DIGI_IN_IQ32_12K, &c) == DIGI_ERR_ARG, "init32 null");
    c.center_hz = 4600; CHECK(digi_fe_init32(&fe, DIGI_IN_IQ32_12K, &c) == DIGI_ERR_ARG, "centre above 4500 refused");
    c.center_hz = -600; CHECK(digi_fe_init32(&fe, DIGI_IN_IQ32_12K, &c) == DIGI_ERR_ARG, "centre below -500 refused");
    c = fixed(0, 99);   CHECK(digi_fe_init32(&fe, DIGI_IN_IQ32_12K, &c) == DIGI_ERR_ARG, "gain exponent out of range refused");
    CHECK(digi_fe_init32(&fe, DIGI_IN_IQ32_12K, 0) == 0, "init32 with defaults");
    CHECK(fe.agc.mode == DIGI_AGC_AUTO, "default gain mode auto");
    CHECK(digi_fe_run(&fe, x16, 16, o) == 0, "the s16 entry does nothing on a 32-bit front end");
    CHECK(digi_fe_init(&fe, DIGI_IN_IQ32_12K, 0, 0) == 0 && fe.in == DIGI_IN_IQ32_12K, "plain init accepts the 32-bit types");
    CHECK(digi_fe_init(&fe, DIGI_IN_IQ32_48K, 0, 0) == 0 && digi_fe_max_out(&fe, 4800) >= 800 && digi_fe_max_out(&fe, 4800) <= 804, "48k max_out %u", digi_fe_max_out(&fe, 4800));
    CHECK(digi_fe_init(&fe, DIGI_IN_IQ_12K, 0, 0) == 0 && digi_fe_run32(&fe, x, 16, o) == 0, "the 32-bit entry does nothing on an s16 front end");
    CHECK(digi_fe_init(&fe, (digi_in_t)(DIGI_IN_IQ32_48K + 1), 0, 0) == DIGI_ERR_ARG, "unknown input type");
}

/* level in -> level out, exact scaling: output amplitude = input amplitude (of full scale) * 32768 * 2^exp */
static void t_level(void)
{
    /* (0.9 of full scale: the abrupt start of the test tone overshoots by 9 %; exp 20 is below the 24-bit resolution of 48 kS/s) */
    static const struct { int e; double amp; } cs[] = { { 0, 0.5 }, { 0, 0.9 }, { 8, 0.25 / 256 }, { 16, 0.25 / 65536 }, { -1, 0.9 }, { 20, 0.25 / 1048576 } };
    for (unsigned k = 0; k < 2; k++)
        for (unsigned i = 0; i < sizeof cs / sizeof cs[0] - k; i++) {
            digi_fe32_cfg_t c = fixed(1500, cs[i].e); uint32_t no; digi_fe_t fe;
            int16_t *o = tone_run(INP[k].in, &c, -500.0, cs[i].amp, 1.5, &no, &fe);
            double want = cs[i].amp * 32768.0 * pow(2.0, cs[i].e), got = tone_amp(o, no, 1000.0), db = 20 * log10(got / want);
            CHECK(fabs(db) < 0.02, "%s exp %d: tone %.1f, want %.1f (%+.3f dB)", INP[k].name, cs[i].e, got, want, db);
            CHECK(fabs(digi_fe_gain_db(&fe) - 6.0206 * cs[i].e) < 0.01, "%s gain_db %.3f for exp %d", INP[k].name, digi_fe_gain_db(&fe), cs[i].e);
            CHECK(fe.clipped == 0, "%s exp %d: %u clipped", INP[k].name, cs[i].e, fe.clipped);
            CHECK(abs((int)no - 12000) <= 2, "%s output count %u", INP[k].name, no);
            free(o);
        }
    {   /* extra linear gain multiplies; gain_db reports the product */
        digi_fe32_cfg_t c = fixed(1500, 4); c.gain = 0.5f; uint32_t no; digi_fe_t fe;
        int16_t *o = tone_run(DIGI_IN_IQ32_12K, &c, 300.0, 0.01, 1.5, &no, &fe);
        double want = 0.01 * 32768.0 * 16 * 0.5, got = tone_amp(o, no, 1800.0);
        CHECK(fabs(20 * log10(got / want)) < 0.02, "user gain: %.1f want %.1f", got, want);
        CHECK(fabs(digi_fe_gain_db(&fe) - (6.0206 * 4 - 6.0206)) < 0.01, "user gain in gain_db %.3f", digi_fe_gain_db(&fe));
        free(o);
    }
}

/* pass band: audio 300 .. 3700 Hz within +-0.1 dB; the edges 200 / 3800 are in the transition band (reported) */
static void t_flat(void)
{
    for (unsigned k = 0; k < 2; k++) {
        double worst = 0, wf = 0, e200 = 0, e3800 = 0;
        digi_fe32_cfg_t c = fixed(1500, 0);
        for (double f = 200; f <= 3800; f += 100) {
            uint32_t no; int16_t *o = tone_run(INP[k].in, &c, f - 1500.0, 0.25, 1.5, &no, 0);
            double db = 20 * log10(tone_amp(o, no, f) / 8192.0);
            if (f == 200) e200 = db; else if (f == 3800) e3800 = db;
            else if (fabs(db) > fabs(worst)) { worst = db; wf = f; }
            free(o);
        }
        printf("  fe %s: 300..3700 Hz worst %+.4f dB at %g Hz; 200 Hz %+.2f dB, 3800 Hz %+.2f dB\n", INP[k].name, worst, wf, e200, e3800);
        CHECK(fabs(worst) < 0.1, "%s flatness %.3f dB at %.0f", INP[k].name, worst, wf);
        CHECK(e200 > -6.0 && e3800 > -6.0, "%s band edges %.2f / %.2f dB", INP[k].name, e200, e3800);
    }
}

/* image / alias rejection: a tone whose audio frequency u = offset + 1500 is outside 0 .. 4000 must not appear anywhere
 * in 200 .. 3800 Hz.  Reference = what an in-band tone of the same input level would give (2^20 LSB: exp 6, half scale). */
static double leak_db(digi_in_t in, double off, double *at)
{
    digi_fe32_cfg_t c = fixed(1500, 6); uint32_t no; double worst = -300;
    int16_t *o = tone_run(in, &c, off, 0.5, 1.5, &no, 0);
    for (double f = 200; f <= 3800; f += 12.5) {
        double db = 20 * log10((tone_amp(o, no, f) + 1e-6) / (0.5 * 32768.0 * 64.0));
        if (db > worst) { worst = db; *at = f; }
    }
    free(o);
    return worst;
}
static void t_alias(void)
{
    /* 12 kS/s: u from -4500 to 7500 (offsets -6000 .. +6000) */
    static const double o12[] = { -1700, -1750, -1800, -2000, -2500, -3000, -4000, -5000, -5900, 2700, 2750, 2800, 3000, 3500, 4500, 5500, 5900 };
    double worst = -300, wo = 0, at = 0, a;
    for (unsigned i = 0; i < sizeof o12 / sizeof o12[0]; i++) { double d = leak_db(DIGI_IN_IQ32_12K, o12[i], &a); if (d > worst) { worst = d; wo = o12[i]; at = a; } }
    printf("  fe iq32_12k: stop band (audio <= -200 or >= 4200 Hz): worst leak %.1f dB (offset %+g Hz appears at %g Hz)\n", worst, wo, at);
    CHECK(worst < -78.0, "iq32_12k stop band %.1f dB at offset %+.0f", worst, wo);
    /* 48 kS/s: the same plus everything that folds at 12 kS/s in the first stage */
    static const double o48[] = { -1700, -2000, -4000, -5900, 2700, 3000, 4500, 5900, 6500, -7000, 8000, -9000, 9700, 10300, -10500, 11000, -11500, 12000, 12500, -13000, 13700,
                                  -14500, 16000, -18000, 20000, -22000, 23000, -23500, 23900 };
    worst = -300;
    for (unsigned i = 0; i < sizeof o48 / sizeof o48[0]; i++) { double d = leak_db(DIGI_IN_IQ32_48K, o48[i], &a); if (d > worst) { worst = d; wo = o48[i]; at = a; } }
    printf("  fe iq32_48k: stop band: worst leak %.1f dB (offset %+g Hz appears at %g Hz)\n", worst, wo, at);
    CHECK(worst < -78.0, "iq32_48k stop band %.1f dB at offset %+.0f", worst, wo);
}

/* side-band sense, slot order, centre */
static void t_sense(void)
{
    for (unsigned k = 0; k < 2; k++) {
        uint32_t no; int16_t *o; digi_fe32_cfg_t c;
        c = fixed(1500, 0); o = tone_run(INP[k].in, &c, +700.0, 0.25, 1.0, &no, 0);
        /* (20 LSB = -52 dB: the leakage of the rectangular measuring window, not of the filter) */
        CHECK(tone_amp(o, no, 2200) > 8000 && tone_amp(o, no, 800) < 20, "%s: +700 Hz of the IQ centre is audio 2200", INP[k].name); free(o);
        c.flags = DIGI_FE_F_CONJ; o = tone_run(INP[k].in, &c, +700.0, 0.25, 1.0, &no, 0);
        CHECK(tone_amp(o, no, 800) > 8000 && tone_amp(o, no, 2200) < 20, "%s: CONJ swaps the side band", INP[k].name); free(o);
        /* the same tone given as Q, I pairs: swap the scene by hand */
        {
            th_scene_t s; digi_fe_t fe; th_scene_init(&s, INP[k].fs, 1.0, 1, 0); th_scene_add_tone(&s, 700.0, 0.25, 0, 1.0);
            for (uint32_t i = 0; i < s.n; i++) { float t = s.x[2 * i]; s.x[2 * i] = s.x[2 * i + 1]; s.x[2 * i + 1] = t; }
            int32_t *x = scene32(&s, FS32);
            c = fixed(1500, 0); c.flags = DIGI_FE_F_QI; digi_fe_init32(&fe, INP[k].in, &c);
            o = run32(&fe, x, s.n, 777, &no);
            CHECK(tone_amp(o, no, 2200) > 8000 && tone_amp(o, no, 800) < 20, "%s: QI order", INP[k].name);
            free(o); free(x); th_scene_free(&s);
        }
        c = fixed(0, 0); o = tone_run(INP[k].in, &c, +1000.0, 0.25, 1.0, &no, 0);
        CHECK(fabs(20 * log10(tone_amp(o, no, 1000) / 8192.0)) < 0.05, "%s: centre 0: +1000 Hz is audio 1000 (%.1f)", INP[k].name, tone_amp(o, no, 1000)); free(o);
        c = fixed(0, 0); c.flags = DIGI_FE_F_CONJ; o = tone_run(INP[k].in, &c, -1000.0, 0.25, 1.0, &no, 0);
        CHECK(fabs(20 * log10(tone_amp(o, no, 1000) / 8192.0)) < 0.05, "%s: centre 0 + CONJ (LSB): -1000 Hz is audio 1000", INP[k].name); free(o);
        c = fixed(1234.5f, 0); o = tone_run(INP[k].in, &c, +400.0, 0.25, 1.0, &no, 0);     /* a centre without a short mixer table */
        CHECK(fabs(20 * log10(tone_amp(o, no, 1634.5) / 8192.0)) < 0.05, "%s: centre 1234.5: +400 Hz is audio 1634.5 (%.1f)", INP[k].name, tone_amp(o, no, 1634.5)); free(o);
        c = fixed(4500, 0); o = tone_run(INP[k].in, &c, -3000.0, 0.25, 1.0, &no, 0);
        CHECK(fabs(20 * log10(tone_amp(o, no, 1500) / 8192.0)) < 0.05, "%s: centre 4500: -3000 Hz is audio 1500", INP[k].name); free(o);
    }
    {   /* 48 kS/s: the low byte of the words is the stream's tag (CONTRACT 6.3.1) and must not reach the audio */
        th_scene_t s; digi_fe_t fe; uint32_t no; digi_fe32_cfg_t c = fixed(1500, 16);
        th_scene_init(&s, 48000, 1.0, 1, 0);
        int32_t *x = scene32(&s, 1.0);
        for (uint32_t i = 0; i < s.n; i++) { x[2 * i] = (int32_t)(~i & 0xFCu); x[2 * i + 1] = (int32_t)(i & 0xFFu); }   /* silence + tags, I then Q */
        digi_fe_init32(&fe, DIGI_IN_IQ32_48K, &c);
        int16_t *o = run32(&fe, x, s.n, 2400, &no);
        int nz = 0; for (uint32_t i = 0; i < no; i++) nz += o[i] != 0;
        CHECK(nz == 0, "48k: tag bytes leak into the audio (%d non-zero samples)", nz);
        free(o); free(x); th_scene_free(&s);
    }
}

/* group delay reported by digi_fe_delay: measured from the phase slope between two tones */
static void t_delay(void)
{
    for (unsigned k = 0; k < 2; k++) {
        digi_fe32_cfg_t c = fixed(1500, 0); uint32_t no; digi_fe_t fe; double p1, p2;
        int16_t *o = tone_run(INP[k].in, &c, -500.0, 0.25, 1.5, &no, &fe); tone_cplx(o, no, 1000.0, 2000, &p1); free(o);
        o = tone_run(INP[k].in, &c, -480.0, 0.25, 1.5, &no, &fe); tone_cplx(o, no, 1020.0, 2000, &p2); free(o);
        /* input tone: phase 2 pi f t at the input; audio = Re(exp(j(2 pi f_iq (t - D)) + j 2 pi c t)): phase at t = 0 is -2 pi f_iq D...
         * the mixers add no delay, so d(phase)/d(f) = -2 pi D */
        double d = p2 - p1; while (d > M_PI) d -= 2 * M_PI; while (d < -M_PI) d += 2 * M_PI;
        double D = -d / (2 * M_PI * 20.0) * 8000.0;
        printf("  fe %s: group delay measured %.3f, reported %.3f output samples (%.3f ms)\n", INP[k].name, D, digi_fe_delay(&fe), digi_fe_delay(&fe) / 8.0);
        CHECK(fabs(D - digi_fe_delay(&fe)) < 0.05, "%s delay %.3f vs %.3f", INP[k].name, D, digi_fe_delay(&fe));
    }
}

/* automatic block-floating gain */
static int16_t *noise_run(digi_fe_t *fe, digi_in_t in, double dbfs, double secs, uint64_t seed, uint32_t blk, uint32_t *no)
{
    th_scene_t s; th_rng_t r; double fs = in == DIGI_IN_IQ32_48K ? 48000.0 : 12000.0;
    th_scene_init(&s, fs, secs, 1, pow(10.0, dbfs / 20.0)); th_seed(&r, seed); th_scene_noise(&s, &r);
    int32_t *x = scene32(&s, FS32);
    int16_t *o = run32(fe, x, s.n, blk, no);
    free(x); th_scene_free(&s);
    return o;
}
static void t_agc(void)
{
    static const double lv[] = { -20, -50, -80, -110, -130, -150 };
    for (unsigned k = 0; k < 2; k++)
        for (unsigned i = 0; i < sizeof lv / sizeof lv[0] - k; i++) {       /* 48 kS/s: 24-bit words cannot carry -150 dBFS */
            digi_fe_t fe; uint32_t no; digi_fe_init32(&fe, INP[k].in, 0);
            int16_t *o = noise_run(&fe, INP[k].in, lv[i], 3.0, 5, 600, &no);
            double out = rms16(o, 8000, no);
            /* noise of sigma per component, white over the input band: the 8 kS/s real output keeps the +-2 kHz part: power
             * sigma^2 * 2 * (4000 / fs) per ... measured against the reported input-referred level instead */
            double in_db = 20 * log10(out / 32768.0) - digi_fe_gain_db(&fe);
            CHECK(out >= 900 && out < 2300, "%s %g dBFS: output rms %.0f not in the target window", INP[k].name, lv[i], out);
            CHECK(fabs(in_db - digi_fe_level_dbfs(&fe)) < 0.5, "%s %g dBFS: level %.2f vs out - gain %.2f", INP[k].name, lv[i], digi_fe_level_dbfs(&fe), in_db);
            /* white complex noise, sigma per component at fs: the real output holds 2 sigma^2 * (band 3900 / fs) / 2 ... = sigma^2 * 3900 / fs */
            double expect = lv[i] + 10 * log10(3900.0 / INP[k].fs);
            CHECK(fabs(digi_fe_level_dbfs(&fe) - expect) < 0.6, "%s %g dBFS: reported level %.2f, expected %.2f", INP[k].name, lv[i], digi_fe_level_dbfs(&fe), expect);
            CHECK(fe.clipped == 0, "%s %g dBFS: %u clipped", INP[k].name, lv[i], fe.clipped);
            CHECK(fe.agc.steps <= 3, "%s %g dBFS: %u gain changes", INP[k].name, lv[i], fe.agc.steps);
            if (k == 0) printf("  agc %s noise %g dBFS: exp %d gain %.1f dB out rms %.0f level %.1f dBFS, %u changes\n", INP[k].name, lv[i], fe.agc.exp, digi_fe_gain_db(&fe), out, digi_fe_level_dbfs(&fe), fe.agc.steps);
            free(o);
        }
    {   /* deterministic and independent of the block size */
        digi_fe_t a, b, c2; uint32_t na, nb, nc;
        digi_fe_init32(&a, DIGI_IN_IQ32_12K, 0); digi_fe_init32(&b, DIGI_IN_IQ32_12K, 0); digi_fe_init32(&c2, DIGI_IN_IQ32_12K, 0);
        int16_t *oa = noise_run(&a, DIGI_IN_IQ32_12K, -70, 2.0, 9, 600, &na), *ob = noise_run(&b, DIGI_IN_IQ32_12K, -70, 2.0, 9, 1, &nb), *oc = noise_run(&c2, DIGI_IN_IQ32_12K, -70, 2.0, 9, 4099, &nc);
        CHECK(na == nb && na == nc && !memcmp(oa, ob, na * 2) && !memcmp(oa, oc, na * 2), "output depends on the block size (%u %u %u)", na, nb, nc);
        CHECK(a.agc.exp == b.agc.exp && a.agc.steps == b.agc.steps, "gain state depends on the block size");
        free(oa); free(ob); free(oc);
    }
    {   /* level steps: +50 dB in the middle (fast attack, few clipped samples), then back (slow recovery) */
        th_scene_t s; th_rng_t r; digi_fe_t fe; uint32_t no;
        th_scene_init(&s, 12000, 6.0, 1, 0); th_seed(&r, 11);
        for (uint32_t i = 0; i < 2 * s.n; i++) { double sg = (i / 2 >= 24000 && i / 2 < 48000) ? pow(10.0, -40.0 / 20) : pow(10.0, -90.0 / 20); s.x[i] = (float)(sg * th_gauss(&r)); }
        int32_t *x = scene32(&s, FS32);
        digi_fe_init32(&fe, DIGI_IN_IQ32_12K, 0);
        int16_t *o = run32(&fe, x, s.n, 600, &no);
        double r1 = rms16(o, 12000, 15900), r2a = rms16(o, 16400, 17000), r2 = rms16(o, 24000, 31000), r3 = rms16(o, 44000, 47000);
        printf("  agc step: rms before %.0f, 50..125 ms after +50 dB %.0f, later %.0f, 1.5 s after -50 dB %.0f; clipped %u, changes %u\n", r1, r2a, r2, r3, fe.clipped, fe.agc.steps);
        CHECK(r1 >= 900 && r1 < 2300, "before the step %.0f", r1);
        CHECK(r2a < 8200 && r2a > 250, "50 ms after the step up the gain has not followed: rms %.0f", r2a);
        CHECK(r2 >= 250 && r2 < 4200, "after the step up %.0f", r2);
        CHECK(r3 >= 900 && r3 < 2300, "1.5 s after the step down %.0f", r3);
        CHECK(fe.clipped > 0 && fe.clipped < 200, "clipped %u samples at a +50 dB step", fe.clipped);
        free(o);
        /* HOLD: nothing changes */
        digi_fe_init32(&fe, DIGI_IN_IQ32_12K, 0);
        uint32_t n1; int16_t *o1 = malloc(sizeof *o1 * 20000);
        n1 = digi_fe_run32(&fe, x, 18000, o1);                       /* 1.5 s of -90 dBFS */
        int e0 = fe.agc.exp; uint32_t st0 = fe.agc.steps;
        digi_fe_agc(&fe, DIGI_AGC_HOLD, 0);
        n1 = digi_fe_run32(&fe, x + 2 * 30000, 12000, o1);           /* the loud part */
        CHECK(fe.agc.exp == e0 && fe.agc.steps == st0, "HOLD: exponent moved %d -> %d", e0, fe.agc.exp);
        CHECK(fe.clipped > 1000, "HOLD: the loud part must clip (%u)", fe.clipped);
        digi_fe_agc(&fe, DIGI_AGC_FIXED, 3);
        n1 = digi_fe_run32(&fe, x, 2400, o1);
        CHECK(fe.agc.exp == 3 && fabs(digi_fe_gain_db(&fe) - 18.062) < 0.01, "FIXED sets the exponent (%d)", fe.agc.exp);
        digi_fe_agc(&fe, DIGI_AGC_AUTO, 0);
        n1 = digi_fe_run32(&fe, x, 12000, o1);
        CHECK(fe.agc.exp == e0, "AUTO again: exponent %d, was %d", fe.agc.exp, e0);
        (void)n1; free(o1); free(x); th_scene_free(&s);
    }
    {   /* digital silence, then a signal: the gain is at its maximum and comes down without a long burst of clipping */
        th_scene_t s; th_rng_t r; digi_fe_t fe; uint32_t no;
        th_scene_init(&s, 12000, 3.0, 1, 0); th_seed(&r, 12);
        for (uint32_t i = 2 * 12000; i < 2 * s.n; i++) s.x[i] = (float)(pow(10.0, -30.0 / 20) * th_gauss(&r));
        int32_t *x = scene32(&s, FS32);
        digi_fe_init32(&fe, DIGI_IN_IQ32_12K, 0);
        int16_t *o = run32(&fe, x, s.n, 600, &no);
        CHECK(fe.clipped < 200, "after silence: %u clipped", fe.clipped);
        CHECK(rms16(o, 20000, no) >= 250 && rms16(o, 20000, no) < 4200, "after silence: rms %.0f", rms16(o, 20000, no));
        free(o); free(x); th_scene_free(&s);
    }
}

static void t_clip(void)
{
    digi_fe32_cfg_t c = fixed(1500, 2); uint32_t no; digi_fe_t fe;
    int16_t *o = tone_run(DIGI_IN_IQ32_12K, &c, 0.0, 0.5, 1.0, &no, &fe);        /* 2x over full scale */
    int mx = -40000, mn = 40000; for (uint32_t i = 0; i < no; i++) { if (o[i] > mx) mx = o[i]; if (o[i] < mn) mn = o[i]; }
    CHECK(mx == 32767 && mn == -32768, "saturation values %d %d", mn, mx);
    CHECK(fe.clipped > no / 2 && fe.clipped < no, "clipped %u of %u", fe.clipped, no);
    free(o);
    c = fixed(1500, 0); o = tone_run(DIGI_IN_IQ32_12K, &c, 0.0, 0.9, 1.0, &no, &fe);
    CHECK(fe.clipped == 0, "a tone at 0.9 of full scale does not clip at exp 0, abrupt start included (%u)", fe.clipped);
    free(o);
    {   /* input words at the int32 limits: no overflow anywhere */
        int32_t x[2 * 600]; int16_t out[420];
        for (int i = 0; i < 600; i++) { x[2 * i] = (i & 1) ? 2147483647 : (-2147483647 - 1); x[2 * i + 1] = (i & 2) ? 2147483647 : (-2147483647 - 1); }
        c = fixed(1500, 24); digi_fe_init32(&fe, DIGI_IN_IQ32_12K, &c);
        uint32_t n = digi_fe_run32(&fe, x, 600, out); int bad = 0;
        for (uint32_t i = 0; i < n; i++) bad += out[i] != 32767 && out[i] != -32768 && abs(out[i]) > 32767;
        CHECK(n == 400 && bad == 0, "extreme input: %u outputs", n);
    }
}

/* 16-bit data carried in the 32-bit words gives what full-resolution data gives, within the 16-bit quantisation; and the
 * 32-bit path agrees with the s16 IQ path on level */
static void t_equiv(void)
{
    th_scene_t s; th_rng_t r; uint32_t na, nb, nc;
    th_scene_init(&s, 12000, 2.0, 1, 300.0); th_seed(&r, 21);
    th_scene_add_tone(&s, -400.0, 3000.0, 0, 2.0); th_scene_add_tone(&s, 900.0, 500.0, 0, 2.0);
    th_scene_noise(&s, &r);
    int16_t *x16 = th_scene_s16(&s, 0);
    int32_t *xa = scene32(&s, 65536.0), *xb = malloc(sizeof *xb * 2 * s.n);
    for (uint32_t i = 0; i < 2 * s.n; i++) xb[i] = (int32_t)x16[i] * 65536;
    digi_fe_t fa, fb; digi_fe32_cfg_t c = fixed(1500, 0);
    digi_fe_init32(&fa, DIGI_IN_IQ32_12K, &c); digi_fe_init32(&fb, DIGI_IN_IQ32_12K, &c);
    int16_t *oa = run32(&fa, xa, s.n, 600, &na), *ob = run32(&fb, xb, s.n, 600, &nb);
    int md = 0; double sd = 0;
    for (uint32_t i = 0; i < na; i++) { int d = abs(oa[i] - ob[i]); if (d > md) md = d; sd += (double)d * d; }
    printf("  equivalence: s16 data in 32-bit words vs full resolution: max difference %d LSB, rms %.2f LSB\n", md, sqrt(sd / na));
    CHECK(na == nb && md <= 3 && sqrt(sd / na) < 0.7, "16-bit data in the 32-bit path differs by %d LSB (rms %.2f)", md, sqrt(sd / na));
    int16_t *oc = th_fe(&s, DIGI_IN_IQ_12K, 0, &nc);
    double a32 = tone_amp(oa, na, 1100.0), a16 = tone_amp(oc, nc, 1100.0), b32 = tone_amp(oa, na, 2400.0), b16 = tone_amp(oc, nc, 2400.0);
    printf("  equivalence: tone at 1100 Hz %.1f (32-bit) %.1f (s16 path), at 2400 Hz %.1f / %.1f\n", a32, a16, b32, b16);
    CHECK(fabs(20 * log10(a32 / a16)) < 0.05 && fabs(20 * log10(b32 / b16)) < 0.1, "32-bit and s16 IQ paths disagree on level");
    CHECK(fabs(20 * log10(a32 / 3000.0)) < 0.05, "absolute level %.1f", a32);
    free(oa); free(ob); free(oc); free(xa); free(xb); free(x16); th_scene_free(&s);
}

/* int32 IQ -> s16 IQ for the LF time decoders (they have their own decimator) */
static void t_iq16(void)
{
    digi_iq16_t c; int16_t o[16];
    static const int32_t x[] = { 65536, -65536, 32768, -32768, 32767, -32769, 2147483647, (-2147483647 - 1), 98304, -98304, 3 * 65536 + 100, 0 };
    digi_iq16_init(&c, 0, DIGI_AGC_FIXED, 0);
    digi_iq16_run(&c, x, 6, o);
    CHECK(o[0] == 1 && o[1] == -1 && o[6] == 32767 && o[7] == -32768 && o[10] == 3 && o[11] == 0, "exp 0: %d %d %d %d %d", o[0], o[1], o[6], o[7], o[10]);
    CHECK(abs(o[2]) <= 1 && abs(o[3]) <= 1 && o[4] == 0, "exp 0 rounding: %d %d %d %d", o[2], o[3], o[4], o[5]);
    CHECK(c.clipped == 1, "exp 0: only the word 0x7FFFFFFF rounds past full scale (%u)", c.clipped);
    digi_iq16_init(&c, 0, DIGI_AGC_FIXED, 16);
    static const int32_t y[] = { 5, -7, 32767, -32768, 32768, -32769, 100000, -100000 };
    digi_iq16_run(&c, y, 4, o);
    CHECK(o[0] == 5 && o[1] == -7 && o[2] == 32767 && o[3] == -32768 && o[4] == 32767 && o[5] == -32768 && o[6] == 32767, "exp 16: the low 16 bits, saturated");
    CHECK(c.clipped == 4, "exp 16 clipped %u", c.clipped);
    digi_iq16_init(&c, DIGI_FE_F_QI | DIGI_FE_F_CONJ, DIGI_AGC_FIXED, 16);
    digi_iq16_run(&c, y, 1, o);
    CHECK(o[0] == -7 && o[1] == -5, "QI + CONJ: %d %d", o[0], o[1]);
    CHECK(fabs(digi_iq16_gain_db(&c) - 96.33) < 0.01, "iq16 gain_db %.2f", digi_iq16_gain_db(&c));
    /* automatic: noise at -100 dBFS + a carrier 20 dB above it comes out near the target, the gain is reported, and the carrier
     * amplitude is exactly input * gain */
    th_scene_t s; th_rng_t r; th_scene_init(&s, 12000, 4.0, 1, pow(10.0, -100.0 / 20)); th_seed(&r, 31);
    th_scene_add_tone(&s, 100.0, pow(10.0, -80.0 / 20), 0, 4.0); th_scene_noise(&s, &r);
    int32_t *xs = scene32(&s, FS32); int16_t *os = malloc(sizeof *os * 2 * s.n);
    digi_iq16_init(&c, 0, DIGI_AGC_AUTO, 0);
    for (uint32_t i = 0; i < s.n; i += 600) digi_iq16_run(&c, xs + 2 * i, 600, os + 2 * i);
    double sr = 0, si = 0, pw = 0; uint32_t a = 24000, m = 0;
    for (uint32_t i = a; i < s.n; i++, m++) { double p = 2 * M_PI * 100.0 * i / 12000.0; sr += os[2 * i] * cos(p) + os[2 * i + 1] * sin(p); si += os[2 * i + 1] * cos(p) - os[2 * i] * sin(p); pw += (double)os[2 * i] * os[2 * i] + (double)os[2 * i + 1] * os[2 * i + 1]; }
    double amp = hypot(sr, si) / m, in_db = 20 * log10(amp / 32768.0) - digi_iq16_gain_db(&c), rms = sqrt(pw / (2.0 * m));
    printf("  iq16 auto: exp %d (%.1f dB), rms per component %.0f, carrier referred to the input %.2f dBFS, %u changes, %u clipped\n", c.agc.exp, digi_iq16_gain_db(&c), rms, in_db, c.agc.steps, c.clipped);
    CHECK(rms >= 900 && rms < 2300, "iq16 auto rms %.0f", rms);
    CHECK(fabs(in_db + 80.0) < 0.1, "iq16 auto: carrier %.2f dBFS", in_db);
    CHECK(c.clipped == 0 && c.agc.steps <= 3, "iq16 auto: %u clipped, %u changes", c.clipped, c.agc.steps);
    free(xs); free(os); th_scene_free(&s);
}

/* FT8 at -19 dB through the 32-bit path at three input levels: the same decodes at every level */
static void t_ft8(void)
{
    enum { NT = 24 };
    static const double lv[3] = { -20, -80, -130 };
    static const digi_in_t ins[2] = { DIGI_IN_IQ32_12K, DIGI_IN_IQ32_48K };
    uint8_t *arena = aligned_alloc(64, DIGI_FT8_ARENA_REC);
    int ok[2][3] = { { 0 } }, ok16 = 0, same = 0; double snr_dev = 0; uint32_t steps_max = 0, clipped = 0;
    static int hit[2][3][NT]; static float snr[2][3][NT];
    for (int t = 0; t < NT; t++) {
        digi_txmsg_t m; th_rng_t r; th_results_t res;
        digi_tx_ft8(&m, "CQ SP6ABC JO81");
        for (int k = 0; k < 2; k++) {
            if (k == 1 && t >= 8) break;                          /* 48 kS/s: fewer trials (4 x the samples) */
            th_scene_t s; double fs = k ? 48000.0 : 12000.0;
            th_scene_init(&s, fs, 15.0, 1, 1.0); th_seed(&r, 5000 + t);
            th_scene_add(&s, &m, -300.0 + 37.0 * (t % 7), 0.5 + 0.1 * (t % 5), -19.0);
            th_scene_noise(&s, &r);
            for (int l = 0; l < 3; l++) {
                digi_pdec_t d; digi_fe_t fe; digi_pcfg_t c = { .on_result = th_collect, .user = &res };
                res.n = 0;
                digi_ft8_init(&d, &c, arena, DIGI_FT8_ARENA_REC);
                digi_fe_init32(&fe, ins[k], 0);
                int32_t *x = scene32(&s, FS32 * pow(10.0, lv[l] / 20.0));
                uint32_t blk = (uint32_t)(fs / 20.0); int16_t o[2400 / 6 * 2 + 16];
                for (uint32_t i = 0; i < s.n; i += blk) {
                    uint32_t no = digi_fe_run32(&fe, x + 2 * (size_t)i, s.n - i < blk ? s.n - i : blk, o);
                    digi_pdec_feed(&d, o, no);
                    digi_pdec_step(&d, 8);
                }
                while (digi_pdec_step(&d, 1000) == DIGI_BUSY) { }
                int i = th_find(&res, "CQ SP6ABC JO81");
                hit[k][l][t] = i >= 0; snr[k][l][t] = i >= 0 ? res.r[i].snr_db : 0; ok[k][l] += i >= 0;
                if (fe.agc.steps > steps_max) steps_max = fe.agc.steps;
                clipped += fe.clipped;
                free(x);
            }
            if (hit[k][0][t] != hit[k][1][t] || hit[k][0][t] != hit[k][2][t]) same++;      /* trials that differ between levels */
            if (hit[k][0][t] && hit[k][1][t] && hit[k][2][t]) snr_dev = fmax(snr_dev, fmax(fabs(snr[k][0][t] - snr[k][1][t]), fabs(snr[k][0][t] - snr[k][2][t])));
            if (k == 0) {                                         /* the s16 IQ path on the same scene, noise rms 2000 LSB */
                digi_pdec_t d; digi_pcfg_t c = { .on_result = th_collect, .user = &res };
                res.n = 0;
                for (uint32_t i = 0; i < 2 * s.n; i++) s.x[i] *= 2000.0f;
                digi_ft8_init(&d, &c, arena, DIGI_FT8_ARENA_REC);
                th_run(&s, DIGI_IN_IQ_12K, 0, &d, 8, 1);
                ok16 += th_find(&res, "CQ SP6ABC JO81") >= 0;
            }
            th_scene_free(&s);
        }
    }
    printf("  ft8 -19 dB, 12 kS/s 32-bit: decoded %d / %d / %d of %d at -20 / -80 / -130 dBFS; s16 IQ path %d of %d\n", ok[0][0], ok[0][1], ok[0][2], NT, ok16, NT);
    printf("  ft8 -19 dB, 48 kS/s 32-bit: decoded %d / %d / %d of 8; max SNR difference between levels %.2f dB; gain changes per period <= %u; clipped %u\n", ok[1][0], ok[1][1], ok[1][2], snr_dev, steps_max, clipped);
    /* The output level differs between the runs (anywhere in 1024 .. 2048 LSB rms), so the rounding differs and a trial
     * right at the decoder's threshold may flip: the rate must be the same, single marginal trials may differ. */
    printf("  ft8: trials whose outcome differs between the three levels: %d of %d\n", same, NT + 8);
    CHECK(abs(ok[0][0] - ok[0][1]) <= 2 && abs(ok[0][0] - ok[0][2]) <= 2, "decode count depends on the level: %d %d %d", ok[0][0], ok[0][1], ok[0][2]);
    CHECK(abs(ok[1][0] - ok[1][1]) <= 1 && abs(ok[1][0] - ok[1][2]) <= 1, "48k decode count depends on the level: %d %d %d", ok[1][0], ok[1][1], ok[1][2]);
    CHECK(same <= 2, "%d trials differ between levels", same);
    CHECK(ok[0][0] >= NT * 6 / 10, "only %d of %d decoded at -19 dB", ok[0][0], NT);
    CHECK(abs(ok[0][0] - ok16) <= 4, "32-bit path %d, s16 IQ path %d decodes", ok[0][0], ok16);
    CHECK(ok[1][0] >= 4, "48k: only %d of 8", ok[1][0]);
    CHECK(snr_dev < 0.5, "reported SNR depends on the level (%.2f dB)", snr_dev);
    CHECK(clipped == 0, "clipped %u", clipped);
    free(arena);
}

int main(int argc, char **argv)
{
    int unit = argc < 2, ft8 = argc < 2;
    if (argc == 6 && !strcmp(argv[1], "gen")) {         /* gen <file> <fs> <seconds> <noise dBFS>: int32 I, Q pairs for tools/icount.py */
        th_scene_t s; th_rng_t r; double sg = pow(10.0, atof(argv[5]) / 20.0);
        th_scene_init(&s, atof(argv[3]), atof(argv[4]), 1, sg); th_seed(&r, 4242);
        th_scene_add_tone(&s, -300.0, 10.0 * sg, 0, atof(argv[4])); th_scene_noise(&s, &r);
        int32_t *x = scene32(&s, FS32);
        FILE *f = fopen(argv[2], "wb");
        if (!f || fwrite(x, 8, s.n, f) != s.n) { fprintf(stderr, "cannot write %s\n", argv[2]); return 2; }
        fclose(f);
        printf("%s: %u pairs at %g S/s, noise %g dBFS per component + tone 20 dB above at -300 Hz\n", argv[2], s.n, s.fs, atof(argv[5]));
        return 0;
    }
    for (int i = 1; i < argc; i++) { if (!strcmp(argv[i], "unit")) unit = 1; if (!strcmp(argv[i], "ft8")) ft8 = 1; }
    if (unit) { t_args(); t_level(); t_flat(); t_alias(); t_sense(); t_delay(); t_agc(); t_clip(); t_equiv(); t_iq16(); }
    if (ft8) t_ft8();
    return th_summary("test_fe32");
}
