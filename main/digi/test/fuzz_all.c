/* fuzz_all.c - deterministic seeded fuzzer for every decoder, the front end, waterfall, queue, encoders, modulator.
 *
 * Build and run (host, Docker gcc:13), sanitizer run as recorded in out/digi/fuzz.txt - ONE command:
 *     cd digi && sh tools/fuzz.sh [seconds per process, default 150] [processes per target, default 8]
 *   which builds /o/host_rob_asan with
 *     EXTRA="-fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer -fno-sanitize-recover=undefined,float-cast-overflow"
 *   runs every target with 8 seeds in parallel (xargs -P 8) and writes out/digi/fuzz.txt + out/digi/fuzz_logs/.
 * Quick mode (a regular test, no sanitizer needed, <= 30 s):
 *     NAME=rob tools/host.sh sh -c 'make -s -j8 O=/o/host_rob /o/host_rob/fuzz_all && /o/host_rob/fuzz_all quick'
 *
 * Usage:  fuzz_all quick
 *         fuzz_all list
 *         fuzz_all <target|all> [seed0 = 1] [seconds = 10] [first_iter = 0] [max_iters = 0 (no limit)]
 * Iteration i of a target with seed s always does the same thing (its generator is seeded with s, i and the target
 * name), so a finding is reproduced with:  fuzz_all <target> <seed> 0 <iter> 1
 * Output: "FINDING <target> seed <s> iter <i>: ..." for every violated check (the run goes on), a sanitizer report
 * ends the process (the status file named by $FUZZ_STATUS then holds target / seed / iteration), and at the end
 * "FUZZ <target> seed <s> iters <n> seconds <t> checks <c> findings <f> max_iter_s <m>".
 *
 * Pass criteria checked here: every loop over step() is bounded (a decoder that does not come back within the bound is
 * a finding), results are NUL-terminated printable text with finite numbers, stats.bad_results / stack_faults /
 * guard_faults stay 0, nothing is written outside a work area / arena / output buffer (exact-size heap blocks for
 * ASan plus guard bytes that are verified), encoders produce tones inside their alphabet.
 *
 * Targets are rows of tables: period decoders in pmodes[] (one line per mode: add Q65 there), direct decoder calls
 * in fz_work(), everything else in targets[].
 */
#define _GNU_SOURCE
#include "th.h"
#include "digi_priv.h"
#include "digi_cw.h"
#include "digi_lftime.h"
#include "lft_gen.h"
#include "ft8dec.h"
#include "ft4dec.h"
#include "wsprdec.h"
#include "jt4dec.h"
#include "pi4dec.h"
#include "q65dec.h"
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>

/* ------------------------------------------------------------------------------------------------ plumbing */
static struct { const char *target; uint64_t seed; uint32_t iter; int findings, quick, status_fd; uint64_t checks; } fz;

#define FZ(cond, ...) do { if (cond) { fz.checks++; if (fz.quick) th_pass++; } else { fz.findings++; if (fz.quick) th_fail++; \
    printf("FINDING %s seed %llu iter %u: ", fz.target, (unsigned long long)fz.seed, fz.iter); printf(__VA_ARGS__); printf("  [%s:%d]\n", __FILE__, __LINE__); fflush(stdout); } } while (0)

static uint32_t ru(th_rng_t *r, uint32_t n) { return n ? (uint32_t)(th_uniform(r) * (double)n) % n : 0; }
static double   rr(th_rng_t *r, double a, double b) { return a + (b - a) * th_uniform(r); }
static int      pc(th_rng_t *r, int percent) { return ru(r, 100) < (uint32_t)percent; }

/* a float that is sometimes sensible, sometimes garbage */
static float rfloat(th_rng_t *r, float lo, float hi)
{
    static const float junk[] = { 0.0f, -0.0f, NAN, INFINITY, -INFINITY, 1e30f, -1e30f, 1e-30f, -1.0f, 3.4e38f, 4000.0f, 4000.01f, 8000.0f, 65536.0f, 2147483648.0f, -2147483904.0f, 1e9f };
    uint32_t k = ru(r, 10);
    if (k < 6) return (float)rr(r, lo, hi);
    if (k < 8) return (float)rr(r, -2.0 * hi - 10.0, 3.0 * hi + 10.0);
    return junk[ru(r, sizeof junk / sizeof junk[0])];
}

static void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) { fprintf(stderr, "out of memory (%zu)\n", n); exit(2); } return p; }

/* heap block of exactly n bytes at an 8-aligned address, followed by guard bytes that are checked on release
 * (ASan sees an overrun at once; without it the guard does) */
#define GB 64u
typedef struct { uint8_t *base, *p; size_t n; } gbuf_t;
static void *gb_make(gbuf_t *g, size_t n)
{
    g->n = n; g->base = xmalloc(n + GB + 8u);
    g->p = g->base; memset(g->p + n, 0xEE, GB);
    return g->p;
}
static void gb_free(gbuf_t *g, const char *what)
{
    int ok = 1;
    for (uint32_t i = 0; i < GB; i++) if (g->p[g->n + i] != 0xEE) ok = 0;
    FZ(ok, "%s: bytes behind the buffer (%zu) overwritten", what, g->n);
    free(g->base); g->base = g->p = 0;
}

static int text_ok(const char *t, size_t cap)
{
    size_t i = 0;
    for (; i < cap && t[i]; i++) if ((unsigned char)t[i] < 0x20 || (unsigned char)t[i] > 0x7e) return 0;
    return i < cap;
}
static void check_result(void *user, const digi_result_t *q)
{
    (*(uint32_t *)user)++;
    FZ(text_ok(q->text, sizeof q->text), "result text not printable / not terminated");
    FZ(isfinite(q->snr_db) && isfinite(q->freq_hz) && isfinite(q->dt_s) && isfinite(q->drift_hz), "result numbers not finite: snr %g f %g dt %g drift %g '%s'", q->snr_db, q->freq_hz, q->dt_s, q->drift_hz, q->text);
    FZ(q->mode < DIGI_NMODES, "result mode %u", q->mode);
    FZ(q->t_ms < 86400000u, "result time %u", q->t_ms);
}

/* ------------------------------------------------------------------------------------------- signal generator */
enum { SG_NOISE_FS = 0, SG_ZERO, SG_MAX, SG_MIN, SG_ALT, SG_DCSTEP, SG_IMPULSE, SG_CHIRP, SG_NOISE, SG_VALID, SG_CLIPPED, SG_CUT, SG_MIX, SG_N };
/* 0 full-scale noise, 1 zeros, 2 all +32767, 3 all -32768, 4 alternating extremes, 5 DC steps, 6 impulses, 7 chirp,
 * 8 Gaussian noise, 9 valid transmissions in noise, 10 the same clipped hard, 11 cut at random points, 12 busy mix + carriers */

static int16_t clip16(double v) { return (int16_t)(v > 32767.0 ? 32767 : v < -32768.0 ? -32768 : (int)floor(v + 0.5)); }

/* add a transmission (or n of them) to x; gain > 1 with clipping makes "clipped real signals" */
static void add_tx(th_rng_t *r, int16_t *x, uint32_t n, const digi_txmsg_t *m, double fs, double f0, double t0, double amp)
{
    digi_mod_t mod;
    int16_t buf[1024];
    if (!m || digi_mod_init(&mod, m, fs, f0, 16384.0f)) return;
    int64_t pos = (int64_t)floor(t0 * fs);
    (void)r;
    for (;;) {
        uint32_t k = digi_mod_audio(&mod, buf, 1024);
        if (!k) break;
        for (uint32_t i = 0; i < k; i++, pos++) if (pos >= 0 && pos < (int64_t)n) x[pos] = clip16((double)x[pos] + amp * buf[i] / 16384.0);
        if (pos >= (int64_t)n) break;
    }
}

typedef int (*enc_fn)(digi_txmsg_t *m, th_rng_t *r);

static void sig_gen(th_rng_t *r, int kind, int16_t *x, uint32_t n, enc_fn enc, double f_lo, double f_hi, double t_nom)
{
    uint32_t i;
    switch (kind) {
    case SG_NOISE_FS: for (i = 0; i < n; i++) x[i] = (int16_t)(ru(r, 65536) - 32768); break;
    case SG_ZERO: memset(x, 0, n * sizeof *x); break;
    case SG_MAX: for (i = 0; i < n; i++) x[i] = 32767; break;
    case SG_MIN: for (i = 0; i < n; i++) x[i] = -32768; break;
    case SG_ALT: { uint32_t per = 1u + ru(r, 5) * ru(r, 40); for (i = 0; i < n; i++) x[i] = (i / per) & 1u ? 32767 : -32768; } break;
    case SG_DCSTEP: { int16_t v = 0; uint32_t next = 0; for (i = 0; i < n; i++) { if (i == next) { v = (int16_t)(ru(r, 65536) - 32768); next = i + 1u + ru(r, n / 4u + 1u); } x[i] = v; } } break;
    case SG_IMPULSE: { memset(x, 0, n * sizeof *x); uint32_t k = 1u + ru(r, 200); while (k-- && n) x[ru(r, n)] = pc(r, 50) ? 32767 : -32768; } break;
    case SG_CHIRP: { double ph = 0, f = rr(r, 0, 4000), df = rr(r, -0.05, 0.05), a = rr(r, 100, 40000); for (i = 0; i < n; i++) { ph += f / 8000.0; f += df; if (f < 0 || f > 4000) df = -df; x[i] = clip16(a * sin(6.283185307179586 * ph)); } } break;
    default: {
        double sigma = kind == SG_NOISE ? rr(r, 0.0, 9000.0) : rr(r, 50.0, 3000.0);
        for (i = 0; i < n; i++) x[i] = clip16(sigma * th_gauss(r));
        if (kind == SG_NOISE) break;
        int ns = kind == SG_MIX ? 2 + (int)ru(r, 12) : 1 + (int)ru(r, 3);
        for (int s = 0; s < ns; s++) {
            digi_txmsg_t m;
            if (!enc || enc(&m, r)) continue;
            double amp = kind == SG_CLIPPED ? rr(r, 30000.0, 400000.0) : sigma * pow(10.0, rr(r, -1.5, 1.2));
            double t0 = t_nom + (kind == SG_CUT || pc(r, 20) ? rr(r, -20.0, 20.0) : rr(r, -1.5, 1.5));
            add_tx(r, x, n, &m, 8000.0, rr(r, f_lo, f_hi), t0, amp);
        }
        if (kind == SG_MIX) for (int s = 0; s < 4; s++) { double f = rr(r, 100, 3900), a = rr(r, 100, 6000), ph = 0; for (i = 0; i < n; i++) { ph += f / 8000.0; x[i] = clip16(x[i] + a * sin(6.283185307179586 * ph)); } }
        if (kind == SG_CUT && n) { uint32_t a = ru(r, n), b = ru(r, n); if (pc(r, 50)) memset(x + a, 0, (n - a) * sizeof *x); else memset(x, 0, (b < a ? b : a) * sizeof *x); }
    } break;
    }
}

