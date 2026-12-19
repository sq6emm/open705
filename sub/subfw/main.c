/* open705 sub firmware for the IC-705 sub CPU IC901 (STM32L051R8), application region
 * 0x08002000..0x0800FFFF, started by ICOM's boot block. Speaks the stock application's link
 * protocol (identity, backlight, keys, analog values, region matrix, status, LEDs, standby, and in
 * mode 0 the PLL / FPGA tuning of op.c) plus the FD commands of diag.c. Every frame is written
 * down in PROTOCOL.md. The transmit gates open only through the FD commands 21 (test, <= 1 s) and
 * 30 (hold, kept alive by the main CPU); the stock transmit request alone never opens them.
 * Safety nets (PROTOCOL.md section 10): the IWDG runs from the first run mode on and is fed by the main loop
 * only; it cannot be stopped, and neither STOP (standby) nor the boot block's updater feeds it, so leaving a
 * watched run mode for standby (A3) or for the updater (A2, fault, link watchdog) goes through a system reset
 * (keep word in RAM for the updater). The link watchdog is link.c link_watch(). */
#include "fw.h"

volatile uint32_t ms;
volatile uint8_t mode = MODE_STANDBY;
volatile uint8_t cmd[CMD_SIZE];
uint8_t rep[REP_SIZE];
uint32_t ram_test_result;
uint8_t matrix[3];
uint16_t keyword;
uint8_t boot_flags, iwdg_on;

__attribute__((section(".fwver"), used)) const char fw_version_zero[9] = "0.00-000";     /* *(0x0800FFF4): the boot block's downgrade check */
__attribute__((section(".fwver"), used)) const char fw_version_text[9] = "D2.12-O7";     /* *(0x0800FFF8) */

/* report ranges and the request bits that ask for them (stock table 0x080034FC) */
static const struct { uint8_t lo, hi; } range[10] = {
    { 0x00, 0x1E }, { 0x1F, 0x26 }, { 0x27, 0x28 }, { 0x29, 0x2A }, { 0x2B, 0x2C }, { 0x2D, 0x2E },
    { 0x2F, 0x30 }, { 0x31, 0x32 }, { 0x33, 0x34 }, { 0x35, 0x35 } };
#define R_IDENT 0x001u
#define R_RAW   0x002u
#define R_KEYS  0x100u
#define R_STAT  0x200u
static uint16_t pend, inflight;
static uint8_t tx_owner;                        /* 0 none, 1 report, 2 diagnostic answer */
static uint8_t diag_out[40], diag_out_len, diag_cmd, diag_tries;
static uint16_t lad_raw[4];
static uint8_t lad_prev[4];
static const uint8_t ana_ch[6] = { 6, 8, 9, 7, 4, 5 };         /* slots 0x27.. : ALCL VDL THML BTSENC VIN TEMP */
static uint16_t auto_ms;                                        /* FD 35: period of the unasked analog report, 0 = off */
static uint8_t auto_mask;
static uint32_t auto_t0;

static void pack(uint8_t *p, unsigned v12) { unsigned v = v12 >> 2; p[0] = (v >> 7) & 7; p[1] = v & 0x7F; }

void keys_snapshot(uint16_t raw12[4]) { for (unsigned i = 0; i < 4; i++) raw12[i] = lad_raw[i]; }

/* stock 0x08004714: four resistor ladders, thresholds from command bytes 0x0E..0x15 */
static void keys_scan(void)
{
    static const uint8_t ch[4] = { 0, 1, 14, 15 };
    static const uint16_t mask[4] = { 0xFFF8, 0xFF87, 0xF87F, 0x87FF };
    static const uint16_t val[4][5] = { { 0, 1, 2, 4, 0 }, { 0, 0x08, 0x10, 0x20, 0x40 },
                                        { 0, 0x80, 0x100, 0x200, 0x400 }, { 0, 0x800, 0x1000, 0x2000, 0x4000 } };
    static const uint8_t stock_thr[8] = { 0xE6, 0xCC, 0xB9, 0x8D, 0x74, 0x48, 0x35, 0x19 };
    uint8_t t[8];
    uint16_t kw = keyword;
    for (unsigned i = 0; i < 8; i++) t[i] = cmd[0x0E] ? cmd[0x0E + i] : stock_thr[i];
    for (unsigned i = 0; i < 4; i++) {
        unsigned v = adc_read(ch[i]), x, code, upper;
        if (v == 0xFFFF) continue;
        lad_raw[i] = (uint16_t)v;
        pack(&rep[0x1F + 2 * i], v);
        x = v >> 4;
        if (x >= t[0]) { code = 0; upper = 0xFF; }
        else if (x >= t[2]) { code = 4; upper = t[1]; }
        else if (x >= t[4]) { code = 3; upper = t[3]; }
        else if (x >= t[6]) { code = 2; upper = t[5]; }
        else { code = 1; upper = t[7]; }
        if (x > upper) code = 0xFF;                             /* between two keys */
        if (code == lad_prev[i] && code != 0xFF) kw = (uint16_t)((kw & mask[i]) | val[i][code]);
        lad_prev[i] = (uint8_t)code;
    }
    if (kw != keyword) { keyword = kw; pend |= R_KEYS; }
}

