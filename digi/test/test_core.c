/* test_core.c - unit tests of the common blocks: math, FFT, front end, waterfall, result ring, modulator,
 * period engine (slots, time setting, skipping, abort, two instances). */
#include "th.h"
#include "digi_math.h"
#include "txsynth.h"
#include "ft8enc.h"

static void t_math(void)
{
    double e_sin = 0, e_cos = 0, e_at = 0, e_log = 0, e_exp = 0, e_erf = 0, e_u32 = 0, e_tanh = 0, e_i0 = 0;
    th_rng_t r; th_seed(&r, 1);
    for (int i = 0; i < 200000; i++) {
        double x = (th_uniform(&r) - 0.5) * 200.0;
        e_sin = fmax(e_sin, fabs(dm_sinf((float)x) - sin((double)(float)x)));
        e_cos = fmax(e_cos, fabs(dm_cosf((float)x) - cos((double)(float)x)));
        double y = (th_uniform(&r) - 0.5) * 8.0, z = (th_uniform(&r) - 0.5) * 8.0;
        e_at = fmax(e_at, fabs(dm_atan2f((float)y, (float)z) - atan2((double)(float)y, (double)(float)z)));
        double p = pow(10.0, (th_uniform(&r) - 0.5) * 60.0);
        e_log = fmax(e_log, fabs(dm_logf((float)p) - log((double)(float)p)) / fmax(1.0, fabs(log(p))));
        double q = (th_uniform(&r) - 0.5) * 160.0;
        e_exp = fmax(e_exp, fabs(dm_expf((float)q) / exp((double)(float)q) - 1.0));
        e_erf = fmax(e_erf, fabs(dm_erff((float)y) - erf((double)(float)y)));
        e_tanh = fmax(e_tanh, fabs(dm_tanhf((float)y) - tanh((double)(float)y)));
        uint32_t ph = (uint32_t)(th_uniform(&r) * 4294967296.0);
        float s, c; dm_sincos_u32(ph, &s, &c);
        double a = 2.0 * M_PI * (double)ph / 4294967296.0;
        e_u32 = fmax(e_u32, fmax(fabs(s - sin(a)), fabs(c - cos(a))));
    }
    for (double x = 0; x < 20; x += 0.37) {      /* I0 against its series in double */
        double t = 1, sum = 1;
        for (int k = 1; k < 200; k++) { t *= (x * x / 4) / ((double)k * k); sum += t; }
        e_i0 = fmax(e_i0, fabs(dm_i0f((float)x) / sum - 1.0));
    }
    printf("  math max err: sin %.2g cos %.2g atan2 %.2g log %.2g exp %.2g erf %.2g tanh %.2g sincos_u32 %.2g i0 %.2g\n", e_sin, e_cos, e_at, e_log, e_exp, e_erf, e_tanh, e_u32, e_i0);
    CHECK(e_sin < 1e-5 && e_cos < 1e-5, "sin/cos");
    CHECK(e_at < 2e-5, "atan2 %.3g", e_at);
    CHECK(e_log < 2e-6, "log %.3g", e_log);
    CHECK(e_exp < 2e-6, "exp %.3g", e_exp);
    CHECK(e_erf < 5e-7, "erf %.3g", e_erf);
    CHECK(e_tanh < 2e-6, "tanh %.3g", e_tanh);
    CHECK(e_u32 < 1e-6, "sincos_u32 %.3g", e_u32);
    CHECK(e_i0 < 2e-6, "i0 %.3g", e_i0);
    CHECK(dm_atan2f(0, 0) == 0 && fabs(dm_atan2f(0, -1) - M_PI) < 1e-6 && fabs(dm_atan2f(-1, 0) + M_PI / 2) < 1e-6, "atan2 axes");
    CHECK(dm_floorf(-1.5f) == -2.0f && dm_floorf(1.5f) == 1.0f && dm_floorf(-2.0f) == -2.0f, "floor");
    double s, c; dm_sincos(1e6 + 0.123, &s, &c);
    CHECK(fabs(s - sin(1e6 + 0.123)) < 1e-9 && fabs(c - cos(1e6 + 0.123)) < 1e-9, "sincos double");
}

static void t_fft(void)
{
    static float tab[4096], z[2 * 4096], x[4096 + 2], p[2049];
    th_rng_t r; th_seed(&r, 2);
    CHECK(digi_fft_init(&(digi_fft_t){ 0 }, 100, tab) == DIGI_ERR_ARG, "fft size check");
    for (uint32_t n = 8; n <= 4096; n *= 2) {
        digi_fft_t f;
        CHECK(digi_fft_init(&f, n, tab) == 0, "fft init %u", n);
        double *ref = malloc(sizeof(double) * 4 * n), err = 0, perr = 0, scale = 0;
        for (uint32_t i = 0; i < n; i++) { z[2 * i] = (float)th_gauss(&r); z[2 * i + 1] = (float)th_gauss(&r); x[i] = z[2 * i]; }
        uint32_t nk = n > 512 ? 37 : n;                                  /* naive DFT on a subset of bins for big n */
        for (uint32_t kk = 0; kk < nk; kk++) {
            uint32_t k = n > 512 ? (kk * 111u) % n : kk;
            double sr = 0, si = 0, rr = 0, ri = 0;
            for (uint32_t i = 0; i < n; i++) {
                double a = -2.0 * M_PI * (double)k * i / n, cs = cos(a), sn = sin(a);
                sr += z[2 * i] * cs - z[2 * i + 1] * sn; si += z[2 * i] * sn + z[2 * i + 1] * cs;
                rr += x[i] * cs; ri += x[i] * sn;
            }
            ref[4 * kk] = sr; ref[4 * kk + 1] = si; ref[4 * kk + 2] = rr; ref[4 * kk + 3] = ri;
        }
        digi_fft(&f, z);
        digi_rfft_power(&f, x, p);
        for (uint32_t kk = 0; kk < nk; kk++) {
            uint32_t k = n > 512 ? (kk * 111u) % n : kk;
            err = fmax(err, hypot(z[2 * k] - ref[4 * kk], z[2 * k + 1] - ref[4 * kk + 1]));
            scale = fmax(scale, hypot(ref[4 * kk], ref[4 * kk + 1]));
            if (k <= n / 2) { double pw = ref[4 * kk + 2] * ref[4 * kk + 2] + ref[4 * kk + 3] * ref[4 * kk + 3]; perr = fmax(perr, fabs(p[k] - pw) / (pw + n)); }
        }
        CHECK(err < 2e-5 * scale * log2(n), "fft %u err %.3g (scale %.3g)", n, err, scale);
        CHECK(perr < 1e-3, "rfft power %u err %.3g", n, perr);
        free(ref);
    }
}

/* amplitude and frequency of the strongest tone of an 8 kS/s buffer (skips the filter transient) */
static void tone_meas(const int16_t *x, uint32_t n, double f, double *amp)
{
    double sr = 0, si = 0; uint32_t a = 2000, m = 0;
    for (uint32_t i = a; i + 500 < n; i++, m++) { double ph = 2 * M_PI * f * i / 8000.0; sr += x[i] * cos(ph); si += x[i] * sin(ph); }
    *amp = 2.0 * hypot(sr, si) / m;
}

