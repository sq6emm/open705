/* open705 product firmware - `fdv bench rade`: the RADE cost benchmark on the radio (docs/FREEDV_RADE.md "Benchmark on the radio").
 * Main loop only (from fdv_poll); softfp + NEON like the rest of main/firmware/fdv.
 *
 * Loads module RADEB (main/modules/radeb), gives it the decoder arena (as FreeDV takes it: the DIGI decoders and FreeDV are stopped
 * first), and runs its items one after the other: per item one untimed call, then N calls, ONE call per main-loop pass, each timed
 * with the CPU cycle counter (api_cycles, 384 MHz). Report (log + `fdv bench`): per item the average / longest call in cycles and
 * the share of the CPU it takes at its real-time rate; then the chains (V1 / V2, RX / TX) as sums of their items.
 * Nothing is keyed, nothing is sent to the IF-DSP; the bench stops when the transmitter is in use, FreeDV / a decoder starts, or
 * `fdv bench stop`. */
#include <stdint.h>
#include <string.h>
#include "fdv.h"
#include "api.h"
#include "mod.h"
#include "radeb_mod.h"
int  log_printf(const char *fmt, ...);                  /* rtcore/log.c */
int  snprintf_(char *b, int cap, const char *fmt, ...); /* main/bootloader/core/util.c */
int  tx_rx_busy(void);                                  /* rtcore/tx.c: the transmitter holds the RF path */
void dg_stop(void);
void dg_lf_stop(void);
extern uint8_t __dg_arena_start[], __dg_arena_end[];

#define CPU_HZ   384000000u
#define N_DEF    100u

enum { B_OFF, B_LOAD, B_OPEN, B_WARM, B_RUN, B_DONE };
static const struct radeb_exports *X;
static struct {
    uint8_t  state, item, int8, ni;                    /* ni: the items the module has (exports v2: nitems) */
    uint16_t warm;                                      /* untimed calls of the current item until it is ready */
    uint32_t n, k;
    uint64_t sum[RADEB_MAXITEMS];
    uint32_t max[RADEB_MAXITEMS], calls[RADEB_MAXITEMS], need[RADEB_MAXITEMS], used[RADEB_MAXITEMS], chk[RADEB_MAXITEMS], rate[RADEB_MAXITEMS], stk[RADEB_MAXITEMS], setup[RADEB_MAXITEMS];
    int8_t   rc[RADEB_MAXITEMS];                          /* 0 measured, -1 does not fit, -2 failed, 1 not run */
    char     why[64];
} B;

static void release(void) { if (X) { mod_put("RADEB"); X = 0; } }
__attribute__((section(".text.keep.fdvb_running"))) int fdvb_running(void) { return B.state != B_OFF && B.state != B_DONE; }   /* (kept: the tests call it) */
void fdvb_stop(const char *why)
{
    if (!fdvb_running()) return;
    release();
    B.state = B_DONE;
    snprintf_(B.why, sizeof B.why, "stopped: %s", why);
    log_printf("fdv bench: %s", B.why);
}
void fdvb_fault(void)                                   /* a fault inside the module (fdv_poll_guarded -> fdv_fault): this item failed */
{
    if (!fdvb_running()) return;
    X = 0;                                              /* (the manager drops a faulted module; no put) */
    if (B.item < B.ni) B.rc[B.item] = -2;
    B.state = B_DONE;
    snprintf_(B.why, sizeof B.why, "stopped: fault in item %u", B.item);
}

static uint32_t avg(int i) { return B.calls[i] ? (uint32_t)(B.sum[i] / B.calls[i]) : 0u; }
static uint32_t pct10(int i)                            /* share of the CPU at the item's real-time rate, in 0.1 % */
{
    return B.rc[i] == 0 ? (uint32_t)((uint64_t)avg(i) * B.rate[i] / CPU_HZ) : 0u;   /* (cycles a call x calls a s x 1000 / Hz) */
}

int fdvb_start(uint32_t n, int int8)
{
    if (fdvb_running()) return -1;
    if (tx_rx_busy()) return -3;
    fdv_stop(); dg_stop(); dg_lf_stop();                /* (the arena's users) */
    memset(&B, 0, sizeof B);
    B.n = n ? n : N_DEF; B.int8 = (uint8_t)(int8 != 0);
    for (int i = 0; i < (int)RADEB_MAXITEMS; i++) B.rc[i] = 1;
    B.state = B_LOAD;
    log_printf("fdv bench: RADE, %u calls per item, %s weights, arena %u K", B.n, B.int8 ? "int8" : "float",
               (unsigned)((__dg_arena_end - __dg_arena_start) / 1024));
    return 0;
}

static void report(void)                               /* (exports v2: the chains - sums of items - come from the module) */
{
    const char *cn;
    uint8_t it[4];
    for (int i = 0; i < (int)B.ni; i++) {
        if (B.rc[i] == 0)
            log_printf("fdv bench: %s: %u calls, avg %u cyc (%u us), max %u, %u.%03u/s = %u.%u %% CPU, %u K, chk %x, stack %u",
                       X ? X->name(i) : "?", B.calls[i], avg(i), avg(i) / (CPU_HZ / 1000000u), B.max[i], B.rate[i] / 1000u, B.rate[i] % 1000u,
                       pct10(i) / 10u, pct10(i) % 10u, B.used[i] / 1024u, B.chk[i], B.stk[i]);
        else log_printf("fdv bench: %s: %s (needs %u K)", X ? X->name(i) : "?", B.rc[i] == -1 ? "does not fit the arena" :
                        B.rc[i] == -2 ? "FAILED" : "not run", B.need[i] / 1024u);
    }
    for (int c = 0; (cn = X->chain(c, it)) != 0; c++) {
        uint32_t p = 0; int ok = 1;
        for (int j = 0; j < 4; j++) if (it[j] < B.ni) { if (B.rc[it[j]]) ok = 0; else p += pct10(it[j]); }
        log_printf("fdv bench: = %s: %s%u.%u %% of the CPU (100 %% = all of it)", cn, ok ? "" : "INCOMPLETE ", p / 10u, p % 10u);
    }
    log_printf("fdv bench: end");
}

