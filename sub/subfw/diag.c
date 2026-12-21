/* open705 sub firmware - FD commands (frames FD <cmd> <args> FE from the main CPU, answered
 * FD <cmd> <status> <data> FE) and the same results as text on the console. The full description of
 * every frame is subfw/PROTOCOL.md; this list is the short form.
 *
 *  01 IDENT              -> "O705D1", version hi lo, mode, reset flags (RCC_CSR >> 24)
 *  02 SELFTEST [flags]   -> see selftest(); flags bit 0 = also do the EEPROM write test
 *  03 GPIO               -> IDR of A B C D H, then ODR of A B C D H (16 bit each, big-endian)
 *  04 LED mask half cnt  -> blink: mask bit 0 RX LED (PA11), bit 1 TX LED (PA12); half period in
 *                           10 ms; cnt toggles (0 = stop)
 *  05 ADC ch             -> 12-bit conversion of channel ch (0..18; 17 VREFINT, 18 temperature)
 *  06 EEPROM             -> word at 0x08080000
 *  07 INPUTS             -> IN0 IN1 IN14 IN15 IN4 IN5 IN6 IN7 IN8 IN9 (12 bit), key word, status
 *  10 PLL_INIT           -> chip enable, reset, the stock start-up register set; -> number of writes
 *  11 PLL_WRITE reg hi lo-> one LMX2571 register; -> GPIOC IDR afterwards (PCK/PDAT/PLSTB/CE levels)
 *  12 PLL_OFF            -> chip enable low
 *  13 FPGA_WORD b3..b0   -> 32-bit tuning word as the stock application clocks it out
 *  14 FPGA_FREQ f3..f0   -> receive frequency in Hz -> tuning word by the stock rule; -> the word
 *  15 TUNE f3..f0        -> PLL (started if needed) + tuning word for the frequency (op.c)
 *  20 TX_ARM 'T' 'X' 'O' 'N'  -> arms ONE TX_KEY within 5 s
 *  21 TX_KEY band dur    -> test gate: band 0 HF/50 (TXS), 1 VHF (TXS+VTXS), 2 UHF (TXS+UTXS); dur
 *                           in 10 ms, 1..100. Needs: armed, mode 0 (FB A1), SCTXS (PB6) high.
 *  22 TX_OFF             -> gates low, hold ended; -> previous gate bits, remaining ms
 *  30 TX_HOLD 'T' 'X' 'H' 'D' [max s hi lo] -> enables the continuous gate (rule below)
 *  31 TX_ALIVE           -> keep-alive of the hold; -> gate bits, 0, six analog values, seconds
 *  33 TX_STATUS          -> gate bits, kind, reason of the last drop, ms left, seconds, SCTXS, drops
 *  34 OP_STATUS          -> mode, flags, band, frequency, LO, tuning word, R22 R20 R18, PLL words
 *  35 AUTO_REPORT n mask -> unasked analog report every n x 10 ms (0 = off)
 * status: 00 ok, E0 unknown command, E1 bad length/argument, E2 not in this mode, E3 refused.
 *
 * THE TRANSMIT GATES (PC6 TXS, PC7 VTXS, PC8 UTXS) - the whole rule, enforced in diag_tick() (SysTick,
 * every millisecond, nothing in the main loop can keep a gate open):
 *   test gate (FD 21): open for the asked time, at most 1 s, one keying per arming.
 *   hold (FD 30): ENABLED only in mode 0 with the PLL started (FC 0D bit 0), a frequency, the stock TX
 *     bit (FC 0B bit 0), the PA thermistor inside 7..982 and below 598, the PA supply above 259 (10-bit
 *     values) and no other gate. The gates then OPEN when SCTXS (PB6, main CPU P4_9) is high and CLOSE
 *     for good (a new FD 30 is needed) as soon as one of these is true:
 *       no keep-alive FD 31 for 250 ms          SCTXS low            mode other than 0
 *       TX bit cleared or frequency bytes changed                    FD 22
 *       thermistor / temperature / supply limit at a keep-alive      the time limit (default 660 s)
 *     and by anything that resets the CPU (the pins are pulled down). */
#include "fw.h"

#define ST_OK 0x00
#define ST_UNKNOWN 0xE0
#define ST_ARG 0xE1
#define ST_MODE 0xE2
#define ST_REFUSED 0xE3