static void t_fe(void)
{
    static const struct { digi_in_t in; double fs; int iq; const char *name; double flat_lo, flat_hi; } inp[] = {
        { DIGI_IN_REAL_12K, 12000, 0, "real12k", 50, 3400 }, { DIGI_IN_REAL_48K, 48000, 0, "real48k", 50, 3400 },
        { DIGI_IN_IQ_12K, 12000, 1, "iq12k", 200, 2800 } };
    for (unsigned k = 0; k < 3; k++) {
        double worst = 0, wf = 0;
        for (double f = inp[k].flat_lo; f <= inp[k].flat_hi; f += 137.0) {
            th_scene_t s; uint32_t no; double amp;
            th_scene_init(&s, inp[k].fs, 1.5, inp[k].iq, 0);
            th_scene_add_tone(&s, inp[k].iq ? f - 1500.0 : f, 10000.0, 0, 1.5);
            int16_t *o = th_fe(&s, inp[k].in, 0, &no);
            tone_meas(o, no, f, &amp);
            double db = 20 * log10(amp / 10000.0);
            if (fabs(db) > fabs(worst)) { worst = db; wf = f; }
            CHECK(abs((int)no - 12000) <= 2, "%s output count %u", inp[k].name, no);
            free(o); th_scene_free(&s);
        }
        printf("  fe %s: pass band %g..%g Hz, worst deviation %+.3f dB at %g Hz\n", inp[k].name, inp[k].flat_lo, inp[k].flat_hi, worst, wf);
        CHECK(fabs(worst) < 0.1, "%s flatness %.3f dB at %.0f", inp[k].name, worst, wf);
    }
    {   /* alias rejection: real 12k, a tone at 4700 Hz would fold to 3300 Hz; 48k: 12.5 kHz -> 3.5 kHz, 7 kHz -> 1 kHz */
        static const struct { digi_in_t in; double fs, f, fa; } al[] = {
            { DIGI_IN_REAL_12K, 12000, 4700, 3300 }, { DIGI_IN_REAL_12K, 12000, 5500, 2500 },
            { DIGI_IN_REAL_48K, 48000, 12500, 3500 }, { DIGI_IN_REAL_48K, 48000, 7000, 1000 }, { DIGI_IN_REAL_48K, 48000, 23000, 1000 } };
        for (unsigned k = 0; k < 5; k++) {
            th_scene_t s; uint32_t no; double amp;
            th_scene_init(&s, al[k].fs, 1.5, 0, 0);
            th_scene_add_tone(&s, al[k].f, 10000.0, 0, 1.5);
            int16_t *o = th_fe(&s, al[k].in, 0, &no);
            tone_meas(o, no, al[k].fa, &amp);
            double db = 20 * log10((amp + 1e-3) / 10000.0);
            printf("  fe alias fs %g: %g Hz -> %g Hz at %.1f dB\n", al[k].fs, al[k].f, al[k].fa, db);
            CHECK(db < -60.0, "alias %.0f Hz at %.1f dB", al[k].f, db);
            free(o); th_scene_free(&s);
        }
    }
    {   /* IQ: image rejection (IQ offset -2500 must not appear at 1000 Hz... it is outside +-1500: nothing anywhere) and sign */
        static const double offs[] = { -2500, 2500, -1900, 1900 };
        for (unsigned k = 0; k < 4; k++) {
            th_scene_t s; uint32_t no; double worst = -200;
            th_scene_init(&s, 12000, 1.5, 1, 0);
            th_scene_add_tone(&s, offs[k], 10000.0, 0, 1.5);
            int16_t *o = th_fe(&s, DIGI_IN_IQ_12K, 0, &no);
            for (double f = 50; f < 3950; f += 50) { double amp; tone_meas(o, no, f, &amp); worst = fmax(worst, 20 * log10((amp + 1e-3) / 10000.0)); }
            printf("  fe iq: offset %+g Hz leaks at most %.1f dB\n", offs[k], worst);
            CHECK(worst < -55.0, "iq out-of-band %+.0f leaks %.1f dB", offs[k], worst);
            free(o); th_scene_free(&s);
        }
        th_scene_t s; uint32_t no; double a1, a2;
        th_scene_init(&s, 12000, 1.5, 1, 0);
        th_scene_add_tone(&s, 400.0, 10000.0, 0, 1.5);              /* above the centre -> 1900 Hz, not 1100 */
        int16_t *o = th_fe(&s, DIGI_IN_IQ_12K, 0, &no);
        tone_meas(o, no, 1900.0, &a1); tone_meas(o, no, 1100.0, &a2);
        CHECK(a1 > 9900 && a2 < 10, "iq sideband sense %.0f %.0f", a1, a2);
        free(o); th_scene_free(&s);
        digi_fe_t fe;
        CHECK(digi_fe_init(&fe, DIGI_IN_IQ_12K, 100.0f, 0) == DIGI_ERR_ARG, "iq centre range");
        CHECK(digi_fe_init(&fe, (digi_in_t)9, 0, 0) == DIGI_ERR_ARG, "input type range");
    }
    {   /* block-size independence and delay: an impulse */
        digi_fe_t a, b; static int16_t in[12000], o1[8100], o2[8100];
        th_rng_t r; th_seed(&r, 5);
        for (int i = 0; i < 12000; i++) in[i] = (int16_t)(3000 * th_gauss(&r));
        digi_fe_init(&a, DIGI_IN_REAL_12K, 0, 0); digi_fe_init(&b, DIGI_IN_REAL_12K, 0, 0);
        uint32_t n1 = digi_fe_run(&a, in, 12000, o1), n2 = 0;
        for (uint32_t i = 0; i < 12000; ) { uint32_t k = 1 + (uint32_t)(th_uniform(&r) * 700); if (k > 12000 - i) k = 12000 - i; n2 += digi_fe_run(&b, in + i, k, o2 + n2); i += k; }
        CHECK(n1 == n2 && n1 == 8000 && !memcmp(o1, o2, n1 * 2), "fe block independence %u %u", n1, n2);
        memset(in, 0, sizeof in); in[3000] = 20000;
        digi_fe_init(&a, DIGI_IN_REAL_12K, 0, 0);
        n1 = digi_fe_run(&a, in, 12000, o1);
        int pk = 0; for (uint32_t i = 0; i < n1; i++) if (abs(o1[i]) > abs(o1[pk])) pk = (int)i;
        CHECK(fabs(pk - (2000.0 + digi_fe_delay(&a))) <= 1.0, "fe delay: peak %d, expected %.1f", pk, 2000.0 + digi_fe_delay(&a));
        /* gain and clipping */
        for (int i = 0; i < 12000; i++) in[i] = (int16_t)(20000 * sin(2 * M_PI * 1000 * i / 12000.0));
        digi_fe_init(&a, DIGI_IN_REAL_12K, 0, 2.0f);
        n1 = digi_fe_run(&a, in, 12000, o1);
        CHECK(a.clipped > 1000 && o1[4000] <= 32767, "fe clip count %u", a.clipped);
    }
}

