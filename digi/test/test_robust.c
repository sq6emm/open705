/* test_robust.c - robustness of the period-decoder engine (digi_pdec.c): stack guard, arena carving and guard words,
 * missing samples (digi_pdec_drop), clock steps (digi_pdec_set_time), midnight, oversized feeds.
 *
 *   test_robust                       all checks
 *   test_robust report                the same + the table for out/digi/robustness.txt (lines starting "ROB")
 *   test_robust sens <ft8|ft4> <gap_ms> <snr_db> <seed0> <trials>     decode probability with one gap (line "SENS")
 */
#include "th.h"
#include "digi_priv.h"

/* ---- arena inside a larger buffer whose surroundings are verified */
#define GA_PRE  (192u * 1024u)
#define GA_POST 4096u
#define GA_FILL 0xEEu
typedef struct { uint8_t *big; uint8_t *arena; uint32_t bytes; } ga_t;
static void *ga_make(ga_t *g, uint32_t bytes)
{
    g->bytes = bytes;
    g->big = aligned_alloc(64, (GA_PRE + (size_t)bytes + GA_POST + 63u) & ~(size_t)63u);
    if (!g->big) { fprintf(stderr, "out of memory\n"); exit(2); }
    memset(g->big, GA_FILL, GA_PRE + (size_t)bytes + GA_POST);
    g->arena = g->big + GA_PRE;
    return g->arena;
}
static int ga_ok(const ga_t *g)                       /* nothing outside the arena was written */
{
    for (uint32_t i = 0; i < GA_PRE; i++) if (g->big[i] != GA_FILL) return 0;
    for (uint32_t i = 0; i < GA_POST; i++) if (g->arena[g->bytes + i] != GA_FILL) return 0;
    return 1;
}
static int ga_untouched(const ga_t *g)                /* nothing at all was written */
{
    for (size_t i = 0; i < GA_PRE + (size_t)g->bytes + GA_POST; i++) if (g->big[i] != GA_FILL) return 0;
    return 1;
}
static void ga_free(ga_t *g) { free(g->big); g->big = 0; }

static th_results_t res;

/* ---- a test-only period mode: its run() recurses to a chosen depth and can overrun its areas */
static struct { int depth, poll_bottom, work_over, priv_over; } tm;
#define TM_PRIV 100u
#define TM_WORK 1000u
static digi_pdec_t *tm_owner;

static int rec(int depth);
static int (*volatile rec_ptr)(int) = rec;             /* called through a volatile pointer: stays a real recursion */
/* not instrumented: ASan puts 32-byte red zones that are never written around pad[], and two of them side by side are
 * as large as the canary, so that the recursion stepped over it without touching it (seen 2026-12-08, sanitizer build).
 * That is the limit of any canary: it sees an overflow only when a frame writes into it. */
static __attribute__((noinline, no_sanitize_address)) int rec(int depth)
{
    volatile uint8_t pad[192];
    for (unsigned i = 0; i < sizeof pad; i++) pad[i] = (uint8_t)(depth + (int)i);
    int r = depth > 0 ? rec_ptr(depth - 1) : (tm.poll_bottom ? digi_pdec_poll() * 0 : 0);
    return r + 1 + (pad[(unsigned)depth % 192u] != (uint8_t)(depth + depth % 192));     /* + 0: the frame is intact */
}

static int tm_run(digi_pdec_t *d)
{
    int r = rec(tm.depth);
    if (tm.work_over) ((volatile uint8_t *)d->work)[d->work_bytes + (uint32_t)tm.work_over - 1u] = 0x77;
    if (tm.priv_over) ((volatile uint8_t *)d->priv)[((TM_PRIV + 7u) & ~7u) + (uint32_t)tm.priv_over - 1u] = 0x77;
    digi_result_t *q = digi_pdec_new_result(d);
    if (q) { q->text[0] = 'o'; q->text[1] = 'k'; q->aux = r; }
    return r;
}
static struct digi_pmode tm_mode = {
    .mode = DIGI_FT8, .max_slots = 2, .period_ms = 1000, .capture_ms = 500, .pre_ms = 0,
    .work_bytes = TM_WORK, .priv_bytes = TM_PRIV, .slot_bytes = 64u * 1024u,
    .f_lo = 100.0f, .f_hi = 200.0f, .run = tm_run, .owner = &tm_owner,
};
#define TM_ARENA (DIGI_STACK_BYTES + 256u * 1024u)

static int tm_go(digi_pdec_t *d, uint32_t budget)      /* one capture, step until not busy; returns the last step() */
{
    static int16_t x[8000];
    digi_pdec_feed(d, x, 8000);                        /* one whole period of the test mode */
    int rc, guard = 0;
    while ((rc = digi_pdec_step(d, budget)) == DIGI_BUSY && guard++ < 100000) { }
    return rc;
}

