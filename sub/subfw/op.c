/* open705 sub firmware - operate functions: first local oscillator (LMX2571) and the FPGA tuning word
 * for an operating frequency, as ICOM's application does them (subfw/PROTOCOL.md section 4).
 *
 * Below 25 MHz the receiver samples directly: the PLL is powered down and the tuning word is the
 * frequency. From 25 MHz up the LO follows one of two plans (ifplan.h), the tuning word is f + 64.512 MHz - LO:
 *  - ICOM's (IFP_STOCK): LO = floor(f / 1 MHz) x 1 MHz + 39.35 MHz, tuning word f mod 1 MHz + 25.162 MHz. The serial
 *    words are the ones ICOM's application sends for the same frequency (emu/test_operate.py runs both and compares);
 *  - centred (IFP_CENTRED, 2.12): the IF at 38.85 MHz +- 100 kHz, the middle of the 1 MHz IF window.
 * The plan is the one of the last FD 15 (fifth byte; four bytes = ICOM's) and stays for the stock frames; after a reset
 * it is ICOM's, so ICOM's main CPU (which never sends FD 15) gets ICOM's behaviour.
 *
 * Two ways in: the stock frames in mode 0 (`FC 0D` bit 0 = start the PLL, `FC 06` = frequency, `FC 0B`
 * bit 0 = TX bit) through op_poll(), and the command FD 15 through op_tune(). */
#include "fw.h"
#include "ifplan.h"

#define F_DIRECT   IFP_F_DIRECT         /* below: no LO */
#define PLL_FPD    129024000u           /* stock constant 0x07B0C000 */

/* LO ranges (stock table 0x080029F8): upper limit, output divider = d1 x d2 with its register codes,
 * multiplier a, pre-divider r, divider b, fraction denominator */
static const struct lo_range { uint32_t lim; uint8_t d2, c2, d1, c1, a, r, b; uint32_t den; } lo_tab[14] = {
    {  67350000u, 16, 4, 5, 1, 4, 8, 2, 64512 }, {  77350000u, 16, 4, 4, 0, 4, 8, 2, 64512 },
    {  90350000u,  8, 3, 7, 3, 4, 8, 2, 64512 }, { 108300000u,  8, 3, 6, 2, 4, 8, 2, 64512 },
    { 135350000u,  8, 3, 5, 1, 4, 8, 2, 64512 }, { 154350000u,  8, 3, 4, 0, 4, 8, 2, 64512 },
    { 179350000u,  4, 2, 7, 3, 4, 8, 2, 64512 }, { 215350000u,  4, 2, 6, 2, 4, 8, 2, 64512 },
    { 439350000u,  4, 2, 5, 1, 4, 8, 2, 64512 }, { 469350000u,  2, 1, 5, 1, 4, 8, 2, 64512 },
    { 470350000u,  2, 1, 5, 1, 5, 7, 2, 57344 }, { 477350000u,  2, 1, 5, 1, 4, 8, 2, 64512 },
    { 478350000u,  2, 1, 5, 1, 4, 6, 1, 96768 }, { 0xFFFFFFFFu, 2, 1, 5, 1, 4, 8, 2, 64512 } };

static const uint8_t sh_reg[6] = { 22, 21, 20, 19, 18, 17 };
static const uint16_t sh_start[6] = { 0x9168, 0x0204, 0x3027, 0xFC00, 0xE2B0, 0x0000 };   /* as the start-up set leaves them */

static struct {
    uint32_t hz, lo, word;              /* applied frequency, LO (0 = PLL down), last tuning word (offset included) */
    uint32_t want_hz;
    uint16_t sh[6];                     /* R22 R21 R20 R19 R18 R17 as last written */
    uint16_t off;                       /* offset of command bytes 04..05 (BCD, Hz) */
    uint16_t r0;                        /* R0 as last written by the tuning (bit 4 rewrite ends with it) */
    uint8_t started, on, tx, sh_valid, pending, want_tx, bit2, offm, plan;
    uint8_t seen[10];                   /* command bytes 06..0A, 0B bits 0..1, 03, 04, 05, 0D bit 2 as last looked at */
} op;

static uint32_t with_offset(uint32_t w);

unsigned op_band(uint32_t hz) { return hz >= 400000000u ? 2u : hz >= 74800000u ? 1u : 0u; }   /* stock 0x08004938 */

void op_reset(void)
{
    for (unsigned i = 0; i < sizeof op; i++) ((uint8_t *)&op)[i] = 0;
    pll_r0 = 0;
}

void op_shadow_lost(void) { op.sh_valid = 0; }
void op_pll_raw(int started) { op.started = (uint8_t)started; op.on = (uint8_t)started; op.lo = 0; op.sh_valid = 0; }