static void status_scan(void)
{
    uint8_t k1 = (uint8_t)((keyword >> 8) & 0x7F), st;
    uint32_t c = GPIOC->IDR;
    if (!(c & (1u << 15))) k1 |= 0x80;                          /* XFC key pulls PC15 low */
    st = (c >> 14) & 1;                                         /* EXTSPK */
    if (rep[0x33] != (uint8_t)keyword || rep[0x34] != k1) { rep[0x33] = (uint8_t)keyword; rep[0x34] = k1; pend |= R_KEYS; }
    if (rep[0x35] != st) { rep[0x35] = st; pend |= R_STAT; }
}

static void outputs_apply(void)
{
    uint8_t o = cmd[2];
    (void)led_override(&o);
    GPIOA->BSRR = (o & 1 ? PA_LED_RX : PA_LED_RX << 16) | (o & 2 ? PA_LED_TX : PA_LED_TX << 16);
    GPIOB->BSRR = o & 4 ? 1u << 2 : 1u << 18;                   /* TEMP_PWS */
    GPIOH->BSRR = (o & 8 ? 1u : 1u << 16) | (o & 16 ? 2u : 2u << 16);
    backlight_set((unsigned)cmd[0] << 8 | cmd[1]);
}

void adc6(uint16_t v10[6])
{
    for (unsigned i = 0; i < 6; i++) {
        unsigned v = adc_read(ana_ch[i]);
        v10[i] = (uint16_t)(v == 0xFFFF ? 0xFFFF : v >> 2);
    }
}

static void analog_sample(unsigned mask)                        /* into the report image, marked for sending */
{
    for (unsigned i = 0; i < 6; i++)
        if (mask & (1u << i)) {
            unsigned v = adc_read(ana_ch[i]);
            pack(&rep[0x27 + 2 * i], v == 0xFFFF ? 0 : v);
            pend |= (uint16_t)(4u << i);
        }
}

int auto_report_set(unsigned period_10ms, unsigned mask)
{
    if (period_10ms == 1 || (mask & ~0x3Fu) || (period_10ms && !mask)) return -1;
    auto_ms = (uint16_t)(period_10ms * 10u);
    auto_mask = (uint8_t)(period_10ms ? mask : 0);
    auto_t0 = ms;
    return 0;
}

static void requests_serve(void)
{
    uint8_t b, c, d;
    irq_off();
    b = cmd[0x0B] & 0x0C; c = cmd[0x0C] & 0x3F; d = cmd[0x0D] & 0x0A;
    cmd[0x0B] &= (uint8_t)~0x0C; cmd[0x0C] &= (uint8_t)~0x3F; cmd[0x0D] &= (uint8_t)~0x0A;
    req_dirty = 0;
    irq_on();
    analog_sample(c);
    if (d & 2) pend |= R_IDENT;
    if (d & 8) pend |= R_RAW;
    if (b & 8) pend |= R_KEYS;
    if (b & 4) pend |= R_STAT;
}

static void transmit(void)
{
    int r = link_tx_result();
    if (r) {
        if (tx_owner == 1 && r == 2) pend |= inflight;
        if (tx_owner == 2 && (r == 1 || ++diag_tries >= 5)) diag_out_len = 0;
        tx_owner = 0;
    }
    if (tx_owner || link_state != LS_IDLE) return;
    if (diag_out_len) {
        if (link_send(link_frame(0xFD, diag_cmd, diag_out, diag_out_len)) == 0) tx_owner = 2;
    } else if (pend) {
        unsigned lo = 0xFF, hi = 0;
        for (unsigned i = 0; i < 10; i++)
            if (pend & (1u << i)) {
                if (range[i].lo < lo) lo = range[i].lo;
                if (range[i].hi > hi) hi = range[i].hi;
            }
        rep[0] = matrix[0]; rep[1] = matrix[1]; rep[2] = matrix[2];
        if (link_send(link_frame(0xFC, (uint8_t)lo, &rep[lo], hi - lo + 1)) == 0) {
            inflight = pend; pend = 0; tx_owner = 1;
        }
    }
}

/* IWDG: LSI (26..56 kHz) / 16, reload 4095: 1.2 .. 2.5 s (RM0377: key CCCC starts, 5555 unlocks PR / RLR,
 * AAAA reloads; only a reset stops it) */