void fdvb_poll(void)
{
    int st;
    uint32_t c0, dt;
    if (!fdvb_running()) return;
    if (tx_rx_busy()) { fdvb_stop("the transmitter is in use"); return; }
    switch (B.state) {
    case B_LOAD:
        X = mod_get("RADEB", &st);
        if (!X) { if (st == MOD_PENDING) return; snprintf_(B.why, sizeof B.why, "module RADEB: %s", mod_why("RADEB")); B.state = B_DONE;
                  log_printf("fdv bench: %s", B.why); return; }
        if (X->ver != RADEB_EXPORTS_VER) { release(); snprintf_(B.why, sizeof B.why, "module RADEB: wrong exports version"); B.state = B_DONE; return; }
        B.ni = (uint8_t)X->nitems(); if (B.ni > RADEB_MAXITEMS) B.ni = RADEB_MAXITEMS;
        for (int i = 0; i < (int)B.ni; i++) B.rate[i] = X->rate_milli(i);
        B.item = 0; B.state = B_OPEN;
        return;
    case B_OPEN: {
        uintptr_t a0 = ((uintptr_t)__dg_arena_start + 63u) & ~(uintptr_t)63u;
        uint32_t t0 = api_cycles();
        int rc = X->open(B.item, B.int8, (void *)a0, (uint32_t)((uintptr_t)__dg_arena_end - a0), &B.need[B.item]);
        B.setup[B.item] = api_cycles() - t0;              /* (one pass: weights filled, state set up - must stay far below the watchdog's 80 ms) */
        B.rc[B.item] = (int8_t)rc;
        if (rc) { log_printf("fdv bench: %s: %s (needs %u K)", X->name(B.item), rc == -1 ? "does not fit" : "set-up failed", B.need[B.item] / 1024u); goto next; }
        B.used[B.item] = B.need[B.item]; B.rc[B.item] = 1; B.k = 0; B.warm = 0; B.state = B_WARM;
        return; }
    case B_WARM:                                        /* (untimed: caches, branch predictor, lazy state; the V2 receiver until in sync) */
        X->step();
        if (X->ready()) { B.state = B_RUN; return; }
        if (++B.warm < 1000u) return;
        B.rc[B.item] = -2; log_printf("fdv bench: %s: not ready after 1000 calls", X->name(B.item));
        goto next;
    case B_RUN:
        c0 = api_cycles(); X->step(); dt = api_cycles() - c0;
        B.sum[B.item] += dt; B.calls[B.item]++; if (dt > B.max[B.item]) B.max[B.item] = dt;
        if (++B.k < B.n) return;
        B.rc[B.item] = 0; B.chk[B.item] = X->check(); B.stk[B.item] = X->stack_used();
        log_printf("fdv bench: %s: avg %u cycles, max %u, set-up %u cycles", X->name(B.item), avg(B.item), B.max[B.item], B.setup[B.item]);
    next:
        if (++B.item < B.ni) { B.state = B_OPEN; return; }
        B.state = B_DONE; snprintf_(B.why, sizeof B.why, "done");
        report();
        release();
        return;
    default: return;
    }
}

int fdvb_console(const char *a, char *o, int cap)       /* `fdv bench rade [n] [float]` | `fdv bench stop` | `fdv bench` */
{
    uint32_t n = 0; int int8 = 1, len = 0;
    while (*a == ' ') a++;
    if (!strncmp(a, "rade", 4)) {
        const char *p = a + 4;
        for (;;) {
            while (*p == ' ') p++;
            if (*p >= '0' && *p <= '9') { n = 0; while (*p >= '0' && *p <= '9') n = n * 10u + (uint32_t)(*p++ - '0'); }
            else if (!strncmp(p, "float", 5)) { int8 = 0; p += 5; }
            else break;
        }
        if (n > 10000u) n = 10000u;
        { int rc = fdvb_start(n, int8);
          return snprintf_(o, cap, rc == 0 ? "fdv bench: RADE started (%u calls per item, %s); results in the log and `fdv bench`" :
                           rc == -3 ? "fdv bench: refused, the transmitter is in use" : "fdv bench: already running", n ? n : N_DEF, int8 ? "int8" : "float"); }
    }
    if (!strncmp(a, "stop", 4)) { fdvb_stop("by the console"); return snprintf_(o, cap, "fdv bench: %s", B.why[0] ? B.why : "not running"); }
    len += snprintf_(o + len, cap - len, "fdv bench: %s, item %u of %u", B.state == B_OFF ? "never run" : fdvb_running() ? "running" : B.why,
                     B.item < B.ni ? B.item + 1u : B.ni, B.ni);
    for (int i = 0; i < (int)B.ni && len < cap - 48; i++)
        len += snprintf_(o + len, cap - len, B.rc[i] == 0 ? "; %d: %u cyc %u.%u %%" : B.rc[i] == -1 ? "; %d: no room" : B.rc[i] == -2 ? "; %d: FAILED" : "",
                         i, avg(i), pct10(i) / 10u, pct10(i) % 10u);
    return len;
}