/* random valid messages */
static void rcall(th_rng_t *r, char *o)
{
    static const char *pfx[] = { "SP", "SQ", "DL", "G", "K", "OH", "9A", "F", "OZ", "W" };
    o += sprintf(o, "%s%u", pfx[ru(r, 10)], ru(r, 10));
    uint32_t k = 1u + ru(r, 3);
    while (k--) *o++ = (char)('A' + ru(r, 26));
    *o = 0;
}
static void rgrid(th_rng_t *r, char *o) { sprintf(o, "%c%c%u%u", 'A' + ru(r, 18), 'A' + ru(r, 18), ru(r, 10), ru(r, 10)); }
static void rmsg77(th_rng_t *r, char *o)
{
    char a[12], b[12], g[8];
    rcall(r, a); rcall(r, b); rgrid(r, g);
    switch (ru(r, 5)) {
    case 0: sprintf(o, "CQ %s %s", a, g); break;
    case 1: sprintf(o, "%s %s %s", a, b, g); break;
    case 2: sprintf(o, "%s %s %+03d", a, b, (int)ru(r, 50) - 30); break;
    case 3: sprintf(o, "%s %s %s", a, b, pc(r, 50) ? "RR73" : "73"); break;
    default: sprintf(o, "TNX %u W", ru(r, 100)); break;
    }
}
static int enc_ft8(digi_txmsg_t *m, th_rng_t *r) { char s[64]; rmsg77(r, s); return digi_tx_ft8(m, s); }
static int enc_ft4(digi_txmsg_t *m, th_rng_t *r) { char s[64]; rmsg77(r, s); return digi_tx_ft4(m, s); }
static int enc_wspr(digi_txmsg_t *m, th_rng_t *r) { char s[64], a[12], g[8]; rcall(r, a); rgrid(r, g); sprintf(s, "%s %s %u", a, g, 10u * ru(r, 7)); return digi_tx_wspr(m, s); }
static int fz_jt4_sub;
static int enc_jt4(digi_txmsg_t *m, th_rng_t *r) { char s[64], a[12], g[8]; rcall(r, a); rgrid(r, g); sprintf(s, "%s %s", a, g); return digi_tx_jt4(m, s, fz_jt4_sub); }
static int enc_pi4(digi_txmsg_t *m, th_rng_t *r) { char s[16]; rcall(r, s); return digi_tx_pi4(m, s); }
/* Q65-60A..E.  digi_q65_init answers DIGI_ERR_ARG for a sub-mode that does not exist and for a search range outside
 * its usable band (documented in digi.h); the harness expects an init that takes any cfg, so the fuzzed sub-mode is
 * folded into A..E here and a refused range falls back to the default one. */
static int fz_q65_sub;
static int enc_q65(digi_txmsg_t *m, th_rng_t *r) { char s[64]; rmsg77(r, s); return digi_tx_q65(m, s, 60, fz_q65_sub); }
static int fz_q65_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t n)
{
    digi_pcfg_t c;
    if (!cfg) return digi_q65_init(d, 0, arena, n);
    c = *cfg; c.period_s = 60; c.submode = ((cfg->submode % 5) + 5) % 5; fz_q65_sub = c.submode;
    int rc = digi_q65_init(d, &c, arena, n);
    if (rc == DIGI_ERR_ARG) { c.f_lo = 0; c.f_hi = 0; rc = digi_q65_init(d, &c, arena, n); }
    return rc;
}

/* ------------------------------------------------------------------------------------------ period decoders */
typedef struct {
    const char *name;
    int (*init)(digi_pdec_t *, const digi_pcfg_t *, void *, uint32_t);
    uint32_t amin, arec, period_ms;
    enc_fn   enc;                       /* a random valid transmission of the mode */
    double   f_lo, f_hi, t_nom;         /* where its tone 0 goes, nominal start in the period (s) */
    int      heavy;                     /* decode cost class: limits the stream length of an iteration */
} fz_pmode_t;

static const fz_pmode_t pmodes[] = {
    { "ft8",  digi_ft8_init,  DIGI_FT8_ARENA_MIN,  DIGI_FT8_ARENA_REC,  15000,  enc_ft8,  250, 2900, 0.5, 0 },
    { "ft4",  digi_ft4_init,  DIGI_FT4_ARENA_MIN,  DIGI_FT4_ARENA_REC,  7500,   enc_ft4,  250, 2900, 0.5, 0 },
    { "wspr", digi_wspr_init, DIGI_WSPR_ARENA_MIN, DIGI_WSPR_ARENA_REC, 120000, enc_wspr, 1400, 1600, 1.0, 1 },
    { "jt4",  digi_jt4_init,  DIGI_JT4_ARENA_MIN,  DIGI_JT4_ARENA_REC,  60000,  enc_jt4,  650, 1350, 1.0, 1 },
    { "pi4",  digi_pi4_init,  DIGI_PI4_ARENA_MIN,  DIGI_PI4_ARENA_REC,  60000,  enc_pi4,  450, 900, 2.0, 1 },
    { "q65",  fz_q65_init,    DIGI_Q65_ARENA_MIN,  DIGI_Q65_ARENA_REC,  60000,  enc_q65,  900, 1100, 1.0, 1 },
    /* Q65 (agent q65) was added from this template:
     * { "q65", digi_q65_init, DIGI_Q65_ARENA_MIN, DIGI_Q65_ARENA_REC, 60000, enc_q65, 800, 1600, 1.0, 1 },
     * with  static int enc_q65(digi_txmsg_t *m, th_rng_t *r) { ... return digi_tx_q65(m, text, 60, 3); }
     * and a line in targets[] below:  { "q65", fz_pdec_q65 }  (copy fz_pdec_ft8).  cfg.submode is fuzzed -3 .. 9. */
};
#define NPMODES ((int)(sizeof pmodes / sizeof pmodes[0]))

static uint32_t fake_us;
static uint32_t fake_now(void) { return fake_us += 37; }

typedef struct { const fz_pmode_t *pm; digi_pdec_t d; uint8_t *arena_base; gbuf_t gb; int16_t *x; uint32_t n, pos; uint32_t nres; } fz_inst_t;

static uint32_t fz_budget(th_rng_t *r)
{
    static const uint32_t b[] = { 1, 1, 2, 3, 7, 50, 400, 5000, 0, 0xffffffffu, 100000 };
    return b[ru(r, sizeof b / sizeof b[0])];
}

static void fz_pinit(th_rng_t *r, fz_inst_t *in, int first)
{
    const fz_pmode_t *pm = in->pm;
    digi_pcfg_t c;
    memset(&c, 0, sizeof c);                             /* fields added later (Q65: period_s) start at their default */
    c.f_lo = rfloat(r, 100.0f, 2000.0f); c.f_hi = rfloat(r, 1000.0f, 3500.0f);
    if (pc(r, 40)) { c.f_lo = 0; c.f_hi = 0; }
    c.submode = (int)ru(r, 13) - 3;
    fz_jt4_sub = c.submode < 0 ? 0 : c.submode > 6 ? 6 : c.submode;
    c.on_result = check_result; c.user = &in->nres;
    if (first) {
        /* refusals: too small, misaligned, null */
        uint32_t small = ru(r, pm->amin - 40000u);
        gbuf_t g; uint8_t *a = gb_make(&g, small);
        int rc = pm->init(&in->d, &c, a, small);
        FZ(rc == DIGI_ERR_ARENA, "init with %u bytes returned %d", small, rc);
        gb_free(&g, "refused arena");
        gb_make(&in->gb, pm->arec);
        rc = pm->init(&in->d, &c, in->gb.p + 1u + ru(r, 7), pm->arec - 8u);
        FZ(rc == DIGI_ERR_ARENA, "misaligned arena returned %d", rc);
        FZ(pm->init(&in->d, &c, 0, pm->arec) == DIGI_ERR_ARG && pm->init(0, &c, in->gb.p, pm->arec) == DIGI_ERR_ARG, "null arguments");
    }
    uint32_t sz = pc(r, 50) ? pm->arec : pc(r, 60) ? pm->amin : pm->amin + ru(r, pm->arec - pm->amin + 1u);
    int rc = pm->init(&in->d, pc(r, 5) ? 0 : &c, in->gb.p, sz);
    FZ(rc == 0, "init with %u bytes (min %u) returned %d", sz, pm->amin, rc);
    if (rc) { rc = pm->init(&in->d, &c, in->gb.p, pm->arec); if (rc) { fprintf(stderr, "cannot init %s\n", pm->name); exit(2); } }
    if (!in->d.cfg.on_result) { in->d.cfg.on_result = check_result; in->d.cfg.user = &in->nres; }
}

