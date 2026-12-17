/* SPDX-License-Identifier: MIT
 * digi_pdec.c - period-decoder engine: capture slots, the resumable decode task, result delivery.
 *
 * The owner's decoders decode one captured period in one call and poll a should_abort() hook every few ms.
 * Here each instance runs that call on a private stack in its arena; the hook (digi_pdec_poll) switches back
 * to the caller of step() when the budget is used up and step() switches in again next time.
 *
 * Arena layout (low -> high), see DESIGN.md "Robustness":
 *     work | guard A | capture slot(s) | canary | private stack | results | mode state | guard B
 * The stack grows down: an overflow runs into the canary and then into the capture slots (sample data, at least
 * one slot = 100 KB or more for every real mode), never out of the arena unless a single frame is larger than
 * that.  The canary is checked at every poll point, after every yield and at the decode end; the two guard words
 * are checked at the decode end.  A damaged canary / guard abandons the decode and fails the instance
 * (step() returns DIGI_ERR_STACK / DIGI_ERR_CORRUPT until the next init).
 */
#include "digi_priv.h"

#if !defined(DIGI_NO_CORO) && (defined(__x86_64__) || (defined(__arm__) && !defined(__thumb__)))
#define DIGI_CORO 1
#else
#define DIGI_CORO 0
#endif

#define CANARY_BYTES 64u
#define GUARD_BYTES  8u
#define STACK_OVERHEAD (CANARY_BYTES + 2u * GUARD_BYTES)     /* taken out of the mode's stack budget */
#define STACK_FILL   0xA5u
#define CANARY_WORD  0xC5A96E3Du
#define GUARD_WORD   0x9D2C5681u
#define GAP_FILL_N   (DIGI_PDEC_GAP_FILL_MS * (DIGI_FS / 1000u))
#define JITTER_N     (DIGI_PDEC_TIME_TOL_MS * (DIGI_FS / 1000u))
#define DAY_MS       86400000u
#define DAY_N        (DAY_MS * (DIGI_FS / 1000u))            /* 691 200 000: fits 32 bits */

static uint32_t (*g_now)(void);
static digi_pdec_t *g_cur;                           /* instance whose decode task is executing */

void digi_set_clock(uint32_t (*now_us)(void)) { g_now = now_us; }

