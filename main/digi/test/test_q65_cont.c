/* test_q65_cont.c - Q65 through the firmware's continuous path vs the one-shot capture decode (emu/fw/digigen.py q65_dec).
 *
 * The firmware (main/firmware/dg) turns the IF-DSP's 12 kS/s int32 IQ into 8 kS/s audio with digi_fe_run32 (DIGI_IN_IQ32_12K,
 * centre 0, AGC auto), feeds digi_pdec continuously and calls digi_pdec_set_time after every block with the UTC of the
 * newest pair minus the front end's group delay (main/firmware/dg/dg_time.c).  This test builds the same stream as the emulator suite
 * (emu/fw/test_fw_digi.py: digigen.py period_audio + iq12 - capture at the period boundary, 127-tap Hilbert, IQ at 4 kS/s
 * zero-stuffed x 3), starting 3 s before a boundary, and checks per period: same text, dt within 0.05 s of the one-shot
 * decode of the same capture and of the true start (signal placed at nominal + offset), frequency within 0.5 Hz.
 *   - the 13 fixtures of t_q65 (Q65-15A, one per 77-bit message type, digigen.py Q65_MSGS / seeds 100.., +0.2 s late)
 *   - Q65-30A and Q65-60A, three periods each, starts nominal + 0.2 / -0.3 / +1.0 s
 * Host only. */
#include "th.h"
#include "q65dec.h"

static const char *MSGS[13] = {
    "0000002675F629114448", "09BDE3506149DC1FAA08", "02B42AC06149DC1FAA08", "B79DF02BE86CA9713590",
    "56B001A3A311CAA00460", "09BDE350C293B8325240", "E7086DC95C6521F816C0", "E7086DC95C6521781700",
    "06149DC04DEF1A980358", "C8B87B17F403A6B87268", "2468ACF13579BDE02540", "63EDCEE2A4AE07F50000",
    "09BDE3550CCB00000180" };

static double nominal(int per) { return per == 60 ? 1.0 : 0.5; }
static uint32_t cap_ms(int per) { return per == 15 ? 14900u : per == 30 ? 29200u : 55200u; }

/* one capture as digigen.py q65_gen writes it (8 kS/s s16, capture window long); hex = NULL: standard message */
static int16_t *make_capture(int per, const char *hex, const char *msg, double dtoff, double snr, uint64_t seed, uint32_t *n)
{
    th_rng_t r; th_scene_t s; digi_txmsg_t m;
    th_seed(&r, seed);
    th_scene_init(&s, 8000, cap_ms(per) / 1000.0, 0, 1500.0);
    if (hex) {
        uint8_t pay[10] = { 0 }, x[15], y[65], crc[2];
        for (int i = 0; i < 20; i++) { int v = hex[i] <= '9' ? hex[i] - '0' : hex[i] - 'A' + 10; pay[i / 2] |= (uint8_t)(i & 1 ? v : v << 4); }
        pay[9] &= 0xF8u;
        memset(x, 0, sizeof x);
        for (int i = 0; i < 77; i++) if ((pay[i >> 3] >> (7 - (i & 7))) & 1u) x[i / 6] |= (uint8_t)(1u << (5 - i % 6));
        q65_crc12(x, crc); x[13] = crc[0]; x[14] = crc[1];
        q65_qra_encode(x, y);
        CHECK(digi_tx_q65(&m, "CQ SP6ABC JO81", per, 0) == 0, "encode");
        for (int i = 0, k = 0; i < m.nsym; i++) if (m.tones[i]) { m.tones[i] = (uint8_t)(y[q65_intr_row(k)] + 1); k++; }
    } else CHECK(digi_tx_q65(&m, msg, per, 0) == 0, "encode '%s'", msg);
    th_scene_add(&s, &m, 1012.0, nominal(per) + dtoff, snr);
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    *n = s.n;
    th_scene_free(&s);
    return x;
}

static uint8_t *arena;
static digi_pdec_t dec;
static th_results_t res;

static int q65_open(int per)
{
    digi_pcfg_t c = { .period_s = per, .submode = 0, .on_result = th_collect, .user = &res };
    uint32_t bytes = DIGI_Q65_ARENA_REC;
    if (!arena) arena = aligned_alloc(64, bytes);
    res.n = 0;
    return digi_q65_init(&dec, &c, arena, bytes);
}

