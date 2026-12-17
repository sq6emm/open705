/* open705 probes - common runtime (see probe.h) */
#include "probe.h"
#include "svcapi.h"
#include "probe_id.h"

/* ---- the SVC functions used (addresses of the build this probe was compiled against) ---- */
#define svc_con_write       ((int (*)(const void *, int))SVC_con_write)
#define svc_con_read        ((int (*)(void *, int))SVC_con_read)
#define svc_con_poll        ((void (*)(void))SVC_con_poll)
#define svc_ms_now          ((uint32_t (*)(void))SVC_ms_now)
#define svc_ccnt_read       ((uint32_t (*)(void))SVC_ccnt_read)
#define svc_key_tick        ((int (*)(void))SVC_key_tick)
#define svc_led_set         ((void (*)(int))SVC_led_set)
#define svc_log_printf      ((int (*)(const char *, ...))SVC_log_printf)
#define svc_brk_disarm      ((void (*)(void))SVC_usb0_brk_disarm)
#define svc_idle_touch      ((void (*)(void))SVC_idle_touch)

uint32_t pr_irq_mask(void);
void pr_irq_restore(uint32_t cpsr);

/* ---- on-chip watchdog (RZ/A1H WDT, P0 clock 32 MHz / 16384: 8-bit counter overflows after
 * 131 ms). Register values are those of the stock reset routine FUN_200780b4, only the start
 * count differs (stock presets 0xFE to reset at once; here 0x00 = the full period). ---- */
#define WDT_WTCSR 0xFCFE0000u
#define WDT_WTCNT 0xFCFE0002u
#define WDT_WRCSR 0xFCFE0004u
#define FRQCR     0xFCFE0010u
#define FRQCR2    0xFCFE0014u
#ifndef PROBE_BUILD_ID
#define PROBE_BUILD_ID "?"
#endif
static uint8_t wdt_use, wdt_on;
static void wdt_stop(void)  { if (wdt_use) { REG16(WDT_WTCSR) = 0xA55F; wdt_on = 0; } }
static void wdt_start(void)
{
    if (!wdt_use) return;
    REG16(WDT_WTCSR) = 0xA55F;              /* watchdog mode, stopped, clock P0/16384 */
    REG16(WDT_WTCNT) = 0x5A00;
    REG16(WDT_WRCSR) = 0x5A5F;              /* overflow = internal reset */
    REG16(WDT_WTCSR) = 0xA57F;              /* run */
    wdt_on = 1;
}
void pr_wdt_feed(void) { if (wdt_on) REG16(WDT_WTCNT) = 0x5A00; }
/* Two SVC calls can block for longer than the watchdog period (log -> SD card, console write with a
 * host that does not read: 0.5 s): the watchdog is stopped around those two - but only while the
 * switched rails are off. With PWRS on (rails_hold) neither path is used: see out_line(). */
#define SVC_CALL(x) do { wdt_stop(); x; wdt_start(); } while (0)
void pr_wdt_off(void) { wdt_stop(); wdt_use = 0; }
int pr_wdt_enabled(void) { return wdt_use; }

/* ---- RAM log ---- */
#define RLOG 0x4000u
static char rlog[RLOG];
static uint32_t rlog_w;
static void rlog_put(const char *s, int n)
{
    for (int i = 0; i < n; i++) { rlog[rlog_w % (RLOG - 1)] = s[i]; rlog_w++; }
}

void *pr_memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
void *pr_memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
void *memset(void *d, int c, size_t n) __attribute__((alias("pr_memset")));
void *memcpy(void *d, const void *s, size_t n) __attribute__((alias("pr_memcpy")));

