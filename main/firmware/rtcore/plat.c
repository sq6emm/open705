/* open705 product firmware - time base, watchdog, LED, POWER key, reset (PRODUCT_FW_PLAN 4.1 step 2).
 * Time base and reset sequence as main/diag/plat.c (OSTM1 free-running behind ccnt_read() in start.S, PMU fallback; the
 * Linux r7s72100 restart order seen working on the radio 2026-12-07). Difference: the watchdog runs for the whole
 * RUN state, not only while PWRS is on - a stalled main loop before the 2 s confirm() is a failed start that the
 * bootloader counts (3 in a row -> its menu). */
#include "rt.h"
#include "rails.h"
#include "tx.h"

uint32_t boot_flags;

uint32_t ccnt_state[3];                     /* last OSTM1 count, accumulated 384 MHz count, 1 = use the PMU counter */
int timebase_init(void)
{
    uint32_t a, n = 0;
    REG8(0xFCFE0428u) = REG8(0xFCFE0428u) & (uint8_t)~0x01u; (void)REG8(0xFCFE0428u);     /* STBCR5: OSTM1 clock on */
    REG8(0xFCFEC418u) = 1;                  /* TT */
    REG8(0xFCFEC420u) = 2;                  /* CTL: free-running, no start interrupt */
    REG8(0xFCFEC414u) = 1;                  /* TS */
    a = REG32(0xFCFEC404u);
    while (REG32(0xFCFEC404u) == a && n < 200000u) n++;
    ccnt_state[0] = REG32(0xFCFEC404u); ccnt_state[1] = 0;
    ccnt_state[2] = n >= 200000u;
    return (int)ccnt_state[2];
}

static uint32_t last_cyc, frac_cyc, ms_acc;
#define CYC_PER_MS (CPU_HZ / 1000u)
uint32_t ms_now(void)
{
    uint32_t c = ccnt_read();
    uint32_t d = c - last_cyc;
    last_cyc = c;
    frac_cyc += d % CYC_PER_MS;
    ms_acc += d / CYC_PER_MS;
    if (frac_cyc >= CYC_PER_MS) { frac_cyc -= CYC_PER_MS; ms_acc++; }
    return ms_acc;
}
/* M3: free-running microseconds that wrap at 2^32 (digi_set_clock; ccnt_read() / 384 wraps at a non-power of two) */
static uint32_t us_last, us_frac, us_acc;
#define CYC_PER_US (CPU_HZ / 1000000u)
uint32_t rt_us_now(void)
{
    uint32_t c = ccnt_read(), d = c - us_last;
    us_last = c;
    us_frac += d % CYC_PER_US; us_acc += d / CYC_PER_US;
    if (us_frac >= CYC_PER_US) { us_frac -= CYC_PER_US; us_acc++; }
    return us_acc;
}

/* ---- watchdog: watchdog mode, reset enabled, P0/16384 = the longest period (~126 ms) ---- */
static uint8_t wdt_on, wdt_held;
int wdt_running(void) { return wdt_on; }
/* 20261218 (v20): the owner's radio hung in FT8 (decode start) with the 1 kHz interrupt stopped AND no main-loop pass, yet no watchdog
 * reset: a loop with interrupts off keeps feeding it. wdt_feed itself refuses once tick_ms has not moved for 3 s by OSTM1 (the
 * free-running 32 MHz counter, no interrupt needed; armed after confirm()): the fault record (kind EXC_STARVE, pc = the caller of
 * wdt_feed, lr = CPSR, addr = GICC RPR << 16 | HPPIR, step = rt_prof_cur) and in FW_HANG_PCS the first 8 return-address candidates
 * found on the stack (the call chain into the stuck loop), then no more feeding: the watchdog resets ~126 ms later */
extern volatile uint32_t tick_ms;
extern volatile uint8_t rt_prof_cur;
extern char __image_end[];
int boot_confirmed(void);
static uint32_t wf_tick, wf_cnt;
static uint8_t wf_armed;
static void __attribute__((noinline)) wdt_starved(uint32_t ra)
{
    volatile struct fw_crumb *c = FW_CRUMB;
    volatile uint32_t *h = FW_HANG_PCS;
    uint32_t cpsr, sp, n = 0;
    __asm__ volatile("mrs %0, cpsr\n mov %1, sp" : "=r"(cpsr), "=r"(sp));
    for (uint32_t *p = (uint32_t *)sp; n < 8u && (uint32_t)p < sp + 4096u; p++)
        if (*p >= 0x20100000u && *p < (uint32_t)__image_end && !(*p & 3u)) h[n++] = *p;
    while (n < 8u) h[n++] = 0;
    c->magic = FW_CRUMB_MAGIC; c->kind = EXC_STARVE; c->pc = ra; c->lr = cpsr;
    c->addr = REG32(0xE8202014u) << 16 | (REG32(0xE8202018u) & 0x3FFu); c->step = rt_prof_cur;
    wdt_held = 1;
}
volatile uint32_t wdt_fed_tick;             /* (v21) tick_ms of the last feed: tick.c late_tick */
volatile uint8_t wdt_quiet;                 /* (v21) 1 = a reset / power-off of our own is on its way: no late-feed record */
/* 20261220 (fw-tx breakin_sweep at one main-loop phase: a watchdog reset 131 ms into a CW break-in over, record kind 10 from delay_us):
 * wdt_feed is ALSO called from the 1 kHz interrupt - its CW key words go out through put() -> ifd_put() -> pr_wdt_feed() (and the mic
 * release mute, 7E 07). The main loop read OSTM1, the interrupt came in before the tick_ms compare, advanced tick_ms and fed: wf_tick
 * = the new ms, wf_cnt = a LATER count than the main loop's `now`; back in the main loop tick_ms == wf_tick, and the unsigned now - wf_cnt
 * wrapped to ~134 s >= 3 s: "starved", the watchdog no longer fed, a reset on the radio. Now the difference is signed: a count from
 * after `now` (an interrupt's feed in between) is never 3 s old; tick_ms is read once; and wf_cnt never moves backwards (an
 * interrupt's feed between this read and the store left a later count: it is kept). (No interrupt masking: it would hold the 1 kHz
 * tick back on every feed.) */