static void pll_power(int on)                                   /* stock 0x08002BD8 */
{
    pll_write(23, on ? 0x0344 : 0x0304);
    pll_r0 = on ? 0x0042 : 0x1042;                              /* the shadow keeps the power word (a calibration is not kept) */
    op.r0 = pll_r0;
    pll_write(0, pll_r0);
    if (on) delay_us(PLL_PD_EXIT_US);                           /* out of power-down: wait before R0 with FCAL_EN (SNAS654A 7.6.31) */
    op.on = (uint8_t)on;
}

/* stock 0x08002582..0x08002698 + table 0x08002F54: reset, the start-up set (powered up), then powered down
 * unless a frequency from 25 MHz up is already known (it is applied right after, as the stock restart does).
 * Command byte 0D bit 2 is cleared (0x08002592). */
static void pll_start(void)
{
    pll_load_table();
    for (unsigned i = 0; i < 6; i++) op.sh[i] = sh_start[i];
    op.sh_valid = 1;
    op.on = 1;
    pll_r0 = op.r0 = 0x0042;
    irq_off(); cmd[0x0D] &= (uint8_t)~4u; irq_on();
    op.bit2 = 0; op.seen[9] = 0;
    op.lo = 0;
    op.started = 1;
    if (!op.want_hz) { pll_power(0); return; }                  /* no frequency yet: powered down */
    if (op.want_hz >= F_DIRECT) { op.pending = 1; return; }     /* LO registers, calibration, word: tune() */
    op.r0 = 0x0043;                                             /* below 25 MHz: stays up, calibration, the word (ICOM) */
    pll_write(0, 0x0043);
    op.pending = 0;
    op.tx = op.want_tx;
    op.hz = op.want_hz;
    op.word = with_offset(op.want_hz);
    fpga_word(op.word);
}

/* 0D bit 4 (stock 0x080027B2 -> 0x08002CC0): every register again from the shadow, in the order of the
 * start-up set, then R0 - only while the PLL is powered up */
static void pll_rewrite(void)
{
    extern const struct pll_reg { uint8_t reg; uint16_t val; } pll_tab[];
    extern const unsigned pll_tab_n;
    if (!op.on) return;
    for (unsigned i = 0; i < pll_tab_n; i++) {
        uint8_t r = pll_tab[i].reg;
        uint16_t v = pll_tab[i].val;
        if (r >= 17 && r <= 22 && op.sh_valid) v = op.sh[22 - r];
        if (r == 23) v = 0x0344;
        pll_write(r, v);
    }
    pll_write(0, op.r0);
}

/* command bytes 03..05 (stock 0x08002502..0x08002530): offset 04..05 (4 BCD digits, Hz) on the tuning word,
 * in receive when 03 bit 0, with a TX bit (0B bit 0 or 1) when 03 bit 1; 03 bit 2 = subtract. LO unchanged. */
static uint32_t with_offset(uint32_t w)
{
    int apply = op.tx ? (op.offm & 2) : (op.offm & 1);
    if (!apply) return w;
    return (op.offm & 4) ? (w > op.off ? w - op.off : 0u) : w + op.off;     /* (ICOM would wrap below 0) */
}

static void lo_registers(uint32_t lo, uint16_t r[6])            /* stock 0x080028D8 */
{
    const struct lo_range *e = lo_tab;
    struct lo_range c;
    uint32_t fpd, num;
    uint64_t x, n;
    if (op.plan == IFP_CENTRED) {                               /* ifplan.h: ICOM's default set, the plan's divider */
        const struct ifp_div *d = ifp_divider(lo);
        c = lo_tab[0];
        c.d2 = d->d2; c.c2 = d->c2; c.d1 = d->d1; c.c1 = d->c1;
        e = &c;
    } else while (lo >= e->lim) e++;
    fpd = e->r * PLL_FPD / ((uint32_t)e->a * e->b);
    x = (uint64_t)lo * e->d1 * e->d2;
    n = x / fpd;
    num = (uint32_t)(((x - n * fpd) * e->den / (fpd >> 2) + 2u) >> 2);
    r[0] = (uint16_t)(0x8060u | ((uint32_t)e->c2 << 10 & 0x1C00u) | ((uint32_t)e->c1 << 8 & 0x0300u) | (e->r & 0x1Fu));
    r[1] = (uint16_t)((uint32_t)e->b << 8 | e->a);
    r[2] = (uint16_t)(0x3000u | ((uint32_t)n & 0x0FFFu));
    r[3] = (uint16_t)e->den;
    r[4] = (uint16_t)num;
    r[5] = (uint16_t)((e->den >> 16 & 0xFFu) << 8 | (num >> 16 & 0xFFu));
}