static void iwdg_start(void)
{
    if (iwdg_on) return;
    IWDG_KR = 0xCCCC;
    IWDG_KR = 0x5555;
    IWDG_PR = 2;
    IWDG_RLR = 0xFFF;
    for (unsigned n = 100000; (IWDG_SR & 3) && n; n--) { }
    IWDG_KR = 0xAAAA;
    iwdg_on = 1;
}

static inline void iwdg_feed(void) { if (iwdg_on) IWDG_KR = 0xAAAA; }   /* main loop (and once after the run entry) */

/* the only way to stop the IWDG: every output low, then a system reset; the start-up code finds the keep
 * word (to_updater) and hands the CPU to the updater before anything starts the IWDG again */
static void __attribute__((noreturn)) reset_now(int to_updater)
{
    irq_off();
    SYST_CSR = 0;
    GPIOC->BSRR = (PC_TXS | PC_VTXS | PC_UTXS) << 16;
    R32(KEEP_ADDR + 8) = (RCC_APB1ENR & 1) ? TIM2->CCR1 : 0;    /* the backlight stays as it was in the updater */
    board_gpio_standby(1);
    R32(KEEP_ADDR) = to_updater ? KEEP_MAGIC : 0;
    R32(KEEP_ADDR + 4) = to_updater ? ~KEEP_MAGIC : 0;
    __asm__ volatile("dsb");
    SCB_AIRCR = 0x05FA0004u;
    for (;;) { }
}

void enter_updater(void)
{
    if (iwdg_on) reset_now(1);
    irq_off();
    SYST_CSR = 0;
    board_gpio_standby(1);                                      /* gates, LEDs, PLL lines low */
    link_quiesce();
    if (!(RCC_APB1ENR & 1) || !(TIM2->CR1 & 1)) tim2_init();    /* the updater's backlight command needs TIM2 */
    boot_updater();
}

static void mode_change(uint8_t req)
{
    if (req == 0xA2) enter_updater();
    tx_gate_off();
    if (req == 0xA3) {
        if (iwdg_on) reset_now(0);                              /* standby (STOP) cannot feed the IWDG */
        if (mode != MODE_STANDBY) board_run_leave();
        irq_off();
        for (unsigned i = 0; i < CMD_SIZE; i++) cmd[i] = 0;
        cmd_dirty = req_dirty = 0;
        irq_on();
        pend = 0;
        auto_ms = 0;
        mode = MODE_STANDBY;
        return;
    }
    if (mode == MODE_STANDBY) {
        iwdg_start();
        board_run_enter();
        iwdg_feed();
        for (unsigned i = 0; i < 4; i++) lad_prev[i] = 0xFF;
        con_printf("run\n");
    } else if (req == 0xA4) matrix_scan();
    mode = req == 0xA1 ? MODE_OPERATE : MODE_PANEL;
    irq_off(); cmd[0x0D] &= (uint8_t)~0x31u; irq_on();         /* one-shot PLL requests of the mode before: dropped (ICOM) */
    for (unsigned i = 0x1F; i < 0x33; i += 2) { rep[i] = 0x07; rep[i + 1] = 0x7F; }   /* ICOM 0x08004D98: "no value yet" */
    outputs_apply();
    pend = 0x3FF;                                               /* stock: the whole report image, unasked */
}

static void hsi16(void)
{
    if (((RCC_CFGR >> 2) & 3) == 1) return;
    RCC_CR |= 1;
    for (unsigned n = 100000; !(RCC_CR & 4) && n; n--) { }
    RCC_CFGR = (RCC_CFGR & ~3u) | 1;
    for (unsigned n = 100000; ((RCC_CFGR >> 2) & 3) != 1 && n; n--) { }
}

/* STOP until the main CPU pulls SCTRG (EXTI line 13) */
static void standby_sleep(void)
{
    con_flush();
    irq_off();
    if (!mode_req && !diag_pending && !diag_out_len && !pend && !tx_owner && link_state == LS_IDLE &&
        (GPIOC->IDR & PC_SCTRG)) {
        SYST_CSR = 0;
        PWR_CR = (PWR_CR & ~2u) | 1u | 4u;                      /* LPSDSR, STOP (PDDS = 0), clear WUF */
        SCB_SCR |= 4;                                           /* SLEEPDEEP */
        __asm__ volatile("wfi\n nop");
        SCB_SCR &= ~4u;
        hsi16();
        SYST_CVR = 0;
        SYST_CSR = 7;
    }
    irq_on();
}