static void t_stack(void)
{
#ifdef DIGI_NO_CORO
    printf("  stack guard: skipped (DIGI_NO_CORO build: the decode runs on the caller's stack)\n");
#else
    ga_t g; digi_pdec_t d, d2;
    digi_pcfg_t c = { .on_result = th_collect, .user = &res };
    void *a = ga_make(&g, TM_ARENA);
    memset(&tm, 0, sizeof tm);

    /* frame size of rec() from two depths */
    CHECK(digi_pdec_init_common(&d, &tm_mode, &c, a, TM_ARENA) == 0, "test mode init");
    CHECK(d.stack_bytes >= DIGI_STACK_BYTES - 128u && d.stack_bytes < DIGI_STACK_BYTES, "usable stack %u of %u", d.stack_bytes, DIGI_STACK_BYTES);
    tm.depth = 10; res.n = 0;
    CHECK(tm_go(&d, 1) == DIGI_IDLE && res.n == 1 && res.r[0].aux == 11 && d.stats.last_rc == 11, "shallow recursion runs (%d results)", res.n);
    uint32_t p10 = d.stats.stack_peak;
    tm.depth = 60;
    CHECK(tm_go(&d, 1) == DIGI_IDLE, "depth 60");
    uint32_t frame = (d.stats.stack_peak - p10) / 50u;
    CHECK(frame >= 192u && frame < 2048u, "frame size %u", frame);
    printf("  stack guard: rec() frame %u bytes, usable stack %u\n", frame, d.stack_bytes);

    /* 60 %% of the stack, with a poll point at the deepest frame: fine, and the peak is reported during the decode */
    int deep = (int)(d.stack_bytes * 6u / 10u / frame);
    digi_pdec_init_common(&d, &tm_mode, &c, a, TM_ARENA);
    tm.depth = deep; tm.poll_bottom = 1; res.n = 0;
    {   static int16_t x[4000];
        digi_pdec_feed(&d, x, 4000);
        CHECK(digi_pdec_step(&d, 1) == DIGI_BUSY, "yields at the bottom of the recursion");
        CHECK(d.stats.stack_peak + 64u >= (uint32_t)deep * frame && d.stats.stack_peak <= d.stack_bytes, "peak during the decode %u (>= %u)", d.stats.stack_peak, (uint32_t)deep * frame);
        CHECK(digi_pdec_step(&d, 1) == DIGI_IDLE && res.n == 1 && res.r[0].aux == deep + 1, "deep recursion completes");
        CHECK(d.stats.stack_faults == 0 && d.stats.guard_faults == 0 && d.failed == 0, "no fault below the limit");
    }

    /* 6 KB beyond the stack, noticed at the poll point: abandoned, instance failed, nothing outside the arena */
    int over = (int)((d.stack_bytes + 6000u) / frame) + 1;
    for (int with_poll = 1; with_poll >= 0; with_poll--) {
        digi_pdec_init_common(&d, &tm_mode, &c, a, TM_ARENA);
        tm.depth = over; tm.poll_bottom = with_poll; res.n = 0;
        int rc = tm_go(&d, 1);
        CHECK(rc == DIGI_ERR_STACK, "overflow (%s): step returns %d", with_poll ? "seen at a poll point" : "seen at the decode end", rc);
        CHECK(d.stats.stack_faults == 1 && d.failed && d.stats.last_rc == DIGI_ERR_STACK, "fault counted (%u)", d.stats.stack_faults);
        CHECK(d.stats.stack_peak == d.stack_bytes, "peak = whole stack (%u)", d.stats.stack_peak);
        CHECK(res.n == 0, "nothing delivered by the abandoned decode (%d)", res.n);
        CHECK(ga_ok(&g), "overflow stayed inside the arena");
        CHECK(tm_owner == 0, "mode lock released");
        CHECK(digi_pdec_step(&d, 1) == DIGI_ERR_STACK && tm_go(&d, 1) == DIGI_ERR_STACK, "failed instance keeps reporting the error");
        CHECK(d.stats.periods == 1, "a failed instance ignores samples (%u periods)", d.stats.periods);
        /* another instance of the mode is not blocked, and the failed one comes back with init */
        ga_t g2; void *a2 = ga_make(&g2, TM_ARENA);
        digi_pdec_init_common(&d2, &tm_mode, &c, a2, TM_ARENA);
        tm.depth = 5; tm.poll_bottom = 1; res.n = 0;
        CHECK(tm_go(&d2, 1) == DIGI_IDLE && res.n == 1, "second instance decodes after the fault");
        CHECK(digi_pdec_init_common(&d, &tm_mode, &c, a, TM_ARENA) == 0 && !d.failed && d.stats.stack_faults == 0, "re-init clears the failure");
        res.n = 0;
        CHECK(tm_go(&d, 1) == DIGI_IDLE && res.n == 1 && res.r[0].aux == 6, "re-initialised instance decodes");
        CHECK(ga_ok(&g) && ga_ok(&g2), "guards intact");
        ga_free(&g2);
    }

    /* a mode may ask for a larger stack: the same depth then fits */
    {
        struct digi_pmode big = tm_mode;
        big.stack_bytes = 2u * DIGI_STACK_BYTES;
        CHECK(digi_pdec_init_common(&d, &big, &c, a, TM_ARENA) == 0 && d.stack_bytes >= 2u * DIGI_STACK_BYTES - 128u, "mode with a 64 K stack (%u)", d.stack_bytes);
        tm.depth = over; tm.poll_bottom = 1; res.n = 0;
        CHECK(tm_go(&d, 1) == DIGI_IDLE && res.n == 1 && d.stats.stack_faults == 0, "deep recursion fits the larger stack");
        CHECK(d.stats.stack_peak > DIGI_STACK_BYTES && d.stats.stack_peak < d.stack_bytes, "peak %u", d.stats.stack_peak);
        big.stack_bytes = 1024u;
        CHECK(digi_pdec_init_common(&d, &big, &c, a, TM_ARENA) == DIGI_ERR_ARG, "absurd stack size refused");
    }

    /* overrun of the work area / of the mode state: guard words */
    for (int k = 0; k < 2; k++) {
        digi_pdec_init_common(&d, &tm_mode, &c, a, TM_ARENA);
        memset(&tm, 0, sizeof tm);
        tm.depth = 3; res.n = 0;
        if (k == 0) tm.work_over = 1 + (int)(((TM_WORK + 7u) & ~7u) - TM_WORK) * 0; else tm.priv_over = 5;
        if (k == 0) tm.work_over = 3;
        int rc = tm_go(&d, 100);
        CHECK(rc == DIGI_ERR_CORRUPT && d.stats.guard_faults == 1 && d.failed && res.n == 0, "%s overrun detected (rc %d, %d results)", k ? "state" : "work", rc, res.n);
        CHECK(digi_pdec_step(&d, 1) == DIGI_ERR_CORRUPT, "stays failed");
        CHECK(ga_ok(&g), "guards intact");
    }
    memset(&tm, 0, sizeof tm);

    /* mode tables that make no sense are refused */
    {
        struct digi_pmode bad = tm_mode;
        bad.run = 0;          CHECK(digi_pdec_init_common(&d, &bad, &c, a, TM_ARENA) == DIGI_ERR_ARG, "no run()");
        bad = tm_mode; bad.owner = 0;      CHECK(digi_pdec_init_common(&d, &bad, &c, a, TM_ARENA) == DIGI_ERR_ARG, "no owner");
        bad = tm_mode; bad.period_ms = 0;  CHECK(digi_pdec_init_common(&d, &bad, &c, a, TM_ARENA) == DIGI_ERR_ARG, "no period");
        bad = tm_mode; bad.capture_ms = 2000; CHECK(digi_pdec_init_common(&d, &bad, &c, a, TM_ARENA) == DIGI_ERR_ARG, "capture > period");
        bad = tm_mode; bad.work_bytes = 0xfffffff0u; CHECK(digi_pdec_init_common(&d, &bad, &c, a, TM_ARENA) == DIGI_ERR_ARENA, "huge work area does not wrap");
        bad = tm_mode; bad.slot_bytes = 0xfffffff0u; CHECK(digi_pdec_init_common(&d, &bad, &c, a, TM_ARENA) == DIGI_ERR_ARENA, "huge slot does not wrap");
        bad = tm_mode; bad.slot_bytes = 800;          /* slot smaller than the capture window (4000 samples): clipped */
        CHECK(digi_pdec_init_common(&d, &bad, &c, a, TM_ARENA) == 0, "small slot accepted");
        tm.depth = 1; res.n = 0;
        CHECK(tm_go(&d, 10) == DIGI_IDLE && res.n == 1 && d.stats.guard_faults == 0, "capture clipped to the slot");
    }
    /* API calls on an instance that was never initialised (zeroed) do nothing */
    {
        static int16_t x[16];
        memset(&d2, 0, sizeof d2);
        digi_pdec_feed(&d2, x, 16); digi_pdec_drop(&d2, 5); digi_pdec_set_time(&d2, 5); digi_pdec_flush(&d2); digi_pdec_abort(&d2);
        digi_pdec_feed(0, x, 16); digi_pdec_drop(0, 5); digi_pdec_set_time(0, 5); digi_pdec_flush(0); digi_pdec_abort(0);
        CHECK(digi_pdec_step(&d2, 1) == DIGI_IDLE && digi_pdec_step(0, 1) == DIGI_IDLE, "zeroed / null instance is inert");
        digi_pdec_init_common(&d, &tm_mode, &c, a, TM_ARENA);
        digi_pdec_feed(&d, 0, 100);
        CHECK(d.pos == 0, "feed(NULL) ignored");
    }
    CHECK(ga_ok(&g), "guards intact at the end");
    ga_free(&g);
#endif
}