#define KA_MS      250u            /* hold: a keep-alive at least this often */
#define HOLD_MAX_S 660u            /* hold: longest transmission */
#define THML_LO    7u              /* PA thermistor, 10 bit: outside LO..HI = sensor fault (stock main firmware's limits) */
#define THML_HI    982u
#define THML_HOT   598u            /* at or above: too hot (stock temperature level 3) */
#define VDL_MIN    259u            /* PA supply, 10 bit: at or below = 4.9 V, stock drive 0 */
enum { GK_NONE, GK_TEST, GK_HOLD };
enum { R_NONE, R_OFF, R_ALIVE, R_SCTXS, R_MODE, R_REQ, R_THM, R_HOT, R_SUPPLY, R_CAP, R_TEST };

volatile uint8_t gate_state;
static volatile uint8_t gate_kind, hold_bits, gate_reason, gate_drops;
static volatile uint16_t gate_ms;                               /* test gate: time left; hold: keep-alive time left */
static volatile uint32_t hold_ms, hold_cap_ms;
static uint8_t hold_bcd[5];
static uint32_t armed_at;
static uint8_t armed;
static uint8_t led_mask, led_half, led_count, led_bits;
static uint32_t led_t0;

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xFFFF); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* gates low, test gate / hold ended. Interrupts off or in the tick. */
static void gate_drop(uint8_t reason)
{
    GPIOC->BSRR = (PC_TXS | PC_VTXS | PC_UTXS) << 16;
    if (gate_kind != GK_NONE) { gate_reason = reason; gate_drops++; }
    gate_state = 0;
    gate_kind = GK_NONE;
    gate_ms = 0;
}

void tx_gate_off(void)
{
    irq_off();
    gate_drop(R_MODE);
    irq_on();
}

int gate_busy(void) { return gate_kind != GK_NONE; }

static void gates_set(uint8_t bits)
{
    GPIOC->BSRR = ((PC_TXS | PC_VTXS | PC_UTXS) << 16) | (bits & 1 ? PC_TXS : 0) | (bits & 2 ? PC_VTXS : 0) | (bits & 4 ? PC_UTXS : 0);
    gate_state = bits;
}

/* every millisecond, in the SysTick handler: nothing in the main loop can keep the gates open */
void diag_tick(void)
{
    unsigned sctxs;
    if (gate_kind == GK_NONE) return;
    sctxs = GPIOB->IDR & PB_SCTXS;
    if (mode != MODE_OPERATE) { gate_drop(R_MODE); return; }
    if (gate_kind == GK_TEST) {
        if (!sctxs) gate_drop(R_SCTXS);
        else if (gate_ms == 0 || --gate_ms == 0) gate_drop(R_TEST);
        return;
    }
    if (!(cmd[0x0B] & 1)) { gate_drop(R_REQ); return; }
    for (unsigned i = 0; i < 5; i++) if (cmd[6 + i] != hold_bcd[i]) { gate_drop(R_REQ); return; }
    if (gate_ms == 0 || --gate_ms == 0) { gate_drop(R_ALIVE); return; }
    if (++hold_ms >= hold_cap_ms) { gate_drop(R_CAP); return; }
    if (gate_state) { if (!sctxs) gate_drop(R_SCTXS); }
    else if (sctxs) gates_set(hold_bits);
}

/* thermistor / temperature / supply: 0 ok, else the reason */
static uint8_t limits(const uint16_t v[6])
{
    if (v[2] == 0xFFFF || v[2] < THML_LO || v[2] > THML_HI) return R_THM;
    if (v[2] >= THML_HOT) return R_HOT;
    if (v[1] == 0xFFFF || v[1] <= VDL_MIN) return R_SUPPLY;
    return 0;
}

void tx_console(void)
{
    static const char *const why[] = { "-", "off command", "keep-alive lost", "SCTXS low", "mode change", "TX bit / frequency",
                                       "thermistor", "temperature", "supply", "time limit", "test gate time" };
    con_printf("tx %s: gates %u, %u ms left, %u s, SCTXS %u, last drop: %s (%u drops)\n",
               gate_kind == GK_HOLD ? "hold" : gate_kind == GK_TEST ? "test gate" : "off", gate_state, gate_ms, hold_ms / 1000u,
               (GPIOB->IDR & PB_SCTXS) != 0, why[gate_reason <= R_TEST ? gate_reason : 0], gate_drops);
}

