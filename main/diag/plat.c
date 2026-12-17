/* open705 diagnostic firmware - time base, LEDs, POWER key, watchdog guard, background poll, reset.
 * Time base and LED / key register use are those of main/bootloader/core/plat.c (PMU cycle counter, P10_3, P8_7). */
#include "diag.h"
#include "m_wlan.h"                     /* module WLAN: background service + network console input */
#include "m_gps.h"
#include "m_audio.h"
#include "m_txmod.h"

uint32_t boot_flags;

/* ---- time base: OSTM1 free-running (start.S ccnt_read), PMU cycle counter only as a fallback ---- */
uint32_t ccnt_state[3];                     /* last OSTM1 count, accumulated 384 MHz count, 1 = use the PMU counter */
int timebase_init(void)                     /* 0 = OSTM1, 1 = fallback */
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

/* ---- time (main/bootloader/core/plat.c) ---- */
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

/* ---- watchdog guard: runs whenever PWRS is on (stock reset values, full 131 ms period as in
 * main/probes/common/probe.c). A stall or an unrecovered fault with the rails on ends in a chip reset =
 * every pin an input = rails off. Fed from every bounded wait. ---- */
static uint8_t wdt_on;
int wdt_guard_on(void) { return wdt_on; }
static inline void wdt_feed(void) { if (wdt_on) REG16(WDT_WTCNT) = 0x5A00; }
void wdt_guard(int on)
{
    if (on && !wdt_on) {
        REG16(WDT_WTCSR) = 0xA55F;
        REG16(WDT_WTCNT) = 0x5A00;
        REG16(WDT_WRCSR) = 0x5A5F;
        REG16(WDT_WTCSR) = 0xA57F;
        wdt_on = 1;
    } else if (!on && wdt_on) {
        REG16(WDT_WTCSR) = 0xA55F;
        REG16(WDT_WRCSR) = 0x5A1F;
        wdt_on = 0;
    }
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

/* ---- LEDs: PWRDS P10_3 (green "Power"), STBYDS P10_2 (orange), BATTDS P10_5 (charge) ---- */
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

/* ---- console input ring + Ctrl-C ---- */
static char inq[256];
static uint8_t in_w, in_r;
static volatile int abort_flag;
int abort_req(void) { return abort_flag; }
void abort_clear(void) { abort_flag = 0; }
int m_bt_con_getc(void);                    /* m_bt.c: console input over the Bluetooth serial channel */
int con_getc(void) { return in_r == in_w ? m_bt_con_getc() : (uint8_t)inq[in_r++]; }

/* ---- POWER key gestures: short (< 1.5 s) and long (>= 2 s, fires while still held) ---- */
static uint32_t diag_key_since;
static uint8_t key_long_done;
int key_ev_short, key_ev_long, diag_led_mode;      /* diag_led_mode: 0 idle 1 Hz, 1 test running 5 Hz, 2 solid */
/* what keeps the main loop from running now (main.c sets it around a console command / a test run); the long press notes it,
 * so the main loop can tell a press made while a job ran (never switched off in the middle of one, M_POWER.md) */
const char *volatile diag_job;
volatile int diag_job_abortable;                    /* 1 = a test run: a long press asks it to end (as Ctrl-C) */
char key_long_job[40];                              /* diag_job at the moment of the last long press, "" = the main loop was free */
int key_long_abort;

void bg_poll(void)
{
    static uint32_t last;
    uint8_t c[32];
    uint32_t t;
    int n, key;
    wdt_feed();
    con_poll();
    n = con_read(c, sizeof c);
    n = wlan_con_merge(c, n, (int)sizeof c);            /* module WLAN: lines typed on the TCP console */
    for (int i = 0; i < n; i++) {
        if (c[i] == 0x03) abort_flag = 1;
        else if ((uint8_t)(in_w - in_r) < 255) inq[in_w++] = (char)c[i];
    }
    out_pump();
    { void m_bt_poll(void); m_bt_poll(); }  /* m_bt.c: Bluetooth module receiver (does nothing while the driver is off) */
    wlan_bg();                                          /* module WLAN: events + TCP console (no-op while the driver is off) */
    if (inp_active) inputs_sample();
    { extern int rad_knobs; void m_radio_sample(void); if (rad_knobs) m_radio_sample(); }    /* module RADIO: encoder DIAL-B (AF) */
    m_gps_rx_pump();
    audio_poll();                           /* m_audio.c: DMA stream pump (does nothing without a session) */
    mtxm_pump();                            /* m_txmod.c: modulation stream pump + CW keyer (do nothing unless transmit is keyed) */
    { extern int cw_sampling; void m_cw_sample(void); if (cw_sampling) m_cw_sample(); }  /* m_cw.c: KEY jack -> keyer, only while `cw on` */
    t = ms_now();
    if (t - last < 10) return;
    last = t;
    key = pwrk_pressed();
    if (key) {
        if (!diag_key_since) { diag_key_since = t ? t : 1; key_long_done = 0; }
        else if (!key_long_done && t - diag_key_since >= 2000) {
            const char *j = diag_job;
            key_long_done = 1; key_ev_long = 1;
            snprintf_(key_long_job, sizeof key_long_job, "%s", j ? j : "");
            key_long_abort = j && diag_job_abortable;
            if (key_long_abort) abort_flag = 1;                 /* a test run ends at its next check, then the main loop switches off */
        }
    } else {
        if (diag_key_since && !key_long_done && t - diag_key_since >= 30 && t - diag_key_since < 1500) key_ev_short = 1;
        diag_key_since = 0;
    }
    if (diag_led_mode != 3) led_set(key ? 1 : diag_led_mode == 2 ? 1 : diag_led_mode == 1 ? (int)((t / 100) & 1) : (int)((t / 500) & 1));
    wdt_feed();
}

static uint8_t in_dpoll;
void diag_poll(void)
{
    bg_poll();
    if (in_dpoll) return;
    in_dpoll = 1;
    sd_poll();
    sdq_flush();
    in_dpoll = 0;
}
void diag_poll_unlock(void) { in_dpoll = 0; }

int wait_ms(uint32_t ms)
{
    uint32_t t0 = ms_now();
    do { bg_poll(); delay_us(100); } while (ms_now() - t0 < ms && !test_expired());
    return test_expired();
}

/* PLL lock line UNLK, P0_4 (input-only port): 1 = LMX2571 locked. One reader for the transmit module (stock rule: no key-up /
 * transmit off while unlocked) and the receiver module (stock rule: receiver hold, IF-DSP word 01 bit 0, while unlocked). */
int pll_locked(void)
{
    uint16_t old = REG16(GPIO_PIBC(0)); int v;
    REG16(GPIO_PIBC(0)) = old | 0x0010u;                     /* input buffer on for the read (PPR shows the pin only then) */
    v = (REG16(GPIO_PPR(0)) >> 4) & 1;
    REG16(GPIO_PIBC(0)) = old;
    return v;
}

/* Watchdog reset = the only way back to the bootloader (stock routine FUN_200780b4, main/bootloader/core/plat.c) */
void plat_reset(void)
{
    delay_ms(50);
    /* Seen on the radio (2026-12-07): the stock-looking sequence below alone never reset it (the firmware hung in
     * the for-loop). What works is the order of the Linux r7s72100 restart handler: WRCSR read once, WOVF cleared,
     * then reset enable, counter, start with the fastest clock. The old sequence stays as the second attempt. */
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

/* unused parts of the svc interface that reused sources reference */
int sec_token_ok(const char *tok) { (void)tok; return 0; }
int addr_write_allowed(uint32_t a, uint32_t n, int unlocked) { (void)a; (void)n; (void)unlocked; return 0; }