/* ---- the real modes */
typedef int (*init_fn)(digi_pdec_t *, const digi_pcfg_t *, void *, uint32_t);
static const struct { const char *name; init_fn init; uint32_t amin, arec; int max_slots, rec_slots; double period_s; uint32_t t0_ms; } modes[] = {
    { "ft8",  digi_ft8_init,  DIGI_FT8_ARENA_MIN,  DIGI_FT8_ARENA_REC,  2, 2, 15.0,  0 },
    { "ft4",  digi_ft4_init,  DIGI_FT4_ARENA_MIN,  DIGI_FT4_ARENA_REC,  2, 2, 7.5,   0 },
    { "wspr", digi_wspr_init, DIGI_WSPR_ARENA_MIN, DIGI_WSPR_ARENA_REC, 1, 1, 120.0, 0 },
    { "jt4",  digi_jt4_init,  DIGI_JT4_ARENA_MIN,  DIGI_JT4_ARENA_REC,  2, 1, 60.0,  0 },
    { "pi4",  digi_pi4_init,  DIGI_PI4_ARENA_MIN,  DIGI_PI4_ARENA_REC,  2, 1, 60.0,  86400000u - 1000u },
};
#define NMODES ((int)(sizeof modes / sizeof modes[0]))

static void msg_of(char *out, int i)
{
    sprintf(out, "CQ SP%d%c%c%c JO%d%d", i % 10, 'A' + i % 26, 'A' + (i * 7 + 3) % 26, 'A' + (i * 11 + 5) % 26, (i * 3) % 10, (i * 7) % 10);
}

/* a busy period of mode m at 8 kS/s: many signals of mixed strength, carriers, noise.  first[]: text of signal 0 */
static int16_t *busy_scene(int m, uint64_t seed, uint32_t *n, char *first)
{
    th_scene_t s; th_rng_t r; digi_txmsg_t tx; char msg[40];
    th_seed(&r, seed);
    th_scene_init(&s, 8000, modes[m].period_s, 0, 1500.0);
    if (m == 0 || m == 1) {
        int ns = m == 0 ? 28 : 16;
        for (int i = 0; i < ns; i++) {
            msg_of(msg, i);
            if ((m == 0 ? digi_tx_ft8(&tx, msg) : digi_tx_ft4(&tx, msg)) != 0) { fprintf(stderr, "encode '%s'\n", msg); exit(2); }
            if (i == 0) strcpy(first, msg);
            th_scene_add(&s, &tx, 300.0 + (2600.0 / ns) * i + 20.0 * th_uniform(&r), 0.5 + (i ? th_uniform(&r) - 0.5 : 0.1), i ? -16.0 + 22.0 * th_uniform(&r) : -3.0);
        }
    } else if (m == 2) {
        for (int i = 0; i < 12; i++) {
            sprintf(msg, "SP%d%c%c%c JO%d%d %d", i % 10, 'A' + i, 'B' + i, 'C' + i, i % 10, (i * 3) % 10, 10 * (i % 4) + 20);
            if (digi_tx_wspr(&tx, msg) != 0) { fprintf(stderr, "encode '%s'\n", msg); exit(2); }
            if (i == 0) strcpy(first, msg);
            th_scene_add(&s, &tx, 1410.0 + 15.0 * i - 1.5 * tx.df_hz, 1.0 + (i ? 2.0 * th_uniform(&r) - 1.0 : 0.2), i ? -24.0 + 20.0 * th_uniform(&r) : -12.0);
        }
        th_scene_add_tone(&s, 1466.0, 300.0, 0, 120.0);
    } else if (m == 3) {
        for (int i = 0; i < 4; i++) {
            sprintf(msg, "SR%dLE%c JO8%d", i, 'G' + i, i);
            if (digi_tx_jt4(&tx, msg, 0) != 0) { fprintf(stderr, "encode '%s'\n", msg); exit(2); }
            if (i == 0) strcpy(first, msg);
            th_scene_add(&s, &tx, 700.0 + 180.0 * i, 1.0 + 0.2 * i, i ? -17.0 + 4.0 * i : -10.0);
        }
        for (int i = 0; i < 6; i++) th_scene_add_tone(&s, 620.0 + 133.0 * i, 200.0 + 150.0 * i, 0, 60.0);
    } else {
        if (digi_tx_pi4(&tx, "SR6LEG") != 0) exit(2);
        strcpy(first, "SR6LEG");
        th_scene_add(&s, &tx, 682.8125, 1.0 + 0.25, -10.0);       /* the scene starts 1 s before the minute */
        if (digi_tx_pi4(&tx, "OZ7IGY") != 0) exit(2);
        th_scene_add(&s, &tx, 682.8125 - 150.0, 1.0 - 0.3, -14.0);
        for (int i = 0; i < 8; i++) th_scene_add_tone(&s, 400.0 + 75.0 * i, 200.0 + 100.0 * i, 0, 60.0);
    }
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    *n = s.n;
    th_scene_free(&s);
    return x;
}