static uint8_t wf_row[DIGI_WF_BINS]; static uint32_t wf_rows;
static void wf_cb(void *u, const uint8_t *row, uint32_t nb, uint32_t idx) { (void)u; (void)idx; memcpy(wf_row, row, nb); wf_rows++; }
static void t_wf_queue(void)
{
    static digi_wf_t w; static int16_t x[8000];
    CHECK(digi_wf_init(&w, 400, -110.0f, wf_cb, 0) == 0, "wf init");
    for (int i = 0; i < 8000; i++) x[i] = (int16_t)(3276.7 * sin(2 * M_PI * 1000.0 * i / 8000.0));   /* -20 dBFS */
    for (int i = 0; i < 8000; i += 400) { digi_wf_feed(&w, x + i, 400); while (digi_wf_step(&w) == DIGI_BUSY) { } }
    int pk = 0; for (int k = 0; k < (int)DIGI_WF_BINS; k++) if (wf_row[k] > wf_row[pk]) pk = k;
    CHECK(wf_rows == 20, "wf rows %u", wf_rows);
    CHECK(pk == 64, "wf peak bin %d", pk);
    CHECK(abs(wf_row[pk] - 2 * (110 - 20)) <= 1, "wf level %d (expected 180)", wf_row[pk]);
    CHECK(wf_row[150] < 40, "wf floor %d", wf_row[150]);

    static digi_queue_t q; digi_result_t r = { 0 }, o;
    digi_queue_init(&q);
    CHECK(digi_queue_get(&q, &o) == 0, "queue empty");
    for (int i = 0; i < 40; i++) { r.aux = i; digi_queue_put(&q, &r); }
    CHECK(q.dropped == 8, "queue dropped %u", q.dropped);
    int n = 0, first = -1; while (digi_queue_get(&q, &o)) { if (first < 0) first = o.aux; n++; }
    CHECK(n == 32 && first == 8, "queue order %d %d", n, first);
}

static void t_mod(void)
{
    /* my modulator against the owner's validated 8 kHz FT8 synthesizer */
    digi_txmsg_t m; digi_mod_t mod; ft8_tx_t tx;
    static int16_t a[101120], b[101120];
    CHECK(digi_tx_ft8(&m, "CQ SP6ABC JO81") == 0, "encode");
    uint8_t t2[79]; ft8_encode_msg("CQ SP6ABC JO81", t2);
    CHECK(!memcmp(m.tones, t2, 79), "ft8 tones match msg77 packer");
    ft8_tx_init(&tx, "CQ SP6ABC JO81", 1200.0, 20000);
    digi_mod_init(&mod, &m, 8000.0, 1200.0, 20000.0f);
    CHECK(digi_mod_total(&mod) == 101120, "ft8 sample count %u", digi_mod_total(&mod));
    ft8_tx_fill(&tx, a, 101120); digi_mod_audio(&mod, b, 101120);
    double e = 0, p = 0; for (int i = 0; i < 101120; i++) { e += (double)(a[i] - b[i]) * (a[i] - b[i]); p += (double)a[i] * a[i]; }
    printf("  mod vs txsynth FT8: error %.1f dB\n", 10 * log10(e / p));
    CHECK(e / p < 1e-3, "ft8 waveform differs: %.3g", e / p);
    /* IQ and frequency outputs agree with the audio output */
    static int16_t iq[2 * 4096]; static float hz[4096], env[4096];
    digi_mod_init(&mod, &m, 12000.0, -200.0, 10000.0f);
    digi_mod_iq(&mod, iq, 4096);
    double emax = 0; for (int i = 600; i < 4096; i++) emax = fmax(emax, fabs(hypot(iq[2 * i], iq[2 * i + 1]) - 10000.0));
    CHECK(emax < 2.0, "iq envelope %.2f", emax);
    CHECK(abs(iq[0]) < 50 && abs(iq[1]) < 50, "iq ramp start");
    digi_mod_init(&mod, &m, 12000.0, 1000.0, 0);
    digi_mod_freq(&mod, hz, env, 4096);
    CHECK(fabs(hz[1000] - (1000.0 + 6.25 * m.tones[0])) < 1e-3 && env[0] < 0.01f && env[2000] == 1.0f, "freq output %.3f", hz[1000]);
    /* all modes: sample counts and symbol timing */
    CHECK(digi_tx_ft4(&m, "CQ SP6ABC JO81") == 0 && m.nsym == 105 && m.tones[0] == 0 && m.tones[104] == 0, "ft4 symbols");
    digi_mod_init(&mod, &m, 12000.0, 1000.0, 0); CHECK(digi_mod_total(&mod) == 105 * 576, "ft4 samples %u", digi_mod_total(&mod));
    CHECK(digi_tx_wspr(&m, "SP6ABC JO81 30") == 0 && m.nsym == 162, "wspr symbols");
    digi_mod_init(&mod, &m, 12000.0, 1500.0, 0); CHECK(digi_mod_total(&mod) == 162 * 8192, "wspr samples %u", digi_mod_total(&mod));
    CHECK(digi_tx_jt4(&m, "CQ SP6ABC JO81", 0) == 0 && m.nsym == 206, "jt4 std");
    CHECK(digi_tx_jt4(&m, "SR6LEG JO81", 6) == 0 && fabs(m.df_hz - 315.0) < 1e-9, "jt4 free text, G spacing");
    digi_mod_init(&mod, &m, 11025.0, 1000.0, 0); CHECK(digi_mod_total(&mod) == 206 * 2520, "jt4 samples %u", digi_mod_total(&mod));
    CHECK(digi_tx_pi4(&m, "SR6LEG") == 0 && m.nsym == 146, "pi4 symbols");
    digi_mod_init(&mod, &m, 12000.0, 682.8125, 0); CHECK(digi_mod_total(&mod) == 146 * 2000, "pi4 samples %u", digi_mod_total(&mod));
    CHECK(digi_tx_pi4(&m, "TOOLONG99") == DIGI_ERR_MSG, "pi4 too long");
    {   /* Q65 (encoder only): 85 symbols, 22 sync symbols on tone 0, data tones 1..64; Q65-60D: 0.6 s symbols, 13.33 Hz spacing */
        int z = 0, hi = 0;
        CHECK(digi_tx_q65(&m, "CQ SP6ABC JO81", 60, 3) == 0 && m.nsym == 85, "q65 symbols");
        for (int i = 0; i < 85; i++) { z += m.tones[i] == 0; if (m.tones[i] > hi) hi = m.tones[i]; }
        CHECK(z == 22 && hi <= 64, "q65 sync count %d max tone %d", z, hi);
        CHECK(fabs(m.sym_s - 0.6) < 1e-9 && fabs(m.df_hz - 8.0 / 0.6) < 1e-6 && m.start_ms == 1000, "q65 timing %g %g", m.sym_s, m.df_hz);
        CHECK(digi_tx_q65(&m, "CQ SP6ABC JO81", 45, 0) == DIGI_ERR_ARG, "q65 bad period");
    }
    CHECK(digi_tx_wspr(&m, "NOT A WSPR MESSAGE AT ALL") == DIGI_ERR_MSG, "wspr bad message");
    CHECK(digi_tx_ft8(&m, 0) == DIGI_ERR_ARG, "null message");
    digi_tx_ft8(&m, "CQ SP6ABC JO81");
    CHECK(digi_mod_init(&mod, &m, 8000.0, 3990.0, 0) == DIGI_ERR_ARG, "tone above Nyquist refused");
    /* period alignment */
    CHECK(digi_tx_wait_ms(&m, 500, 0) == 0 && digi_tx_wait_ms(&m, 501, 0) == 14999 && digi_tx_wait_ms(&m, 700, 300) == 0 && digi_tx_wait_ms(&m, 0, 0) == 500, "ft8 start alignment");
    digi_tx_wspr(&m, "SP6ABC JO81 30");
    CHECK(digi_tx_wait_ms(&m, 60000, 0) == 61000 && digi_tx_wait_ms(&m, 121000, 0) == 0, "wspr start alignment");
}