/* the LO registers that differ from the shadow, then R0 with FCAL_EN (VCO calibration: the lock detector, UNLK, main CPU, follows) */
static void lo_apply(uint32_t lo)
{
    uint16_t r[6];
    lo_registers(lo, r);
    for (unsigned i = 0; i < 6; i++)
        if (!op.sh_valid || r[i] != op.sh[i]) { pll_write(sh_reg[i], r[i]); op.sh[i] = r[i]; }
    op.sh_valid = 1;
    op.r0 = 0x0043;
    pll_write(0, 0x0043);
    op.lo = lo;
}

/* First FD 15 from 25 MHz up after the chip enable (2026-12-21, radio: out/radio2/pll_reboot_2026-12-21.txt, 15 of 15 boots at
 * 50.1 / 60 / 70.2 MHz): the first start - RESET R0 2000 (shadow 0: POWERDOWN 0, F1 selected, R0[5:1] 0), the start-up set, the LO
 * registers, R0 0043 - did not lock on the low-VHF LO (88.95 .. 109 MHz), with the CE wait of 200 us or 2 ms alike; main's relock,
 * FD 15 7.074 MHz (R23 0304, R0 1042 = powered down) and FD 15 f again (RESET R0 3042: the reset with POWERDOWN 1 and F2, the same
 * set and LO words, R0 0043 leaving power-down WITH the calibration), locked every time. On the emulator the two starts differ
 * only in the RESET word (emu/test_operate.py PowerUpSequence). ICOM's own sub never starts that way: at boot ICOM's main sends
 * FC 0D 03 without a frequency (RESET 2000, the set, powered down), and every later start resets from that power word.
 * So the first start here is that radio sequence, word for word, without the 300 ms timeout: the 2.12 start, PLL_PRIME_US for
 * the calibration to end, powered down, then the restart below. Not a cure proven in the chip: the v84 relock in main stays. */
uint16_t pll_primes;                                            /* first starts primed since reset (console `o`) */
static void pll_prime(uint32_t hz)
{
    op.want_hz = hz;
    pll_start();
    op.pending = 0;
    lo_apply(ifp_lo(hz, op.plan));
    delay_us(PLL_PRIME_US);
    pll_power(0);
    op.lo = 0;
    pll_primes++;
}

/* PLL and tuning word for hz. flags: bit 0 PLL on afterwards, bit 1 PLL started here, bit 2 PLL power
 * state or registers changed here, bit 3 the first start was primed (pll_prime). -> number of PLL words written */
static unsigned tune(uint32_t hz, uint8_t *flags, int offset);
unsigned op_tune(uint32_t hz, unsigned plan, uint8_t *flags)
{
    if (plan != op.plan) { op.plan = (uint8_t)plan; op.lo = 0; }   /* another register set for the same LO value: written again */
    return tune(hz, flags, 0);
}
static unsigned tune(uint32_t hz, uint8_t *flags, int offset)
{
    unsigned n0 = pll_words, f = 0;
    if (!offset && hz >= F_DIRECT && (!op.started || !op.on)) {
        /* FD 15 from 25 MHz up with the PLL down or never started: a full restart (RESET, start-up set - powered up -,
         * then the LO registers and FCAL below), the sequence ICOM's application runs on the radio for every tune
         * (main: FC 0D 03 + frequency). 2.10 powered up with R23 0344 + R0 0042 from R0 1042 instead: never locked
         * on the radio (2026-12-08, UNLK low at 28 / 50 / 144 / 432 MHz). Never started since the chip enable: primed first. */
        if (!op.started) { pll_prime(hz); f |= 8; }
        op.want_hz = hz;
        pll_start();
        op.pending = 0;
        f |= 2 | 4;
    }
    if (!op.started) { pll_start(); f |= 2; }
    if (hz < F_DIRECT) {
        if (op.on) { pll_power(0); f |= 4; }
        op.lo = 0;
        op.word = hz;
    } else {
        uint32_t lo = ifp_lo(hz, op.plan);
        if (!op.on) { pll_power(1); f |= 4; }
        if (lo != op.lo || !op.sh_valid) { lo_apply(lo); f |= 4; }
        op.word = hz + IFP_FS - lo;                             /* = FS - IF (stock plan: f mod 1 MHz + 25.162 MHz) */
    }
    if (op.on) f |= 1;
    op.hz = hz;
    if (offset) op.word = with_offset(op.word);
    fpga_word(op.word);
    if (flags) *flags = (uint8_t)f;
    return pll_words - n0;
}