static uint32_t run8k(digi_pdec_t *d, const int16_t *x, uint32_t a, uint32_t b, uint32_t budget, int steps)
{
    uint32_t worked = 0;
    for (uint32_t i = a; i < b; i += 400u) {
        digi_pdec_feed(d, x + i, b - i < 400u ? b - i : 400u);
        for (int j = 0; j < steps; j++) if (digi_pdec_step(d, budget) == DIGI_BUSY) worked++; else break;
    }
    return worked;
}
static uint32_t finish(digi_pdec_t *d, uint32_t budget)
{
    uint32_t worked = 0;
    while (worked < 100000000u && digi_pdec_step(d, budget) == DIGI_BUSY) worked++;
    return worked;
}

#define WORK_FILL 0x5Au
static uint32_t work_high(const digi_pdec_t *d)
{
    const uint8_t *w = (const uint8_t *)d->work;
    uint32_t i = d->work_bytes;
    while (i > 0 && w[i - 1] == WORK_FILL) i--;
    return i;
}

static void t_arena(int only)
{
    for (int m = 0; m < NMODES; m++) {
        if (only >= 0 && only != m) continue;
        ga_t g; digi_pdec_t d;
        digi_pcfg_t c = { .on_result = th_collect, .user = &res };
        uint32_t big = 2u * modes[m].arec;
        uint8_t *a = ga_make(&g, big);
        /* what the mode really needs: need1 = one slot, need2 = all the slots the mode can use, needr = as _ARENA_REC.
         * The macros must be sufficient and at most 1/12 (8 %%) too large. */
        CHECK(modes[m].init(&d, &c, a, modes[m].amin) == 0 && d.nslots == 1, "%s: _ARENA_MIN gives one slot (%d)", modes[m].name, d.nslots);
        uint32_t need1 = d.stats.arena_used;
        CHECK(modes[m].init(&d, &c, a, big) == 0 && d.nslots == modes[m].max_slots, "%s: big arena, %d slot(s)", modes[m].name, d.nslots);
        uint32_t need2 = d.stats.arena_used, stack = d.stack_bytes, work = d.work_bytes;
        CHECK(modes[m].init(&d, &c, a, modes[m].arec) == 0 && d.nslots == modes[m].rec_slots, "%s: _ARENA_REC gives %d slot(s)", modes[m].name, d.nslots);
        uint32_t needr = d.stats.arena_used;
        CHECK(need1 <= modes[m].amin && modes[m].amin - need1 < modes[m].amin / 12u, "%s: _ARENA_MIN %u vs need %u", modes[m].name, modes[m].amin, need1);
        CHECK(needr <= modes[m].arec && modes[m].arec - needr < modes[m].arec / 12u, "%s: _ARENA_REC %u vs need %u", modes[m].name, modes[m].arec, needr);
        printf("ROB %-4s arena need: 1 slot %u, %d slots %u;  _ARENA_MIN %u (+%u), _ARENA_REC %u (%d slot%s, +%u)\n", modes[m].name, need1, modes[m].max_slots, need2,
               modes[m].amin, modes[m].amin - need1, modes[m].arec, modes[m].rec_slots, modes[m].rec_slots > 1 ? "s" : "", modes[m].arec - needr);
        ga_free(&g);

        /* every size class: below the need a clean refusal that writes nothing; at and above it the right slot count */
        a = ga_make(&g, big);
        int bad = 0, dirty = 0, tested = 0;
        for (uint32_t sz = 0; sz <= big; ) {
            int rc = modes[m].init(&d, &c, a, sz);
            tested++;
            if (sz < need1) { if (rc != DIGI_ERR_ARENA) bad++; if (!ga_untouched(&g)) { dirty++; memset(g.big, GA_FILL, GA_PRE + big + GA_POST); } }
            else {
                int want = sz >= need2 ? modes[m].max_slots : 1;
                if (rc != 0 || d.nslots != want || d.stats.arena_used > sz || (uint8_t *)d.arena_end > a + sz) bad++;
                if (!ga_ok(&g)) dirty++;
                for (uint32_t i = sz; i < big && i < sz + 64u; i++) if (a[i] != GA_FILL) { dirty++; break; }   /* nothing behind sz */
                memset(a, GA_FILL, d.stats.arena_used);
            }
            if (sz < 16u || (sz + 40u >= need1 && sz < need1 + 40u) || (sz + 40u >= need2 && sz < need2 + 40u)) sz++;
            else { uint32_t nx = sz + 4093u; if (sz < need1 && nx > need1 - 40u) nx = need1 - 40u; else if (sz < need2 - 40u && nx > need2 - 40u) nx = need2 - 40u; sz = nx; }
        }
        CHECK(bad == 0 && dirty == 0, "%s: %d arena sizes 0..%u: %d wrong results, %d stray writes", modes[m].name, tested, big, bad, dirty);
        for (uint32_t off = 1; off < 8; off++)
            CHECK(modes[m].init(&d, &c, a + off, big - 8u) == DIGI_ERR_ARENA && ga_untouched(&g), "%s: arena pointer + %u refused, nothing written", modes[m].name, off);
        CHECK(modes[m].init(&d, &c, 0, big) == DIGI_ERR_ARG, "%s: null arena", modes[m].name);
        ga_free(&g);

        /* a busy period decoded in an arena of exactly the need (one slot), big budget, and in _ARENA_REC with
         * the smallest budget (a yield at every poll point); the surroundings stay untouched */
        uint32_t n; char first[40];
        int16_t *x = busy_scene(m, 900 + (uint64_t)m, &n, first);
        for (int v = 0; v < 2; v++) {
            uint32_t sz = v ? modes[m].arec : need1;
            a = ga_make(&g, sz);
            res.n = 0;
            CHECK(modes[m].init(&d, &c, a, sz) == 0, "%s: init with %u bytes", modes[m].name, sz);
            memset(d.work, WORK_FILL, d.work_bytes);
            if (modes[m].t0_ms) digi_pdec_set_time(&d, modes[m].t0_ms);
            double t0 = th_now();
            uint32_t worked = run8k(&d, x, 0, n, v ? 1u : 100000u, v ? 4 : 0);
            digi_pdec_flush(&d);
            worked += finish(&d, v ? 1u : 100000u);
            int i = th_find(&res, first);
            CHECK(i >= 0, "%s (%s): strongest signal not decoded (%d results, rc %d)", modes[m].name, v ? "REC, budget 1" : "exact need", res.n, d.stats.last_rc);
            CHECK(ga_ok(&g), "%s: decode wrote outside its arena", modes[m].name);
            CHECK(d.stats.guard_faults == 0 && d.stats.stack_faults == 0 && d.stats.bad_results == 0 && !d.failed, "%s: faults %u/%u, repaired results %u", modes[m].name, d.stats.guard_faults, d.stats.stack_faults, d.stats.bad_results);
            CHECK(d.stats.stack_peak > 0 && d.stats.stack_peak <= d.stack_bytes / 2u, "%s: stack peak %u of %u", modes[m].name, d.stats.stack_peak, d.stack_bytes);
            int clean = 1;
            for (int k = 0; k < res.n; k++) {
                const digi_result_t *q = &res.r[k];
                if (!memchr(q->text, 0, sizeof q->text) || !isfinite(q->snr_db) || !isfinite(q->freq_hz) || !isfinite(q->dt_s) || !isfinite(q->drift_hz)) clean = 0;
            }
            CHECK(clean, "%s: results well formed", modes[m].name);
            printf("ROB %-4s %-9s arena %7u  need1 %7u need2 %7u  MIN %7u REC %7u  stack %5u peak %5u  work %6u high %6u  results %2d  steps %6u  host %.1f s\n",
                   modes[m].name, v ? "REC/b1" : "need/big", sz, need1, need2, modes[m].amin, modes[m].arec, stack, d.stats.stack_peak, work, work_high(&d), res.n, worked, th_now() - t0);
            ga_free(&g);
        }
        free(x);
    }
}