/* the one-shot decode of digigen.py (q65_dec): the capture, flush, decode */
static int one_shot(int per, const int16_t *x, uint32_t n, digi_result_t *out)
{
    CHECK(q65_open(per) == 0, "init");
    digi_pdec_feed(&dec, x, n); digi_pdec_flush(&dec);
    while (digi_pdec_step(&dec, 0x7fffffff) == DIGI_BUSY) { }
    if (res.n) *out = res.r[0];
    return res.n;
}

/* digigen.py iq12 over the whole stream (periodic): audio -> 12 kS/s int32 pairs I, Q (3 pairs per 2 audio samples) */
static int32_t *iq12(const int16_t *a, uint32_t n, uint32_t *npairs)
{
    enum { NH = 127, C = NH / 2 };
    double h[NH];
    for (int k = 0; k < NH; k++) {
        int m = k - C;
        double w = 0.42 - 0.5 * cos(2 * M_PI * k / (NH - 1)) + 0.08 * cos(4 * M_PI * k / (NH - 1));
        h[k] = (m % 2 == 0) ? 0.0 : 2.0 / (M_PI * m) * w;
    }
    const double scale = 3 * 4096;
    int32_t *o = calloc((size_t)(n / 2 + 1) * 6u, sizeof *o);
    uint32_t p = 0;
    for (uint32_t k = 0; k < n; k += 2) {
        double re = a[((int64_t)k - C + n) % n], im = 0.0;
        for (int j = 0; j < NH; j++) if (h[j] != 0.0) im += h[j] * a[((int64_t)k - j + n) % n];
        o[2 * p] = (int32_t)lround(re * scale); o[2 * p + 1] = (int32_t)lround(im * scale); p++;
        o[2 * p] = 0; o[2 * p + 1] = 0; p++;
        o[2 * p] = 0; o[2 * p + 1] = 0; p++;
    }
    *npairs = p;
    return o;
}

/* digigen.py period_audio: one period, boundary at index 0, the rest of the period filled from the capture's start */
static void period_audio(int16_t *a, const int16_t *cap, uint32_t capn, int per)
{
    uint32_t P = (uint32_t)per * 8000u;
    for (uint32_t i = 0; i < P; i++) a[i] = cap[i < capn ? i : (i - capn) % capn];
}

/* nper periods of captures caps[] (one each) through the firmware path; returns results in res */
static void continuous(int per, int16_t **caps, const uint32_t *capn, int nper, uint32_t boundary_ms)
{
    const uint32_t P = (uint32_t)per * 8000u, pre = 3u * 8000u;
    uint32_t na = pre + (uint32_t)nper * P;
    int16_t *a = malloc(na * sizeof *a), *tmp = malloc(P * sizeof *tmp);
    period_audio(tmp, caps[nper - 1], capn[nper - 1], per);
    memcpy(a, tmp + P - pre, pre * sizeof *a);                              /* the 3 s before the first boundary */
    for (int k = 0; k < nper; k++) period_audio(a + pre + (uint32_t)k * P, caps[k], capn[k], per);
    uint32_t np;
    int32_t *iq = iq12(a, na, &np);
    digi_fe_t fe;
    digi_fe32_cfg_t fc = { 0.0f, 0.0f, 0, DIGI_AGC_AUTO, 0 };
    CHECK(digi_fe_init32(&fe, DIGI_IN_IQ32_12K, &fc) == 0, "fe init");
    CHECK(q65_open(per) == 0, "init");
    const uint32_t u0 = boundary_ms - 3000u;                                /* UTC of pair 0 */
    const uint32_t delay_ms = (uint32_t)(digi_fe_delay(&fe) * 125.0f + 500.0f) / 1000u;   /* as dg_time_feed_done */
    static int16_t pcm[1024];
    const uint32_t blk = 600;                                               /* 50 ms sets */
    for (uint32_t i = 0; i < np; i += blk) {
        uint32_t k = np - i < blk ? np - i : blk;
        digi_pdec_feed(&dec, pcm, digi_fe_run32(&fe, iq + 2u * (size_t)i, k, pcm));
        digi_pdec_set_time(&dec, (u0 + (i + k) / 12u - delay_ms) % 86400000u);
        while (digi_pdec_step(&dec, 0x7fffffff) == DIGI_BUSY) { }
    }
    while (digi_pdec_step(&dec, 0x7fffffff) == DIGI_BUSY) { }
    free(iq); free(a); free(tmp);
}