static void fz_pcheck(const fz_inst_t *in, const char *when)
{
    const digi_pdec_t *d = &in->d;
    FZ(!d->failed && d->stats.stack_faults == 0 && d->stats.guard_faults == 0, "%s %s: failed %u stack faults %u guard faults %u", in->pm->name, when, d->failed, d->stats.stack_faults, d->stats.guard_faults);
    FZ(d->stats.bad_results == 0, "%s %s: %u results had to be repaired", in->pm->name, when, d->stats.bad_results);
    FZ(d->stats.stack_peak <= d->stack_bytes * 3u / 4u, "%s %s: stack peak %u of %u", in->pm->name, when, d->stats.stack_peak, d->stack_bytes);
    FZ(d->pos < d->period_n && d->period_t_ms < 86400000u, "%s %s: position %u / time %u out of range", in->pm->name, when, d->pos, d->period_t_ms);
    FZ(d->stats.decoded == in->nres || d->stats.decoded < in->nres, "%s %s: delivered %u, counted %u", in->pm->name, when, in->nres, d->stats.decoded);
}

/* drive `ninst` instances (modes from mode_idx[]) with random interleaving */
static void fz_pdec_run(th_rng_t *r, const int *mode_idx, int ninst)
{
    fz_inst_t in[4];
    int use_clock = pc(r, 25);
    memset(in, 0, sizeof in);
    fake_us = ru(r, 0xffffffffu);
    digi_set_clock(use_clock ? fake_now : 0);
    for (int k = 0; k < ninst; k++) {
        fz_inst_t *q = &in[k];
        q->pm = &pmodes[mode_idx[k]];
        fz_pinit(r, q, 1);
        double periods = q->pm->heavy ? (pc(r, 70) ? rr(r, 0.05, 0.6) : rr(r, 1.0, 1.25)) : (pc(r, 30) ? rr(r, 0.05, 1.0) : rr(r, 1.0, 2.6));
        if (fz.quick && q->pm->heavy) periods = rr(r, 0.05, 0.3);
        q->n = (uint32_t)(periods * q->pm->period_ms * 8.0);
        q->x = xmalloc((size_t)q->n * sizeof(int16_t) + 2);
        sig_gen(r, (int)ru(r, SG_N), q->x, q->n, q->pm->enc, q->pm->f_lo, q->pm->f_hi, q->pm->t_nom);
        if (pc(r, 70)) digi_pdec_set_time(&q->d, pc(r, 80) ? (uint32_t)(86400000.0 * th_uniform(r)) / q->pm->period_ms * q->pm->period_ms : ru(r, 0xffffffffu));
    }
    uint32_t left = (uint32_t)ninst, ops = 0;
    static const uint32_t blk[] = { 0, 1, 2, 3, 7, 13, 97, 400, 401, 1021, 4001, 8000, 16000, 40009, 120000, 480000 };
    while (left && ops++ < 2000000u) {
        fz_inst_t *q = &in[ru(r, (uint32_t)ninst)];
        if (q->pos >= q->n) continue;
        uint32_t k = blk[ru(r, sizeof blk / sizeof blk[0])];
        if (pc(r, 30)) k = ru(r, 30000u);
        if (k > q->n - q->pos) k = q->n - q->pos;
        digi_pdec_feed(&q->d, q->x + q->pos, k);
        q->pos += k;
        if (q->pos >= q->n) left--;
        uint32_t what = ru(r, 100);
        if (what < 3) digi_pdec_set_time(&q->d, pc(r, 50) ? ru(r, 0xffffffffu) : q->d.period_t_ms + q->d.pos / 8u + ru(r, 300u) - 150u);
        else if (what < 5) digi_pdec_flush(&q->d);
        else if (what < 7) digi_pdec_abort(&q->d);
        else if (what < 10) { uint32_t g = pc(r, 70) ? ru(r, 1200u) : ru(r, 0x7fffffffu); digi_pdec_drop(&q->d, g); }
        else if (what < 11) { fz_pcheck(q, "before re-init"); q->nres = 0; fz_pinit(r, q, 0); }       /* also in mid-decode */
        int ns = (int)ru(r, 4);
        for (int s = 0; s < ns; s++) {
            fz_inst_t *p = &in[ru(r, (uint32_t)ninst)];
            int rc = digi_pdec_step(&p->d, fz_budget(r));
            FZ(rc == DIGI_IDLE || rc == DIGI_BUSY, "%s step returned %d", p->pm->name, rc);
        }
    }
    /* drain: every decode must end */
    for (int k = 0; k < ninst; k++) if (pc(r, 70)) digi_pdec_flush(&in[k].d);
    {
        uint32_t steps = 0, busy = 1;
        while (busy && steps < 60000000u) {
            busy = 0;
            for (int k = 0; k < ninst; k++) { int rc = digi_pdec_step(&in[k].d, steps < 2000u ? fz_budget(r) : 100000u); steps++; if (rc == DIGI_BUSY) busy = 1; else FZ(rc == DIGI_IDLE, "%s step returned %d", in[k].pm->name, rc); }
        }
        FZ(!busy, "decode did not finish within %u steps", steps);
    }
    for (int k = 0; k < ninst; k++) {
        fz_pcheck(&in[k], "at the end");
        FZ(in[k].d.co_state == 0, "%s: decode task still alive", in[k].pm->name);
        gb_free(&in[k].gb, in[k].pm->name);
        free(in[k].x);
    }
    digi_set_clock(0);
}

static void fz_pdec_one(th_rng_t *r, int m) { int idx[2] = { m, m }; fz_pdec_run(r, idx, pc(r, 25) ? 2 : 1); }
static void fz_pdec_ft8(th_rng_t *r)  { fz_pdec_one(r, 0); }
static void fz_pdec_ft4(th_rng_t *r)  { fz_pdec_one(r, 1); }
static void fz_pdec_wspr(th_rng_t *r) { fz_pdec_one(r, 2); }
static void fz_pdec_jt4(th_rng_t *r)  { fz_pdec_one(r, 3); }
static void fz_pdec_pi4(th_rng_t *r)  { fz_pdec_one(r, 4); }
static void fz_pdec_q65(th_rng_t *r)  { fz_pdec_one(r, 5); }
static void fz_multi(th_rng_t *r)
{
    int idx[4], n = 2 + (int)ru(r, 3);
    for (int k = 0; k < n; k++) idx[k] = (int)ru(r, 100) < 70 ? (int)ru(r, 2) : (int)ru(r, NPMODES);     /* mostly the fast modes */
    fz_pdec_run(r, idx, n);
}

/* --------------------------------------------------------------- the batch decoders called directly (work areas) */
typedef struct { const int16_t *x; uint32_t n; int fail_after; } fsrc_t;
static int fsrc_read(void *ctx, uint32_t start, float *out, uint32_t n)
{
    fsrc_t *s = (fsrc_t *)ctx;
    if (s->fail_after >= 0 && s->fail_after-- == 0) return -1;
    if (start >= s->n) return 0;
    if (n > s->n - start) n = s->n - start;
    for (uint32_t i = 0; i < n; i++) out[i] = (float)s->x[start + i] * (1.0f / 32768.0f);
    return (int)n;
}
static int ab_left;
static int ab_fn(void) { return ab_left > 0 ? (--ab_left == 0) : 0; }

#define CHECK_OUT(type, out, nres, maxout, what) do { \
    FZ((nres) <= ((maxout) > 0 ? (maxout) : 0), "%s returned %d results for maxout %d", what, (nres), (maxout)); \
    for (int i_ = 0; i_ < (nres) && i_ < (maxout); i_++) { const type *q_ = &(out)[i_]; \
        FZ(text_ok(q_->msg, sizeof q_->msg), "%s: message not printable / terminated", what); \
        FZ(isfinite(q_->freq_hz) && isfinite(q_->dt_s) && isfinite(q_->snr_db), "%s: numbers not finite (f %g dt %g snr %g)", what, q_->freq_hz, q_->dt_s, q_->snr_db); } } while (0)