/* ---- degenerate captures: silence, a constant at full scale, a full-scale square wave (regressions of fuzz findings:
 * WSPR turned 0/0 into a symbol with an undefined float -> int conversion; visible in the sanitizer build) */
static void t_extremes(void)
{
    for (int m = 0; m < NMODES; m++) {
        uint32_t n = (uint32_t)(modes[m].period_s * 8000.0);
        int16_t *x = malloc(n * sizeof *x);
        uint8_t *a = aligned_alloc(64, (modes[m].amin + 63u) & ~63u);
        digi_pcfg_t c = { .on_result = th_collect, .user = &res };
        for (int v = 0; v < 3; v++) {
            digi_pdec_t d;
            for (uint32_t i = 0; i < n; i++) x[i] = v == 0 ? 0 : v == 1 ? 32767 : ((i / 3u) & 1u ? 32767 : -32768);
            res.n = 0;
            modes[m].init(&d, &c, a, modes[m].amin);
            run8k(&d, x, 0, n, 100, 1);
            digi_pdec_flush(&d);
            uint32_t w = finish(&d, 100000);
            CHECK(w < 100000000u && res.n == 0 && d.stats.periods >= 1 && !d.failed && d.stats.bad_results == 0 && d.stats.last_rc <= 0,
                  "%s, degenerate input %d: %d results, rc %d, repaired %u", modes[m].name, v, res.n, d.stats.last_rc, d.stats.bad_results);
        }
        free(a); free(x);
    }
}

/* ---- missing samples, clock steps (FT8: three periods, one signal each) */
#define T0 3600000u
static const char *msgs[3] = { "CQ SP6ABC JO81", "SP6ABC DL1XYZ -07", "DL1XYZ SP6ABC RR73" };
static int16_t *three_periods(uint32_t *n)
{
    th_scene_t s; th_rng_t r; digi_txmsg_t m;
    th_seed(&r, 4711);
    th_scene_init(&s, 8000, 45.0, 0, 1500.0);
    for (int k = 0; k < 3; k++) { digi_tx_ft8(&m, msgs[k]); th_scene_add(&s, &m, 1000.0 + 200.0 * k, 15.0 * k + 0.5 + 0.2, -8.0); }
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    *n = s.n;
    th_scene_free(&s);
    return x;
}
/* which of the three were decoded (bit mask); checks time stamp and dt of each */
static int got3(const char *what, uint32_t t_first)
{
    int mask = 0;
    for (int k = 0; k < 3; k++) {
        int i = th_find(&res, msgs[k]);
        if (i < 0) continue;
        mask |= 1 << k;
        CHECK(res.r[i].t_ms == (t_first + 15000u * (uint32_t)k) % 86400000u, "%s: period %d time stamp %u", what, k, res.r[i].t_ms);
        CHECK(fabs(res.r[i].dt_s - 0.2) < 0.05, "%s: period %d dt %.3f", what, k, res.r[i].dt_s);
    }
    return mask;
}