/* ---- formatting ---- */
int pr_vsnprintf(char *b, int cap, const char *fmt, va_list ap)
{
    int n = 0;
#define PUT(ch) do { char ch_ = (char)(ch); if (n < cap - 1) b[n] = ch_; n++; } while (0)   /* (ch) has side effects */
    for (; *fmt; fmt++) {
        int width = 0, zero = 0, left = 0;
        if (*fmt != '%') { PUT(*fmt); continue; }
        fmt++;
        if (*fmt == '-') { left = 1; fmt++; }
        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == 'l') fmt++;
        switch (*fmt) {
        case 's': { const char *s = va_arg(ap, const char *); int l = 0; if (!s) s = "(null)";
                    while (s[l]) l++;
                    if (!left) for (int i = l; i < width; i++) PUT(' ');
                    while (*s) PUT(*s++);
                    if (left) for (int i = l; i < width; i++) PUT(' ');
                    break; }
        case 'c': PUT(va_arg(ap, int)); break;
        case 'd': case 'u': case 'x': case 'X': {
            uint32_t v = va_arg(ap, uint32_t); char t[12]; int l = 0, neg = 0;
            uint32_t base = (*fmt == 'x' || *fmt == 'X') ? 16 : 10;
            if (*fmt == 'd' && (int32_t)v < 0) { neg = 1; v = (uint32_t)-(int32_t)v; }
            do { uint32_t dgt = v % base; t[l++] = (char)(dgt < 10 ? '0' + dgt : 'a' + dgt - 10); v /= base; } while (v);
            if (neg) t[l++] = '-';
            { int pad = width - l;
              if (!left) while (pad-- > 0) PUT(zero ? '0' : ' ');
              while (l) PUT(t[--l]);
              if (left) while (pad-- > 0) PUT(' '); }
            break; }
        case '%': PUT('%'); break;
        case 0: fmt--; break;
        default: PUT('%'); PUT(*fmt); break;
        }
    }
    if (cap > 0) b[n < cap ? n : cap - 1] = 0;
    return n < cap ? n : cap - 1;
#undef PUT
}
int pr_snprintf(char *b, int cap, const char *fmt, ...)
{
    va_list ap; int n;
    va_start(ap, fmt); n = pr_vsnprintf(b, cap, fmt, ap); va_end(ap);
    return n;
}

/* ---- output while PWRS is on: nothing that can block, the watchdog stays armed ---- */
#define SVC_TXQ 4096u                           /* size of the bootloader's console queue (main/bootloader/core/usb/usb0.c; same build: CRC-bound) */
#define SDQ 0x3000u
static uint8_t rails_hold;
static char sdq[SDQ];                           /* SD-log lines waiting for the rails to go off, NUL separated */
static uint32_t sdq_n, sdq_lost, con_skipped;

static void con_out(const char *b, int n)
{
    if (!rails_hold) { SVC_CALL(svc_con_write(b, n)); return; }
    /* con_write() waits (up to 0.5 s) only when its queue is full: write only what fits as a whole */
    if (SVC_TXQ - (REG32(SVC_tx_w) - REG32(SVC_tx_r)) < (uint32_t)n + 8u) { con_skipped++; return; }
    pr_wdt_feed();
    svc_con_write(b, n);                        /* watchdog running: a stall or fault in here ends in the reset (rails off) */
    pr_wdt_feed();
}

static void out_line(char *b, int n, int sd)
{
    if (sd && !rails_hold) SVC_CALL(svc_log_printf("%s", b));
    else if (sd) {
        char t[16]; int k = pr_snprintf(t, sizeof t, "@%u ", svc_ms_now());      /* written later: keep the time of the event */
        if (sdq_n + (uint32_t)(k + n + 1) <= SDQ) { pr_memcpy(sdq + sdq_n, t, (size_t)k); pr_memcpy(sdq + sdq_n + k, b, (size_t)n + 1u); sdq_n += (uint32_t)(k + n + 1); }
        else sdq_lost++;
    }
    b[n++] = '\r'; b[n++] = '\n';
    rlog_put(b, n);
    con_out(b, n);
}
void pr_printf(const char *fmt, ...)
{
    char b[164]; va_list ap; int n;
    va_start(ap, fmt); n = pr_vsnprintf(b, 160, fmt, ap); va_end(ap);
    out_line(b, n, 0);
}
void pr_sdlog(const char *fmt, ...)
{
    char b[164]; va_list ap; int n;
    va_start(ap, fmt); n = pr_vsnprintf(b, 110, fmt, ap); va_end(ap);
    out_line(b, n, 1);
}

