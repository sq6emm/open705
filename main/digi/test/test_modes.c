/* test_modes.c - each period mode end to end: encode -> scene (+noise) -> front end -> decoder -> text.
 * Usage: test_modes [mode ...]   (default: all).  Moderate SNR; the sweeps measure the limits. */
#include "th.h"

static uint8_t *arena;
static th_results_t res;
static digi_pcfg_t cfg(float lo, float hi, int sub) { digi_pcfg_t c = { .f_lo = lo, .f_hi = hi, .submode = sub, .on_result = th_collect, .user = &res }; return c; }
static void *get_arena(uint32_t bytes) { free(arena); arena = aligned_alloc(64, (bytes + 63u) & ~63u); return arena; }

static void show(const char *tag)
{
    for (int i = 0; i < res.n; i++)
        printf("  %-10s '%s' snr %+.1f f %.1f dt %+.2f q %d\n", tag, res.r[i].text, res.r[i].snr_db, res.r[i].freq_hz, res.r[i].dt_s, res.r[i].quality);
}

static void t_ft8(void)
{
    static const struct { digi_in_t in; double fs; int iq; const char *name; } inp[] = {
        { DIGI_IN_REAL_12K, 12000, 0, "real12k" }, { DIGI_IN_REAL_48K, 48000, 0, "real48k" },
        { DIGI_IN_IQ_12K, 12000, 1, "iq12k" }, { DIGI_IN_REAL_8K, 8000, 0, "real8k" } };
    for (unsigned k = 0; k < 4; k++) {
        digi_pdec_t d; digi_txmsg_t m; th_scene_t s; th_rng_t r;
        digi_pcfg_t c = cfg(0, 0, 0);
        res.n = 0;
        CHECK(digi_ft8_init(&d, &c, get_arena(DIGI_FT8_ARENA_REC), DIGI_FT8_ARENA_REC) == 0, "ft8 init");
        CHECK(d.nslots == 2, "ft8 slots %d", d.nslots);
        CHECK(digi_tx_ft8(&m, "CQ SP6ABC JO81") == 0, "ft8 encode");
        th_seed(&r, 100 + k);
        th_scene_init(&s, inp[k].fs, 15.0, inp[k].iq, 2000.0);
        /* IQ scenes: frequencies are offsets from the centre, which lands on 1500 Hz audio */
        double f0 = inp[k].iq ? -300.0 : 1200.0;
        th_scene_add(&s, &m, f0, 0.5 + 0.3, -12.0);
        th_scene_noise(&s, &r);
        th_run(&s, inp[k].in, 0, &d, 8, 2);
        show(inp[k].name);
        int i = th_find(&res, "CQ SP6ABC JO81");
        CHECK(i >= 0, "ft8 %s: not decoded (%d results)", inp[k].name, res.n);
        if (i >= 0) {
            CHECK(fabs(res.r[i].freq_hz - 1200.0) < 1.5, "ft8 %s freq %.2f", inp[k].name, res.r[i].freq_hz);
            CHECK(fabs(res.r[i].dt_s - 0.3) < 0.06, "ft8 %s dt %.3f", inp[k].name, res.r[i].dt_s);
            CHECK(fabs(res.r[i].snr_db + 12.0) < 2.5, "ft8 %s snr %.1f", inp[k].name, res.r[i].snr_db);
        }
        CHECK(res.n == 1, "ft8 %s: %d results", inp[k].name, res.n);
        CHECK(d.stats.stack_peak > 0 && d.stats.stack_peak < DIGI_STACK_BYTES - 4096, "ft8 stack %u", d.stats.stack_peak);
        printf("  ft8 %s: polls %u stack %u rc %d\n", inp[k].name, d.stats.last_polls, d.stats.stack_peak, d.stats.last_rc);
        th_scene_free(&s);
    }
}

static void t_wspr(void)
{
    digi_pdec_t d; digi_txmsg_t m; th_scene_t s; th_rng_t r;
    digi_pcfg_t c = cfg(0, 0, 0);
    res.n = 0;
    CHECK(digi_wspr_init(&d, &c, get_arena(DIGI_WSPR_ARENA_MIN), DIGI_WSPR_ARENA_MIN) == 0, "wspr init");
    CHECK(digi_tx_wspr(&m, "SP6ABC JO81 30") == 0, "wspr encode");
    th_seed(&r, 7);
    th_scene_init(&s, 12000, 120.0, 0, 2000.0);
    th_scene_add(&s, &m, 1520.0 - 1.5 * m.df_hz, 1.0 + 0.4, -22.0);
    th_scene_noise(&s, &r);
    th_run(&s, DIGI_IN_REAL_12K, 0, &d, 8, 2);
    show("wspr");
    int i = th_find(&res, "SP6ABC JO81 30");
    CHECK(i >= 0, "wspr not decoded (%d results, rc %d)", res.n, d.stats.last_rc);
    if (i >= 0) {
        CHECK(fabs(res.r[i].freq_hz - 1520.0) < 1.0, "wspr freq %.2f", res.r[i].freq_hz);
        CHECK(fabs(res.r[i].snr_db + 22.0) < 2.5, "wspr snr %.1f", res.r[i].snr_db);
        CHECK(res.r[i].aux == 30, "wspr dBm %d", (int)res.r[i].aux);
    }
    printf("  wspr: polls %u stack %u rc %d\n", d.stats.last_polls, d.stats.stack_peak, d.stats.last_rc);
    th_scene_free(&s);
}