static void fz_work(th_rng_t *r)
{
    static const uint32_t rates[] = { 8000, 8000, 8000, 8000, 12000, 6000, 11025, 7999, 0, 48000, 6400 };
    static const struct { enc_fn enc; double f_lo, f_hi, t_nom, period_s; uint32_t work; } md[5] = {
        { enc_ft8, 250, 2900, 0.5, 15.0, 256u * 1024u }, { enc_ft4, 250, 2900, 0.5, 7.5, FT4_WORK_BYTES },
        { enc_wspr, 1400, 1600, 1.0, 120.0, WSPR_WORK_BYTES }, { enc_jt4, 650, 1350, 1.0, 60.0, 240u * 1024u }, { enc_pi4, 450, 900, 2.0, 60.0, PI4_WORK_BYTES } };
    int m = fz.quick ? (int)ru(r, 2) : (int)ru(r, 5), sub = (int)ru(r, 9) - 1;
    fz_jt4_sub = sub < 0 ? 0 : sub > 6 ? 6 : sub;
    double per = pc(r, 60) ? 1.0 : rr(r, 0.0, 1.3);
    if ((m == 2 || m == 3) && pc(r, 50)) per = rr(r, 0.0, 0.3);
    uint32_t n = (uint32_t)(per * md[m].period_s * 8000.0);
    int16_t *x = xmalloc((size_t)n * 2 + 2);
    sig_gen(r, (int)ru(r, SG_N), x, n, md[m].enc, md[m].f_lo, md[m].f_hi, md[m].t_nom);
    fsrc_t fs = { x, n, pc(r, 5) ? (int)ru(r, 50) : -1 };
    dsrc_t src = { &fs, fsrc_read, pc(r, 90) ? n : ru(r, 2u * n + 10u), rates[ru(r, sizeof rates / sizeof rates[0])] };
    if (src.len > n) fs.n = n;                                       /* the source may promise more than it has */
    /* work area: any size from 0 to a bit more than the mode's, sometimes unaligned */
    uint32_t wl = pc(r, 35) ? md[m].work : pc(r, 50) ? ru(r, md[m].work + md[m].work / 4u) : md[m].work - ru(r, 4096u);
    uint32_t off = pc(r, 10) ? 1u + ru(r, 7) : 0u;
    gbuf_t gw; uint8_t *w = (uint8_t *)gb_make(&gw, (size_t)wl + off) + off;
    int maxout = pc(r, 70) ? 64 : pc(r, 90) ? 1 + (int)ru(r, 70) : (int)ru(r, 5) - 2;
    float f_lo = rfloat(r, 100.0f, 2000.0f), f_hi = rfloat(r, 1000.0f, 3500.0f), nom = pc(r, 80) ? (float)md[m].t_nom : rfloat(r, -3.0f, 5.0f);
    /* the decoders take their search range from the glue, which never passes NaN / inf (digi_pdec_init_common): the
     * same clamp here.  Everything else is raw. */
    if (!(f_lo > 0.0f)) f_lo = 0.0f; else if (!(f_lo < 4000.0f)) f_lo = 4000.0f;
    if (!(f_hi > 0.0f)) f_hi = 0.0f; else if (!(f_hi < 4000.0f)) f_hi = 4000.0f;
    if (!(nom > -100.0f && nom < 100.0f)) nom = 0.5f;
    ab_left = pc(r, 30) ? 1 + (int)ru(r, 3000) : 0;
    int (*ab)(void) = pc(r, 10) ? 0 : ab_fn;
    int mo = maxout > 0 ? maxout : 1, rc = 0;
    gbuf_t go;
    static ft8_state_t st;
    ft8_state_t *stp = pc(r, 70) ? &st : 0;
    if (pc(r, 5)) memset(&st, 0, sizeof st);
    switch (m) {
    case 0: { ft8_result_t *o = gb_make(&go, sizeof *o * (size_t)mo); rc = ft8_decode(&src, f_lo, f_hi, nom, o, maxout, w, wl, ab, stp); CHECK_OUT(ft8_result_t, o, rc, maxout, "ft8_decode"); FZ(rc >= FT8_ERR_IO, "ft8_decode rc %d", rc); } break;
    case 1: { ft4_result_t *o = gb_make(&go, sizeof *o * (size_t)mo); rc = ft4_decode(&src, f_lo, f_hi, nom, o, maxout, w, wl, ab, stp); CHECK_OUT(ft4_result_t, o, rc, maxout, "ft4_decode"); FZ(rc >= FT4_ERR_IO, "ft4_decode rc %d", rc); } break;
    case 2: {
        wspr_result_t *o = gb_make(&go, sizeof *o * (size_t)mo);
        if (pc(r, 50)) rc = wspr_decode(&src, f_lo - 1500.0f, f_hi - 1500.0f, nom - 1.0f, o, maxout, w, wl, ab);
        else {                                                       /* the I/Q entry the glue uses: 375 S/s */
            int np = (int)ru(r, 46000u) - 500;
            int16_t *iq = xmalloc(sizeof(int16_t) * 2u * 46000u);
            for (int i = 0; i < 2 * 46000; i++) iq[i] = n ? x[(uint32_t)i % n] : 0;
            wspr_set_band(f_lo - 1500.0f, f_hi - 1500.0f);
            rc = wspr_decode_iq16(iq, iq + 46000, np, o, maxout, w, wl, ab);
            free(iq);
        }
        CHECK_OUT(wspr_result_t, o, rc, maxout, "wspr_decode"); FZ(rc >= WSPR_ERR_WORK, "wspr_decode rc %d", rc);
        for (int i = 0; i < rc && i < maxout; i++) FZ(isfinite(o[i].drift_hz) && text_ok(o[i].call, sizeof o[i].call) && text_ok(o[i].grid, sizeof o[i].grid), "wspr result fields");
    } break;
    case 3: { jt4_result_t *o = gb_make(&go, sizeof *o * (size_t)mo); rc = jt4_decode(&src, sub, f_lo, f_hi, nom, o, maxout, w, wl, ab); CHECK_OUT(jt4_result_t, o, rc, maxout, "jt4_decode"); FZ(rc >= JT4_ERR_IO, "jt4_decode rc %d", rc); } break;
    default: { pi4_result_t *o = gb_make(&go, sizeof *o * (size_t)mo); rc = pi4_decode(&src, f_lo, f_hi, nom, o, maxout, w, wl, ab); CHECK_OUT(pi4_result_t, o, rc, maxout, "pi4_decode"); FZ(rc >= PI4_ERR_IO, "pi4_decode rc %d", rc); } break;
    }
    /* maxout <= 0: an error or 0 results (wsprdec returns 0 and writes nothing; the others refuse) */
    gb_free(&go, "result array");
    gw.p = gw.base;                                                  /* guard check at the true end */
    {   int ok = 1; for (uint32_t i = 0; i < GB; i++) if (gw.base[wl + off + i] != 0xEE) ok = 0;
        FZ(ok, "decoder %d wrote behind its work area (len %u, offset %u, rc %d)", m, wl, off, rc); }
    free(gw.base);
    free(x);
}

/* q65_decode called directly: every period / sub-mode (also unsupported ones), garbage search ranges and start
 * windows, capture lengths from 0 to 1.2 periods, every work-area size, unaligned work, abort at random polls */
static void fz_q65w(th_rng_t *r)
{
    static const int per[] = { 15, 30, 60 };
    int P = pc(r, 90) ? per[ru(r, 3)] : (int)ru(r, 400) - 50;
    int sub = pc(r, 90) ? (int)ru(r, 5) : (int)ru(r, 20) - 5;
    float nom = P == 60 ? 1.0f : 0.5f;
    q65_params_t p = { P, sub, pc(r, 60) ? 900.0f : rfloat(r, 300.0f, 1500.0f), pc(r, 60) ? 1100.0f : rfloat(r, 600.0f, 2500.0f),
                       pc(r, 80) ? nom : rfloat(r, -3.0f, 5.0f), pc(r, 80) ? nom : rfloat(r, -1.0f, 4.0f), pc(r, 80) ? (P == 15 ? 1.6f : 3.0f) : rfloat(r, -1.0f, 5.0f),
                       pc(r, 50) ? 0u : pc(r, 50) ? ru(r, 6000) : ru(r, 30), 0 };
    static q65_calls_t calls;                            /* kept across iterations: learning + lookups */
    if (pc(r, 70)) p.calls = &calls;
    double secs = (P == 15 || P == 30 ? P : 60) * (pc(r, 60) ? 0.92 : rr(r, 0.0, 1.2));
    uint32_t n = (uint32_t)(secs * 8000.0);
    int16_t *x = xmalloc((size_t)n * 2 + 2);
    fz_q65_sub = sub >= 0 && sub <= 4 ? sub : 0;
    sig_gen(r, (int)ru(r, SG_N), x, n, enc_q65, 900, 1100, nom);
    uint32_t need = q65_work_need(&p, n);
    uint32_t wl = pc(r, 40) ? (need ? need : Q65_WORK_BYTES) : pc(r, 50) ? ru(r, Q65_WORK_BYTES + Q65_WORK_BYTES / 4u) : Q65_WORK_BYTES - ru(r, 4096u);
    uint32_t off = pc(r, 10) ? 1u + ru(r, 7) : 0u;
    gbuf_t gw; uint8_t *w = (uint8_t *)gb_make(&gw, (size_t)wl + off) + off;
    int maxout = pc(r, 70) ? Q65_MAXOUT : (int)ru(r, 12) - 3;
    ab_left = pc(r, 30) ? 1 + (int)ru(r, 3000) : 0;
    int mo = maxout > 0 ? maxout : 1;
    gbuf_t go;
    q65_result_t *o = gb_make(&go, sizeof *o * (size_t)mo);
    int ab0 = ab_left;
    int rc = q65_decode(pc(r, 2) ? 0 : x, n, &p, o, maxout, w, wl, pc(r, 10) ? 0 : ab_fn);
    FZ(rc >= Q65_ERR_ABORT, "q65_decode rc %d", rc);
    if (p.max_polls && !ab0) FZ(rc != Q65_ERR_ABORT, "q65_decode: the budget gave Q65_ERR_ABORT");
    for (int i = 0; i < rc && i < maxout; i++) {
        char t[48];
        FZ(q65_unpack77(o[i].user, 0, t, sizeof t) == 0, "q65_decode delivered an invalid payload '%s'", o[i].msg);
        FZ(o[i].plog > Q65_MIN_PLOG, "q65_decode delivered a word below the acceptance limit (plog %.1f) '%s'", o[i].plog, o[i].msg);
    }
    if (!need || off || wl < need) FZ(rc <= 0, "q65_decode decoded with an invalid set-up (need %u, offset %u): %d", need, off, rc);
    CHECK_OUT(q65_result_t, o, rc, maxout, "q65_decode");
    FZ(q65_supported(P, sub) || need == 0, "q65_work_need %u for the unsupported pair %d s / %d", need, P, sub);
    gb_free(&go, "q65 result array");
    gw.p = gw.base;
    {   int ok = 1; for (uint32_t i = 0; i < GB; i++) if (gw.base[wl + off + i] != 0xEE) ok = 0;
        FZ(ok, "q65_decode wrote behind its work area (len %u, offset %u, rc %d)", wl, off, rc); }
    free(gw.base);
    free(x);
}