int led_override(uint8_t *bits)
{
    if (!led_count) return 0;
    *bits = (uint8_t)((*bits & ~led_mask) | (led_bits & led_mask));
    return 1;
}

void diag_poll(void)
{
    if (led_count && ms - led_t0 >= led_half * 10u) {
        led_t0 = ms;
        led_bits ^= 3;
        led_count--;
    }
    if (armed && ms - armed_at > 5000u) armed = 0;
}

static uint32_t crc32(const uint8_t *p, uint32_t n)
{
    static const uint32_t t[16] = { 0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
        0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4,
        0xA00AE278, 0xBDBDF21C };
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ t[c & 15];
        c = (c >> 4) ^ t[c & 15];
    }
    return ~c;
}

#define EE_WORD (*(volatile uint32_t *)0x08080000u)
#define EE_MAGIC 0x07050000u

static int eeprom_count(void)
{
    uint32_t v = EE_WORD, nv;
    unsigned n;
    if (v != 0 && (v & 0xFFFF0000u) != EE_MAGIC) return -1;     /* not ours: leave it alone */
    nv = EE_MAGIC | ((v + 1) & 0xFFFF);
    irq_off();
    if (FL_PECR & 1) { FL_PEKEYR = 0x89ABCDEFu; FL_PEKEYR = 0x02030405u; }
    for (n = 400000; (FL_SR & 1) && n; n--) { }
    EE_WORD = nv;
    for (n = 400000; (FL_SR & 1) && n; n--) { }
    FL_SR = 0x00032F02u;
    FL_PECR |= 1;
    irq_on();
    delay_us(100);
    return EE_WORD == nv ? 0 : -2;
}

/* self test -> 26 bytes:
 *  0..1  result bits, 1 = passed: 0 clock (HSI16 ready and system clock), 1 RAM (march at start),
 *        2 flash CRC, 3 EEPROM, 4 VREFINT (VDDA 2.4..3.6 V), 5 temperature sensor (-40..110 C),
 *        6 timers (TIM21 against SysTick, TIM2 running); bit 15 = EEPROM write test was done
 *  2..5  CRC-32 computed   6..9 EEPROM word   10..11 VREFINT raw   12..13 temperature raw
 *  14..15 VDDA mV   16 temperature C (signed)   17..18 TIM21 count for 2 ms (1 MHz)
 *  19..22 RAM test result (0 or failing address | 1)   23 RCC_CR low byte   24 RCC_CFGR low byte
 *  25 HSI16 trim (RCC_ICSCR bits 15..8) */
static unsigned selftest(unsigned flags, uint8_t *o)
{
    unsigned res = 0, vref, ts, vdda = 0, cnt, t;
    int temp = 0;
    uint32_t crc, t0;
    if ((RCC_CR & 5) == 5 && ((RCC_CFGR >> 2) & 3) == 1) res |= 1;
    if (ram_test_result == 0) res |= 2;
    crc = crc32((const uint8_t *)0x08002000u, 0xDFF0);
    if (crc == *(const uint32_t *)0x0800FFF0u) res |= 4;
    if (flags & 1) {
        res |= 0x8000;
        if (eeprom_count() == 0) res |= 8;
    } else if (EE_WORD == 0 || (EE_WORD & 0xFFFF0000u) == EE_MAGIC) res |= 8;
    vref = adc_read(17);
    ts = adc_read(18);
    if (vref && vref != 0xFFFF) {
        vdda = 3000u * *(const uint16_t *)0x1FF80078u / vref;
        if (vdda >= 2400 && vdda <= 3600) res |= 0x10;
        if (ts != 0xFFFF) {
            int c1 = *(const uint16_t *)0x1FF8007Au, c2 = *(const uint16_t *)0x1FF8007Eu;
            int v = (int)(ts * vdda / 3000u);
            if (c2 > c1) {
                temp = (v - c1) * 100 / (c2 - c1) + 30;
                if (temp >= -40 && temp <= 110) res |= 0x20;
            }
        }
    }
    RCC_APB2ENR |= 1u << 2;                                     /* TIM21: 1 MHz free running */
    TIM21->CR1 = 0; TIM21->PSC = 15; TIM21->ARR = 0xFFFF; TIM21->EGR = 1;
    t0 = ms; while (ms == t0) { }
    TIM21->CNT = 0; TIM21->CR1 = 1;
    t0 = ms; while (ms - t0 < 2) { }
    cnt = TIM21->CNT;
    TIM21->CR1 = 0;
    RCC_APB2ENR &= ~(1u << 2);
    t = TIM2->CNT; delay_us(5);
    if (cnt >= 1800 && cnt <= 2200 && (TIM2->CNT != t || TIM2->CNT != t)) res |= 0x40;
    put16(o, res); put32(o + 2, crc); put32(o + 6, EE_WORD); put16(o + 10, vref); put16(o + 12, ts);
    put16(o + 14, vdda); o[16] = (uint8_t)temp; put16(o + 17, cnt); put32(o + 19, ram_test_result);
    o[23] = (uint8_t)RCC_CR; o[24] = (uint8_t)RCC_CFGR; o[25] = (uint8_t)(RCC_ICSCR >> 8);
    con_printf("selftest %04x: clock %s ram %s flash %s (crc %08x) eeprom %s (%08x) vdda %u mV %s temp %d C %s timers %s (%u)\n",
               res, res & 1 ? "ok" : "FAIL", res & 2 ? "ok" : "FAIL", res & 4 ? "ok" : "FAIL", crc,
               res & 8 ? "ok" : "FAIL", EE_WORD, vdda, res & 0x10 ? "ok" : "FAIL", temp,
               res & 0x20 ? "ok" : "FAIL", res & 0x40 ? "ok" : "FAIL", cnt);
    return 26;
}