void wdt_feed(void)
{
    if (!wdt_on || wdt_held) return;
    wdt_fed_tick = tick_ms;
    if (boot_confirmed()) {
        uint32_t now = REG32(0xFCFEC404u), t = tick_ms;
        if (t != wf_tick || !wf_armed) { wf_tick = t; if (!wf_armed || (int32_t)(now - wf_cnt) > 0) wf_cnt = now; wf_armed = 1; }
        else if ((int32_t)(now - wf_cnt) >= (int32_t)(3000u * 32000u)) { wdt_starved((uint32_t)__builtin_return_address(0)); return; }
    }
    REG16(WDT_WTCNT) = 0x5A00;
}
void wdt_hold_off(void) { wdt_held = 1; }   /* 20261218: the hang detector (tick.c): no more feeding - the watchdog resets */
void wdt_start(void)
{
    if (wdt_on) return;
    /* (v21) as main/bootloader/core/plat.c plat_reset_now (radio 2026-12-07): WRCSR read once and WOVF cleared FIRST - after a
     * watchdog reset (reboot, bootmenu, the bootloader's hand-over) WOVF stays set and, without this, an overflow of the counter
     * started below never reset the radio: the owner's FT8 hangs stood for minutes and every hang detector's record was lost
     * at the power-off */
    (void)REG8(WDT_WRCSR);
    REG16(WDT_WRCSR) = 0xA500;
    REG16(WDT_WTCSR) = 0xA55F;
    REG16(WDT_WTCNT) = 0x5A00;
    REG16(WDT_WRCSR) = 0x5A5F;
    REG16(WDT_WTCSR) = 0xA57F;
    wdt_on = 1;
}

void delay_us(uint32_t us)
{
    while (us) {
        uint32_t part = us > 5000u ? 5000u : us;
        uint32_t start = ccnt_read(), need = part * (CPU_HZ / 1000000u), cap = part * 64u + 64u;
        while (ccnt_read() - start < need && cap--) { }
        wdt_feed();
        us -= part;
    }
}
void delay_ms(uint32_t ms)
{
    uint32_t t0 = ms_now();
    uint32_t cap = ms * 20000u + 1000u;
    while (ms_now() - t0 < ms && cap--) { if (!(cap & 0xFF)) wdt_feed(); }
    wdt_feed();
}

/* ---- LED PWRDS P10_3 (green "Power"), POWER key P8_7 (low = pressed) ---- */
void led_set(int on)
{
    uint16_t v = REG16(GPIO_P(LED_PORT));
    REG16(GPIO_P(LED_PORT)) = on ? (v | LED_BIT) : (v & (uint16_t)~LED_BIT);
}
void led_init(void)
{
    led_set(1);
    REG16(GPIO_PM(LED_PORT)) = REG16(GPIO_PM(LED_PORT)) & (uint16_t)~LED_BIT;
    REG16(GPIO_PIBC(PWRK_PORT)) = REG16(GPIO_PIBC(PWRK_PORT)) | PWRK_BIT;
}
int pwrk_pressed(void) { return (REG16(GPIO_PPR(PWRK_PORT)) & PWRK_BIT) == 0; }

/* every long wait of the shared sources (main/bootloader/core/diskio.c, the pr_* shim) comes through here */
extern volatile uint32_t api_clock_ms;
void bg_poll(void) { wdt_feed(); api_clock_ms = ms_now(); input_sample(); cw_sample(); }   /* (M1.5: no encoder edge, no key sample lost in a wait) */

void safe_state(void)
{
    /* the single exit of every fault (PRODUCT_FW_PLAN 1.2): the receive path's pins idle, FPGA / DSPs in reset, PWRS off with
     * the pins of the idle set released (main/probes/common/rails.c), LED off. The transmitter joins here in M2. */
    tx_safe();                              /* M2: SCTXS low first */
    cw_safe();
    iqw_safe(); iq_safe();                              /* M3: the IQ DMA off before the receive path goes idle */
    rx_safe();
    if (rails_pwrs_is_on()) rails_pwrs_off();
    led_set(0);
}

/* Watchdog reset = the way back to the bootloader (main/diag/plat.c plat_reset, same order) */
void plat_reset(void)
{
    extern void con_detach(void);
    wdt_quiet = 1;
    con_detach();                           /* 20261219v16 (usbcdc.c): D+ off 400 ms with the hub powered, then USB3R3V off 300 ms */
    delay_ms(50);
    (void)REG8(WDT_WRCSR);
    REG16(WDT_WRCSR) = 0xA500;
    REG16(WDT_WRCSR) = 0x5A5F;
    REG16(WDT_WTCNT) = 0x5A00;
    REG16(WDT_WTCSR) = 0xA578;
    for (volatile uint32_t i = 0; i < 20000000u; i++) { }
    REG16(WDT_WRCSR) = 0x5A5F;
    REG16(WDT_WTCNT) = 0x5AFE;
    REG16(WDT_WTCSR) = 0xA55F;
    REG16(WDT_WTCSR) = 0xA57F;
    for (;;) { }
}