/* -------------------------------------------------------------------------------------------- CW decoder */
static void fz_cw(th_rng_t *r)
{
    digi_cw_t *d = xmalloc(sizeof *d);
    digi_cw_cfg_t c;
    uint32_t nres = 0;
    memset(&c, 0, sizeof c);
    if (pc(r, 60)) { c.f_lo = rfloat(r, 100.0f, 1000.0f); c.f_hi = rfloat(r, 800.0f, 3500.0f); c.f_fixed = pc(r, 30) ? rfloat(r, 300.0f, 3000.0f) : 0.0f;
                     c.wpm_min = rfloat(r, 5.0f, 20.0f); c.wpm_max = rfloat(r, 15.0f, 60.0f); c.max_signals = pc(r, 80) ? ru(r, 6) : ru(r, 0xffffffffu); }
    c.on_result = check_result; c.user = &nres;
    gbuf_t g; uint8_t *a;
    {   uint32_t small = ru(r, DIGI_CW_ARENA_BYTES);
        a = gb_make(&g, small);
        int rc = digi_cw_init(d, &c, a, small);
        FZ(rc < 0, "cw init with %u arena bytes returned %d", small, rc);
        gb_free(&g, "cw small arena"); }
    a = gb_make(&g, DIGI_CW_ARENA_BYTES);
    FZ(digi_cw_init(d, &c, a + 1u + ru(r, 7), DIGI_CW_ARENA_BYTES - 8u) < 0, "cw misaligned arena accepted");
    int rc = digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES);
    if (rc) {                                                        /* garbage configuration refused: fine, use a sane one */
        FZ(rc == DIGI_ERR_ARG, "cw init returned %d", rc);
        memset(&c, 0, sizeof c); c.on_result = check_result; c.user = &nres;
        rc = digi_cw_init(d, &c, a, DIGI_CW_ARENA_BYTES);
        FZ(rc == 0, "cw init with defaults returned %d", rc);
    }
    if (rc == 0) {
        uint32_t n = 8000u * (1u + ru(r, fz.quick ? 6 : 40));
        int16_t *x = xmalloc(n * sizeof *x);
        int kind = (int)ru(r, SG_N);
        sig_gen(r, kind < SG_VALID ? kind : SG_NOISE, x, n, 0, 0, 0, 0);
        if (kind >= SG_VALID) {                                      /* keyed tones */
            int ns = 1 + (int)ru(r, 4);
            for (int s = 0; s < ns; s++) {
                digi_cw_tx_t *t = xmalloc(sizeof *t);
                digi_cw_txcfg_t tc = { (float)rr(r, 5, 60), 0, (float)rr(r, 0, 10), (float)rr(r, 300, 3000), 8000 };
                char txt[64]; uint32_t L = 1u + ru(r, 60);
                for (uint32_t i = 0; i < L; i++) txt[i] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ?/=+."[ru(r, 42)];
                txt[L] = 0;
                if (digi_cw_tx_start(t, &tc, txt) == 0) {
                    int16_t b[512]; uint32_t pos = ru(r, 8000), k; float lev = (float)rr(r, 100, kind == SG_CLIPPED ? 32767 : 8000);
                    while (pos < n && (k = digi_cw_tx_audio(t, b, 512, lev)) != 0) for (uint32_t i = 0; i < k && pos < n; i++, pos++) x[pos] = clip16((double)x[pos] + b[i] * (kind == SG_CLIPPED ? 8.0 : 1.0));
                }
                free(t);
            }
            if (kind == SG_CUT) memset(x + ru(r, n), 0, 2);
        }
        uint32_t pos = 0, guard = 0;
        while (pos < n && guard++ < 1000000u) {
            uint32_t k = pc(r, 50) ? ru(r, 600) : pc(r, 80) ? ru(r, 5000) : ru(r, 40000);
            if (k > n - pos) k = n - pos;
            digi_cw_feed(d, x + pos, k); pos += k;
            int ns = (int)ru(r, 4);
            for (int s = 0; s < ns; s++) { int q = digi_cw_step(d, pc(r, 50) ? ru(r, 4) : pc(r, 50) ? ru(r, 100) : 0xffffffffu); FZ(q == DIGI_IDLE || q == DIGI_BUSY, "cw step returned %d", q); }
            if (pc(r, 2)) digi_cw_flush(d);
        }
        uint32_t steps = 0;
        while (digi_cw_step(d, 1u + ru(r, 8)) == DIGI_BUSY && steps < 10000000u) steps++;
        FZ(steps < 10000000u, "cw step loop did not end");
        digi_cw_flush(d);
        free(x);
    }
    gb_free(&g, "cw arena");
    free(d);
}

/* ------------------------------------------------------------------------------------ DCF77 / e-CzasPL decoders */
static void check_fix(void *user, const digi_lf_fix_t *f)
{
    (*(uint32_t *)user)++;
    FZ(isfinite(f->frac) && isfinite(f->accuracy_us) && isfinite(f->freq_err_hz) && isfinite(f->cn0_dbhz), "fix numbers not finite: frac %g acc %g ferr %g cn0 %g", f->frac, f->accuracy_us, f->freq_err_hz, f->cn0_dbhz);
    FZ(f->frac >= -0.51f && f->frac <= 0.51f && f->quality >= 0 && f->quality <= 100, "fix frac %g quality %d", f->frac, f->quality);
}

static void fz_lf(th_rng_t *r, int dcf)
{
    digi_dcf77_t *dd = xmalloc(sizeof *dd); digi_eczas_t *de = xmalloc(sizeof *de);
    digi_lf_cfg_t c;
    uint32_t nres = 0, nfix = 0;
    memset(&c, 0, sizeof c);
    c.offset_hz = pc(r, 50) ? 0.0f : rfloat(r, -1500.0f, 1500.0f);
    c.fs_in = pc(r, 70) ? (pc(r, 50) ? 12000u : 0u) : pc(r, 50) ? 8000u : ru(r, 100000u);
    c.search_hz = pc(r, 60) ? 0.0f : rfloat(r, 0.0f, 50.0f);
    c.flags = pc(r, 70) ? ru(r, 8) : ru(r, 0xffffffffu);
    c.on_result = pc(r, 90) ? check_result : 0; c.user = &nres;
    c.on_fix = pc(r, 90) ? check_fix : 0; c.fix_user = &nfix;
    int rc = dcf ? digi_dcf77_init(dd, &c) : digi_eczas_init(de, &c);
    FZ(rc == 0 || rc == DIGI_ERR_ARG, "lf init returned %d", rc);
    FZ((dcf ? digi_dcf77_init(0, &c) : digi_eczas_init(0, &c)) == DIGI_ERR_ARG && (dcf ? digi_dcf77_init(dd, 0) : digi_eczas_init(de, 0)) == DIGI_ERR_ARG, "lf init null arguments");
    if (rc) {
        FZ(c.fs_in != 12000u && c.fs_in != 8000u && c.fs_in != 0u ? 1 : !(c.offset_hz >= -4000.0f && c.offset_hz <= 4000.0f), "lf init refused a valid configuration (fs %u offset %g)", c.fs_in, c.offset_hz);
        c.fs_in = 12000; c.offset_hz = 0.0f;
        rc = dcf ? digi_dcf77_init(dd, &c) : digi_eczas_init(de, &c);
        FZ(rc == 0, "lf init with a plain configuration returned %d", rc);
    }
    if (rc == 0) {
        uint32_t fs = c.fs_in ? c.fs_in : 12000u;
        uint32_t n = fs * (2u + ru(r, fz.quick ? 20 : 200));           /* pairs */
        int16_t *iq = xmalloc((size_t)n * 2 * sizeof *iq);
        int kind = (int)ru(r, SG_N);
        if (kind >= SG_VALID) {
            lftgen_t g;
            lftgen_init(&g, dcf, (double)fs, rr(r, 5.0, 60.0), (double)c.offset_hz + rr(r, -6.0, 6.0), 8.5e8 + rr(r, 0, 1e7), fz.seed + fz.iter);
            lftgen_block(&g, iq, n);
            if (kind == SG_CLIPPED) for (uint32_t i = 0; i < 2 * n; i++) iq[i] = clip16(40.0 * iq[i]);
            if (kind == SG_CUT) { uint32_t a = ru(r, n); memset(iq + 2 * a, 0, (size_t)(n - a) * 2 * sizeof *iq); }
        } else sig_gen(r, kind, iq, 2 * n, 0, 0, 0, 0);
        uint32_t pos = 0, guard = 0;
        uint64_t fed = 0;
        while (pos < n && guard++ < 1000000u) {
            uint32_t k = pc(r, 40) ? ru(r, 300) : pc(r, 70) ? ru(r, 6000) : ru(r, 200000);
            if (k > n - pos) k = n - pos;
            if (dcf) digi_dcf77_feed(dd, iq + 2 * pos, k); else digi_eczas_feed(de, iq + 2 * pos, k);
            pos += k; fed += k;
            if (pc(r, 3)) { uint32_t g = pc(r, 70) ? ru(r, 3000) : pc(r, 80) ? ru(r, 2000000u) : ru(r, 0xffffffffu); if (dcf) digi_dcf77_drop(dd, g); else digi_eczas_drop(de, g); fed += g; }
            int ns = (int)ru(r, 4);
            for (int s = 0; s < ns; s++) {
                uint32_t b = pc(r, 50) ? ru(r, 4) : pc(r, 50) ? ru(r, 200) : 0xffffffffu;
                int q = dcf ? digi_dcf77_step(dd, b) : digi_eczas_step(de, b);
                FZ(q == DIGI_IDLE || q == DIGI_BUSY, "lf step returned %d", q);
            }
            if (pc(r, 5)) {
                digi_lf_stats_t st; digi_lf_fix_t fx;
                if (dcf) digi_dcf77_stats(dd, &st); else digi_eczas_stats(de, &st);
                FZ(st.in_pairs == fed && st.state <= 4 && !isnan(st.cn0_dbhz) && !isnan(st.freq_err_hz), "lf stats: pairs %llu (fed %llu) state %u cn0 %g ferr %g", (unsigned long long)st.in_pairs, (unsigned long long)fed, st.state, st.cn0_dbhz, st.freq_err_hz);
                if (dcf ? digi_dcf77_get_fix(dd, &fx) : digi_eczas_get_fix(de, &fx)) { uint32_t dummy = 0; check_fix(&dummy, &fx); }
            }
        }
        uint32_t steps = 0;
        while ((dcf ? digi_dcf77_step(dd, 1u + ru(r, 50)) : digi_eczas_step(de, 1u + ru(r, 50))) == DIGI_BUSY && steps < 10000000u) steps++;
        FZ(steps < 10000000u, "lf step loop did not end");
        free(iq);
    }
    free(dd); free(de);
}
static void fz_dcf77(th_rng_t *r) { fz_lf(r, 1); }
static void fz_eczas(th_rng_t *r) { fz_lf(r, 0); }