unsigned diag_exec(const uint8_t *in, unsigned n, uint8_t *out)
{
    uint8_t c = in[0];
    const uint8_t *a = in + 1;
    unsigned na = n - 1, len = 0;
    uint8_t *o = out + 1;
    int run = mode != MODE_STANDBY;
    out[0] = ST_OK;
    switch (c) {
    case 0x01:
        for (unsigned i = 0; i < 6; i++) o[i] = (uint8_t)FW_IDENT[i];
        put16(o + 6, FW_VERSION); o[8] = mode; o[9] = boot_flags;
        o[10] = link_recoveries; o[11] = iwdg_on;
        len = 12;
        con_printf("ident %s v%x.%02x mode %u\n", FW_IDENT, FW_VERSION >> 8, FW_VERSION & 0xFF, mode);
        break;
    case 0x02:
        if (!run) { out[0] = ST_MODE; break; }
        len = selftest(na ? a[0] : 0, o);
        break;
    case 0x03: {
        struct gpio *const p[5] = { GPIOA, GPIOB, GPIOC, GPIOD, GPIOH };
        for (unsigned i = 0; i < 5; i++) { put16(o + 2 * i, p[i]->IDR); put16(o + 10 + 2 * i, p[i]->ODR); }
        len = 20;
        con_printf("gpio idr A %04x B %04x C %04x D %04x H %04x odr A %04x B %04x C %04x D %04x H %04x\n",
                   GPIOA->IDR, GPIOB->IDR, GPIOC->IDR, GPIOD->IDR, GPIOH->IDR,
                   GPIOA->ODR, GPIOB->ODR, GPIOC->ODR, GPIOD->ODR, GPIOH->ODR);
        break;
    }
    case 0x04:
        if (!run) { out[0] = ST_MODE; break; }
        if (na != 3 || (a[0] & ~3u)) { out[0] = ST_ARG; break; }
        led_mask = a[0]; led_half = a[1] ? a[1] : 1; led_count = a[2]; led_bits = 1; led_t0 = ms;
        con_printf("led mask %u half %u0 ms count %u\n", a[0], led_half, a[2]);
        break;
    case 0x05: {
        unsigned v;
        if (!run) { out[0] = ST_MODE; break; }
        if (na != 1 || a[0] > 18) { out[0] = ST_ARG; break; }
        v = adc_read(a[0]);
        put16(o, v); len = 2;
        con_printf("adc ch %u = %u\n", a[0], v);
        break;
    }
    case 0x06:
        put32(o, EE_WORD); len = 4;
        con_printf("eeprom %08x\n", EE_WORD);
        break;
    case 0x07: {
        static const uint8_t ch[6] = { 4, 5, 6, 7, 8, 9 };
        uint16_t raw[4];
        if (!run) { out[0] = ST_MODE; break; }
        keys_snapshot(raw);
        for (unsigned i = 0; i < 4; i++) put16(o + 2 * i, raw[i]);
        for (unsigned i = 0; i < 6; i++) put16(o + 8 + 2 * i, adc_read(ch[i]));
        put16(o + 20, keyword); o[22] = rep[0x34]; o[23] = rep[0x35];
        len = 24;
        con_printf("ladders %u %u %u %u  in4 %u in5 %u in6 %u in7 %u in8 %u in9 %u  keys %04x xfc %u extspk %u\n",
                   raw[0], raw[1], raw[2], raw[3], o[8] << 8 | o[9], o[10] << 8 | o[11], o[12] << 8 | o[13],
                   o[14] << 8 | o[15], o[16] << 8 | o[17], o[18] << 8 | o[19], keyword, rep[0x34] >> 7, rep[0x35] & 1);
        break;
    }
    case 0x10:
        if (!run) { out[0] = ST_MODE; break; }
        if (gate_busy()) { out[0] = ST_REFUSED; break; }
        o[0] = (uint8_t)pll_init_default(); len = 1;
        con_printf("pll init: %u registers written\n", o[0]);
        break;
    case 0x11:
        if (!run) { out[0] = ST_MODE; break; }
        if (na != 3 || a[0] > 0x7F) { out[0] = ST_ARG; break; }
        if (gate_busy()) { out[0] = ST_REFUSED; break; }
        pll_enable();
        pll_write(a[0], (uint16_t)(a[1] << 8 | a[2]));
        op_shadow_lost();
        put16(o, GPIOC->IDR); len = 2;
        con_printf("pll R%u = %04x, port C %04x\n", a[0], a[1] << 8 | a[2], GPIOC->IDR);
        break;
    case 0x12:
        if (gate_busy()) { out[0] = ST_REFUSED; break; }
        GPIOC->BSRR = (PC_PLCE | PC_PLSTB | PC_PCK | PC_PDAT) << 16;
        op_pll_raw(0);
        pll_r0 = 0;                                             /* the R0 shadow too (as op_reset): the next FD 15 is a fresh start, primed (op.c) */
        con_printf("pll off\n");
        break;
    case 0x13:
    case 0x14: {
        uint32_t w;
        if (!run) { out[0] = ST_MODE; break; }
        if (na != 4) { out[0] = ST_ARG; break; }
        if (gate_busy()) { out[0] = ST_REFUSED; break; }
        w = get32(a);
        if (c == 0x14 && w >= 25000000u) w = w % 1000000u + 25162000u;      /* stock 0x0800247A */
        fpga_word(w);
        put32(o, w & 0x3FFFFFFFu); len = 4;
        con_printf("fpga word %08x\n", w & 0x3FFFFFFFu);
        break;
    }
    case 0x15: {
        uint32_t hz;
        uint8_t fl = 0;
        unsigned nw;
        if (!run) { out[0] = ST_MODE; break; }
        if ((na != 4 && na != 5) || (na == 5 && a[4] > 1)) { out[0] = ST_ARG; break; }   /* 2.12: [plan] 0 ICOM's, 1 centred IF */
        hz = get32(a);
        if (hz < 30000u || hz > 470000000u) { out[0] = ST_ARG; break; }
        if (gate_busy()) { out[0] = ST_REFUSED; break; }
        nw = op_tune(hz, na == 5 ? a[4] : 0u, &fl);
        put32(o, op_word()); put32(o + 4, op_lo()); o[8] = fl; o[9] = (uint8_t)nw; len = 10;
        con_printf("tune %u Hz: lo %u word %u, %u pll words\n", hz, op_lo(), op_word(), nw);
        break;
    }
    case 0x20:
        if (na != 4 || a[0] != 'T' || a[1] != 'X' || a[2] != 'O' || a[3] != 'N') { armed = 0; out[0] = ST_ARG; break; }
        armed = 1; armed_at = ms;
        con_printf("tx armed\n");
        break;
    case 0x21: {
        static const uint8_t st[3] = { 1, 3, 5 };               /* stock table 0x08004974: TXS, +VTXS, +UTXS */
        uint8_t was = armed;
        armed = 0;
        if (na != 2 || a[0] > 2 || a[1] == 0 || a[1] > 100) { out[0] = ST_ARG; break; }
        if (mode != MODE_OPERATE) { out[0] = ST_MODE; break; }
        o[0] = (uint8_t)(!was ? 1 : gate_busy() ? 3 : !(GPIOB->IDR & PB_SCTXS) ? 2 : 0); len = 1;
        if (o[0]) { out[0] = ST_REFUSED; con_printf("tx refused: %s\n", o[0] == 1 ? "not armed" : o[0] == 3 ? "a gate is in use" : "SCTXS low"); break; }
        irq_off();
        gate_ms = (uint16_t)(a[1] * 10u);
        gate_kind = GK_TEST;
        gates_set(st[a[0]]);
        irq_on();
        con_printf("tx gates on: band %u for %u0 ms\n", a[0], a[1]);
        break;
    }
    case 0x22:
        irq_off();
        o[0] = gate_state; put16(o + 1, gate_ms);
        gate_drop(R_OFF);
        armed = 0;
        irq_on();
        len = 3;
        con_printf("tx off (was %u)\n", o[0]);
        break;
    case 0x30: {
        static const uint8_t bits[3] = { 1, 3, 5 };             /* stock table 0x08004974 */
        uint16_t v[6];
        uint8_t band = 0, why;
        unsigned cap = HOLD_MAX_S;
        int r;
        if ((na != 4 && na != 6) || a[0] != 'T' || a[1] != 'X' || a[2] != 'H' || a[3] != 'D') { out[0] = ST_ARG; break; }
        if (na == 6) cap = (unsigned)a[4] << 8 | a[5];
        if (cap == 0 || cap > HOLD_MAX_S) { out[0] = ST_ARG; break; }
        if (mode != MODE_OPERATE) { out[0] = ST_MODE; break; }
        op_poll();                                              /* a frequency frame that came just before */
        adc6(v);
        r = op_ready(&band);
        why = limits(v);
        o[0] = (uint8_t)(gate_busy() ? 7 : r ? r : !(cmd[0x0B] & 1) ? 3 : why == R_THM ? 4 : why == R_HOT ? 5 : why == R_SUPPLY ? 6 : 0);
        len = 1;
        if (o[0]) { out[0] = ST_REFUSED; con_printf("tx hold refused: %u\n", o[0]); break; }
        irq_off();
        for (unsigned i = 0; i < 5; i++) hold_bcd[i] = cmd[6 + i];
        hold_bits = bits[band];
        hold_ms = 0;
        hold_cap_ms = cap * 1000u;
        gate_ms = KA_MS;
        gate_kind = GK_HOLD;                                    /* the tick opens the gates when SCTXS is high */
        irq_on();
        o[0] = band; o[1] = bits[band]; len = 2;
        con_printf("tx hold enabled: band %u, at most %u s\n", band, cap);
        break;
    }
    case 0x31: {
        uint16_t v[6];
        uint8_t why;
        if (gate_kind == GK_HOLD) {
            adc6(v);
            why = limits(v);
            irq_off();
            if (gate_kind == GK_HOLD) { if (why) gate_drop(why); else gate_ms = KA_MS; }
            irq_on();
            if (why) con_printf("tx hold dropped: limit %u\n", why);
        }
        irq_off();
        o[0] = gate_state; o[1] = gate_kind == GK_HOLD ? 0 : gate_reason;
        len = gate_kind == GK_HOLD ? 16 : 2;
        if (len == 2) out[0] = ST_REFUSED;
        else { for (unsigned i = 0; i < 6; i++) put16(o + 2 + 2 * i, v[i] == 0xFFFF ? 0x3FF : v[i]); put16(o + 14, hold_ms / 1000u); }
        irq_on();
        break;
    }
    case 0x33:
        irq_off();
        o[0] = gate_state; o[1] = gate_kind; o[2] = gate_reason; put16(o + 3, gate_ms); put16(o + 5, hold_ms / 1000u);
        o[7] = (GPIOB->IDR & PB_SCTXS) != 0; o[8] = gate_drops;
        irq_on();
        len = 9;
        break;
    case 0x34:
        len = op_status(o);
        break;
    case 0x35:
        if (!run) { out[0] = ST_MODE; break; }
        if (na != 2 || auto_report_set(a[0], a[1])) { out[0] = ST_ARG; break; }
        o[0] = a[0]; o[1] = a[0] ? a[1] : 0; len = 2;
        break;
    default:
        out[0] = ST_UNKNOWN;
        break;
    }
    return len + 1;
}
