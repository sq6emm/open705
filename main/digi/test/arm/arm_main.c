/* arm_main.c - freestanding image for the target: (1) link check - references every public entry point so that
 * nothing the firmware would call is left unresolved; (2) the instruction-count runs of tools/icount.py: the
 * harness writes a job number and a capture into RAM, _start runs the job and parks at `done`.
 */
#include "digi.h"
#include "digi_cw.h"
#include "digi_lftime.h"
#include "digi_mem.h"
#include "digi_deframe.h"
#ifndef DIGI_NO_SIMD_CHECK
#include "../simd_check.h"
#endif

#define ARENA __attribute__((section(".arena"), aligned(8)))
static uint8_t arena_a[DIGI_Q65_ARENA_REC > DIGI_JT4_ARENA_REC ? DIGI_Q65_ARENA_REC : DIGI_JT4_ARENA_REC] ARENA;  /* one decoder at a time: the largest arena */

/* filled by the harness before the start (tools/icount.py) */
volatile struct icount_job {
    uint32_t job;           /* 1 ft8, 2 wspr, 3 jt4, 4 pi4, 5 fe real12k, 6 fe iq12k, 7 fe real48k, 8 waterfall, 9 cw, 10 dcf77, 11 eczas, 12 ft4, else link check only */
    uint32_t nsamples;      /* samples at CAPTURE */
    uint32_t submode;
    uint32_t budget;        /* step() budget in poll points (0 = no limit: one step) */
    uint32_t steps;         /* out: step() calls of the decode */
    uint32_t nresults;      /* out: results delivered */
    uint32_t polls;         /* out */
    uint32_t stack_peak;    /* out */
    int32_t  rc;            /* out */
    char     text[4][44];   /* out: first results */
    float    snr[4];
    float    energy;        /* out: front-end jobs: mean square of the output (compare with gen_capture's figure) */
    uint32_t text_fnv;      /* out: FNV-1a over the texts of all results in order (test/cap_dec.c prints the same on the host) */
} icount_job __attribute__((section(".data")));
#define CAPTURE ((const int16_t *)0x20700000u)             /* up to 2 MiB of s16 written by the harness */

static void on_result(void *user, const digi_result_t *r)
{
    (void)user;
    uint32_t i = icount_job.nresults++;
    { uint32_t h = i ? icount_job.text_fnv : 2166136261u; for (int k = 0; r->text[k]; k++) h = (h ^ (uint8_t)r->text[k]) * 16777619u; icount_job.text_fnv = (h ^ 10u) * 16777619u; }
    if (i < 4) { for (int k = 0; k < 44; k++) icount_job.text[i][k] = r->text[k]; icount_job.snr[i] = r->snr_db; }
}
static void wf_row(void *u, const uint8_t *row, uint32_t n, uint32_t idx) { (void)u; (void)row; (void)n; (void)idx; icount_job.nresults++; }

void icount_mark(void);                                   /* the harness counts instructions between calls of this */
__attribute__((noinline)) void icount_mark(void) { __asm__ volatile(""); }

static void run_pdec(digi_pdec_t *d)
{
    digi_pdec_feed(d, CAPTURE, icount_job.nsamples);
    digi_pdec_flush(d);
    icount_mark();
    while (digi_pdec_step(d, icount_job.budget ? icount_job.budget : 0x7fffffff) == DIGI_BUSY) icount_job.steps++;
    icount_mark();
    icount_job.polls = d->stats.last_polls; icount_job.stack_peak = d->stats.stack_peak; icount_job.rc = d->stats.last_rc;
}

static void run_fe(digi_in_t in)
{
    static digi_fe_t fe;
    static int16_t out[4096];
    uint32_t n = icount_job.nsamples, ch = in == DIGI_IN_IQ_12K ? 2u : 1u;
    digi_fe_init(&fe, in, 0, 0);
    icount_mark();
    double e = 0.0;
    for (uint32_t i = 0; i < n; i += 2400) {
        uint32_t k = digi_fe_run(&fe, CAPTURE + i * ch, n - i < 2400 ? n - i : 2400, out);
        icount_job.nresults += k;
        for (uint32_t j = 0; j < k; j++) e += (double)out[j] * (double)out[j];
    }
    icount_mark();
    icount_job.energy = (float)(e / (double)icount_job.nresults);
}

/* 32-bit IQ front ends (jobs 20 / 21) and the int32 -> s16 IQ converter (job 22): CAPTURE holds int32 pairs I, Q;
 * nsamples = pairs.  Blocks of 50 ms.  submode: 0 = automatic gain, else fixed exponent submode - 100. */