/* ---- period engine */
static th_results_t res;
static uint32_t fake_us;
static uint32_t fake_now(void) { return fake_us += 50; }      /* every clock read costs 50 us */

static void t_engine(void)
{
    static uint8_t arena[DIGI_FT8_ARENA_REC] __attribute__((aligned(8)));
    static uint8_t arena2[DIGI_FT8_ARENA_REC] __attribute__((aligned(8)));
    digi_pdec_t d, d2; digi_txmsg_t m; th_scene_t s; th_rng_t r;
    digi_pcfg_t c = { .on_result = th_collect, .user = &res };
    CHECK(digi_ft8_init(&d, &c, arena + 1, sizeof arena - 8) == DIGI_ERR_ARENA, "misaligned arena refused");
    CHECK(digi_ft8_init(&d, &c, arena, 100000) == DIGI_ERR_ARENA, "small arena refused");
    CHECK(digi_ft8_init(&d, &c, arena, DIGI_FT8_ARENA_MIN) == 0 && d.nslots == 1, "min arena: one slot (%d)", d.nslots);
    CHECK(digi_ft8_init(0, &c, arena, sizeof arena) == DIGI_ERR_ARG, "null instance");
    CHECK(digi_pdec_step(&d, 10) == DIGI_IDLE, "idle without samples");

    /* three consecutive periods with different messages, time set mid-stream, tiny budget: every period decoded */
    th_seed(&r, 11);
    th_scene_init(&s, 12000, 45.0 + 7.0, 0, 1500.0);          /* the stream starts 8 s into a period (7 s to the next) */
    static const char *msgs[3] = { "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RR73" };
    for (int k = 0; k < 3; k++) { digi_tx_ft8(&m, msgs[k]); th_scene_add(&s, &m, 900.0 + 400.0 * k, 7.0 + 15.0 * k + 0.5, -8.0); }
    th_scene_noise(&s, &r);
    res.n = 0;
    digi_ft8_init(&d, &c, arena, sizeof arena);
    digi_pdec_set_time(&d, 3600000u + 8000u);                  /* 01:00:08.000 UTC */
    uint32_t worked = th_run(&s, DIGI_IN_REAL_12K, 0, &d, 20, 1);
    for (int k = 0; k < 3; k++) {
        int i = th_find(&res, msgs[k]);
        CHECK(i >= 0, "period %d not decoded", k);
        if (i >= 0) CHECK(res.r[i].t_ms == 3600000u + 15000u * (uint32_t)(k + 1), "period %d time %u", k, res.r[i].t_ms);
    }
    CHECK(res.n == 3 && d.stats.periods == 3 && d.stats.skipped == 0, "periods %u decoded %d skipped %u", d.stats.periods, res.n, d.stats.skipped);
    CHECK(worked > 100, "decode was sliced into %u steps", worked);
    printf("  engine: 3 periods, %u working steps of budget 20, stack peak %u\n", worked, d.stats.stack_peak);
    th_scene_free(&s);

    /* one slot and no stepping while two periods arrive: the first is dropped (counted), the second decodes */
    th_scene_init(&s, 12000, 30.0, 0, 1500.0);
    for (int k = 0; k < 2; k++) { digi_tx_ft8(&m, msgs[k]); th_scene_add(&s, &m, 1000.0, 15.0 * k + 0.5, -8.0); }
    th_scene_noise(&s, &r);
    res.n = 0;
    digi_ft8_init(&d, &c, arena, DIGI_FT8_ARENA_MIN);
    th_run(&s, DIGI_IN_REAL_12K, 0, &d, 1000, 0);
    CHECK(d.stats.skipped == 1 && res.n == 1 && th_find(&res, msgs[1]) == 0, "one slot: skipped %u, results %d", d.stats.skipped, res.n);

    /* two instances of the same mode interleaved: the second waits, both decode; clock-based budgets */
    res.n = 0; fake_us = 0;
    digi_set_clock(fake_now);
    digi_ft8_init(&d, &c, arena, sizeof arena); digi_ft8_init(&d2, &c, arena2, sizeof arena2);
    {
        uint32_t no; int16_t *o = th_fe(&s, DIGI_IN_REAL_12K, 0, &no);
        digi_pdec_feed(&d, o, 120000); digi_pdec_feed(&d2, o + 120000, 120000);
        int b1 = 1, b2 = 1, waits = 0, guard = 0;
        while ((b1 || b2) && guard++ < 1000000) {
            b1 = digi_pdec_step(&d, 400) == DIGI_BUSY;
            b2 = digi_pdec_step(&d2, 400) == DIGI_BUSY;
            if (b1 && b2 && d2.co_state == 0) waits++;
        }
        CHECK(th_find(&res, msgs[0]) >= 0 && th_find(&res, msgs[1]) >= 0 && res.n == 2, "two instances: %d results", res.n);
        CHECK(waits > 0, "second instance waited for the first");
        CHECK(d.stats.max_slice_us >= 400 && d.stats.max_slice_us < 400 + 2000, "slice %u us for budget 400", d.stats.max_slice_us);
        CHECK(d.stats.last_us > 0, "decode time recorded");
        printf("  engine: two instances, d2 waited %d steps; max slice %u us (fake clock), decode %u us\n", waits, d.stats.max_slice_us, d.stats.last_us);
        /* abort: the decode ends at its next poll point */
        res.n = 0;
        digi_ft8_init(&d, &c, arena, sizeof arena);
        digi_pdec_feed(&d, o, 120000);
        CHECK(digi_pdec_step(&d, 200) == DIGI_BUSY, "decode started");
        digi_pdec_abort(&d);
        int steps = 0; while (digi_pdec_step(&d, 200) == DIGI_BUSY && steps < 10) steps++;
        CHECK(steps <= 1 && d.stats.aborted == 1 && d.co_state == 0, "abort: %d more steps, aborted %u", steps, d.stats.aborted);
        /* flush: a partial capture is decoded on request */
        res.n = 0;
        digi_ft8_init(&d, &c, arena, sizeof arena);
        digi_pdec_feed(&d, o, 13600 * 8);
        CHECK(digi_pdec_step(&d, 1000) == DIGI_IDLE, "nothing to decode before the window closes");
        digi_pdec_flush(&d);
        while (digi_pdec_step(&d, 100000) == DIGI_BUSY) { }
        CHECK(th_find(&res, msgs[0]) >= 0, "flush decodes the partial capture");
        free(o);
    }
    digi_set_clock(0);
    th_scene_free(&s);
}

