/* open705 bootloader - time base (PMU cycle counter), Power LED, POWER key, reset */
#include "svc.h"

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
void delay_us(uint32_t us)
{
    uint32_t start = ccnt_read(), need = us * (CPU_HZ / 1000000u);
    uint32_t cap = us * 64u + 64u;            /* iteration cap if the counter were dead */
    while (ccnt_read() - start < need && cap--) { }
}
void delay_ms(uint32_t ms)
{
    uint32_t t0 = ms_now();
    uint32_t cap = ms * 20000u + 1000u;
    while (ms_now() - t0 < ms && cap--) { }
}

/* P10_3 = PWRDS. Same register use as the HW-proven boot stage: 16-bit RMW of P10 / PM10, bit 3 only. */
void led_set(int on)
{
    uint16_t v = REG16(GPIO_P(LED_PORT));
    REG16(GPIO_P(LED_PORT)) = on ? (v | LED_BIT) : (v & (uint16_t)~LED_BIT);
}
void led_init(void)
{
    led_set(1);
    REG16(GPIO_PM(LED_PORT)) = REG16(GPIO_PM(LED_PORT)) & (uint16_t)~LED_BIT;   /* output */
    /* POWER key input buffer (boot stage T2 path does the same and restores it; we keep it on) */
    REG16(GPIO_PIBC(PWRK_PORT)) = REG16(GPIO_PIBC(PWRK_PORT)) | PWRK_BIT;
}
int pwrk_pressed(void) { return (REG16(GPIO_PPR(PWRK_PORT)) & PWRK_BIT) == 0; }

int led_cur_code = 1;
int led_busy_on;
static int led_m, led_m_arg;
int led_key_override = -1;
void led_code(int code) { led_cur_code = code; }
void led_busy(int busy) { led_busy_on = busy; }
void led_mode(int mode, int arg) { led_m = mode; led_m_arg = arg; }

uint32_t key_since;              /* ms when the key went down, 0 = up */
int key_long_fired;
int key_boot_hold = -1;          /* -1 = not sampled yet */
int op_inhibit;
uint32_t idle_limit_min = 20, idle_since_ms;
void idle_touch(void) { idle_since_ms = ms_now(); }

/* POWER-key timing only (one GPIO read, no USB, no flash, no SD): also called from inside the
 * flash wait loops. key_long_fired (held >= 5 s) is read by uploaded probes to stop themselves. */
int key_tick(void)
{
    uint32_t t = ms_now();
    int key = pwrk_pressed();
    if (key_boot_hold < 0) key_boot_hold = key;
    if (!key) key_boot_hold = 0;
    if (key) { if (!key_since) key_since = t ? t : 1; idle_since_ms = t; } else key_since = 0;
    if (key && t - key_since >= 5000) key_long_fired = 1;
    return key;
}

/* LED (P10_3), in this order of priority:
 *   forced by the key handler (led_key_override)   busy: 5 Hz while a flash / card operation runs
 *   LM_FAST 10 Hz   LM_REC 2.5 Hz   LM_CONFIRM 0.9 s on / 0.1 s off   LM_ITEM n flashes (0.2 s) + 1.5 s pause
 *   LM_CODE: heartbeat, <code> flashes of 120 ms per 2 s (-1 = solid) */
void bg_poll(void)
{
    static uint32_t last;
    uint32_t t = ms_now();
    con_poll();
    if (t - last < 10) return;
    last = t;
    key_tick();
    int on;
    if (led_key_override >= 0) on = led_key_override;
    else if (led_busy_on) on = (t / 100) & 1;
    else if (led_m == LM_FAST) on = (t / 50) & 1;
    else if (led_m == LM_REC) on = (t / 200) & 1;
    else if (led_m == LM_CONFIRM) on = t % 1000 < 900;
    else if (led_m == LM_ITEM) {
        uint32_t ph = t % ((uint32_t)led_m_arg * 400u + 1500u);
        on = ph < (uint32_t)led_m_arg * 400u && (ph % 400) < 200;
    }
    else if (led_cur_code < 0) on = 1;
    else {                                                          /* N flashes per 2 s */
        uint32_t ph = t % 2000;
        on = ph < (uint32_t)led_cur_code * 300 && (ph % 300) < 120;
    }
    led_set(on);
}

/* Watchdog reset, register-for-register the stock app routine FUN_200780b4 */
volatile int plat_resetting;
void plat_reset_now(void)
{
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
/* Every reset requested by the bootloader ends here. The display side is put back first: backlight 0,
 * sub-CPU to standby, LCD power off (bounded, about 0.1 s). The sub-CPU is on the hold rail and would
 * keep the backlight on across the reset. A CPU fault in that clean-up still ends in the reset. */
void plat_reset(void)
{
    plat_resetting = 1;
    disp_off("restart");
    delay_ms(50);
    plat_reset_now();
}

/* Before the hand-over to firmware-main: everything the bootloader switched on goes off again, so
 * that firmware-main starts from a known state: display off + sub-CPU in standby (0.7: unless
 * disp_keep_for_main() handed the lit picture over - disp_off() then does nothing), log file closed,
 * USB detached + controller and USB3R3V off, SD card rail off. PWRS was never on, the watchdog never started. */
void plat_quiesce(const char *why)
{
    disp_off(why);
    log_printf("%s: closing the log, USB off, SD card off", why);
    log_close();
    con_shutdown();
    sd_off();
    led_key_override = -1; led_busy(0);
    led_set(1);                                 /* Power LED stays on: the radio is on */
}