static void run_set(const char *tag, int per, int nper, const char *const *hex, const char *const *msg, const double *dtoff,
                    const uint64_t *seed, double snr)
{
    int16_t *caps[16]; uint32_t capn[16];
    digi_result_t ref[16];
    int have[16];
    for (int k = 0; k < nper; k++) {
        caps[k] = make_capture(per, hex ? hex[k] : 0, msg ? msg[k] : 0, dtoff[k], snr, seed[k], &capn[k]);
        have[k] = one_shot(per, caps[k], capn[k], &ref[k]);
        CHECK(have[k] == 1, "%s %d: one-shot %d results", tag, k, have[k]);
    }
    const uint32_t boundary = 12u * 3600000u + 40u * (uint32_t)per * 1000u;   /* as test_fw_digi.py setup */
    continuous(per, caps, capn, nper, boundary);
    for (int k = 0; k < nper; k++) {
        uint32_t t = boundary + (uint32_t)k * (uint32_t)per * 1000u;
        int f = -1;
        for (int i = 0; i < res.n; i++) if (res.r[i].t_ms == t) { CHECK(f < 0, "%s %d: two results", tag, k); f = i; }
        CHECK(f >= 0, "%s %d: no continuous decode for period %u (%d results)", tag, k, t, res.n);
        if (f < 0 || !have[k]) continue;
        const digi_result_t *c = &res.r[f], *o = &ref[k];
        /* 0.05 s; Q65-60 (1.67 baud): its dt grid is 1/8 symbol = 0.075 s, two captures that differ in the last bits
         * (front end) may peak one grid step apart, as t_types_e2e allows (0.125 / baud + 0.02) */
        const double dtol = per == 60 ? 0.095 : 0.05;
        printf("  %s %2d  one-shot '%s' dt %+.3f f %.2f snr %+.1f | continuous dt %+.3f f %.2f snr %+.1f (true dt %+.2f)\n", tag, k,
               o->text, o->dt_s, o->freq_hz, o->snr_db, c->dt_s, c->freq_hz, c->snr_db, dtoff[k]);
        CHECK(!strcmp(c->text, o->text), "%s %d: text '%s' vs '%s'", tag, k, c->text, o->text);
        CHECK(fabs(c->dt_s - o->dt_s) <= dtol, "%s %d: dt continuous %+.3f one-shot %+.3f", tag, k, c->dt_s, o->dt_s);
        CHECK(fabs(c->dt_s - dtoff[k]) <= dtol, "%s %d: dt continuous %+.3f true %+.3f", tag, k, c->dt_s, dtoff[k]);
        CHECK(fabs(c->freq_hz - o->freq_hz) <= 0.5, "%s %d: freq %.2f vs %.2f", tag, k, c->freq_hz, o->freq_hz);
        CHECK(fabs(c->snr_db - o->snr_db) <= 1.0, "%s %d: snr %.1f vs %.1f", tag, k, c->snr_db, o->snr_db);
    }
    CHECK(dec.stats.skipped == 0, "%s: skipped %u", tag, dec.stats.skipped);
    for (int k = 0; k < nper; k++) free(caps[k]);
}

int main(void)
{
    {   /* t_q65's fixtures */
        const char *hex[13]; double off[13]; uint64_t seed[13];
        for (int k = 0; k < 13; k++) { hex[k] = MSGS[k]; off[k] = 0.2; seed[k] = 100u + (uint64_t)k; }
        run_set("15A", 15, 13, hex, 0, off, seed, -12.0);
    }
    {
        static const char *M[3] = { "CQ SP6ABC JO81", "SP6ABC SR6LEG -15", "SR6LEG SP6ABC RR73" };
        static const double off[3] = { 0.2, -0.3, 1.0 };
        static const uint64_t seed[3] = { 300, 301, 302 };
        run_set("30A", 30, 3, 0, M, off, seed, -14.0);
        run_set("60A", 60, 3, 0, M, off, seed, -16.0);
    }
    free(arena);
    return th_summary("q65_cont");
}