/* ---- FFT against a direct DFT (double): complex forward / inverse, real packed forward / inverse, sub-plans */
static void dft(const double *x, uint32_t n, int sign, int cplx, double *o)       /* x: n complex (or n real) */
{
    for (uint32_t k = 0; k < n; k++) {
        double sr = 0, si = 0;
        for (uint32_t i = 0; i < n; i++) {
            double a = sign * 2.0 * M_PI * (double)((uint64_t)k * i % n) / n, cs = cos(a), sn = sin(a);
            double re = cplx ? x[2 * i] : x[i], im = cplx ? x[2 * i + 1] : 0.0;
            sr += re * cs - im * sn; si += re * sn + im * cs;
        }
        o[2 * k] = sr; o[2 * k + 1] = si;
    }
}
static void t_fft2(void)
{
    enum { NMAX = 2048 };
    static float tab[65536], z[2 * NMAX], x[NMAX], p[NMAX / 2 + 1], big[2 * 16384];
    static double in[2 * NMAX], ref[2 * NMAX];
    th_rng_t r; th_seed(&r, 22);
    digi_fft_t f, g;
    CHECK(digi_fft_init(&f, 4, tab) == DIGI_ERR_ARG && digi_fft_init(&f, 24, tab) == DIGI_ERR_ARG && digi_fft_init(&f, 131072, tab) == DIGI_ERR_ARG, "fft sizes refused");
    CHECK(digi_fft_init(&f, 65536, tab) == 0, "fft 65536 accepted");
    for (uint32_t n = 8; n <= NMAX; n *= 2) {
        CHECK(digi_fft_init(&f, n, tab) == 0, "init %u", n);
        {   /* digi_fft_br: input stored in bit-reversed order by the caller -> the same bits as digi_fft */
            static float za[2 * NMAX], zb[2 * NMAX];
            int lg = 0, bad = 0;
            while ((1u << lg) < n) lg++;
            for (uint32_t i = 0; i < n; i++) {
                uint32_t rv = 0;
                for (int b = 0; b < lg; b++) if (i & (1u << b)) rv |= 1u << (lg - 1 - b);
                za[2 * i] = (float)i * 0.37f - 3.0f; za[2 * i + 1] = (float)((i * 7u) % 13u) - 6.0f;
                zb[2 * rv] = za[2 * i]; zb[2 * rv + 1] = za[2 * i + 1];
            }
            digi_fft(&f, za); digi_fft_br(&f, zb);
            for (uint32_t i = 0; i < 2 * n; i++) if (za[i] != zb[i]) bad++;
            CHECK(bad == 0, "fft_br n=%u: %d values differ from digi_fft", n, bad);
        }
        double scale = 0, e1 = 0, e2 = 0, e3 = 0, e4 = 0, e5 = 0;
        for (uint32_t i = 0; i < 2 * n; i++) { in[i] = th_gauss(&r); z[i] = (float)in[i]; in[i] = z[i]; }
        dft(in, n, -1, 1, ref);
        digi_fft(&f, z);
        for (uint32_t i = 0; i < 2 * n; i++) { e1 = fmax(e1, fabs(z[i] - ref[i])); scale = fmax(scale, fabs(ref[i])); }
        CHECK(e1 < 3e-6 * scale * log2(n), "fft %u: forward err %.3g (scale %.3g)", n, e1, scale);
        digi_ifft(&f, z);                                           /* back: n times the input */
        for (uint32_t i = 0; i < 2 * n; i++) e2 = fmax(e2, fabs(z[i] / n - in[i]));
        CHECK(e2 < 2e-6 * log2(n), "fft %u: inverse round trip err %.3g", n, e2);
        for (uint32_t i = 0; i < 2 * n; i++) z[i] = (float)in[i];
        dft(in, n, +1, 1, ref);
        digi_ifft(&f, z);
        for (uint32_t i = 0; i < 2 * n; i++) e3 = fmax(e3, fabs(z[i] - ref[i]));
        CHECK(e3 < 3e-6 * scale * log2(n), "fft %u: inverse err %.3g", n, e3);
        /* real */
        for (uint32_t i = 0; i < n; i++) { x[i] = (float)th_gauss(&r); in[i] = x[i]; }
        dft(in, n, -1, 0, ref);
        digi_rfft(&f, x);
        e4 = fmax(fabs(x[0] - ref[0]), fabs(x[1] - ref[n]));         /* X[0], X[n/2] */
        for (uint32_t k = 1; k < n / 2; k++) e4 = fmax(e4, fmax(fabs(x[2 * k] - ref[2 * k]), fabs(x[2 * k + 1] - ref[2 * k + 1])));
        CHECK(e4 < 3e-6 * scale * log2(n), "rfft %u: err %.3g", n, e4);
        digi_irfft(&f, x);
        for (uint32_t i = 0; i < n; i++) e5 = fmax(e5, fabs(x[i] - in[i]));
        CHECK(e5 < 2e-6 * log2(n), "irfft %u: round trip err %.3g", n, e5);
        for (uint32_t i = 0; i < n; i++) x[i] = (float)in[i];
        digi_rfft_power(&f, x, p);
        double e6 = 0;
        for (uint32_t k = 0; k <= n / 2; k++) { double pw = ref[2 * k] * ref[2 * k] + ref[2 * k + 1] * ref[2 * k + 1]; e6 = fmax(e6, fabs(p[k] - pw) / (pw + n)); }
        CHECK(e6 < 2e-5, "rfft power %u: err %.3g", n, e6);
    }
    /* a sub-plan of a larger table gives the same bits as its own plan */
    {
        static float t2[256], za[512], zb[512];
        digi_fft_init(&f, 4096, tab);
        CHECK(digi_fft_sub(&f, 256, &g) == 0 && g.n == 256, "sub-plan");
        CHECK(digi_fft_sub(&f, 8192, &g) == DIGI_ERR_ARG && digi_fft_sub(&f, 100, &g) == DIGI_ERR_ARG, "sub-plan size check");
        digi_fft_sub(&f, 256, &g);
        digi_fft_t h; digi_fft_init(&h, 256, t2);
        for (int i = 0; i < 512; i++) za[i] = zb[i] = (float)th_gauss(&r);
        digi_fft(&g, za); digi_fft(&h, zb);
        CHECK(!memcmp(za, zb, sizeof za), "sub-plan result identical");
    }
    /* large sizes: Parseval and a single tone */
    for (uint32_t n = 8192; n <= 16384; n *= 2) {
        digi_fft_init(&f, n, tab);
        double et = 0, ef = 0;
        for (uint32_t i = 0; i < n; i++) {
            double a = 2.0 * M_PI * 1234.0 * i / n;
            big[2 * i] = (float)(cos(a) + 0.01 * th_gauss(&r)); big[2 * i + 1] = (float)(sin(a) + 0.01 * th_gauss(&r));
            et += (double)big[2 * i] * big[2 * i] + (double)big[2 * i + 1] * big[2 * i + 1];
        }
        digi_fft(&f, big);
        for (uint32_t i = 0; i < 2 * n; i++) ef += (double)big[i] * big[i];
        CHECK(fabs(ef / n / et - 1.0) < 1e-5, "fft %u: Parseval %.3g", n, ef / n / et - 1.0);
        CHECK(fabs(hypot(big[2 * 1234], big[2 * 1234 + 1]) / n - 1.0) < 1e-3, "fft %u: tone bin %.4f", n, hypot(big[2 * 1234], big[2 * 1234 + 1]) / n);
    }
}