static void console_cmd(int c)
{
    static const struct { char c; uint8_t cmd; } map[] = { { 'i', 1 }, { 's', 2 }, { 'g', 3 }, { 'a', 7 }, { 'e', 6 } };
    if (c == 'o') { op_console(); return; }
    if (c == 't') { tx_console(); return; }
    uint8_t in[2] = { 0, 0 }, out[40];
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (map[i].c == c) { in[0] = map[i].cmd; (void)diag_exec(in, 1, out); return; }
    if (c == 'm') con_printf("matrix %02x %02x %02x\n", matrix[0], matrix[1], matrix[2]);
    else if (c == 'l') con_printf("link rx %u err %u tx %u fail %u mode %u\n", link_rx_frames, link_rx_errors,
                                  link_tx_frames, link_tx_fail, mode);
    else con_printf("open705 sub diag: i ident, s selftest, g gpio, a inputs, e eeprom, m matrix, l link, o operate, t transmit gate\n");
}

void SysTick_Handler(void)
{
    ms++;
    diag_tick();
    link_poll();
}

void EXTI4_15_IRQHandler(void) { link_exti(); }

/* any fault or unexpected interrupt: give the CPU to the boot block's updater, so the main CPU
 * can always install another image ("ICOM4075S" is answered with 0x55 there) */
void Fault_Handler(void) { enter_updater(); }

extern void app_entry(void);
__attribute__((section(".vectors"), used)) static void (*const vectors[48])(void) = {
    (void (*)(void))0x20002000, app_entry, Fault_Handler, Fault_Handler,
    Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler,
    Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, SysTick_Handler,
    Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler,
    EXTI4_15_IRQHandler,
    Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler,
    Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler,
    Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler, Fault_Handler,
};

int main(uint32_t ram_result, uint32_t keep_updater)
{
    uint32_t t_keys = 0, t_slow = 0, csr = RCC_CSR;
    ram_test_result = ram_result;
    boot_flags = (uint8_t)(csr >> 24);
    RCC_CSR = csr | CSR_RMVF;                                   /* the next start sees only its own cause */
    RCC_APB1ENR |= 1u << 28;                                    /* PWR */
    RCC_APB2ENR |= 1u;                                          /* SYSCFG */
    hsi16();
    RCC_CFGR |= 1u << 15;                                       /* STOPWUCK: HSI16 after STOP */
    board_gpio_standby(1);
    tim2_init();
    for (unsigned i = 0; i < 6; i++) { rep[3 + i] = (uint8_t)FW_IDENT[i]; rep[9 + i] = (uint8_t)FW_IDENT2[i]; }
    SYST_RVR = 15999; SYST_CVR = 0; SYST_CSR = 7;               /* 1 ms */
    link_init();
    if (keep_updater && (csr & CSR_SFTRSTF)) {                  /* reset_now(1): the IWDG is stopped now */
        backlight_set(R32(KEEP_ADDR + 8));
        enter_updater();
    }
    irq_on();
    con_init();
    con_printf("\nopen705 sub diag %s v%x.%02x, ram %s, crc %08x, standby\n", FW_IDENT, FW_VERSION >> 8,
               FW_VERSION & 0xFF, ram_result ? "FAIL" : "ok", *(const uint32_t *)0x0800FFF0u);
    con_off();

    for (;;) {
        iwdg_feed();                                            /* the only place: a hung main loop resets */
        if (mode_req) {
            uint8_t r;
            irq_off(); r = mode_req; mode_req = 0; irq_on();
            mode_change(r);
        }
        irq_off();                                              /* (the tick may open the gate: test and write in one piece) */
        if (!gate_state) GPIOC->BSRR = (PC_TXS | PC_VTXS | PC_UTXS) << 16;
        irq_on();
        if (mode != MODE_STANDBY) {
            int c;
            if (ms - t_keys >= 4) { t_keys = ms; keys_scan(); status_scan(); }
            if (cmd_dirty || ms - t_slow >= 10) {
                t_slow = ms; cmd_dirty = 0; diag_poll(); outputs_apply();
                if (mode == MODE_OPERATE) op_poll();
            }
            if (req_dirty) requests_serve();
            if (auto_ms && ms - auto_t0 >= auto_ms) { auto_t0 += auto_ms; if (ms - auto_t0 >= auto_ms) auto_t0 = ms; analog_sample(auto_mask); }
            if ((c = con_getc()) >= 0) console_cmd(c);
        } else if (req_dirty) {
            irq_off(); cmd[0x0B] &= (uint8_t)~0x0C; cmd[0x0C] = 0; cmd[0x0D] &= (uint8_t)~0x0A; req_dirty = 0; irq_on();
        }
        if (diag_pending && !diag_out_len) {
            diag_cmd = diag_buf[0];
            diag_out_len = (uint8_t)diag_exec(diag_buf, diag_len, diag_out);
            diag_tries = 0;
            diag_pending = 0;
        }
        {   int w = link_watch();
            if (w == 2) enter_updater();
            if (w) con_printf("link watchdog: link reset %u\n", link_recoveries);
        }
        transmit();
        con_poll();
        if (mode == MODE_STANDBY) standby_sleep();
    }
}