static void run_fe32(digi_in_t in, int conv)
{
    static digi_fe_t fe; static digi_iq16_t cv;
    static int16_t out[4096];
    const int32_t *cap = (const int32_t *)(const void *)CAPTURE;
    uint32_t n = icount_job.nsamples, blk = in == DIGI_IN_IQ32_48K ? 2400u : 600u;
    digi_fe32_cfg_t c = { 1500.0f, 0.0f, 0, icount_job.submode ? DIGI_AGC_FIXED : DIGI_AGC_AUTO, (int8_t)((int)icount_job.submode - 100) };
    if (conv) digi_iq16_init(&cv, 0, c.agc, c.gain_exp); else icount_job.rc = digi_fe_init32(&fe, in, &c);
    icount_mark();
    double e = 0.0;
    for (uint32_t i = 0; i < n; i += blk) {
        uint32_t k = n - i < blk ? n - i : blk;
        if (conv) { digi_iq16_run(&cv, cap + 2 * i, k, out); k *= 2; } else k = digi_fe_run32(&fe, cap + 2 * i, k, out);
        icount_job.nresults += k;
        for (uint32_t j = 0; j < k; j++) e += (double)out[j] * (double)out[j];
    }
    icount_mark();
    icount_job.energy = (float)(e / (double)icount_job.nresults);
    icount_job.steps = conv ? cv.agc.steps : fe.agc.steps;                      /* gain changes */
    icount_job.polls = conv ? cv.clipped : fe.clipped;
    icount_job.stack_peak = (uint32_t)(int32_t)(conv ? cv.agc.exp : fe.agc.exp);
}

static void lf_result(void *user, const digi_result_t *r) { on_result(user, r); }
static void lf_fix(void *user, const digi_lf_fix_t *f) { (void)user; (void)f; icount_job.polls++; }   /* fixes incl. unconfirmed */