/* ------------------------------------------------------------------------------- front end, waterfall, queue */
static void fz_fe(th_rng_t *r)
{
    digi_fe_t *fe = xmalloc(sizeof *fe);
    int in = pc(r, 90) ? (int)ru(r, 4) : (int)ru(r, 300) - 100;
    float center = pc(r, 50) ? 0.0f : rfloat(r, 300.0f, 3700.0f), gain = pc(r, 50) ? 0.0f : rfloat(r, 0.01f, 100.0f);
    int rc = digi_fe_init(fe, (digi_in_t)in, center, gain);
    FZ(rc == 0 || rc == DIGI_ERR_ARG, "fe init returned %d", rc);
    FZ(digi_fe_init(0, DIGI_IN_REAL_12K, 0, 0) == DIGI_ERR_ARG, "fe init null");
    if (in < 0 || in > 3) { if (rc == 0 && in >= 0 && in <= 5) rc = 1; else FZ(rc == DIGI_ERR_ARG, "fe init accepted input type %d", in); }
    if (rc == 0) {
        int ch = in == DIGI_IN_IQ_12K ? 2 : 1;
        uint32_t total = 0, out_total = 0, rounds = 1u + ru(r, 40);
        int kind = (int)ru(r, SG_N);
        float d = digi_fe_delay(fe);
        FZ(isfinite(d) && d >= 0.0f && d < 1000.0f, "fe delay %g", d);
        for (uint32_t k = 0; k < rounds; k++) {
            uint32_t nf = pc(r, 30) ? ru(r, 4) : pc(r, 70) ? ru(r, 2000) : ru(r, 100000);
            gbuf_t gi, go;
            int16_t *x = gb_make(&gi, (size_t)nf * (size_t)ch * 2u);
            sig_gen(r, kind < SG_VALID ? kind : SG_NOISE_FS, x, nf * (uint32_t)ch, 0, 0, 0, 0);
            uint32_t mo = digi_fe_max_out(fe, nf);
            int16_t *o = gb_make(&go, (size_t)mo * 2u);
            uint32_t no = digi_fe_run(fe, x, nf, o);
            FZ(no <= mo, "fe wrote %u samples, max_out says %u (in %u frames)", no, mo, nf);
            total += nf; out_total += no;
            gb_free(&go, "fe output"); gb_free(&gi, "fe input");
        }
        double want = (double)total * fe->L / fe->M;
        FZ(fabs((double)out_total - want) <= 2.0, "fe produced %u samples for %u frames (expected %.1f)", out_total, total, want);
    }
    free(fe);
}

/* 32-bit IQ front end (IF-DSP stream, digi_fe_init32 / digi_fe_run32) and the s16 converter digi_iq16_run:
 * garbage configuration, int32 extremes, random block sizes, gain mode changes on the fly */
static int32_t r32(th_rng_t *r, int kind, uint32_t i)
{
    switch (kind) {
    case 0: return (int32_t)(th_gauss(r) * 2.0e6);                                   /* noise around -60 dBFS */
    case 1: return (int32_t)(ru(r, 0xffffffffu) - 0x7fffffffu);                       /* any word */
    case 2: return (i & 1u) ? INT32_MAX : INT32_MIN;                                  /* full-scale square */
    case 3: return 0;
    case 4: return (int32_t)(th_gauss(r) * 64.0);                                     /* near the bottom */
    default: return (int32_t)(1.9e9 * sin(0.37 * (double)i));                         /* loud tone */
    }
}
static void fz_fe32(th_rng_t *r)
{
    digi_fe_t *fe = xmalloc(sizeof *fe);
    int in = pc(r, 90) ? (pc(r, 50) ? DIGI_IN_IQ32_12K : DIGI_IN_IQ32_48K) : (int)ru(r, 300) - 100;
    digi_fe32_cfg_t c = { pc(r, 30) ? 0.0f : rfloat(r, -500.0f, 4500.0f), pc(r, 50) ? 0.0f : rfloat(r, 0.01f, 100.0f), (uint8_t)ru(r, 256),
                          (uint8_t)(pc(r, 80) ? (pc(r, 50) ? DIGI_AGC_AUTO : DIGI_AGC_FIXED) : ru(r, 256)), (int8_t)(pc(r, 80) ? (int)ru(r, 27) - 2 : (int)ru(r, 256) - 128) };
    int rc = digi_fe_init32(fe, (digi_in_t)in, pc(r, 5) ? 0 : &c);
    FZ(rc == 0 || rc == DIGI_ERR_ARG, "fe32 init returned %d", rc);
    FZ(digi_fe_init32(0, DIGI_IN_IQ32_12K, 0) == DIGI_ERR_ARG, "fe32 init null");
    if (in != DIGI_IN_IQ32_12K && in != DIGI_IN_IQ32_48K) FZ(rc == DIGI_ERR_ARG, "fe32 init accepted input type %d", in);
    if (rc == 0) {
        uint32_t total = 0, out_total = 0, rounds = 1u + ru(r, 30);
        int kind = (int)ru(r, 6);
        float d = digi_fe_delay(fe);
        FZ(isfinite(d) && d >= 0.0f && d < 1000.0f, "fe32 delay %g", d);
        for (uint32_t k = 0; k < rounds; k++) {
            uint32_t nf = pc(r, 30) ? ru(r, 5) : pc(r, 70) ? ru(r, 3000) : ru(r, 60000);
            gbuf_t gi, go;
            int32_t *x = gb_make(&gi, (size_t)nf * 8u);
            for (uint32_t i = 0; i < 2u * nf; i++) x[i] = r32(r, pc(r, 2) ? (int)ru(r, 6) : kind, i);
            uint32_t mo = digi_fe_max_out(fe, nf);
            int16_t *o = gb_make(&go, (size_t)mo * 2u);
            uint32_t no = digi_fe_run32(fe, x, nf, o);
            FZ(no <= mo, "fe32 wrote %u samples, max_out says %u (in %u frames)", no, mo, nf);
            total += nf; out_total += no;
            gb_free(&go, "fe32 output"); gb_free(&gi, "fe32 input");
            if (pc(r, 10)) digi_fe_agc(fe, (int)ru(r, 5) - 1, (int)ru(r, 40) - 10);
            float g = digi_fe_gain_db(fe), l = digi_fe_level_dbfs(fe);
            FZ(isfinite(g) && isfinite(l) && l >= -201.0f && l <= 50.0f, "fe32 gain %g dB level %g dBFS", g, l);
        }
        double want = (in == DIGI_IN_IQ32_48K ? (double)total / 4.0 : (double)total) * 2.0 / 3.0;
        FZ(fabs((double)out_total - want) <= 2.0, "fe32 produced %u samples for %u frames (expected %.1f)", out_total, total, want);
    }
    {   /* int32 -> s16 IQ for the LF time decoders */
        digi_iq16_t q;
        digi_iq16_init(&q, (uint32_t)ru(r, 4), (int)ru(r, 5) - 1, (int)ru(r, 60) - 20);
        int kind = (int)ru(r, 6);
        for (uint32_t k = 0, rounds = 1u + ru(r, 10); k < rounds; k++) {
            uint32_t np = pc(r, 30) ? ru(r, 5) : ru(r, 20000);
            gbuf_t gi, go;
            int32_t *x = gb_make(&gi, (size_t)np * 8u);
            for (uint32_t i = 0; i < 2u * np; i++) x[i] = r32(r, kind, i);
            int16_t *o = gb_make(&go, (size_t)np * 4u);
            digi_iq16_run(&q, x, np, o);
            gb_free(&go, "iq16 output"); gb_free(&gi, "iq16 input");
        }
        FZ(isfinite(digi_iq16_gain_db(&q)), "iq16 gain %g", digi_iq16_gain_db(&q));
    }
    free(fe);
}

static struct { uint32_t rows, last, bad; } wfc;
static void wf_row(void *user, const uint8_t *row, uint32_t nbins, uint32_t idx)
{
    (void)user; (void)row;
    if (nbins != DIGI_WF_BINS || (wfc.rows && idx <= wfc.last)) wfc.bad++;
    wfc.last = idx; wfc.rows++;
}
static void fz_wf(th_rng_t *r)
{
    digi_wf_t *w = xmalloc(sizeof *w);
    uint32_t hop = pc(r, 80) ? 1u + ru(r, 2000) : pc(r, 50) ? ru(r, 3) : ru(r, 0xffffffffu);
    float ref = pc(r, 60) ? (float)rr(r, -140, 0) : rfloat(r, -200.0f, 50.0f);
    memset(&wfc, 0, sizeof wfc);
    FZ(digi_wf_init(0, 400, -100.0f, wf_row, 0) == DIGI_ERR_ARG && digi_wf_init(w, 400, -100.0f, 0, 0) == DIGI_ERR_ARG, "wf init null");
    int rc = digi_wf_init(w, hop, ref, wf_row, 0);
    FZ(rc == 0 || rc == DIGI_ERR_ARG, "wf init returned %d", rc);
    FZ(rc == DIGI_ERR_ARG ? (hop == 0 || hop > DIGI_WF_NFFT * 16u || !(ref > -1000.0f && ref < 1000.0f)) : (hop != 0), "wf init: hop %u ref %g -> %d", hop, ref, rc);
    if (rc == 0) {
        uint32_t rounds = 1u + ru(r, 60), fed = 0;
        int kind = (int)ru(r, SG_N);
        for (uint32_t k = 0; k < rounds; k++) {
            uint32_t n = pc(r, 30) ? ru(r, 4) : pc(r, 80) ? ru(r, 3000) : ru(r, 100000);
            gbuf_t g; int16_t *x = gb_make(&g, (size_t)n * 2u);
            sig_gen(r, kind < SG_VALID ? kind : SG_NOISE_FS, x, n, 0, 0, 0, 0);
            digi_wf_feed(w, x, n); fed += n;
            gb_free(&g, "wf input");
            uint32_t ns = ru(r, 5), steps = 0;
            if (pc(r, 30)) ns = 0xffffffffu;
            while (ns-- && steps++ < 1000000u) if (digi_wf_step(w) != DIGI_BUSY) break;
            FZ(steps < 1000000u, "wf step loop did not end");
        }
        uint32_t steps = 0;
        while (digi_wf_step(w) == DIGI_BUSY && steps < 1000000u) steps++;
        FZ(wfc.bad == 0, "waterfall rows: %u bad (size or order)", wfc.bad);
        FZ(w->rows <= fed / hop + 1u && w->pending < hop, "waterfall rows %u for %u samples, hop %u, pending %u", w->rows, fed, hop, w->pending);
    }
    free(w);
}