static void t_drop_time(void)
{
    static uint8_t arena[DIGI_FT8_ARENA_REC] __attribute__((aligned(8)));
    digi_pdec_t d; uint32_t n;
    digi_pcfg_t c = { .on_result = th_collect, .user = &res };
    int16_t *x = three_periods(&n);
    int mk;
#define START(t) do { res.n = 0; digi_ft8_init(&d, &c, arena, sizeof arena); digi_pdec_set_time(&d, (t)); } while (0)
#define FEED(a, b) run8k(&d, x, (a), (b), 50, 2)
#define END() finish(&d, 1000)

    START(T0); FEED(0, n); END();
    mk = got3("baseline", T0);
    CHECK(mk == 7 && d.stats.periods == 3 && d.stats.damaged_periods == 0 && d.stats.dropped_samples == 0 && d.stats.time_jumps == 0, "baseline: mask %d", mk);

    /* a short gap at several places of the first period: zero-filled, everything decodes, alignment kept */
    static const struct { uint32_t at, len; } gaps[] = { { 8000, 160 }, { 40000, 400 }, { 96000, 800 }, { 4400, 800 }, { 106000, 800 } };
    for (unsigned k = 0; k < sizeof gaps / sizeof gaps[0]; k++) {
        START(T0); FEED(0, gaps[k].at); digi_pdec_drop(&d, gaps[k].len); FEED(gaps[k].at + gaps[k].len, n); END();
        mk = got3("short gap", T0);
        CHECK(mk == 7 && d.stats.damaged_periods == 0 && d.stats.dropped_samples == gaps[k].len && d.stats.periods == 3, "gap of %u ms at %.2f s: mask %d, damaged %u", gaps[k].len / 8, gaps[k].at / 8000.0, mk, d.stats.damaged_periods);
    }
    /* the fill budget of a capture is capture / 32 (FT8: 456 ms), at least DIGI_PDEC_GAP_FILL_MS */
    START(T0);
    CHECK(d.gap_max == 14600u * 8u / 32u && d.gap_max >= DIGI_PDEC_GAP_FILL_MS * 8u, "FT8 fill budget %u samples", d.gap_max);
    /* three gaps of 150 ms: still within the budget of one capture; four: the capture is given up */
    for (int ng = 3; ng <= 4; ng++) {
        START(T0);
        uint32_t pos = 0;
        for (int k = 0; k < ng; k++) { FEED(pos, 16000u * (uint32_t)(k + 1)); digi_pdec_drop(&d, 1200); pos = 16000u * (uint32_t)(k + 1) + 1200u; }
        FEED(pos, n); END();
        mk = got3("several gaps", T0);
        CHECK(mk == (ng == 3 ? 7 : 6) && d.stats.damaged_periods == (ng == 3 ? 0u : 1u), "%d gaps of 150 ms: mask %d damaged %u", ng, mk, d.stats.damaged_periods);
    }
    /* a long gap: that period is counted damaged and not decoded, the next ones decode at the right time */
    START(T0); FEED(0, 40000); digi_pdec_drop(&d, 4000); FEED(44000, n); END();
    mk = got3("long gap", T0);
    CHECK(mk == 6 && d.stats.damaged_periods == 1 && d.stats.periods == 2 && d.stats.dropped_samples == 4000, "gap of 500 ms: mask %d damaged %u periods %u", mk, d.stats.damaged_periods, d.stats.periods);
    /* exactly the budget is filled, one sample more is long */
    START(T0); FEED(0, 40000); digi_pdec_drop(&d, 3650); FEED(43650, n); END();
    mk = got3("456 ms", T0);
    CHECK(mk == 7 && d.stats.damaged_periods == 0, "gap of 456.25 ms: mask %d damaged %u", mk, d.stats.damaged_periods);
    START(T0); FEED(0, 40000); digi_pdec_drop(&d, 3651); FEED(43651, n); END();
    mk = got3("457 ms", T0);
    CHECK(mk == 6 && d.stats.damaged_periods == 1, "gap of 456.4 ms: mask %d damaged %u", mk, d.stats.damaged_periods);
    /* a gap in the idle tail of the period (14.7 .. 14.9 s) costs nothing */
    START(T0); FEED(0, 117600); digi_pdec_drop(&d, 1600); FEED(119200, n); END();
    mk = got3("gap in the idle tail", T0);
    CHECK(mk == 7 && d.stats.damaged_periods == 0, "gap in the idle tail: mask %d damaged %u", mk, d.stats.damaged_periods);
    /* a gap across the period boundary (14.9 .. 15.05 s): the new capture starts with 50 ms of zeros */
    START(T0); FEED(0, 119200); digi_pdec_drop(&d, 1200); FEED(120400, n); END();
    mk = got3("gap across the boundary", T0);
    CHECK(mk == 7 && d.stats.damaged_periods == 0, "gap across the boundary: mask %d damaged %u", mk, d.stats.damaged_periods);
    /* 20 s missing from 1 s on: two periods damaged, the third decodes at the right place */
    START(T0); FEED(0, 8000); digi_pdec_drop(&d, 160000); FEED(168000, n); END();
    mk = got3("20 s gap", T0);
    CHECK(mk == 4 && d.stats.damaged_periods == 2, "20 s gap: mask %d damaged %u", mk, d.stats.damaged_periods);
    /* hours missing: bounded work, alignment kept (3 h + 1 s = a whole number of periods + 1 s) */
    START(T0); FEED(0, 8000); digi_pdec_drop(&d, 3u * 3600u * 8000u + 8000u * 14u); FEED(120000, n); END();
    mk = 0;
    for (int k = 1; k < 3; k++) { int i = th_find(&res, msgs[k]); if (i >= 0 && fabs(res.r[i].dt_s - 0.2) < 0.05 && res.r[i].t_ms == T0 + 3u * 3600000u + 15000u * (uint32_t)k) mk |= 1 << k; }
    CHECK(mk == 6 && d.pos == 0, "3 h gap: mask %d", mk);

    /* clock jitter is ignored, also across a period boundary (count at 14.99 s, clock at 15.005 s and back) */
    START(T0);
    FEED(0, 119920); digi_pdec_set_time(&d, T0 + 15005u);
    FEED(119920, 120080); digi_pdec_set_time(&d, T0 + 14970u);
    FEED(120080, 200000); digi_pdec_set_time(&d, T0 + 25000u + 49u); digi_pdec_set_time(&d, T0 + 25000u - 49u);
    FEED(200000, n); END();
    mk = got3("jitter", T0);
    CHECK(mk == 7 && d.stats.time_jumps == 0 && d.stats.damaged_periods == 0 && d.stats.periods == 3, "jitter: mask %d jumps %u damaged %u periods %u", mk, d.stats.time_jumps, d.stats.damaged_periods, d.stats.periods);
    /* a step of +80 ms in mid-capture: like a gap of 80 ms */
    START(T0); FEED(0, 40000); digi_pdec_set_time(&d, T0 + 5000u + 80u); FEED(40640, n); END();
    mk = got3("+80 ms", T0);
    CHECK(mk == 7 && d.stats.time_jumps == 1 && d.stats.damaged_periods == 0, "+80 ms step: mask %d jumps %u damaged %u", mk, d.stats.time_jumps, d.stats.damaged_periods);
    /* +3 s in mid-capture: capture given up, re-aligned */
    START(T0); FEED(0, 40000); digi_pdec_set_time(&d, T0 + 8000u); FEED(64000, n); END();
    mk = got3("+3 s", T0);
    CHECK(mk == 6 && d.stats.time_jumps == 1 && d.stats.damaged_periods == 1, "+3 s step: mask %d jumps %u damaged %u", mk, d.stats.time_jumps, d.stats.damaged_periods);
    /* the clock was 2 s fast and is corrected in mid-capture (step back) */
    START(T0 + 15000u); FEED(104000, 144000);          /* fed from true 13 s on, believed to be 15 s: a capture starts */
    digi_pdec_set_time(&d, T0 + 18000u); FEED(144000, n); END();
    mk = got3("-2 s", T0);
    CHECK(mk == 4 && d.stats.time_jumps == 1 && d.stats.damaged_periods == 1, "-2 s step: mask %d jumps %u damaged %u", mk, d.stats.time_jumps, d.stats.damaged_periods);
    /* a time setting in mid-period without a capture in progress damages nothing */
    START(T0 + 2000u); FEED(0, 40000); digi_pdec_set_time(&d, T0 + 5000u); FEED(40000, n); END();
    mk = got3("mid-period start", T0);
    CHECK(mk == 6 && d.stats.time_jumps == 1 && d.stats.damaged_periods == 0, "mid-period start: mask %d jumps %u damaged %u", mk, d.stats.time_jumps, d.stats.damaged_periods);
    /* a leap of minutes (+7 min) between two periods: nothing damaged, time stamps follow the new clock */
    START(T0); FEED(0, 119000); digi_pdec_set_time(&d, T0 + 420000u + 14875u); FEED(119000, n); END();
    {
        int i0 = th_find(&res, msgs[0]), i1 = th_find(&res, msgs[1]), i2 = th_find(&res, msgs[2]);
        CHECK(i0 >= 0 && i1 >= 0 && i2 >= 0 && d.stats.damaged_periods == 0 && d.stats.time_jumps == 1, "+7 min between captures: all decoded, damaged %u", d.stats.damaged_periods);
        if (i0 >= 0 && i1 >= 0 && i2 >= 0)
            CHECK(res.r[i0].t_ms == T0 && res.r[i1].t_ms == T0 + 420000u + 15000u && res.r[i2].t_ms == T0 + 420000u + 30000u, "+7 min: time stamps %u %u %u", res.r[i0].t_ms, res.r[i1].t_ms, res.r[i2].t_ms);
    }
    /* midnight */
    START(86400000u - 15000u); FEED(0, n); END();
    mk = got3("midnight", 86400000u - 15000u);
    CHECK(mk == 7 && th_find(&res, msgs[1]) >= 0 && res.r[th_find(&res, msgs[1])].t_ms == 0, "midnight wrap: mask %d", mk);
    START(86400000u - 15000u); FEED(0, 120000 - 80); digi_pdec_set_time(&d, 3u); FEED(120000 - 80, n); END();      /* jitter across midnight */
    mk = got3("midnight jitter", 86400000u - 15000u);
    CHECK(mk == 7 && d.stats.time_jumps == 0, "jitter across midnight: mask %d jumps %u", mk, d.stats.time_jumps);
    START(T0); digi_pdec_set_time(&d, T0 + 86400000u * 3u); FEED(0, n); END();                                 /* values above 24 h are taken modulo */
    CHECK(got3("modulo", T0) == 7 && d.stats.time_jumps == 0, "utc modulo 24 h");
    /* a clock step while a decode runs: its results keep the time of the captured period */
    START(T0);
    digi_pdec_feed(&d, x, 120000);
    CHECK(digi_pdec_step(&d, 1) == DIGI_BUSY, "decode of period 0 running");
    digi_pdec_set_time(&d, T0 + 3600000u + 15000u);
    END();
    CHECK(res.n == 1 && th_find(&res, msgs[0]) == 0 && res.r[0].t_ms == T0, "step during a decode: time stamp %u", res.n ? res.r[0].t_ms : 0);
    digi_pdec_feed(&d, x + 120000, 120000); END();
    CHECK(res.n == 2 && res.r[1].t_ms == T0 + 3600000u + 15000u, "next period has the new time (%u)", res.n > 1 ? res.r[1].t_ms : 0);
    /* the first time setting arrives 60 ms after a period boundary: that period is still captured */
    res.n = 0; digi_ft8_init(&d, &c, arena, sizeof arena);
    digi_pdec_set_time(&d, T0 + 60u); FEED(480, n); END();
    mk = got3("late start", T0);
    CHECK(mk == 7 && d.stats.periods == 3, "time set 60 ms into a period: mask %d", mk);
    /* more than a period in one feed() call: with two slots the last two periods are decoded, one is counted skipped */
    START(T0); digi_pdec_feed(&d, x, n); END();
    mk = got3("one big feed", T0);
    CHECK(mk == 6 && d.stats.skipped == 1 && d.stats.periods == 3, "45 s in one feed: mask %d skipped %u", mk, d.stats.skipped);
    /* garbage search ranges never make init fail: NaN / inf / reversed -> defaults, the rest is clamped */
    {
        static const float lo[] = { NAN, INFINITY, -INFINITY, 3000.0f, -500.0f, 1e30f, 0.0f, 100.0f };
        static const float hi[] = { NAN, 100.0f, INFINITY, 200.0f, 1e30f, -1e30f, NAN, 100.0f };
        int ok = 1;
        for (unsigned k = 0; k < sizeof lo / sizeof lo[0]; k++) {
            digi_pcfg_t cc = { .f_lo = lo[k], .f_hi = hi[k], .on_result = th_collect, .user = &res };
            if (digi_ft8_init(&d, &cc, arena, sizeof arena) != 0 || !(d.cfg.f_lo >= 0.0f && d.cfg.f_hi <= 4000.0f && d.cfg.f_hi > d.cfg.f_lo)) ok = 0;
        }
        CHECK(ok, "garbage f_lo / f_hi sanitised");
        digi_pcfg_t cc = { .f_lo = 1000.0f, .f_hi = 1010.0f, .on_result = th_collect, .user = &res };          /* too narrow for FT8: decode error, no crash */
        res.n = 0;
        digi_ft8_init(&d, &cc, arena, sizeof arena); digi_pdec_feed(&d, x, 120000); END();
        CHECK(res.n == 0 && d.stats.last_rc < 0 && !d.failed, "too narrow range: decoder error %d", d.stats.last_rc);
    }
    free(x);
}