/* ---- time ---- */
#define CPU_HZ 384000000u
uint32_t pr_cycles(void) { return svc_ccnt_read(); }
uint32_t pr_ms(void) { return svc_ms_now(); }
void pr_delay_us(uint32_t us)
{
    while (us) {
        uint32_t part = us > 5000u ? 5000u : us;
        uint32_t t0 = pr_cycles(), need = part * (CPU_HZ / 1000000u), cap = part * 64u + 64u;
        while (pr_cycles() - t0 < need && cap--) { }
        pr_wdt_feed();
        us -= part;
    }
}

/* ---- poll: console, keys, LED, limits ---- */
static int quit_reason;
static uint32_t t_end, key_since;
static char inq[32];
static uint8_t in_w, in_r;

int pr_power_key(void) { return (REG16(GPIO_PPR(8)) & 0x80u) == 0; }
int pr_quit(void) { return quit_reason; }
static uint32_t limit_s;
uint32_t pr_limit_s(void) { return limit_s; }
void pr_seconds_left(uint32_t s)
{
    uint32_t cap = rails_hold ? PR_PWRS_MAX_S : 3600u;
    t_end = pr_ms() + (s > cap ? cap : s) * 1000u;
}

void pr_rails(int on)
{
    if (on) {
        rails_hold = 1;
        if ((int32_t)(t_end - pr_ms()) > (int32_t)(PR_PWRS_MAX_S * 1000u)) t_end = pr_ms() + PR_PWRS_MAX_S * 1000u;
        return;
    }
    if (!rails_hold) return;
    rails_hold = 0;                             /* PWRS is off: the blocking paths may be used again */
    for (uint32_t i = 0; i < sdq_n; ) {
        SVC_CALL(svc_log_printf("%s", sdq + i));
        while (i < sdq_n && sdq[i]) i++;
        i++;
    }
    if (sdq_lost) SVC_CALL(svc_log_printf("probe: %u log lines did not fit into the RAM queue while PWRS was on (see the RAM log)", sdq_lost));
    if (con_skipped) pr_printf("(%u console lines were skipped while PWRS was on - the host did not read; they are in the RAM log)", con_skipped);
    sdq_n = 0; sdq_lost = 0; con_skipped = 0;
}
const char *pr_quit_name(int q)
{
    return q == PR_QUIT_KEY ? "console key" : q == PR_QUIT_POWER ? "[POWER] held 2 s" : q == PR_QUIT_TIME ? "time limit" : "done";
}

int pr_poll(void)
{
    uint8_t c[16];
    int n = 0, key = 0;
    uint32_t t;
    pr_wdt_feed();
    n = svc_con_read(c, sizeof c);              /* polls USB when its queue is empty */
    svc_con_poll();                             /* and push pending output */
    pr_wdt_feed();
    for (int i = 0; i < n; i++) {
        if (c[i] == 'q' || c[i] == 'Q' || c[i] == 0x1B || c[i] == 0x03) { if (!quit_reason) quit_reason = PR_QUIT_KEY; }
        else if ((uint8_t)(in_w - in_r) < sizeof inq) inq[in_w++ % sizeof inq] = (char)c[i];
    }
    t = pr_ms();
    key = svc_key_tick();                       /* keeps the SVC 5 s [POWER] exit timing alive */
    if (key) { if (!key_since) key_since = t ? t : 1; else if (t - key_since >= 2000u && !quit_reason) quit_reason = PR_QUIT_POWER; }
    else key_since = 0;
    if (!quit_reason && (int32_t)(t - t_end) >= 0) quit_reason = PR_QUIT_TIME;
    svc_led_set(key ? 1 : (int)((t / 125u) & 1u));      /* 4 Hz: a probe is running */
    svc_idle_touch();
    return quit_reason;
}
int pr_getc(void) { return in_r == in_w ? -1 : (uint8_t)inq[in_r++ % sizeof inq]; }