void digi_strlcpy(char *d, const char *s, uint32_t cap)
{
    uint32_t i = 0;
    if (!cap) return;
    for (; i + 1 < cap && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

/* --------------------------------------------------------------------------- AddressSanitizer (host tests only) */
#if defined(__SANITIZE_ADDRESS__) && DIGI_CORO
#include <sanitizer/asan_interface.h>
#include <sanitizer/common_interface_defs.h>
/* ASan must be told about the stack switches (fiber annotations) and about frames that never return (a decode
 * abandoned or an instance re-initialised in mid-decode leaves poisoned red zones in the arena). */
#define ASAN_NFIB 16
static struct asan_fib { digi_pdec_t *d; void *fake_main, *fake_co; const void *main_bottom; size_t main_size; void *stk; size_t stk_n; } asan_fib[ASAN_NFIB];
static struct asan_fib *asan_get(digi_pdec_t *d)
{
    struct asan_fib *f = 0;
    for (int i = 0; i < ASAN_NFIB; i++) { if (asan_fib[i].d == d) return &asan_fib[i]; if (!f && !asan_fib[i].d) f = &asan_fib[i]; }
    if (!f) f = &asan_fib[0];
    f->d = d; f->fake_main = f->fake_co = 0; f->main_bottom = 0; f->main_size = 0;
    f->stk = d->stack; f->stk_n = d->stack_bytes;
    return f;
}
/* the task of d is gone (finished, abandoned, or d is being initialised again): forget it, clear its red zones */
static void asan_drop(digi_pdec_t *d)
{
    for (int i = 0; i < ASAN_NFIB; i++)
        if (asan_fib[i].d == d) { ASAN_UNPOISON_MEMORY_REGION(asan_fib[i].stk, asan_fib[i].stk_n); asan_fib[i].d = 0; }
}
#define ASAN_UNPOISON(p, n)   ASAN_UNPOISON_MEMORY_REGION((p), (n))
#define ASAN_TO_CORO(d)       do { struct asan_fib *f_ = asan_get(d); __sanitizer_start_switch_fiber(&f_->fake_main, (d)->stack, (d)->stack_bytes); } while (0)
#define ASAN_BACK_IN_MAIN(d)  do { struct asan_fib *f_ = asan_get(d); __sanitizer_finish_switch_fiber(f_->fake_main, 0, 0); } while (0)
#define ASAN_IN_CORO(d)       do { struct asan_fib *f_ = asan_get(d); __sanitizer_finish_switch_fiber(f_->fake_co, &f_->main_bottom, &f_->main_size); } while (0)
#define ASAN_TO_MAIN(d, last) do { struct asan_fib *f_ = asan_get(d); __sanitizer_start_switch_fiber((last) ? 0 : &f_->fake_co, f_->main_bottom, f_->main_size); } while (0)
#define ASAN_DROP(d)          asan_drop(d)
#define NO_ASAN __attribute__((no_sanitize_address))
#else
#define ASAN_UNPOISON(p, n)   ((void)0)
#define ASAN_TO_CORO(d)       ((void)0)
#define ASAN_BACK_IN_MAIN(d)  ((void)0)
#define ASAN_IN_CORO(d)       ((void)0)
#define ASAN_TO_MAIN(d, last) ((void)0)
#define ASAN_DROP(d)          ((void)0)
#define NO_ASAN
#endif

/* ------------------------------------------------------------------------------------------ context switch */
#if DIGI_CORO
void digi_ctx_switch(void **save_sp, void *new_sp);
void digi_ctx_boot(void);
void digi_ctx_entry(digi_pdec_t *d);
#if defined(__x86_64__)
__asm__(
    ".pushsection .text\n"
    ".globl digi_ctx_switch\n.type digi_ctx_switch,@function\n"
    "digi_ctx_switch:\n"
    "  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
    "  movq %rsp, (%rdi)\n  movq %rsi, %rsp\n"
    "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n  ret\n"
    ".size digi_ctx_switch, .-digi_ctx_switch\n"
    ".globl digi_ctx_boot\n.type digi_ctx_boot,@function\n"
    "digi_ctx_boot:\n  movq %r12, %rdi\n  call digi_ctx_entry\n  ud2\n"
    ".size digi_ctx_boot, .-digi_ctx_boot\n"
    ".popsection\n");
#define CTX_FRAME_WORDS 7                            /* r15 r14 r13 r12 rbx rbp ret */
#define CTX_ARG_WORD    3
#define CTX_ALIGN       16u
#else   /* ARM state, AAPCS: r4-r11, lr and (with an FPU) d8-d15 are callee-saved */
#ifdef __ARM_FP
#define CTX_VPUSH "  vpush {d8-d15}\n"
#define CTX_VPOP  "  vpop {d8-d15}\n"
#define CTX_FPWORDS 16
#else
#define CTX_VPUSH
#define CTX_VPOP
#define CTX_FPWORDS 0
#endif
__asm__(
    ".pushsection .text\n.syntax unified\n.arm\n.align 2\n"
    ".global digi_ctx_switch\n.type digi_ctx_switch,%function\n"
    "digi_ctx_switch:\n"
    "  push {r4-r11, lr}\n" CTX_VPUSH
    "  str sp, [r0]\n  mov sp, r1\n"
    CTX_VPOP "  pop {r4-r11, pc}\n"
    ".size digi_ctx_switch, .-digi_ctx_switch\n"
    ".global digi_ctx_boot\n.type digi_ctx_boot,%function\n"
    "digi_ctx_boot:\n  mov r0, r4\n  bl digi_ctx_entry\n  b .\n"
    ".size digi_ctx_boot, .-digi_ctx_boot\n"
    ".popsection\n");
#define CTX_FRAME_WORDS (CTX_FPWORDS + 9)            /* [d8-d15] r4..r11 lr */
#define CTX_ARG_WORD    CTX_FPWORDS
#define CTX_ALIGN       8u
#endif

__attribute__((used)) void digi_ctx_entry(digi_pdec_t *d)
{
    ASAN_IN_CORO(d);
    d->stats.last_rc = d->pm->run(d);
    d->co_state = 2;
    ASAN_TO_MAIN(d, 1);
    digi_ctx_switch(&d->co_sp, d->main_sp);          /* never resumed */
    for (;;) { }
}

static void co_start(digi_pdec_t *d)
{
    uintptr_t top = ((uintptr_t)d->stack + d->stack_bytes) & ~(uintptr_t)(CTX_ALIGN - 1u);
    uintptr_t *f = (uintptr_t *)top - CTX_FRAME_WORDS;
    ASAN_UNPOISON(d->stack, d->stack_bytes);
    for (int i = 0; i < CTX_FRAME_WORDS; i++) f[i] = 0;
    f[CTX_ARG_WORD] = (uintptr_t)d;
    f[CTX_FRAME_WORDS - 1] = (uintptr_t)&digi_ctx_boot;
    d->co_sp = f;
}
#endif

/* ----------------------------------------------------------------------------------------- stack / arena guard */
static uint8_t *canary_of(const digi_pdec_t *d) { return (uint8_t *)d->stack - CANARY_BYTES; }

static void put_word(uint8_t *p, uint32_t w) { p[0] = (uint8_t)w; p[1] = (uint8_t)(w >> 8); p[2] = (uint8_t)(w >> 16); p[3] = (uint8_t)(w >> 24); }
static int is_word(const uint8_t *p, uint32_t w)
{
    return p[0] == (uint8_t)w && p[1] == (uint8_t)(w >> 8) && p[2] == (uint8_t)(w >> 16) && p[3] == (uint8_t)(w >> 24);
}

NO_ASAN static int canary_ok(const digi_pdec_t *d)
{
    const uint8_t *c = canary_of(d);
    for (uint32_t i = 0; i < CANARY_BYTES; i += 4) if (!is_word(c + i, CANARY_WORD ^ i)) return 0;
    return 1;
}

static int guards_ok(const digi_pdec_t *d)
{
    const uint8_t *a = (const uint8_t *)d->work + d->work_bytes;                     /* guard A: behind the work area */
    const uint8_t *b = (const uint8_t *)d->arena_end - GUARD_BYTES;                  /* guard B: behind the mode state */
    return is_word(a, GUARD_WORD) && is_word(a + 4, ~GUARD_WORD) && is_word(b, GUARD_WORD) && is_word(b + 4, ~GUARD_WORD);
}

/* bytes of the private stack used: exact = scan every byte; else probe every 32nd byte (cheap, while a decode runs) */
NO_ASAN static uint32_t stack_used(const digi_pdec_t *d, int exact)
{
    const uint8_t *s = (const uint8_t *)d->stack;
    uint32_t i = 0;
    if (!exact) {
        while (i + 32u <= d->stack_bytes && s[i] == STACK_FILL) i += 32u;
        i = i >= 32u ? i - 32u : 0u;                         /* the first touched byte is in the last stride */
    }
    while (i < d->stack_bytes && s[i] == STACK_FILL) i++;
    return d->stack_bytes - i;
}

static void stack_note(digi_pdec_t *d, int exact)
{
    uint32_t u = stack_used(d, exact);
    if (u > d->stats.stack_peak) d->stats.stack_peak = u;
}

int digi_pdec_poll(void)
{
    digi_pdec_t *d = g_cur;
    if (!d) return 0;
    d->stats.last_polls++;
#if DIGI_CORO
    if (!canary_ok(d)) {                                 /* stack overflow: leave this stack at once, for good */
        d->co_state = 3;
        ASAN_TO_MAIN(d, 1);
        digi_ctx_switch(&d->co_sp, d->main_sp);
        for (;;) { }
    }
    if (d->abort_req) return 1;
    if (g_now) { if ((uint32_t)(g_now() - d->t0) < d->budget) return 0; }
    else if (++d->used < d->budget) return 0;
    ASAN_TO_MAIN(d, 0);
    digi_ctx_switch(&d->co_sp, d->main_sp);          /* back to step(); returns here on the next step() */
    ASAN_IN_CORO(d);
    return d->abort_req;
#else
    return d->abort_req;
#endif
}

/* ------------------------------------------------------------------------------------------------- set-up */
static uintptr_t al8(uintptr_t p) { return (p + 7u) & ~(uintptr_t)7u; }

static float band_edge(float f)                         /* garbage (NaN, inf, negative, beyond Nyquist) -> 0 .. fs/2 */
{
    if (!(f > 0.0f)) return 0.0f;
    if (!(f < 0.5f * (float)DIGI_FS)) return 0.5f * (float)DIGI_FS;
    return f;
}

int digi_pdec_init_common(digi_pdec_t *d, const struct digi_pmode *pm, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    if (!d || !pm || !arena || !pm->run || !pm->owner || !pm->period_ms || pm->capture_ms > pm->period_ms) return DIGI_ERR_ARG;
    if ((uintptr_t)arena & 7u) return DIGI_ERR_ARENA;
    uint32_t stack_total = pm->stack_bytes ? pm->stack_bytes : DIGI_STACK_BYTES;
    stack_total &= ~7u;
    if (stack_total < 4096u || stack_total > (1u << 24)) return DIGI_ERR_ARG;
    uint32_t res_b = (uint32_t)al8(DIGI_PRES_MAX * sizeof(digi_result_t)), priv_b = (uint32_t)al8(pm->priv_bytes);
    uint32_t work_b = (uint32_t)al8(pm->work_bytes), slot_b = (uint32_t)al8(pm->slot_bytes);
    if (slot_b < 8u) slot_b = 8u;
    /* 64-bit sums: a huge size in a mode table must not wrap */
    uint64_t fixed = (uint64_t)stack_total + res_b + priv_b + work_b;      /* canary and guards are inside stack_total */
    if ((uint64_t)arena_bytes < fixed + slot_b) return DIGI_ERR_ARENA;     /* nothing has been written so far */
    uint32_t ns = (uint32_t)(((uint64_t)arena_bytes - fixed) / slot_b);
    if (ns > pm->max_slots) ns = pm->max_slots;
    if (ns > DIGI_PSLOTS_MAX) ns = DIGI_PSLOTS_MAX;
    if (ns == 0) return DIGI_ERR_ARG;                                      /* max_slots = 0 in the mode table */

    if (*pm->owner == d) *pm->owner = 0;                 /* re-init of an instance that was decoding: give the mode lock back */
    if (g_cur == d) g_cur = 0;
    ASAN_DROP(d);
    {   uint8_t *z = (uint8_t *)d; for (uint32_t i = 0; i < sizeof *d; i++) z[i] = 0; }
    d->pm = pm;
    if (cfg) d->cfg = *cfg;
    /* search range: never rejected.  NaN / inf / negative / above 4 kHz are clamped to 0 .. 4000 Hz; an empty or
     * reversed range selects the default of the mode; a range too narrow for the mode makes the decodes return
     * the decoder's argument error (stats.last_rc) without results. */
    d->cfg.f_lo = band_edge(d->cfg.f_lo); d->cfg.f_hi = band_edge(d->cfg.f_hi);
    if (!(d->cfg.f_hi > d->cfg.f_lo)) { d->cfg.f_lo = pm->f_lo; d->cfg.f_hi = pm->f_hi; }
    d->period_n = pm->period_ms * (DIGI_FS / 1000u);
    d->capture_n = pm->capture_ms * (DIGI_FS / 1000u);
    d->gap_max = d->capture_n / DIGI_PDEC_GAP_FILL_DIV;                    /* about 3 % of the signal: cost <= 0.2 dB measured */
    if (d->gap_max < GAP_FILL_N) d->gap_max = GAP_FILL_N;

    uintptr_t p = (uintptr_t)arena;
    uint8_t *ga, *gb, *can;
    ASAN_UNPOISON(arena, (size_t)(fixed + (uint64_t)ns * slot_b));
    d->work = (void *)p; d->work_bytes = work_b;                    p += work_b;
    ga = (uint8_t *)p;                                              p += GUARD_BYTES;
    for (uint32_t i = 0; i < ns; i++) {
        d->slot[i].buf = (int16_t *)p; d->slot[i].state = PS_EMPTY; p += slot_b;
    }
    d->nslots = (uint8_t)ns;
    can = (uint8_t *)p;                                             p += CANARY_BYTES;
    d->stack = (void *)p; d->stack_bytes = stack_total - STACK_OVERHEAD; p += d->stack_bytes;
    d->res = (digi_result_t *)p;                                    p += res_b;
    d->priv = (void *)p;                                            p += priv_b;
    gb = (uint8_t *)p;                                              p += GUARD_BYTES;
    d->arena_end = (void *)p;
    d->stats.arena_used = (uint32_t)(p - (uintptr_t)arena);
    for (uint32_t i = 0; i < CANARY_BYTES; i += 4) put_word(can + i, CANARY_WORD ^ i);
    put_word(ga, GUARD_WORD); put_word(ga + 4, ~GUARD_WORD);
    put_word(gb, GUARD_WORD); put_word(gb + 4, ~GUARD_WORD);
    {   uint8_t *s = (uint8_t *)d->stack; for (uint32_t i = 0; i < d->stack_bytes; i++) s[i] = STACK_FILL; }
    {   uint8_t *s = (uint8_t *)d->priv; for (uint32_t i = 0; i < priv_b; i++) s[i] = 0; }
    d->fill = d->run = PD_NONE;
    if (pm->priv_init) pm->priv_init(d);
    return 0;
}

/* ------------------------------------------------------------------------------------------------ capture */
static void period_begin(digi_pdec_t *d)
{
    int s = -1;
    d->gap_n = 0;
    for (int i = 0; i < d->nslots && s < 0; i++) if (d->slot[i].state == PS_EMPTY) s = i;
    if (s < 0) {                                         /* take the oldest slot that waits for a decode */
        for (int i = 0; i < d->nslots; i++)
            if (d->slot[i].state == PS_READY && (s < 0 || (int32_t)(d->slot[i].gen - d->slot[s].gen) < 0)) s = i;
        if (s >= 0) d->stats.skipped++;
    }
    if (s < 0) { d->stats.skipped++; d->fill = PD_NONE; return; }   /* every slot is being decoded */
    d->slot[s].state = PS_FILL; d->slot[s].n = 0; d->slot[s].gen = d->period_count; d->slot[s].t_ms = d->period_t_ms;
    d->fill = (uint8_t)s;
    if (d->pm->cap_begin) d->pm->cap_begin(d, s);
}

static void capture_end(digi_pdec_t *d)
{
    if (d->fill == PD_NONE) return;
    d->slot[d->fill].state = PS_READY;
    d->fill = PD_NONE;
    d->stats.periods++;
}

/* the capture in progress lost too much (gap, clock step): it is not decoded */
static void capture_damaged(digi_pdec_t *d)
{
    if (d->fill == PD_NONE) return;
    d->slot[d->fill].state = PS_EMPTY;
    d->fill = PD_NONE;
    d->stats.damaged_periods++;
}

static void period_next(digi_pdec_t *d)
{
    d->pos = 0; d->period_count++;
    d->period_t_ms = (d->period_t_ms + d->pm->period_ms) % DAY_MS;
}

/* position in the period at which a running decode that holds every slot is asked to stop (pm->abort_lead_ms);
 * 0 = no deadline */
static uint32_t deadline_pos(const digi_pdec_t *d)
{
    uint32_t lead = d->pm->abort_lead_ms, gap = d->period_n - d->capture_n;
    if (!lead || lead > 60000u) return 0;
    lead *= DIGI_FS / 1000u;
    if (lead > gap / 2u) lead = gap / 2u;
    return lead ? d->period_n - lead : 0;
}
static void deadline_check(digi_pdec_t *d)
{
    if (d->co_state != 1 || d->abort_req) return;
    for (int i = 0; i < d->nslots; i++) if (d->slot[i].state == PS_EMPTY) return;
    d->abort_req = 1;                                    /* the next poll returns 1; counted in stats.aborted */
}

/* x = NULL: n missing samples (zeros while the gap budget of the capture lasts, then the capture is given up) */
static void feed_core(digi_pdec_t *d, const int16_t *x, uint32_t n)
{
    static const int16_t zeros[64] = { 0 };
    const uint32_t dl = deadline_pos(d);
    while (n) {
        if (d->pos >= d->period_n) period_next(d);       /* cannot happen; keeps a damaged struct from running away */
        if (d->pos == 0) period_begin(d);
        uint32_t lim = d->pos < d->capture_n ? d->capture_n : d->period_n;
        if (dl && d->pos < dl && lim > dl) lim = dl;     /* stop at the deadline so that it is seen before the period ends */
        uint32_t k = lim - d->pos;
        if (k > n) k = n;
        if (d->pos < d->capture_n && d->fill != PD_NONE) {
            if (!x) {
                if (k > d->gap_max - d->gap_n) capture_damaged(d);
                else d->gap_n += k;
            }
            if (d->fill != PD_NONE) {
                uint32_t room = d->pm->cap_put ? k : (uint32_t)al8(d->pm->slot_bytes) / 2u - d->slot[d->fill].n;
                uint32_t c = k < room ? k : room;        /* a mode table whose slot is smaller than its window */
                if (d->pm->cap_put) {
                    if (x) d->pm->cap_put(d, d->fill, x, c);
                    else for (uint32_t i = 0; i < c; i += 64u) d->pm->cap_put(d, d->fill, zeros, c - i < 64u ? c - i : 64u);
                } else {
                    int16_t *b = d->slot[d->fill].buf + d->slot[d->fill].n;
                    if (x) for (uint32_t i = 0; i < c; i++) b[i] = x[i];
                    else for (uint32_t i = 0; i < c; i++) b[i] = 0;
                    d->slot[d->fill].n += c;
                }
            }
        }
        d->pos += k; n -= k;
        if (x) x += k;
        if (dl && d->pos >= dl && d->pos < d->period_n) deadline_check(d);
        if (d->pos == d->capture_n) capture_end(d);
        if (d->pos >= d->period_n) { capture_end(d); period_next(d); }
    }
}

void digi_pdec_feed(digi_pdec_t *d, const int16_t *x, uint32_t n)
{
    if (!d || !d->pm || d->failed || !x) return;
    feed_core(d, x, n);
}

void digi_pdec_drop(digi_pdec_t *d, uint32_t nsamples)
{
    if (!d || !d->pm || d->failed || !nsamples) return;
    d->stats.dropped_samples += nsamples;
    feed_core(d, 0, nsamples);
}

void digi_pdec_set_time(digi_pdec_t *d, uint32_t utc_ms_of_day)
{
    if (!d || !d->pm || d->failed) return;
    const struct digi_pmode *pm = d->pm;
    uint32_t u = utc_ms_of_day % DAY_MS;
    uint32_t p = (u + pm->pre_ms) % pm->period_ms;       /* ms into the capture period */
    uint32_t pos = p * (DIGI_FS / 1000u);
    uint32_t t = (u + DAY_MS + pm->pre_ms % DAY_MS - p) % DAY_MS;
    if (d->have_time) {
        /* signed distance clock - running sample count, on the circle of the day */
        uint32_t cur = (d->period_t_ms % DAY_MS) * (DIGI_FS / 1000u) + d->pos, now = t * (DIGI_FS / 1000u) + pos;
        uint32_t fw = (now + DAY_N - cur % DAY_N) % DAY_N;                 /* forward distance 0 .. DAY_N-1 */
        if (fw < JITTER_N || DAY_N - fw < JITTER_N) return;                /* clock jitter must not tear captures */
        d->stats.time_jumps++;
        if (fw <= d->gap_max) { feed_core(d, 0, fw); return; }             /* small step forward = a short gap */
    }
    capture_damaged(d);                                  /* a torn capture is not decoded */
    d->pos = pos; d->period_t_ms = t; d->have_time = 1;
    if (pos > 0 && pos <= d->gap_max && pos < d->capture_n) {              /* just after a boundary: capture this period, */
        d->pos = 0;                                                         /* its first samples are zeros */
        feed_core(d, 0, pos);
    }
}

void digi_pdec_flush(digi_pdec_t *d)
{
    if (!d || !d->pm || d->failed) return;
    capture_end(d);
    period_next(d);
}

/* --------------------------------------------------------------------------------------------- decoding */
static int pd_read(void *ctx, uint32_t start, float *out, uint32_t n)
{
    const digi_pdec_t *d = (const digi_pdec_t *)ctx;
    if (d->run >= d->nslots) return -1;
    uint32_t len = d->slot[d->run].n;
    if (start >= len) return 0;
    if (n > len - start) n = len - start;
    const int16_t *b = d->slot[d->run].buf + start;
    for (uint32_t i = 0; i < n; i++) out[i] = (float)b[i] * (1.0f / 32768.0f);   /* full scale = 1.0 (FT8 waterfall range) */
    return (int)n;
}

void digi_pdec_src(const digi_pdec_t *d, dsrc_t *src)
{
    src->ctx = (void *)(uintptr_t)d; src->read = pd_read;
    src->len = d->run < d->nslots ? d->slot[d->run].n : 0; src->fs = DIGI_FS;
}

void digi_pdec_release_slot(digi_pdec_t *d)
{
    if (d->run < d->nslots) { d->slot[d->run].state = PS_EMPTY; d->run = PD_DETACHED; }
}

digi_result_t *digi_pdec_new_result(digi_pdec_t *d)
{
    if (d->nres < 0 || d->nres >= DIGI_PRES_MAX) return 0;
    digi_result_t *r = &d->res[d->nres++];
    uint8_t *z = (uint8_t *)r;
    for (uint32_t i = 0; i < sizeof *r; i++) z[i] = 0;
    r->mode = d->pm->mode;
    r->t_ms = d->cur_t_ms;
    return r;
}

void digi_pdec_abort(digi_pdec_t *d) { if (d && d->pm && d->co_state == 1) d->abort_req = 1; }

/* text of a result as delivered: always terminated, printable ASCII only */
static int fix_float(float *v) { if (*v > -3.0e38f && *v < 3.0e38f) return 0; *v = 0.0f; return 1; }   /* NaN, inf */

/* a result as delivered: text terminated and printable ASCII, numbers finite.  Returns 1 if something was repaired
 * (that is a decoder bug; counted in stats.bad_results so that tests and the fuzzer see it). */
static int result_clean(digi_result_t *r)
{
    uint32_t i = 0;
    int bad = 0;
    for (; i + 1 < sizeof r->text && r->text[i]; i++) if ((uint8_t)r->text[i] < 0x20u || (uint8_t)r->text[i] > 0x7eu) { r->text[i] = '?'; bad = 1; }
    if (r->text[i]) bad = 1;                             /* not terminated */
    for (; i < sizeof r->text; i++) r->text[i] = 0;
    bad |= fix_float(&r->snr_db) | fix_float(&r->freq_hz) | fix_float(&r->dt_s) | fix_float(&r->drift_hz);
    return bad;
}

int digi_pdec_step(digi_pdec_t *d, uint32_t budget)
{
    if (!d || !d->pm) return DIGI_IDLE;
    if (d->failed) return d->failed == 1 ? DIGI_ERR_STACK : DIGI_ERR_CORRUPT;
    if (d->co_state == 0) {                              /* start the decode of the oldest waiting slot */
        int s = -1;
        for (int i = 0; i < d->nslots; i++)
            if (d->slot[i].state == PS_READY && (s < 0 || (int32_t)(d->slot[i].gen - d->slot[s].gen) < 0)) s = i;
        if (s < 0) return DIGI_IDLE;
        {   /* another instance of this mode decodes - unless the lock is stale: its holder was re-initialised as another
             * mode (or for good) in the middle of a decode (review finding) */
            digi_pdec_t *o = *d->pm->owner;
            if (o && o != d && !(o->pm && o->pm->owner == d->pm->owner && o->co_state == 1)) *d->pm->owner = 0;
            else if (o && o != d) return DIGI_BUSY;
        }
        *d->pm->owner = d;
        d->slot[s].state = PS_DECODING; d->run = (uint8_t)s;
        d->cur_t_ms = d->slot[s].t_ms;
        d->abort_req = 0; d->nres = 0;
        d->stats.last_polls = 0; d->stats.last_us = 0;
        d->co_state = 1;
#if DIGI_CORO
        co_start(d);
#endif
    }
    uint32_t t_start = g_now ? g_now() : 0;
    d->budget = budget ? budget : 1u; d->used = 0; d->t0 = t_start;
    g_cur = d;
#if DIGI_CORO
    ASAN_TO_CORO(d);
    digi_ctx_switch(&d->main_sp, d->co_sp);
    ASAN_BACK_IN_MAIN(d);
#else
    d->stats.last_rc = d->pm->run(d);
    d->co_state = 2;
#endif
    g_cur = 0;
    if (g_now) {
        uint32_t dt = g_now() - t_start;
        d->stats.last_us += dt;
        if (dt > d->stats.max_slice_us) d->stats.max_slice_us = dt;
    }
    {   /* guard: the canary after every slice, the arena guard words when the decode is over */
        int bad = 0;
#if DIGI_CORO
        if (d->co_state == 3 || !canary_ok(d)) bad = 1;
#endif
        if (!bad && d->co_state == 2 && !guards_ok(d)) bad = 2;
        if (bad) {
            /* the decode task is never resumed; nothing it produced is delivered.  The capture slots, the canary and
             * the guards may be damaged: the instance stays failed until it is initialised again. */
            ASAN_UNPOISON(d->stack, d->stack_bytes);
            ASAN_DROP(d);
            d->co_state = 0; d->nres = 0; d->run = PD_NONE; d->fill = PD_NONE;
            for (int i = 0; i < d->nslots; i++) d->slot[i].state = PS_EMPTY;
            if (*d->pm->owner == d) *d->pm->owner = 0;
            if (bad == 1) { d->stats.stack_faults++; d->stats.stack_peak = d->stack_bytes; d->stats.last_rc = DIGI_ERR_STACK; }
            else { d->stats.guard_faults++; d->stats.last_rc = DIGI_ERR_CORRUPT; }
            d->failed = (uint8_t)bad;
            return d->stats.last_rc;
        }
    }
    if (d->co_state != 2) { stack_note(d, 0); return DIGI_BUSY; }
    /* finished: release, deliver */
    ASAN_DROP(d);
    d->co_state = 0;
    if (d->run < d->nslots) d->slot[d->run].state = PS_EMPTY;
    d->run = PD_NONE;
    *d->pm->owner = 0;
    if (d->abort_req) d->stats.aborted++;
    stack_note(d, 1);
    {   /* the callback may re-initialise this instance: work on copies */
        int n = d->nres;
        digi_result_t *res = d->res;
        digi_result_fn fn = d->cfg.on_result;
        void *user = d->cfg.user;
        const struct digi_pmode *pm = d->pm;
        d->nres = 0;
        if (n > DIGI_PRES_MAX) n = DIGI_PRES_MAX;
        for (int i = 0; i < n; i++) {
            if (d->pm != pm || d->res != res) break;     /* re-initialised by the callback: res may be reused memory */
            int rep = result_clean(&res[i]);
            if (d->pm == pm && !d->failed) { d->stats.decoded++; d->stats.bad_results += (uint32_t)rep; }
            if (fn) fn(user, &res[i]);
        }
    }
    for (int i = 0; i < d->nslots; i++) if (d->slot[i].state == PS_READY) return DIGI_BUSY;
    return DIGI_IDLE;
}