static void fz_queue(th_rng_t *r)
{
    digi_queue_t *q = xmalloc(sizeof *q);
    uint32_t put = 0, got = 0, dropped = 0, ops = 100u + ru(r, 3000);
    digi_queue_init(q);
    if (pc(r, 20)) { q->head = q->tail = 0xfffffff0u; }             /* the counters wrap */
    for (uint32_t i = 0; i < ops; i++) {
        if (pc(r, 55)) {
            digi_result_t x; memset(&x, 0, sizeof x); x.aux = (int32_t)put; x.t_ms = put * 7u;
            if (put - got - dropped >= DIGI_QUEUE_LEN) dropped++;
            digi_queue_put(q, &x); put++;
        } else {
            digi_result_t x; int k = digi_queue_get(q, &x);
            if (put - got - dropped == 0) FZ(k == 0, "queue: got a result from an empty ring");
            else { FZ(k == 1 && (uint32_t)x.aux == got + dropped && x.t_ms == (got + dropped) * 7u, "queue: expected item %u, got %d (rc %d)", got + dropped, (int)x.aux, k); got++; }
        }
        FZ(q->dropped == dropped && q->head - q->tail <= DIGI_QUEUE_LEN, "queue: dropped %u (model %u), fill %u", q->dropped, dropped, q->head - q->tail);
    }
    free(q);
}

/* ------------------------------------------------------------------------------------ encoders and modulator */
static void rstring(th_rng_t *r, char *s, uint32_t cap)
{
    static const char *seeds[] = { "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "SP6ABC JO81 30", "<SP6ABC> JO81AB 30", "PJ4/K1ABC 37", "SR6LEG", "CQ DX SP6ABC JO81", "SP6ABC/P DL1XYZ/QRP RR73",
                                   "TNX BOB 73 GL", "CQ TEST K1ABC FN42", "K1ABC W9XYZ R 579 WI", "", " ", "   CQ  ", "<...> SP6ABC -11", "CQ 123 SP6ABC JO81", "SP6ABC JO81 -30", "SP6ABC JO81 99999999999" };
    uint32_t k = ru(r, 10), L;
    if (k < 4) { strncpy(s, seeds[ru(r, sizeof seeds / sizeof seeds[0])], cap - 1); s[cap - 1] = 0; L = (uint32_t)strlen(s);
                 uint32_t mut = ru(r, 4); while (mut-- && L) s[ru(r, L)] = (char)(pc(r, 70) ? 32 + ru(r, 95) : 1 + ru(r, 255)); return; }
    if (k < 5) { rmsg77(r, s); return; }
    L = k < 8 ? ru(r, 40) : ru(r, cap);
    for (uint32_t i = 0; i < L; i++) s[i] = k == 5 ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 /+-.?<>"[ru(r, 45)] : (char)(1 + ru(r, 255));     /* any byte but NUL */
    s[L] = 0;
}

static void fz_tx(th_rng_t *r)
{
    digi_txmsg_t m;
    char *s = xmalloc(600);                                          /* exact-size heap copy: reads behind the NUL are seen by ASan */
    rstring(r, s, 600);
    size_t L = strlen(s);
    char *msg = xmalloc(L + 1); memcpy(msg, s, L + 1); free(s);
    int which = (int)ru(r, 6), sub = (int)ru(r, 12) - 3, per = pc(r, 70) ? (int[]){ 15, 30, 60, 120, 300 }[ru(r, 5)] : (int)ru(r, 400) - 50, rc;
    memset(&m, 0xA5, sizeof m);
    switch (which) {
    case 0: rc = digi_tx_ft8(&m, msg); break;
    case 1: rc = digi_tx_ft4(&m, msg); break;
    case 2: rc = digi_tx_wspr(&m, msg); break;
    case 3: rc = digi_tx_jt4(&m, msg, sub); break;
    case 4: rc = digi_tx_pi4(&m, msg); break;
    default: rc = digi_tx_q65(&m, msg, per, sub); break;
    }
    FZ(rc == 0 || rc == DIGI_ERR_MSG || rc == DIGI_ERR_ARG, "encoder %d returned %d", which, rc);
    if (rc == 0) {
        int ok = m.nsym > 0 && m.nsym <= DIGI_TX_MAXSYM && m.ntones >= 2 && m.sym_s > 0 && m.df_hz > 0 && m.period_ms > 0 && isfinite(m.sym_s) && isfinite(m.df_hz);
        for (int i = 0; ok && i < m.nsym; i++) if (m.tones[i] >= m.ntones) ok = 0;
        FZ(ok, "encoder %d: bad symbols for '%s' (nsym %u ntones %u)", which, msg, m.nsym, m.ntones);
        uint32_t wait = digi_tx_wait_ms(&m, ru(r, 0xffffffffu), pc(r, 50) ? ru(r, 2000) : ru(r, 0xffffffffu));
        FZ(wait < m.period_ms, "wait %u ms for a period of %u", wait, m.period_ms);
    } else if (pc(r, 50)) {
        /* a message struct that no encoder made: the modulator must refuse it or cope */
        uint8_t *b = (uint8_t *)&m;
        for (size_t i = 0; i < sizeof m; i++) b[i] = (uint8_t)ru(r, 256);
        if (pc(r, 50)) { m.nsym = (uint16_t)(1u + ru(r, DIGI_TX_MAXSYM)); m.ntones = (uint8_t)(1u + ru(r, 70)); m.sym_s = rr(r, 0.001, 4.0); m.df_hz = rr(r, 0.1, 500.0); m.bt = pc(r, 50) ? 0.0f : rfloat(r, 0.3f, 3.0f); m.ramp_s = rfloat(r, 0.0f, 0.1f); }
        (void)digi_tx_wait_ms(&m, ru(r, 0xffffffffu), ru(r, 0xffffffffu));
        rc = 0;
    }
    free(msg);
    (void)digi_tx_wait_ms(0, 5, 5);
    if (rc == 0) {
        digi_mod_t mod;
        double fs = pc(r, 40) ? (double[]){ 8000, 12000, 48000, 11025, 44100, 1000, 999.9, 96000 }[ru(r, 8)] : pc(r, 70) ? rr(r, 500.0, 200000.0) : (double)rfloat(r, 1000.0f, 48000.0f);
        double f0 = pc(r, 70) ? rr(r, -0.5 * fs, 0.5 * fs) : (double)rfloat(r, 100.0f, 3000.0f);
        float level = pc(r, 50) ? 0.0f : rfloat(r, 1.0f, 32767.0f);
        int mrc = digi_mod_init(&mod, &m, fs, f0, level);
        FZ(mrc == 0 || mrc == DIGI_ERR_ARG, "mod init returned %d", mrc);
        FZ(digi_mod_init(0, &m, 8000, 1000, 0) == DIGI_ERR_ARG && digi_mod_init(&mod, 0, 8000, 1000, 0) == DIGI_ERR_ARG, "mod init null");
        if (mrc == 0 && digi_mod_init(&mod, &m, fs, f0, level) == 0) {
            uint32_t tot = digi_mod_total(&mod), done = 0, rounds = 0, lim = fz.quick ? 60000u : 400000u;
            int path = (int)ru(r, 3);
            FZ(tot > 0, "modulator: no samples (fs %g, nsym %u, sym_s %g)", fs, m.nsym, m.sym_s);
            while (done < lim && rounds++ < 100000u) {
                uint32_t n = pc(r, 20) ? ru(r, 3) : ru(r, 5000), k;
                gbuf_t g, g2;
                if (path == 0) { int16_t *o = gb_make(&g, (size_t)n * 2u); k = digi_mod_audio(&mod, o, n); gb_free(&g, "mod audio"); }
                else if (path == 1) { int16_t *o = gb_make(&g, (size_t)n * 4u); k = digi_mod_iq(&mod, o, n); gb_free(&g, "mod iq"); }
                else {
                    float *hz = gb_make(&g, (size_t)n * 4u), *env = pc(r, 80) ? gb_make(&g2, (size_t)n * 4u) : 0;
                    k = digi_mod_freq(&mod, hz, env, n);
                    int ok = 1;
                    for (uint32_t i = 0; i < k; i++) if (!isfinite(hz[i]) || (env && !(env[i] >= 0.0f && env[i] <= 1.0001f))) ok = 0;
                    FZ(ok, "modulator: frequency / envelope out of range");
                    gb_free(&g, "mod freq"); if (env) gb_free(&g2, "mod env");
                }
                FZ(k <= n, "modulator wrote %u of %u", k, n);
                done += k;
                if (n && k < n) break;
                if (n && k == 0) break;
            }
            FZ(done <= tot, "modulator: %u samples, total says %u", done, tot);
        }
    }
}