/* ---- vector kernels (plain-C variant on the host) against straightforward double-precision references */
#include "digi_simd.h"
#include "simd_check.h"
/* table-driven math of digi_math.h against libm */
static void t_fastmath(void)
{
    double e_sc = 0, e_log = 0, e_exp = 0, e_ln = 0;
    th_rng_t r; th_seed(&r, 44);
    for (int i = 0; i < 300000; i++) {
        uint32_t ph = (uint32_t)(th_uniform(&r) * 4294967296.0);
        if (i < 600) ph = (uint32_t)i * 0x00800000u - 1u + (uint32_t)(i % 3);          /* table cell boundaries */
        float s, c; dm_fast_sincos_u32(ph, &s, &c);
        double a = 2.0 * M_PI * (double)ph / 4294967296.0;
        e_sc = fmax(e_sc, fmax(fabs(s - sin(a)), fabs(c - cos(a))));
        float p = (float)pow(10.0, (th_uniform(&r) - 0.5) * 70.0);
        double l2 = log2((double)p);
        e_log = fmax(e_log, fabs(dm_fast_log2f(p) - l2) / fmax(1.0, fabs(l2)));
        float q = (float)(1.0 + (th_uniform(&r) - 0.5) * 0.2);                           /* near 1: absolute error */
        e_ln = fmax(e_ln, fabs(dm_fast_logf(q) - log((double)q)));
        float x = (float)((th_uniform(&r) - 0.5) * 170.0);
        e_exp = fmax(e_exp, fabs(dm_fast_expf(x) / exp((double)x) - 1.0) / (8.0 + fabs(x)));   /* the argument is scaled in float */
    }
    printf("  fast math max err: sincos %.2g log2 %.2g (rel) ln near 1 %.2g (abs) exp %.2g (rel)\n", e_sc, e_log, e_ln, e_exp);
    CHECK(e_sc < 3e-7, "fast sincos %.3g", e_sc);
    CHECK(e_log < 4e-7, "fast log2 %.3g", e_log);
    CHECK(e_ln < 2e-7, "fast ln near 1 %.3g", e_ln);
    CHECK(e_exp < 1e-7, "fast exp %.3g (relative, per 8 + |x|)", e_exp);
    CHECK(dm_fast_exp2f(-200.0f) == 0.0f && dm_fast_exp2f(0.0f) == 1.0f && dm_fast_exp2f(10.0f) == 1024.0f && dm_fast_exp2f(-3.0f) == 0.125f, "fast exp2 exact points");
    CHECK(dm_fast_exp2f(300.0f) > 1e37f, "fast exp2 clamps");
    CHECK(fabs(dm_fast_log2f(1.0f)) < 1e-7 && fabs(dm_fast_log2f(8.0f) - 3.0f) < 1e-6, "fast log2 points");
}