/* WSPR goes through the capture hook (down-converter): gaps there too */
static void t_drop_wspr(void)
{
    static uint8_t arena[DIGI_WSPR_ARENA_MIN] __attribute__((aligned(8)));
    digi_pdec_t d; digi_txmsg_t m; th_scene_t s; th_rng_t r;
    digi_pcfg_t c = { .on_result = th_collect, .user = &res };
    th_seed(&r, 77);
    th_scene_init(&s, 8000, 240.0, 0, 1500.0);
    digi_tx_wspr(&m, "SP6ABC JO81 30");
    th_scene_add(&s, &m, 1520.0 - 1.5 * m.df_hz, 1.0 + 0.4, -16.0);
    th_scene_add(&s, &m, 1480.0 - 1.5 * m.df_hz, 120.0 + 1.0 - 0.3, -16.0);
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    for (int v = 0; v < 3; v++) {
        uint32_t gap = v == 0 ? 640u : v == 1 ? 24000u : 40000u;   /* 80 ms / 3 s (filled: the budget is 116 s / 32 = 3.6 s) / 5 s, 30 s into the first period */
        res.n = 0;
        digi_wspr_init(&d, &c, arena, sizeof arena);
        digi_pdec_set_time(&d, 0);
        run8k(&d, x, 0, 240000, 100, 2); digi_pdec_drop(&d, gap); run8k(&d, x, 240000 + gap, s.n, 100, 2);
        digi_pdec_flush(&d); finish(&d, 1000);
        int n1 = 0, n2 = 0;
        for (int i = 0; i < res.n; i++) {
            if (strcmp(res.r[i].text, "SP6ABC JO81 30")) continue;
            if (res.r[i].t_ms == 0 && fabs(res.r[i].freq_hz - 1520.0) < 1.0) n1++;
            if (res.r[i].t_ms == 120000 && fabs(res.r[i].freq_hz - 1480.0) < 1.0 && fabs(res.r[i].dt_s + 0.3) < 0.1) n2++;
        }
        CHECK(n1 == (v == 2 ? 0 : 1) && n2 == 1 && d.stats.damaged_periods == (v == 2 ? 1u : 0u), "wspr, gap %u ms: period 0 %d, period 1 %d, damaged %u", gap / 8, n1, n2, d.stats.damaged_periods);
    }
    free(x); th_scene_free(&s);
}