static void t_jt4(void)
{
    static const int subs[] = { 0, 5, 6 };       /* A, F, G */
    for (unsigned k = 0; k < 3; k++) {
        digi_pdec_t d; digi_txmsg_t m; th_scene_t s; th_rng_t r;
        digi_pcfg_t c = cfg(0, 0, subs[k]);
        res.n = 0;
        CHECK(digi_jt4_init(&d, &c, get_arena(DIGI_JT4_ARENA_MIN), DIGI_JT4_ARENA_MIN) == 0, "jt4 init");
        CHECK(digi_tx_jt4(&m, "SR6LEG JO81", subs[k]) == 0, "jt4 encode");
        th_seed(&r, 30 + k);
        th_scene_init(&s, 12000, 60.0, 0, 2000.0);
        th_scene_add(&s, &m, 1000.0, 1.0 + 0.2, -16.0);
        th_scene_noise(&s, &r);
        th_run(&s, DIGI_IN_REAL_12K, 0, &d, 8, 2);
        show("jt4");
        int i = th_find(&res, "SR6LEG JO81");
        CHECK(i >= 0, "jt4%c not decoded (%d results, rc %d)", 'A' + subs[k], res.n, d.stats.last_rc);
        if (i >= 0) CHECK(fabs(res.r[i].freq_hz - 1000.0) < 3.0 && fabs(res.r[i].dt_s - 0.2) < 0.15, "jt4%c f %.1f dt %.2f", 'A' + subs[k], res.r[i].freq_hz, res.r[i].dt_s);
        printf("  jt4%c: polls %u stack %u rc %d\n", 'A' + subs[k], d.stats.last_polls, d.stats.stack_peak, d.stats.last_rc);
        th_scene_free(&s);
    }
}

static void t_pi4(void)
{
    digi_pdec_t d; digi_txmsg_t m; th_scene_t s; th_rng_t r;
    digi_pcfg_t c = cfg(0, 0, 0);
    res.n = 0;
    CHECK(digi_pi4_init(&d, &c, get_arena(DIGI_PI4_ARENA_MIN), DIGI_PI4_ARENA_MIN) == 0, "pi4 init");
    CHECK(digi_tx_pi4(&m, "SR6LEG") == 0, "pi4 encode");
    th_seed(&r, 50);
    th_scene_init(&s, 12000, 60.0, 0, 2000.0);
    /* the scene starts 1 s before the UTC minute (capture pre-roll): tell the decoder */
    digi_pdec_set_time(&d, 86400000u - 1000u);
    th_scene_add(&s, &m, 682.8125, 1.0 + 0.25, -16.0);
    th_scene_noise(&s, &r);
    th_run(&s, DIGI_IN_REAL_12K, 0, &d, 8, 2);
    show("pi4");
    int i = th_find(&res, "SR6LEG");
    CHECK(i >= 0, "pi4 not decoded (%d results, rc %d)", res.n, d.stats.last_rc);
    if (i >= 0) {
        CHECK(fabs(res.r[i].freq_hz - 682.8125) < 3.0 && fabs(res.r[i].dt_s - 0.25) < 0.1, "pi4 f %.1f dt %.2f", res.r[i].freq_hz, res.r[i].dt_s);
        CHECK(res.r[i].t_ms == 0, "pi4 period time %u", res.r[i].t_ms);
    }
    printf("  pi4: polls %u stack %u rc %d\n", d.stats.last_polls, d.stats.stack_peak, d.stats.last_rc);
    th_scene_free(&s);
}

int main(int argc, char **argv)
{
    int all = argc < 2;
#define WANT(name) (all || ({ int w_ = 0; for (int i_ = 1; i_ < argc; i_++) if (!strcmp(argv[i_], name)) w_ = 1; w_; }))
    if (WANT("ft8")) t_ft8();
    if (WANT("wspr")) t_wspr();
    if (WANT("jt4")) t_jt4();
    if (WANT("pi4")) t_pi4();
    free(arena);
    return th_summary("test_modes");
}