int pr_delay_ms(uint32_t ms)
{
    uint32_t t0 = pr_ms();
    do { pr_poll(); pr_delay_us(200); } while (pr_ms() - t0 < ms);
    return quit_reason;
}

int pr_confirm(const char *word, uint32_t seconds)
{
    char got[16]; int n = 0;
    uint32_t t0 = pr_ms();
    pr_poll();
    while (pr_getc() >= 0) { }                  /* nothing typed before the question counts */
    while (pr_ms() - t0 < seconds * 1000u) {
        int c;
        if (pr_poll()) return 0;                /* quit key, [POWER], time limit: no */
        while ((c = pr_getc()) >= 0) {
            if (c == '\r' || c == '\n') {
                int i = 0;
                got[n] = 0;
                while (word[i] && word[i] == got[i]) i++;
                if (n && !word[i] && !got[i]) return 1;
                if (n) { pr_printf("not the expected word - nothing was switched"); return 0; }
            } else if (n < (int)sizeof got - 1) {
                char e = (char)c;
                got[n++] = e;
                con_out(&e, 1);                 /* echo */
            }
        }
        pr_delay_us(500);
    }
    pr_printf("no confirmation within %u s - nothing was switched", seconds);
    return 0;
}

/* ---- entry from crt0 ---- */
static uint32_t crc32(const uint8_t *p, uint32_t n)
{
    static const uint32_t t[16] = { 0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
                                    0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C };
    uint32_t c = 0xFFFFFFFFu;
    while (n--) { c ^= *p++; c = t[c & 15] ^ (c >> 4); c = t[c & 15] ^ (c >> 4); }
    return ~c;
}

/* returns r0 = result, r1 = address of the RAM log (a 64-bit value comes back in r0:r1) */
uint64_t pr_start(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    uint64_t logaddr = (uint64_t)(uint32_t)rlog << 32;
    uint32_t cpsr, r;
    cpsr = pr_irq_mask();                       /* the monitor's break-in interrupt must not stop the check half-way */
    if (crc32((const uint8_t *)SVC_RO_START, SVC_RO_LEN) != SVC_RO_CRC) { pr_irq_restore(cpsr); return logaddr | PR_E_SVC; }   /* nothing touched */
    svc_brk_disarm();                           /* the probe polls USB itself; a console key ends it */
    wdt_use = !(a2 & 1u);
    quit_reason = 0; rails_hold = 0; sdq_n = 0; sdq_lost = 0; con_skipped = 0;
    limit_s = a1 ? a1 : probe_default_seconds;
    pr_seconds_left(limit_s);
    pr_sdlog("probe %s build %s: start a0=%x a1=%x a2=%x a3=%x (limit %u s, watchdog %s)", probe_name, PROBE_BUILD_ID, a0, a1, a2, a3,
             limit_s, wdt_use ? "on" : "off");
    /* every bit rate and delay in the probes assumes the boot stage's clock tree: P1 = 64 MHz, P0 = 32 MHz, CPU 384 MHz */
    if ((REG16(FRQCR) != 0x7035u || REG16(FRQCR2) != 0x0001u) && !(&probe_any_clock && probe_any_clock)) {
        pr_sdlog("probe %s: FRQCR %04x FRQCR2 %04x, expected 7035 0001 - nothing touched", probe_name, REG16(FRQCR), REG16(FRQCR2));
        for (int i = 0; i < 200; i++) svc_con_poll();
        pr_irq_restore(cpsr);
        return logaddr | PR_E_HW;
    }
    wdt_start();
    r = probe_main(a0, a2, a3);
    pr_rails(0);                                /* (a probe that switched PWRS has done this in its rails-off function) */
    wdt_stop();
    if (wdt_use) REG16(WDT_WRCSR) = 0x5A1F;     /* overflow reset disabled again (reset value) */
    wdt_use = 0;
    pr_sdlog("probe %s: end, result %08x (%s), stopped by: %s", probe_name, r, r ? "FAILED/refused" : "ok", pr_quit_name(quit_reason));
    for (int i = 0; i < 200; i++) svc_con_poll();
    pr_irq_restore(cpsr);
    return logaddr | r;
}