/* ---- decode probability with one gap inside the signal */
static int sens(int argc, char **argv)
{
    if (argc < 7) { fprintf(stderr, "usage: test_robust sens <ft8|ft4> <gap_ms> <snr_db> <seed0> <trials>\n"); return 2; }
    int ft4 = !strcmp(argv[2], "ft4");
    uint32_t gap = (uint32_t)atoi(argv[3]) * 8u;
    double snr = atof(argv[4]);
    uint64_t seed0 = strtoull(argv[5], 0, 10);
    int trials = atoi(argv[6]), ok = 0, dmg = 0;
    uint32_t asz = ft4 ? DIGI_FT4_ARENA_MIN : DIGI_FT8_ARENA_MIN;
    uint8_t *arena = aligned_alloc(64, (asz + 63u) & ~63u);
    double per = ft4 ? 7.5 : 15.0, len = ft4 ? 4.48 : 12.64;      /* signal length without the ramps */
    digi_pcfg_t c = { .on_result = th_collect, .user = &res };
    for (int t = 0; t < trials; t++) {
        digi_pdec_t d; digi_txmsg_t m; th_scene_t s; th_rng_t r;
        th_seed(&r, seed0 + (uint64_t)t);
        th_scene_init(&s, 8000, per, 0, 1500.0);
        if (ft4) digi_tx_ft4(&m, "CQ SP6ABC JO81"); else digi_tx_ft8(&m, "CQ SP6ABC JO81");
        double f = 500.0 + 2000.0 * th_uniform(&r), dt = 0.6 * th_uniform(&r) - 0.3;
        th_scene_add(&s, &m, f, 0.5 + dt, snr);
        th_scene_noise(&s, &r);
        int16_t *x = th_scene_s16(&s, 0);
        /* the gap lies fully inside the signal, uniformly */
        uint32_t at = (uint32_t)((0.5 + dt + th_uniform(&r) * (len - gap / 8000.0)) * 8000.0);
        res.n = 0;
        if (ft4) digi_ft4_init(&d, &c, arena, asz); else digi_ft8_init(&d, &c, arena, asz);
        digi_pdec_feed(&d, x, at);
        if (gap && gap <= d.gap_max) digi_pdec_drop(&d, gap);
        else if (gap) { memset(x + at, 0, gap * sizeof *x); digi_pdec_feed(&d, x + at, gap); }   /* what a larger fill limit would give */
        digi_pdec_feed(&d, x + at + gap, s.n - at - gap);
        digi_pdec_flush(&d);
        finish(&d, 1000000);
        if (th_find(&res, "CQ SP6ABC JO81") >= 0) ok++;
        dmg += (int)d.stats.damaged_periods;
        free(x); th_scene_free(&s);
    }
    printf("SENS %s gap_ms %u snr %.1f seed0 %llu trials %d decoded %d damaged %d\n", ft4 ? "ft4" : "ft8", gap / 8, snr, (unsigned long long)seed0, trials, ok, dmg);
    free(arena);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "sens")) return sens(argc, argv);
    int only = -1;
    if (argc > 2 && !strcmp(argv[1], "arena")) { for (int m = 0; m < NMODES; m++) if (!strcmp(argv[2], modes[m].name)) only = m; t_arena(only); return th_summary("test_robust"); }
    t_stack();
    t_extremes();
    t_drop_time();
    t_drop_wspr();
    t_arena(-1);
    return th_summary("test_robust");
}