static void t_simd(int print)
{
    enum { N = 400 };
    static float a[N], b[N], c[N], d[N], o[2 * N], o2[2 * N];
    static int16_t ia[N], ib[N];
    th_rng_t r; th_seed(&r, 33);
    if (print) {
        static float out[SC_MAX], buf[6 * SC_LEN], tab[SC_LEN];
        int n = sc_run(out, buf, tab);
        for (int i = 0; i < n; i++) printf("%a,\n", (double)out[i]);
        return;
    }
    for (int i = 0; i < N; i++) { a[i] = (float)th_gauss(&r); b[i] = (float)th_gauss(&r); c[i] = (float)th_gauss(&r); d[i] = (float)th_gauss(&r);
                                  ia[i] = (int16_t)(3000 * th_gauss(&r)); ib[i] = (int16_t)(3000 * th_gauss(&r)); }
    static const uint32_t lens[] = { 0, 1, 3, 4, 5, 16, 129, 255, 360 };
    double worst = 0;
    for (unsigned li = 0; li < sizeof lens / sizeof *lens; li++) {
        uint32_t n = lens[li];
        double s = 0, s2 = 0, cr = 0, ci = 0, kr = 0, ki = 0, qr = 0, qi = 0, mag = 1e-30, mag16 = 1e-30;
        for (uint32_t i = 0; i < n; i++) {
            s += (double)a[i] * b[i]; s2 += (double)a[i] * c[i];
            cr += (double)a[i] * c[i] - (double)b[i] * d[i]; ci += (double)a[i] * d[i] + (double)b[i] * c[i];
            kr += (double)a[i] * c[i] + (double)b[i] * d[i]; ki += (double)b[i] * c[i] - (double)a[i] * d[i];
            qr += (double)ia[i] * c[i] + (double)ib[i] * d[i]; qi += (double)ib[i] * c[i] - (double)ia[i] * d[i];
            mag += fabs(a[i] * b[i]) + fabs(a[i] * c[i]) + fabs(b[i] * d[i]) + fabs(a[i] * d[i]) + fabs(b[i] * c[i]);
            mag16 += fabs(ia[i] * c[i]) + fabs(ib[i] * d[i]) + fabs(ib[i] * c[i]) + fabs(ia[i] * d[i]);
        }
        float x1, x2;
        double e = fabs(ds_dot(a, b, n) - s) / mag;
        ds_dot2(a, b, c, n, &x1, &x2); e = fmax(e, fmax(fabs(x1 - s), fabs(x2 - s2)) / mag);
        ds_cdot(a, b, c, d, n, &x1, &x2); e = fmax(e, fmax(fabs(x1 - cr), fabs(x2 - ci)) / mag);
        ds_cdotc(a, b, c, d, n, &x1, &x2); e = fmax(e, fmax(fabs(x1 - kr), fabs(x2 - ki)) / mag);
        ds_cdotc_s16(ia, ib, c, d, n, &x1, &x2); e = fmax(e, fmax(fabs(x1 - qr), fabs(x2 - qi)) / mag16);
        CHECK(e < 1e-6, "simd sums n=%u: rel err %.3g", n, e);
        worst = fmax(worst, e);
        /* element-wise kernels: exact */
        int bad = 0;
        for (int i = 0; i < 2 * N; i++) o[i] = o2[i] = 7.0f;
        ds_power(a, o, n / 2); for (uint32_t i = 0; i < n / 2; i++) if (o[i] != a[2 * i] * a[2 * i] + a[2 * i + 1] * a[2 * i + 1]) bad++;
        if (o[n / 2] != 7.0f) bad++;
        ds_power_acc(a, o2, n / 2); for (uint32_t i = 0; i < n / 2; i++) if (o2[i] != 7.0f + (a[2 * i] * a[2 * i] + a[2 * i + 1] * a[2 * i + 1])) bad++;
        ds_mul(a, b, o, n); for (uint32_t i = 0; i < n; i++) if (o[i] != a[i] * b[i]) bad++;
        ds_win_iq16(ia, ib, c, o, n); for (uint32_t i = 0; i < n; i++) if (o[2 * i] != (float)ia[i] * c[i] || o[2 * i + 1] != (float)ib[i] * c[i]) bad++;
        ds_norm2_off(a, b, 0.5f, -2.0f, o, n); for (uint32_t i = 0; i < n; i++) if (o[i] != (a[i] + 0.5f) * (a[i] + 0.5f) + (b[i] - 2.0f) * (b[i] - 2.0f)) bad++;
        if (n) { float m = a[0]; for (uint32_t i = 1; i < n; i++) if (a[i] > m) m = a[i]; if (ds_max(a, n) != m) bad++; }
        CHECK(bad == 0, "simd element-wise n=%u: %d wrong", n, bad);
    }
    CHECK(ds_rbit(1u) == 0x80000000u && ds_rbit(0x12345678u) == 0x1e6a2c48u, "rbit");
    /* radix-4 pass against the two radix-2 stages it replaces (double) */
    {
        enum { Q = 20 };
        float z[8 * Q], w[2 * Q]; double zz[8 * Q], e = 0;
        for (int k = 0; k < Q; k++) { double an = -2.0 * M_PI * k / (4.0 * Q); w[2 * k] = (float)cos(an); w[2 * k + 1] = (float)sin(an); }
        for (int i = 0; i < 8 * Q; i++) { z[i] = (float)th_gauss(&r); zz[i] = z[i]; }
        for (int k = 0; k < Q; k++) {
            double an = -2.0 * M_PI * k / (4.0 * Q);
            double complex_w[2] = { cos(an), sin(an) }, w2[2] = { cos(2 * an), sin(2 * an) };
            double *A = zz + 2 * k, *B = zz + 2 * (k + Q), *C = zz + 2 * (k + 2 * Q), *D = zz + 2 * (k + 3 * Q);
            double t1r = B[0] * w2[0] - B[1] * w2[1], t1i = B[0] * w2[1] + B[1] * w2[0];
            double t2r = D[0] * w2[0] - D[1] * w2[1], t2i = D[0] * w2[1] + D[1] * w2[0];
            double ar = A[0] + t1r, ai = A[1] + t1i, br = A[0] - t1r, bi = A[1] - t1i;
            double cr = C[0] + t2r, ci = C[1] + t2i, dr = C[0] - t2r, di = C[1] - t2i;
            double ur = cr * complex_w[0] - ci * complex_w[1], ui = cr * complex_w[1] + ci * complex_w[0];
            double vr = dr * complex_w[1] + di * complex_w[0], vi = -dr * complex_w[0] + di * complex_w[1];   /* (-j w) d' */
            A[0] = ar + ur; A[1] = ai + ui; C[0] = ar - ur; C[1] = ai - ui;
            B[0] = br + vr; B[1] = bi + vi; D[0] = br - vr; D[1] = bi - vi;
        }
        ds_fft_r4(z, w, Q);
        for (int i = 0; i < 8 * Q; i++) e = fmax(e, fabs(z[i] - zz[i]));
        CHECK(e < 5e-6, "radix-4 pass err %.3g", e);
    }
    /* 16-term dot product of four 4-vectors against the plain double sum */
    {
        const float *pr[4] = { a + 3, a + 40, a + 81, a + 200 }, *pi[4] = { b + 7, b + 44, b + 90, b + 300 };
        double sr = 0, si = 0, mag = 1e-30; float x1, x2;
        for (int k = 0; k < 4; k++) for (int m = 0; m < 4; m++) {
            sr += (double)pr[k][m] * c[4 * k + m] - (double)pi[k][m] * d[4 * k + m]; si += (double)pr[k][m] * d[4 * k + m] + (double)pi[k][m] * c[4 * k + m];
            mag += fabs(pr[k][m] * c[4 * k + m]) + fabs(pi[k][m] * d[4 * k + m]) + fabs(pr[k][m] * d[4 * k + m]) + fabs(pi[k][m] * c[4 * k + m]);
        }
        ds_cdot4x4(pr, pi, c, d, &x1, &x2);
        CHECK(fmax(fabs(x1 - sr), fabs(x2 - si)) / mag < 1e-6, "cdot4x4 err %.3g %.3g", x1 - sr, x2 - si);
    }
    /* four phasor tables / four correlations per lane: bit-identical to the scalar loops they replace */
    {
        enum { M = 257 };
        static float c4[4 * M], s4[4 * M];
        const float fq[4] = { 0.011f, 0.036f, 0.061f, -0.2f };
        float cd[4], sd[4], ai[4], aq[4];
        int bad = 0;
        for (int m = 0; m < 4; m++) { cd[m] = (float)cos(fq[m]); sd[m] = (float)sin(fq[m]); }
        ds_rot4(c4, s4, cd, sd, M);
        for (int m = 0; m < 4; m++) {
            float cc = 1.0f, ss = 0.0f, ri = 0.0f, rq = 0.0f;
            for (int j = 0; j < M; j++) {
                if (j) { float t = cc * cd[m] - ss * sd[m]; ss = cc * sd[m] + ss * cd[m]; cc = t; }
                if (c4[4 * j + m] != cc || s4[4 * j + m] != ss) bad++;
            }
            for (int j = 0; j < 255; j++) {      /* as wsprdec.c: i += id c + qd s; q += -id s + qd c */
                float idk = (float)ia[j + 1], qdk = (float)ib[j + 1];
                ri += idk * c4[4 * j + m] + qdk * s4[4 * j + m]; rq += -idk * s4[4 * j + m] + qdk * c4[4 * j + m];
            }
            if (m == 0) {
                for (int q = 0; q < 4; q++) ai[q] = aq[q] = 0.0f;
                ds_corr4_s16(ia + 1, ib + 1, c4, s4, 0, ai, aq);
                ds_corr4_s16(ia + 1, ib + 1, c4, s4, 100, ai, aq);
                ds_corr4_s16(ia + 101, ib + 101, c4 + 400, s4 + 400, 155, ai, aq);
            }
            if (ai[m] != ri || aq[m] != rq) bad++;
        }
        CHECK(bad == 0, "rot4 / corr4_s16: %d values differ from the scalar loops", bad);
        CHECK(fabs(c4[4 * 256] - cos(256 * 0.011)) < 1e-4 && fabs(s4[4 * 256 + 3] - sin(256 * -0.2)) < 1e-4, "rot4 value");
    }
    /* the fixed self-check that the target image repeats with its NEON kernels */
    {
        static float out[SC_MAX], buf[6 * SC_LEN], tab[SC_LEN];
        int n = sc_run(out, buf, tab), inexact = -1;
        int bad = sc_compare(out, n, &inexact);
        CHECK(n <= SC_MAX && n == SC_NEXPECT, "self-check count %d (expected %d)", n, SC_NEXPECT);
        CHECK(bad == 0, "self-check: %d of %d values outside the tolerance", bad, n);
        CHECK(inexact == 0, "self-check: %d of %d values not bit-identical to the reference", inexact, n);
    }
    printf("  simd: plain-C kernels, worst relative error of the sums %.2g\n", worst);
}

