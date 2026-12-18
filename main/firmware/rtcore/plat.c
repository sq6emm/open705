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
void wdt_feed(void) { if (wdt_on && !wdt_held) REG16(WDT_WTCNT) = 0x5A00; }
void wdt_hold_off(void) { wdt_held = 1; }   /* 20261218: the hang detector (tick.c): no more feeding - the watchdog resets */
void wdt_start(void)
{
    if (wdt_on) return;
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
    iq_safe();                              /* M3: the IQ DMA off before the receive path goes idle */
    rx_safe();
    if (rails_pwrs_is_on()) rails_pwrs_off();
    led_set(0);
}

/* Watchdog reset = the way back to the bootloader (main/diag/plat.c plat_reset, same order) */
void plat_reset(void)
{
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