static int bcd_hz(const uint8_t *b, uint32_t *hz)               /* 5 bytes, 10 digits of Hz */
{
    uint32_t v = 0;
    if (b[0] > 0x09) return -1;                                 /* 1 GHz and more: not a frequency of this radio */
    for (unsigned i = 0; i < 5; i++) {
        if ((b[i] >> 4) > 9 || (b[i] & 15) > 9) return -1;
        v = v * 100u + (b[i] >> 4) * 10u + (b[i] & 15);
    }
    *hz = v;
    return 0;
}

static int bcd4(const uint8_t *b, uint16_t *v)                  /* stock 0x080048CC: 2 bytes, 4 digits */
{
    if ((b[0] >> 4) > 9 || (b[0] & 15) > 9 || (b[1] >> 4) > 9 || (b[1] & 15) > 9) return -1;
    *v = (uint16_t)((b[0] >> 4) * 1000u + (b[0] & 15) * 100u + (b[1] >> 4) * 10u + (b[1] & 15));
    return 0;
}

/* main loop, mode 0 only: the stock frames. 0D bits 0, 4, 5 are one-shot requests (kept set by link.c until
 * taken here, as ICOM's 0x08003D52 / 0x08003DD0 / 0x08003DEC clear them); 0D bit 2 is a level. */
void op_poll(void)
{
    uint8_t now[10], rq;
    uint32_t hz;
    uint16_t off;
    irq_off();
    for (unsigned i = 0; i < 5; i++) now[i] = cmd[6 + i];
    now[5] = cmd[0x0B] & 3;
    now[6] = cmd[3]; now[7] = cmd[4]; now[8] = cmd[5];
    now[9] = cmd[0x0D] & 4;
    rq = cmd[0x0D] & 0x31;
    if (gate_busy()) rq = 0;                                    /* no PLL / word changes under an open gate: kept for later */
    cmd[0x0D] &= (uint8_t)~rq;
    irq_on();
    if (rq & 1) { pll_start(); now[9] = 0; }
    for (unsigned i = 0; i < 9; i++)
        if (now[i] != op.seen[i]) {
            for (unsigned k = 0; k < 9; k++) op.seen[k] = now[k];
            if (bcd_hz(now, &hz) == 0 && hz) {
                op.want_hz = hz; op.want_tx = now[5] ? 1 : 0; op.pending = 1;
                op.offm = now[6];
                if (bcd4(&now[7], &off) == 0) op.off = off;
            }
            break;
        }
    if (op.started && now[9] != op.seen[9] && !gate_busy()) {  /* stock 0x080026A2: power on a change of bit 2 */
        int down = now[9] || (op.want_hz && op.want_hz < F_DIRECT);
        op.seen[9] = now[9];
        if (down && op.on) { pll_power(0); op.lo = 0; }
        else if (!down && !op.on) {
            pll_power(1);
            op.r0 = 0x0043;                                     /* VCO calibration after the power-up (as ICOM) */
            pll_write(0, 0x0043);
        }
    }
    if (op.pending && op.started) {
        op.pending = 0;
        op.tx = op.want_tx;
        (void)tune(op.want_hz, 0, 1);
    }
    if (op.started && (rq & 0x10)) pll_rewrite();
    if (op.started && (rq & 0x20) && op.hz) fpga_word(op.word);
}

/* what the transmit hold asks: 0 ok (*band set), 1 PLL not started, 2 no frequency */
int op_ready(uint8_t *band)
{
    if (!op.started) return 1;
    if (!op.hz || op.pending) return 2;
    *band = (uint8_t)op_band(op.hz);
    return 0;
}

static unsigned op_flags(void)
{
    return (op.started ? 1u : 0u) | (op.on ? 2u : 0u) | (op.tx ? 4u : 0u) |
           ((RCC_APB2ENR & (1u << 14)) && (USART1->CR1 & 1) ? 8u : 0u);
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xFFFF); }

/* FD 34: mode, flags, band, frequency, LO, tuning word, R22, R20, R18, PLL words since reset, IF plan (2.12) */
unsigned op_status(uint8_t *o)
{
    o[0] = mode; o[1] = (uint8_t)op_flags(); o[2] = (uint8_t)op_band(op.hz);
    put32(o + 3, op.hz); put32(o + 7, op.lo); put32(o + 11, op.word);
    put16(o + 15, op.sh[0]); put16(o + 17, op.sh[2]); put16(o + 19, op.sh[4]); put16(o + 21, pll_words); o[23] = op.plan;
    return 24;
}

void op_console(void)
{
    con_printf("op %u Hz tx %u band %u lo %u word %u pll %s%s plan %s primed %u\n", op.hz, op.tx, op_band(op.hz), op.lo, op.word,
               op.on ? "on" : "off", op.started ? "" : " (not started)", op.plan ? "centred" : "stock", pll_primes);
}

uint32_t op_lo(void) { return op.lo; }
uint32_t op_word(void) { return op.word; }