/* ---- regressions of findings of test/fuzz_all.c in the core (agent rob) */
static uint32_t rg_rows, rg_bad, rg_last;
static void rg_cb(void *user, const uint8_t *row, uint32_t nbins, uint32_t idx)
{
    (void)user; (void)row;
    if (nbins != DIGI_WF_BINS || (rg_rows && idx <= rg_last)) rg_bad++;
    rg_last = idx; rg_rows++;
}
static void t_fuzz_regress(void)
{
    /* waterfall with a hop larger than the FFT and a backlog: "pending" went below zero (fuzz wf seed 1 iter 2) */
    static digi_wf_t w; static int16_t x[100000];
    static const uint32_t hops[] = { 1738, 513, 8192, 600, 1, 512 };
    for (unsigned k = 0; k < sizeof hops / sizeof hops[0]; k++) {
        uint32_t steps = 0;
        rg_rows = rg_bad = 0;
        CHECK(digi_wf_init(&w, hops[k], -100.0f, rg_cb, 0) == 0, "wf init hop %u", hops[k]);
        digi_wf_feed(&w, x, 100000);
        while (digi_wf_step(&w) == DIGI_BUSY && steps < 200000u) steps++;
        CHECK(steps < 200000u && w.pending < hops[k] && w.rows == 100000u / hops[k] && rg_bad == 0, "wf hop %u, backlog: rows %u (want %u) pending %u steps %u", hops[k], w.rows, 100000u / hops[k], w.pending, steps);
    }
    CHECK(digi_wf_init(&w, 400, NAN, rg_cb, 0) == DIGI_ERR_ARG && digi_wf_init(&w, 400, INFINITY, rg_cb, 0) == DIGI_ERR_ARG, "wf reference level must be a number");
    CHECK(digi_wf_init(&w, 0, -100.0f, rg_cb, 0) == DIGI_ERR_ARG && digi_wf_init(&w, 8193, -100.0f, rg_cb, 0) == DIGI_ERR_ARG, "wf hop range");
    /* modulator: garbage rates / message structs are refused (fuzz tx seed 1 iter 378, 767) */
    digi_txmsg_t m; digi_mod_t mod;
    CHECK(digi_tx_ft8(&m, "CQ SP6ABC JO81") == 0, "encode");
    CHECK(digi_mod_init(&mod, &m, NAN, 1000.0, 0) == DIGI_ERR_ARG && digi_mod_init(&mod, &m, INFINITY, 1000.0, 0) == DIGI_ERR_ARG && digi_mod_init(&mod, &m, -8000.0, 1000.0, 0) == DIGI_ERR_ARG, "mod: sample rate not a number");
    CHECK(digi_mod_init(&mod, &m, 8000.0, NAN, 0) == DIGI_ERR_ARG && digi_mod_init(&mod, &m, 8000.0, -INFINITY, 0) == DIGI_ERR_ARG, "mod: f0 not a number");
    CHECK(digi_mod_init(&mod, &m, 8000.0, 1000.0, NAN) == 0 && mod.level == 20000.0f, "mod: level NaN -> default");
    {   digi_txmsg_t g = m;
        g.sym_s = -2.4e102; CHECK(digi_mod_init(&mod, &g, 8000.0, 1000.0, 0) == DIGI_ERR_ARG, "mod: negative symbol length");
        g.sym_s = NAN;      CHECK(digi_mod_init(&mod, &g, 8000.0, 1000.0, 0) == DIGI_ERR_ARG, "mod: symbol length NaN");
        g.sym_s = 1e9;      CHECK(digi_mod_init(&mod, &g, 8000.0, 1000.0, 0) == DIGI_ERR_ARG, "mod: more than 2^32 samples");
        g = m; g.df_hz = NAN; CHECK(digi_mod_init(&mod, &g, 8000.0, 1000.0, 0) == DIGI_ERR_ARG, "mod: tone spacing NaN");
        g = m; g.ntones = 0; CHECK(digi_mod_init(&mod, &g, 8000.0, 1000.0, 0) == DIGI_ERR_ARG, "mod: no tones");
        g = m; g.tones[5] = 200; g.bt = NAN; g.ramp_s = NAN;      /* symbols outside the alphabet / odd shaping: no crash, bounded output */
        if (digi_mod_init(&mod, &g, 8000.0, 1000.0, 0) == 0) {
            static int16_t o[4096]; uint32_t tot = 0, k;
            while ((k = digi_mod_audio(&mod, o, 4096)) != 0 && tot < 1000000u) tot += k;
            CHECK(tot == digi_mod_total(&mod), "mod: odd message struct, %u samples", tot);
        }
    }
    CHECK(digi_tx_wait_ms(&m, 0xffffffffu, 0xffffffffu) < m.period_ms && digi_tx_wait_ms(0, 1, 1) == 0, "tx wait with extreme arguments");
    /* WSPR encoder: a 6-character call with the digit in the second place wrote one byte behind call6[] on the stack
     * (wsprenc.c w_pack_call; fuzz tx, ASan / UBSan "index 6 out of bounds"); a power with 10+ digits overflowed an int */
    CHECK(digi_tx_wspr(&m, "K1ABCD JO81 30") == DIGI_ERR_MSG, "wspr: 6-character call with the digit second is not a standard call");
    CHECK(digi_tx_wspr(&m, "K1ABC JO81 30") == 0 && digi_tx_wspr(&m, "SP6ABC JO81 30") == 0, "wspr: the calls that fit still encode");
    CHECK(digi_tx_wspr(&m, "SP6ABC JO81 99999999999") == DIGI_ERR_MSG, "wspr: absurd power refused");
    /* compound calls: the base call was copied into call6[8] / call[12] without a length check (wsprenc.c w_pack_prefix,
     * fuzz tx, UBSan "index 8 out of bounds" / "index 12 out of bounds"); only the sanitizer build sees the write itself */
    CHECK(digi_tx_wspr(&m, "ABCDEFGHIJKL/P 30") == DIGI_ERR_MSG, "wspr: over-long call with a one-character suffix refused");
    CHECK(digi_tx_wspr(&m, "ABCDEFGHIJK/12 30") == DIGI_ERR_MSG, "wspr: over-long call with a two-digit suffix refused");
    CHECK(digi_tx_wspr(&m, "P/ABCDEFGHIJKLM 30") == DIGI_ERR_MSG, "wspr: over-long call behind a prefix refused");
    CHECK(digi_tx_wspr(&m, "SP6ABC/P 30") == 0 && digi_tx_wspr(&m, "PJ4/K1ABC 37") == 0, "wspr: compound calls that fit still encode");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "simd-print")) { t_simd(1); return 0; }      /* regenerates test/simd_expect.inc */
    t_math(); t_fft(); t_fft2(); t_fastmath(); t_simd(0); t_fe(); t_wf_queue(); t_mod(); t_engine(); t_fuzz_regress();
    return th_summary("test_core");
}