static void fz_cwtx(th_rng_t *r)
{
    digi_cw_tx_t *t = xmalloc(sizeof *t);
    digi_cw_txcfg_t c;
    memset(&c, 0, sizeof c);
    if (pc(r, 70)) { c.wpm = rfloat(r, 5.0f, 60.0f); c.farns_wpm = pc(r, 50) ? 0.0f : rfloat(r, 5.0f, 60.0f); c.rise_ms = rfloat(r, 0.0f, 20.0f); c.tone_hz = rfloat(r, 300.0f, 3000.0f); c.fs = pc(r, 50) ? 0.0f : rfloat(r, 4000.0f, 48000.0f); }
    char *s = xmalloc(1200);
    if (pc(r, 50)) rstring(r, s, pc(r, 80) ? 200 : 1200);
    else { static const char *tok[] = { "<AR>", "<SK>", "<BT>", "<KN>", "<AS>", "<SOS>", "<", ">", "<XX>", "<AR", "CQ ", "DE ", "SP6ABC ", "5NN ", "?", "=", "  " };
           s[0] = 0; uint32_t k = ru(r, 40); while (k--) strcat(s, tok[ru(r, sizeof tok / sizeof tok[0])]); }
    size_t L = strlen(s);
    char *txt = xmalloc(L + 1); memcpy(txt, s, L + 1); free(s);
    float dur = digi_cw_tx_duration(&c, txt);
    FZ(!isnan(dur) && dur >= 0.0f, "cw duration %g", dur);
    int rc = digi_cw_tx_start(t, &c, txt);
    FZ(rc == 0 || rc == DIGI_ERR_ARG, "cw tx start returned %d", rc);
    FZ(digi_cw_tx_start(0, &c, txt) == DIGI_ERR_ARG && digi_cw_tx_start(t, &c, 0) == DIGI_ERR_ARG, "cw tx start null");
    if (rc == 0 && digi_cw_tx_start(t, &c, txt) == 0) {
        int path = (int)ru(r, 3);
        uint32_t guard = 0;
        if (path == 0) {
            int on; float sec; double tot = 0;
            while (digi_cw_tx_next(t, &on, &sec) && guard++ < 100000u) { FZ(isfinite(sec) && sec >= 0.0f && (on == 0 || on == 1), "cw event %d %g", on, sec); tot += sec; }
            FZ(guard < 100000u, "cw tx: events do not end");
        } else {
            uint32_t done = 0, lim = fz.quick ? 100000u : 2000000u;
            while (done < lim && guard++ < 1000000u) {
                uint32_t n = pc(r, 20) ? ru(r, 3) : ru(r, 4000), k;
                gbuf_t g;
                if (path == 1) { float *e = gb_make(&g, (size_t)n * 4u); k = digi_cw_tx_envelope(t, e, n); int ok = 1; for (uint32_t i = 0; i < k; i++) if (!(e[i] >= -0.001f && e[i] <= 1.001f)) ok = 0; FZ(ok, "cw envelope out of 0..1"); }
                else { int16_t *o = gb_make(&g, (size_t)n * 2u); k = digi_cw_tx_audio(t, o, n, pc(r, 50) ? 0.0f : rfloat(r, 100.0f, 32767.0f)); }
                gb_free(&g, "cw tx output");
                FZ(k <= n, "cw tx wrote %u of %u", k, n);
                done += k;
                if (n && k == 0) break;
            }
        }
    }
    {   /* Morse table */
        char pat[16]; int n = digi_cw_pattern((char)ru(r, 256), pat);
        FZ(n >= 0 && n <= 11 && (size_t)n == strlen(pat), "cw pattern length %d '%s'", n, pat);
        const char *c1 = digi_cw_char(pc(r, 50) ? ru(r, 600) : ru(r, 0xffffffffu));
        FZ(!c1 || text_ok(c1, 8), "cw char text");
    }
    free(txt); free(t);
}

/* Q65 77-bit unpacking (q65msg.c): random payloads of every type, random call tables (random calls, the calls the
 * messages themselves teach), every output size; the text stays inside its buffer, is terminated and printable */
static void fz_q65msg(th_rng_t *r)
{
    static q65_calls_t t;
    if (pc(r, 5)) q65_calls_init(&t);
    for (int k = 0; k < 200; k++) {
        uint8_t x[13];
        for (int i = 0; i < 13; i++) x[i] = (uint8_t)ru(r, 64);
        if (pc(r, 60)) { x[12] &= 0x30u; x[12] |= (uint8_t)(ru(r, 8) << 1); }   /* steer i3 / n3 */
        if (pc(r, 20)) {
            char c[16]; int n = (int)ru(r, 14);
            for (int i = 0; i < n; i++) c[i] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ/<>.a"[ru(r, 42)];
            c[n] = 0;
            q65_calls_add(&t, c);
            FZ(t.n <= Q65_CALLS_N, "calls table overflow %u", t.n);
        }
        uint32_t cap = pc(r, 70) ? 48u : ru(r, 50);
        gbuf_t g; char *o = gb_make(&g, cap ? cap : 1);
        int rc = q65_unpack77(x, pc(r, 80) ? &t : 0, o, cap);
        FZ(rc == 0 || rc == -1, "q65_unpack77 rc %d", rc);
        if (rc == 0) FZ(text_ok(o, cap), "q65_unpack77 text");
        if (cap < 2u) FZ(rc == -1, "q65_unpack77 with cap %u: rc %d", cap, rc);
        gb_free(&g, "q65_unpack77 text");
        if (pc(r, 50)) q65_calls_learn(&t, x);
        for (uint32_t i = 0; i < t.n; i++) FZ(text_ok(t.call[i], Q65_CALL_LEN) && strlen(t.call[i]) >= 3, "calls table entry %u", i);
    }
}

/* ----------------------------------------------------------------------------------------------- driver */
static const struct { const char *name; void (*run)(th_rng_t *r); int quick_iters; } targets[] = {
    { "ft8",   fz_pdec_ft8,  40 },
    { "ft4",   fz_pdec_ft4,  40 },
    { "wspr",  fz_pdec_wspr, 12 },
    { "jt4",   fz_pdec_jt4,  12 },
    { "pi4",   fz_pdec_pi4,  12 },
    { "q65",   fz_pdec_q65,  3 },
    { "multi", fz_multi,     8 },
    { "work",  fz_work,      30 },      /* the batch decoders called directly with every work-area size */
    { "q65w",  fz_q65w,      4 },       /* the same for q65_decode, every period and sub-mode */
    { "q65msg", fz_q65msg,   200 },     /* 77-bit unpacking of every type, the call table */
    { "cw",    fz_cw,        40 },
    { "dcf77", fz_dcf77,     40 },
    { "eczas", fz_eczas,     40 },
    { "fe",    fz_fe,        300 },
    { "fe32",  fz_fe32,      60 },
    { "wf",   fz_wf,        300 },
    { "queue", fz_queue,     50 },
    { "tx",    fz_tx,        3000 },
    { "cwtx",  fz_cwtx,      300 },
};
#define NTARGETS ((int)(sizeof targets / sizeof targets[0]))

static uint64_t name_hash(const char *s) { uint64_t h = 1469598103934665603ull; while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ull; } return h; }

static void run_target(int t, uint64_t seed, double seconds, uint32_t first, uint32_t max_iters)
{
    double t0 = th_now(), worst = 0;
    uint32_t it = first, n = 0;
    int f0 = fz.findings; uint64_t c0 = fz.checks;
    fz.target = targets[t].name; fz.seed = seed;
    for (;;) {
        th_rng_t r;
        char line[96];
        th_seed(&r, seed * 0x9E3779B97F4A7C15ull + (uint64_t)it * 0xD1B54A32D192ED03ull + name_hash(targets[t].name));
        fz.iter = it;
        if (fz.status_fd >= 0) { int k = snprintf(line, sizeof line, "%-8s seed %-12llu iter %-10u\n", targets[t].name, (unsigned long long)seed, it); if (pwrite(fz.status_fd, line, (size_t)k, 0) < 0) { } }
        double ti = th_now();
        targets[t].run(&r);
        ti = th_now() - ti;
        if (ti > worst) worst = ti;
        it++; n++;
        if (max_iters && n >= max_iters) break;
        if (!max_iters && th_now() - t0 >= seconds) break;
    }
    printf("FUZZ %-6s seed %llu iters %u seconds %.1f checks %llu findings %d max_iter_s %.2f\n", targets[t].name, (unsigned long long)seed, n, th_now() - t0,
           (unsigned long long)(fz.checks - c0), fz.findings - f0, worst);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const char *st = getenv("FUZZ_STATUS");
    fz.status_fd = st ? open(st, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
    if (argc < 2) { fprintf(stderr, "usage: fuzz_all quick | list | <target|all> [seed0] [seconds] [first_iter] [max_iters]\n"); return 2; }
    if (!strcmp(argv[1], "list")) { for (int t = 0; t < NTARGETS; t++) printf("%s\n", targets[t].name); return 0; }
    if (!strcmp(argv[1], "quick")) {
        fz.quick = 1;
        for (int t = 0; t < NTARGETS; t++) run_target(t, 1, 0, 0, (uint32_t)targets[t].quick_iters);
        return th_summary("fuzz_all");
    }
    uint64_t seed = argc > 2 ? strtoull(argv[2], 0, 10) : 1;
    double seconds = argc > 3 ? atof(argv[3]) : 10.0;
    uint32_t first = argc > 4 ? (uint32_t)strtoul(argv[4], 0, 10) : 0, maxit = argc > 5 ? (uint32_t)strtoul(argv[5], 0, 10) : 0;
    int found = 0;
    for (int t = 0; t < NTARGETS; t++) if (!strcmp(argv[1], "all") || !strcmp(argv[1], targets[t].name)) { run_target(t, seed, seconds, first, maxit); found = 1; }
    if (!found) { fprintf(stderr, "no target '%s'\n", argv[1]); return 2; }
    return fz.findings ? 10 : 0;                         /* (a sanitizer report ends the process with 1 or a signal) */
}