int main(void)
{
    static digi_pdec_t d;
    digi_pcfg_t c = { 0, 0, (int)icount_job.submode, on_result, 0, 0 };
    switch (icount_job.job) {
    case 1: icount_job.rc = digi_ft8_init(&d, &c, arena_a, sizeof arena_a); run_pdec(&d); break;
    case 2: icount_job.rc = digi_wspr_init(&d, &c, arena_a, sizeof arena_a); run_pdec(&d); break;
    case 3: icount_job.rc = digi_jt4_init(&d, &c, arena_a, sizeof arena_a); run_pdec(&d); break;
    case 4: icount_job.rc = digi_pi4_init(&d, &c, arena_a, sizeof arena_a); run_pdec(&d); break;
    case 5: run_fe(DIGI_IN_REAL_12K); break;
    case 6: run_fe(DIGI_IN_IQ_12K); break;
    case 7: run_fe(DIGI_IN_REAL_48K); break;
    case 8: {
        static digi_wf_t w;
        digi_wf_init(&w, 400, -110.0f, wf_row, 0);
        icount_mark();
        for (uint32_t i = 0; i + 400 <= icount_job.nsamples; i += 400) { digi_wf_feed(&w, CAPTURE + i, 400); while (digi_wf_step(&w) == DIGI_BUSY) { } }
        icount_mark();
        break; }
    case 9: {                                             /* CW: 8 kS/s audio in blocks of 400 samples (50 ms) */
        static digi_cw_t cw; static uint8_t cw_arena[DIGI_CW_ARENA_BYTES] __attribute__((aligned(8)));
        digi_cw_cfg_t cc = { 0 }; cc.on_result = on_result;
        icount_job.rc = digi_cw_init(&cw, &cc, cw_arena, sizeof cw_arena);
        icount_mark();
        for (uint32_t i = 0; i + 400 <= icount_job.nsamples; i += 400) { digi_cw_feed(&cw, CAPTURE + i, 400); while (digi_cw_step(&cw, 1) == DIGI_BUSY) icount_job.steps++; }
        digi_cw_flush(&cw);
        icount_mark();
        break; }
    case 10: case 11: {                                   /* LF time: 12 kS/s IQ in blocks of 600 pairs (50 ms); nsamples = pairs */
        static digi_dcf77_t dc; static digi_eczas_t ec;
        digi_lf_cfg_t lc = { 0 }; lc.offset_hz = 100.0f; lc.on_result = lf_result; lc.on_fix = lf_fix; lc.flags = DIGI_LF_FIX_UNCONFIRMED;
        int dcf = icount_job.job == 10;
        icount_job.rc = dcf ? digi_dcf77_init(&dc, &lc) : digi_eczas_init(&ec, &lc);
        icount_mark();
        for (uint32_t i = 0; i + 600 <= icount_job.nsamples; i += 600) {
            if (dcf) { digi_dcf77_feed(&dc, CAPTURE + 2 * i, 600); while (digi_dcf77_step(&dc, 1) == DIGI_BUSY) icount_job.steps++; }
            else     { digi_eczas_feed(&ec, CAPTURE + 2 * i, 600); while (digi_eczas_step(&ec, 1) == DIGI_BUSY) icount_job.steps++; }
        }
        icount_mark();
        { digi_lf_stats_t st; if (dcf) digi_dcf77_stats(&dc, &st); else digi_eczas_stats(&ec, &st); icount_job.stack_peak = st.state; }
        break; }
#ifndef DIGI_NO_FT4
    case 12: icount_job.rc = digi_ft4_init(&d, &c, arena_a, sizeof arena_a); run_pdec(&d); break;
#endif
#ifndef DIGI_NO_SIMD_CHECK
    case 13: {                                            /* vector kernels + FFT against the plain-C reference values (test/simd_check.h) */
        static float sc_out[SC_MAX], sc_buf[6 * SC_LEN], sc_tab[SC_LEN];
        int inexact = 0, n;
        icount_mark();
        n = sc_run(sc_out, sc_buf, sc_tab);
        icount_mark();
        icount_job.nresults = (uint32_t)n;                /* values checked */
        icount_job.rc = sc_compare(sc_out, n, &inexact);  /* outside the tolerance */
        icount_job.steps = (uint32_t)inexact;             /* not bit-identical */
        icount_job.stack_peak = DS_NEON;                  /* 1 = NEON kernels, 0 = plain C */
        break; }
#endif
    case 14:                                              /* Q65: submode = period_s * 10 + sub-mode (603 = Q65-60D) */
        c.period_s = (int)icount_job.submode / 10; c.submode = (int)icount_job.submode % 10;
        icount_job.rc = digi_q65_init(&d, &c, arena_a, DIGI_Q65_ARENA_REC_P(c.period_s)); run_pdec(&d); break;
    case 20: run_fe32(DIGI_IN_IQ32_12K, 0); break;
    case 21: run_fe32(DIGI_IN_IQ32_48K, 0); break;
    case 22: run_fe32(DIGI_IN_IQ32_12K, 1); break;
    default: {                                            /* link check: take the address of everything public */
        static void *const api[] = {
            digi_fe_init32, digi_fe_run32, digi_fe_agc, digi_fe_gain_db, digi_fe_level_dbfs, digi_iq16_init, digi_iq16_run, digi_iq16_gain_db,
            digi_mem_init, digi_mem_need, digi_mem_is_period, digi_mem_acquire, digi_mem_release, digi_mem_active,
            digi_queue_init, digi_queue_put, digi_queue_get, digi_set_clock, digi_fe_init, digi_fe_run, digi_fe_max_out, digi_fe_delay,
            digi_fft_init, digi_fft, digi_rfft_power, digi_wf_init, digi_wf_feed, digi_wf_step,
            digi_pdec_set_time, digi_pdec_feed, digi_pdec_step, digi_pdec_flush, digi_pdec_abort,
            digi_ft8_init, digi_wspr_init, digi_jt4_init, digi_pi4_init,
            digi_tx_ft8, digi_tx_ft4, digi_tx_wspr, digi_tx_jt4, digi_tx_pi4, digi_mod_init, digi_mod_total, digi_mod_audio, digi_mod_iq,
            digi_mod_freq, digi_tx_wait_ms, digi_tx_q65, digi_q65_init,
            digi_cw_init, digi_cw_feed, digi_cw_step, digi_cw_flush, digi_cw_pattern, digi_cw_char,
            digi_cw_tx_start, digi_cw_tx_next, digi_cw_tx_envelope, digi_cw_tx_audio,
            digi_dcf77_init, digi_dcf77_feed, digi_dcf77_step, digi_dcf77_get_fix, digi_dcf77_stats,
            digi_eczas_init, digi_eczas_feed, digi_eczas_step, digi_eczas_get_fix, digi_eczas_stats,
            digi_dfr_parse_cap, digi_dfr_parse_query, digi_dfr_init, digi_dfr_feed, digi_dfr_lost_audio, digi_dfr_reset,
#ifndef DIGI_NO_FT4
            digi_ft4_init,
#endif
        };
        /* every element read through a volatile lvalue: otherwise -O2 folds the array away and only api[0] is linked
         * (found 2026-12-08: the check image held 51 public functions, the deframer none) */
        uint32_t live = 0;
        for (uint32_t i = 0; i < sizeof api / sizeof api[0]; i++) live += *(void *const volatile *)&api[i] != 0;
        icount_job.nresults = live;
        break; }
    }
    return 0;
}

void done(void);
__attribute__((noinline)) void done(void) { for (;;) { } }

__attribute__((naked, section(".head"))) void _start(void)
{
    __asm__ volatile(
        "ldr sp, =__stack_top\n"
#ifdef __ARM_FP
        "mrc p15, 0, r0, c1, c0, 2\n orr r0, r0, #0x00f00000\n mcr p15, 0, r0, c1, c0, 2\n"     /* CPACR: cp10/cp11 full access */
        "mov r0, #0x40000000\n vmsr fpexc, r0\n"                                                /* FPEXC.EN */
#ifdef DIGI_ARM_RUNFAST                                 /* INTEGRATION.md 2: FPSCR.FZ + DN (what NEON arithmetic always does) */
        "vmrs r0, fpscr\n orr r0, r0, #0x03000000\n vmsr fpscr, r0\n"
#endif
#endif
        "bl main\n bl done\n");
}
