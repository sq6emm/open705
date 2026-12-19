/*
 * ADSP-2147x IOP peripherals (host-independent): register store, programmable interrupt routing
 * (PICR0-3), SPORT0-7 chained DMA, SPIB slave (CPU command link) with chained DMA, primary SPI
 * master with DMA and a built-in SPI NOR (the configuration flash IC553 on the DPI pins), FLAGS
 * pin hooks, DPI interrupt latch. Register layouts: ADSP-214xx SHARC Processor Hardware Reference
 * rev 1.1 (TCBs table 3-15/3-16, CPx table 3-11, SPCTLx A-84, SPICTL A-115, SPIDMAC A-116,
 * SPISTAT A-118, default interrupt routing A-6, EPDATA flag mux table 24-15).
 * See docs/research/sharc_core.md for what is modelled and what is a guess.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sharc_iop.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static void ilog(SharcIop *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
SH_FAST static void ilog(SharcIop *s, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    if (!s->host.log && !s->verbose) {
        return;                 /* nobody shows it: skip the formatting */
    }
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (s->host.log) s->host.log(s->host.opaque, buf);
    else if (s->verbose) fprintf(stderr, "sharc-iop: %s\n", buf);
}

/* ---- interrupt routing ---------------------------------------------------- */

#define PICR0 0x2200
/* peripheral source codes (HWR table A-6) */
enum {
    SRC_DAIHI = 0, SRC_SPIHI = 1, SRC_GPT0 = 2, SRC_SP1 = 3, SRC_SP3 = 4, SRC_SP5 = 5,
    SRC_SP0 = 6, SRC_SP2 = 7, SRC_SP4 = 8, SRC_EPDM0 = 9, SRC_GPT1 = 10, SRC_SP7 = 11,
    SRC_DAILI = 12, SRC_EPDM1 = 13, SRC_DPI = 14, SRC_MTM = 15, SRC_SP6 = 16,
    SRC_SPIBLI = 18, SRC_TWI = 0x17, SRC_ACC0 = 0x1B, SRC_ACC1 = 0x1C,
};
static const int sport_src[8] = { SRC_SP0, SRC_SP1, SRC_SP2, SRC_SP3, SRC_SP4, SRC_SP5, SRC_SP6, SRC_SP7 };

SH_FAST static void iop_irq(SharcIop *s, int src)
{
    for (int p = 0; p < 19; p++) {
        uint32_t r = s->reg[PICR0 + p / 6];
        int f = (r >> (5 * (p % 6))) & 31;
        if (f == src) {
            sharc_core_raise(s->core, SH_INT_P0 + p);
            s->nirq[p]++;
        }
    }
}

/* ---- DMA helpers ------------------------------------------------------------ */

SH_FAST static inline uint32_t tcb_addr(uint32_t cp)
{
    return 0x80000 | (cp & 0x7FFFF);
}

/* DMA index registers hold 19-bit internal normal-word addresses */
SH_FAST static inline uint32_t dma_addr(uint32_t ii)
{
    /* the internal index registers are 19 bits wide (HWR table 3-11): normal-word internal
     * memory 0x80000 + (II & 0x7FFFF); the program's IISPI = addr - 0x80000 relies on it */
    return 0x80000 | (ii & 0x7FFFF);
}

/* an accelerator moves a whole buffer in one core cycle: mark the block(s) of its two ends as
 * DMA-accessed (anomalies 15000005 / 15000024) and move the words through the unmarked paths */
SH_FAST static void dma_mark_range(SharcCore *c, uint32_t a0, uint32_t a1)
{
    sharc_dma_mark(c, a0);
    sharc_dma_mark(c, a1);
}

/* load the TCB that `cp` points to into the channel registers (ii, im, c, cp) */
SH_FAST static void dma_load_tcb(SharcIop *s, uint32_t *regs4, uint32_t cp, bool *pci)
{
    uint32_t a = tcb_addr(cp);
    SharcCore *c = s->core;
    /* CP points at the TCB's last word: II at CP, IM at CP-1, C at CP-2, next CP at CP-3
     * (the order the chain loader fetches it; matches the CCES TCBs in the Icom program) */
    regs4[0] = sharc_dma_read32(c, a);          /* index */
    regs4[1] = sharc_dma_read32(c, a - 1);      /* modifier */
    regs4[2] = sharc_dma_read32(c, a - 2);      /* count */
    regs4[3] = sharc_dma_read32(c, a - 3);      /* next CP */
    *pci = (cp & 0x80000) != 0;
}

/* ---- event scheduling ---------------------------------------------------------- */

SH_FAST static void sched_update(SharcIop *s)
{
    uint64_t m = UINT64_MAX;
    for (int k = 0; k < SH_EV_N; k++) {
        if (s->due[k] < m) m = s->due[k];
    }
    s->next_due = m;
}

SH_FAST static inline void sched_set(SharcIop *s, int ev, uint64_t at)
{
    s->due[ev] = at;
#ifdef SHARC_HAS_IOP_HOOKS
    if (!s->in_events && at != UINT64_MAX) {
        /* scheduled from a register access in the middle of a core slice: end the slice at the
         * next instruction so the event is not late by up to a slice */
        s->core->stop_req = true;
        s->core->irq_dirty = true;
    }
#endif
    if (at < s->next_due) s->next_due = at;
    else sched_update(s);
}

SH_FAST static inline uint64_t iop_now(SharcIop *s)
{
    return s->core->cycles;
}

/* the model's cycle counter is a time base of core_hz (245.76 MHz, the 705's CCLK); when PMCTL
 * sets a slower CCLK the core is held for the difference (sharc_iop_tick), and peripheral times
 * given in CCLK / PCLK cycles convert with these */
SH_FAST static inline uint64_t ccyc(SharcIop *s, uint64_t n)
{
    return s->cclk_hz == s->core_hz ? n : (uint64_t)((unsigned __int128)n * s->core_hz / s->cclk_hz);
}

SH_FAST static inline uint64_t cdiv(SharcIop *s, uint64_t ticks)
{
    return s->cclk_hz == s->core_hz ? ticks : (uint64_t)((unsigned __int128)ticks * s->cclk_hz / s->core_hz);
}

/* CCLK from the PLL settings (datasheet p.25: fVCO = 2 PLLM fINPUT, CCLK = fVCO / PLLD,
 * fINPUT = CLKIN or CLKIN / 2 with INDIV; bypass: CCLK = fINPUT). The model cannot run faster
 * than its time base: a CCLK above 245.76 MHz is held at it [G-limitation] */
SH_FAST static void pll_update(SharcIop *s)
{
    uint64_t fin = s->clkin_hz / (s->pll_indiv ? 2 : 1);
    uint64_t f = s->pll_bp ? fin : 2ull * s->pll_m * fin / s->pll_d;
    if (f > s->core_hz) {
        if (s->cclk_hz != s->core_hz) ilog(s, "PLL: CCLK %llu Hz above the model's %u Hz time base", (unsigned long long)f, s->core_hz);
        f = s->core_hz;
    }
    if (f == 0) f = 1;
    if (f != s->cclk_hz) {
        ilog(s, "PLL: CCLK %llu Hz (PMCTL %08x, cycle %llu)", (unsigned long long)f, s->reg[IOP_PMCTL],
             (unsigned long long)s->core->cycles);
        s->cclk_hz = (uint32_t)f;
        s->route_dirty = true;                      /* SPORT master periods */
#ifdef SHARC_HAS_IOP_HOOKS
        s->core->stop_req = true;                   /* the slice bound depends on CCLK */
        s->core->irq_dirty = true;
#endif
    }
}

/* ---- SPORTs ------------------------------------------------------------------ */
/*
 * HWR rev 1.1 ch. 11 and A-157..A-173. Per frame (FS) a channel moves one word in standard
 * mode, two (L/R) in I2S / left-justified mode (OPMODE = 1) and one per active slot in
 * multichannel (TDM) mode (SPMCTLx MCEA/MCEB, SPxCS0-3, NCH). Data flow per channel:
 *   DMA (SDEN): the word is read from / written to memory at its slot (no prefetch into the
 *     data buffer: Icom's program relies on the slot-time behaviour of the previous model; on
 *     silicon the DMA keeps the 2-word buffer full);
 *   core (SDEN = 0): TXSPxy / RXSPxy with the 2-stage buffer (data register + shift register),
 *     DXS status in SPCTLx, the "buffer not full / not empty" interrupt, DERR (underflow /
 *     overflow) to SPERRCTLx / SPERRSTAT / SPERRI.
 * Word format at the pin (a 32-bit slot, MSB first, as the board streams use it): SLEN bits
 * left-aligned; receive right-justifies with zero fill or sign extension (DTYPE), LSBF reverses
 * the bits in standard / multichannel mode, PACK splits a 32-bit buffer word into two slots
 * (bits 15..0 first). Companding (DTYPE 1x) is not modelled (data passes linear).
 * Routing (SRU, HWR A-123..A-150): every channel's data pin comes from SRU_PINx / SRU_PBENx
 * (transmit) or SRU_DATx (receive). DAI pins with board nets (sharc.md table 5 / SM p.81) reach
 * the board hooks as the Icom slot that uses the pin (host sport_tx/sport_rx index); a receiver
 * routed from another SPORT's output (directly or through a pin it drives) gets that channel's
 * last slot (loopback); LOW / HIGH give 0 / all ones; a pin without a net reads 0 [G].
 * Frame clock per SPORT: the FPGA's BCLK (DAI_P04) and FRM (DAI_P14) drive the board's
 * 48 kHz frame; a master (ICLK/IFS, MSTR in I2S mode) or a SPORT slaved to another master /
 * BCLK with internal FS runs on its own period from DIVx: SCLK = PCLK / (4 (CLKDIV + 1)),
 * FS every FSDIV + 1 SCLKs (I2S / LJ: per channel, so a frame is 2 (FSDIV + 1)) [HWR 11-10].
 */

static const uint32_t sport_base[8] = { 0xC00, 0xC00, 0x400, 0x400, 0x800, 0x800, 0x4800, 0x4800 };

#define SPC_SPEN_A   (1u << 0)
#define SPC_LSBF     (1u << 3)
#define SPC_PACK     (1u << 9)
#define SPC_ICLK     (1u << 10)     /* MSTR in I2S / LJ mode */
#define SPC_OPMODE   (1u << 11)
#define SPC_IFS      (1u << 14)
#define SPC_SDEN_A   (1u << 18)
#define SPC_SCHEN_A  (1u << 19)
#define SPC_SDEN_B   (1u << 20)
#define SPC_SCHEN_B  (1u << 21)
#define SPC_BHD      (1u << 23)
#define SPC_SPEN_B   (1u << 24)
#define SPC_SPTRAN   (1u << 25)
#define SPC_RO       0xFC000000u    /* DERR_B, DXS_B, DERR_A, DXS_A */

static inline uint32_t sp_ctl_addr(int sp) { return sport_base[sp] + (sp & 1); }
static inline uint32_t sp_div_addr(int sp) { return sport_base[sp] + 2 + (sp & 1); }
static inline uint32_t sp_mctl_addr(int sp) { return sport_base[sp] + ((sp & 1) ? 0x17 : 0x04); }
static inline uint32_t sp_cs_addr(int sp) { return sport_base[sp] + ((sp & 1) ? 0x09 : 0x05); }
static inline uint32_t sp_err_addr(int sp) { return sport_base[sp] + 0x18 + (sp & 1); }
static inline uint32_t sp_ctln_addr(int sp) { return sport_base[sp] + 0x1A + (sp & 1); }
/* TXSPxA, RXSPxA, TXSPxB, RXSPxB */
static inline uint32_t sp_data_addr(int sp) { return sport_base[sp] + 0x60 + (sp & 1) * 4; }

SH_FAST static uint32_t *sport_dma_regs(SharcIop *s, int sp, int ch)
{
    /* II, IM, C, CP for A at +0x40 (even) / +0x48 (odd), B at +4 */
    uint32_t a = sport_base[sp] + 0x40 + (sp & 1) * 8 + ch * 4;
    return &s->reg[a];
}

SH_FAST static uint32_t sport_ctl(SharcIop *s, int sp)
{
    return s->reg[sp_ctl_addr(sp)];
}

SH_FAST static inline bool sp_mce(SharcIop *s, int sp, int ch)
{
    return (s->reg[sp_mctl_addr(sp)] >> (ch ? 23 : 0)) & 1;
}

SH_FAST static inline bool sp_enabled(SharcIop *s, int sp, int ch, uint32_t ctl)
{
    return (ctl & (ch ? SPC_SPEN_B : SPC_SPEN_A)) || sp_mce(s, sp, ch);
}

SH_FAST static inline bool sp_dma_mode(uint32_t ctl, int ch)
{
    return (ctl & (ch ? SPC_SDEN_B : SPC_SDEN_A)) != 0;
}

/* --- SRU decode (DAI) --- */

/* board nets on the DAI pins (index = pin 1..20): the Icom slot sp*2+ch that uses the net,
 * -1 = no net, -2 = BCLK (FPGA), -3 = FRM (FPGA). Direction: dai_net_out. [C nets, sharc.md] */
static const int8_t dai_net[21] = { -1, 8, 15, 4, -2, 12, 9, 6, 10, 11, 13, 0, 2, 5, -3, -1, -1, -1, -1, 7, 14 };
static const uint8_t dai_net_out[21] = { 0, 0, 1, 1, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 1 };

/* group D code of SPORT sp channel ch's data output */
SH_FAST static inline int sp_dout_code(int sp, int ch)
{
    return sp < 6 ? 0x14 + sp * 2 + ch : 0x2C + (sp - 6) * 2 + ch;
}

SH_FAST static inline int dai_pin_src(SharcIop *s, int p)          /* SRU_PINx field (group D) */
{
    return (s->reg[0x2460 + (p - 1) / 4] >> (7 * ((p - 1) % 4))) & 0x7F;
}

SH_FAST static inline int dai_pin_en_code(SharcIop *s, int p)      /* SRU_PBENx field (group F) */
{
    return (s->reg[0x2478 + (p - 1) / 5] >> (6 * ((p - 1) % 5))) & 0x3F;
}

/* is DAI pin p driven by the DSP (pin buffer enabled)? */
SH_FAST static bool dai_pin_driven(SharcIop *s, int p)
{
    int e = dai_pin_en_code(s, p);
    if (e == 1) return true;                        /* HIGH */
    if (e >= 0x08 && e <= 0x27) {                   /* SPORTn CLK/FS/DA/DB_PBEN_O */
        int sp = (e - 8) / 4, what = (e - 8) & 3;
        uint32_t ctl = sport_ctl(s, sp);
        if (what >= 2) return (ctl & SPC_SPTRAN) != 0;          /* data: when transmitting */
        if (what == 0) return (ctl & SPC_ICLK) != 0;            /* clock: master */
        return (ctl & (SPC_IFS | ((ctl & SPC_OPMODE) ? SPC_ICLK : 0))) != 0;   /* FS */
    }
    return false;                                   /* LOW, MISCAx (not modelled) */
}

/* SRU_DATx field (group B) of the data input of SPORT sp channel ch */
SH_FAST static int sp_din_code(SharcIop *s, int sp, int ch)
{
    static const uint16_t pos[6][2][2] = {        /* [sp][ch] = {register, shift} */
        { { 0x2440, 0 }, { 0x2440, 6 } }, { { 0x2440, 12 }, { 0x2440, 18 } },
        { { 0x2440, 24 }, { 0x2441, 0 } }, { { 0x2441, 6 }, { 0x2441, 12 } },
        { { 0x2441, 18 }, { 0x2441, 24 } }, { { 0x2442, 0 }, { 0x2442, 6 } } };
    if (sp >= 6) {
        return (s->reg[0x2446] >> (6 * ((sp - 6) * 2 + ch))) & 0x3F;    /* SRU_DAT6 [G order] */
    }
    return (s->reg[pos[sp][ch][0]] >> pos[sp][ch][1]) & 0x3F;
}

/* channel (sp*2+ch) whose data output code is c (group B / D numbering), or -1 */
SH_FAST static int sp_chan_of_dout(int c)
{
    if (c >= 0x14 && c <= 0x1F) return c - 0x14;
    if (c >= 0x2C && c <= 0x2F) return 12 + (c - 0x2C);
    return -1;
}

/* DAI interrupt inputs DAI_INT_22-31 (SRU_EXT_MISCB fields 0-5, SRU_EXT_MISCA fields 0-3,
 * group E codes, HWR A-145): an input routed from a frame-rate signal sees a rising and a
 * falling edge every frame: FRM (DAI_PB14_O from the FPGA) or a master SPORT's FS */
/* PCG A/B (HWR 15, A-153 tables A-96/97): clock / frame sync = CLKIN / CLKxDIV / FSxDIV when
 * enabled with the CLKIN source; period in time-base ticks, 0 = none (external source, bypass
 * dividers 0/1, phase not modelled) */
SH_FAST static uint64_t pcg_period(SharcIop *s, int x, bool fs)
{
    uint32_t c0 = s->reg[0x24C0 + 2 * x], c1 = s->reg[0x24C1 + 2 * x];
    if (!(c0 & (fs ? (1u << 30) : (1u << 31)))) return 0;
    if (c1 & (fs ? (1u << 30) : (1u << 31))) return 0;     /* PCG_EXTx_I source */
    uint32_t div = (fs ? c0 : c1) & 0xFFFFF;
    if (div < 2) return 0;
    return (uint64_t)div * s->core_hz / s->clkin_hz;
}

SH_FAST static void dai_route(SharcIop *s)
{
    s->dai_frm_mask = 0;
    memset(s->dai_spfs_mask, 0, sizeof(s->dai_spfs_mask));
    for (int n = 22; n < 32; n++) {
        uint32_t r = n < 28 ? s->reg[0x2471] : s->reg[0x2470];
        int code = (r >> (5 * (n < 28 ? n - 22 : n - 28))) & 31;
        if (code == 0xD && !dai_pin_driven(s, 14)) s->dai_frm_mask |= 1u << n;
        else if (code >= 0x14 && code <= 0x19) s->dai_spfs_mask[code - 0x14] |= 1u << n;
    }
}

SH_FAST static void dai_edges(SharcIop *s, uint32_t mask)
{
    uint32_t bits = mask & (s->reg[0x2481] | s->reg[0x2480]);   /* IMASK_RE | IMASK_FE */
    if (!bits) return;
    uint32_t hi = bits & s->reg[0x2484], lo = bits & ~s->reg[0x2484];   /* DAI_IRPTL_PRI */
    if (hi) { uint32_t o = s->reg[0x2488]; s->reg[0x2488] |= hi; if (!o) iop_irq(s, SRC_DAIHI); }
    if (lo) { uint32_t o = s->reg[0x2489]; s->reg[0x2489] |= lo; if (!o) iop_irq(s, SRC_DAILI); }
}

SH_FAST static void sport_route(SharcIop *s)
{
    s->route_dirty = false;
    dai_route(s);
    /* open705 (wide IQ, docs/BANDWIDTH.md): a DAI pin whose source is another pin (group D codes 0x00..0x13 = DAI_PB01_O..PB20_O
     * [D HWR table A-79]) and whose buffer is enabled repeats that pin: the words of the input net appear on the output net.
     * The word is copied when a SPORT receiver fetches the input net's slot (sp_rx_slot); a net that no enabled receiver
     * fetches is moved by sport_frame, two slots per frame. */
    memset(s->pin_thru, 0, sizeof s->pin_thru);
    for (int p = 1; p <= 20; p++) {
        int c = dai_pin_src(s, p);
        if (c < 0x14 && dai_pin_driven(s, p) && dai_net[p] >= 0 && dai_net_out[p]) {
            int q = c + 1;
            if (dai_net[q] >= 0 && !dai_net_out[q] && !dai_pin_driven(s, q)) s->pin_thru[dai_net[q]] |= (uint16_t)(1u << dai_net[p]);
        }
    }
    for (int sp = 0; sp < 8; sp++) {
        for (int ch = 0; ch < 2; ch++) {
            SharcSpRoute *r = &s->sproute[sp][ch];
            int oc = sp_dout_code(sp, ch);
            r->ntx = 0;
            for (int p = 1; p <= 20 && r->ntx < 4; p++) {
                if (dai_pin_src(s, p) == oc && dai_pin_driven(s, p)) {
                    r->tx_net[r->ntx++] = dai_net_out[p] ? dai_net[p] : -1;
                }
            }
            /* receive side */
            if ((s->reg[sp_mctl_addr(sp)] | s->reg[sp_mctl_addr(sp ^ 1)]) & (1u << 12)) {   /* SPL: loopback pair */
                r->rx_kind = 3;
                r->rx_net = (int8_t)((sp ^ 1) * 2 + ch);
                continue;
            }
            int c = sp_din_code(s, sp, ch);
            if (c < 0x14) {
                int p = c + 1, src;
                if (dai_pin_driven(s, p) && (src = sp_chan_of_dout(dai_pin_src(s, p))) >= 0) {
                    r->rx_kind = 3;
                    r->rx_net = (int8_t)src;
                } else if (!dai_pin_driven(s, p) && dai_net[p] >= 0 && !dai_net_out[p]) {
                    r->rx_kind = 2;
                    r->rx_net = dai_net[p];
                } else {
                    r->rx_kind = 0;                 /* no board net on the pin [G: pull-down] */
                }
            } else if (sp_chan_of_dout(c) >= 0) {
                r->rx_kind = 3;
                r->rx_net = (int8_t)sp_chan_of_dout(c);
            } else if (c == 0x3F) {
                r->rx_kind = 1;
            } else {
                r->rx_kind = 0;
            }
        }
    }
    /* frame clocks */
    for (int sp = 0; sp < 8; sp++) {
        uint32_t ctl = sport_ctl(s, sp), div = s->reg[sp_div_addr(sp)];
        bool i2s = (ctl & SPC_OPMODE) && !sp_mce(s, sp, 0) && !sp_mce(s, sp, 1);
        bool ifs = i2s ? (ctl & SPC_ICLK) != 0 : (ctl & SPC_IFS) != 0;
        bool iclk = (ctl & SPC_ICLK) != 0;
        uint64_t clkdiv = ((div >> 1) & 0x7FFF), fsdiv = div >> 16;
        uint64_t sclk;                              /* core cycles per SCLK, 0 = none */
        int cs = sp < 6 ? (s->reg[0x2430] >> (5 * sp)) & 31 : (s->reg[0x2435] >> (5 * (sp - 6))) & 31;
        int fsrc = sp < 6 ? (s->reg[0x2450] >> (5 * sp)) & 31 : (s->reg[0x2454] >> (5 * (sp - 6))) & 31;
        if (iclk) {
            sclk = ccyc(s, 8 * (clkdiv ? clkdiv + 1 : 2));   /* PCLK / (4 (CLKDIV + 1)), PCLK = CCLK / 2 */
        } else if (cs == 3 && !dai_pin_driven(s, 4)) {
            sclk = 80;                              /* BCLK from the FPGA: 64 fs = 3.072 MHz */
        } else if ((cs == 0x1C || cs == 0x1D) && pcg_period(s, cs - 0x1C, false)) {
            sclk = pcg_period(s, cs - 0x1C, false);   /* PCG_CLKA/B_O */
        } else if (cs >= 0x14 && cs <= 0x19 && (sport_ctl(s, cs - 0x14) & SPC_ICLK)) {
            uint32_t d2 = s->reg[sp_div_addr(cs - 0x14)];
            sclk = ccyc(s, 8 * (((d2 >> 1) & 0x7FFF) + 1));
        } else {
            sclk = 0;                               /* PCG / pins without a clock: none */
        }
        if (!ifs && fsrc == 0xD && !dai_pin_driven(s, 14)) {
            s->sp_clk[sp] = 0;                      /* FRM from the FPGA: the board frame */
        } else if (ifs && sclk) {
            s->sp_clk[sp] = 1;
            s->sp_period[sp] = sclk * (fsdiv + 1) * (i2s ? 2 : 1);
        } else if (!ifs && (fsrc == 0x1C || fsrc == 0x1D) && pcg_period(s, fsrc - 0x1C, true)) {
            s->sp_clk[sp] = 1;                      /* PCG_FSA/B_O */
            s->sp_period[sp] = pcg_period(s, fsrc - 0x1C, true);
        } else if (!ifs && fsrc >= 0x14 && fsrc <= 0x19) {
            int m = fsrc - 0x14;                    /* slaved to SPORTm's FS */
            uint32_t c2 = sport_ctl(s, m), d2 = s->reg[sp_div_addr(m)];
            bool i2 = (c2 & SPC_OPMODE) != 0;
            if ((i2 ? (c2 & SPC_ICLK) : (c2 & SPC_IFS)) && (c2 & SPC_ICLK)) {
                s->sp_clk[sp] = 1;
                s->sp_period[sp] = ccyc(s, 8 * (((d2 >> 1) & 0x7FFF) + 1) * ((d2 >> 16) + 1) * (i2 ? 2 : 1));
            } else {
                s->sp_clk[sp] = 2;
            }
        } else {
            s->sp_clk[sp] = 2;
        }
    }
    for (int sp = 0; sp < 8; sp++) {
        if (((s->reg[sp_mctl_addr(sp)] | s->reg[sp_mctl_addr(sp ^ 1)]) & (1u << 12)) &&
            !(sport_ctl(s, sp) & SPC_SPTRAN)) {
            /* SPL: the transmitter of the pair is the master (HWR A-170) */
            s->sp_clk[sp] = s->sp_clk[sp ^ 1];
            s->sp_period[sp] = s->sp_period[sp ^ 1];
        }
        uint32_t ctl = sport_ctl(s, sp);
        bool on = sp_enabled(s, sp, 0, ctl) || sp_enabled(s, sp, 1, ctl);
        if (s->sp_clk[sp] == 1 && on && s->sp_period[sp]) {
            if (s->due[SH_EV_SPORT0 + sp] == UINT64_MAX) {
                /* the SPORT starts 3 SCLKs after enable (HWR 11-58); one period is close enough */
                sched_set(s, SH_EV_SPORT0 + sp, iop_now(s) + s->sp_period[sp]);
            }
        } else if (s->due[SH_EV_SPORT0 + sp] != UINT64_MAX) {
            s->due[SH_EV_SPORT0 + sp] = UINT64_MAX;
            sched_update(s);
        }
    }
}

SH_FAST static void sport_start(SharcIop *s, int sp, int ch)
{
    uint32_t ctl = sport_ctl(s, sp);
    SharcDmaCh *d = &s->sp_dma[sp][ch];
    uint32_t *r = sport_dma_regs(s, sp, ch);
    bool chain = ch ? (ctl >> 21) & 1 : (ctl >> 19) & 1;
    if (chain && !(r[3] & 0x7FFFF)) {
        /* chained with no chain pointer yet: the channel waits for a write to CPSPx (HWR 3,
         * "Starting Chain Loading") */
        d->active = false;
        return;
    }
    d->active = true;
    d->pci = false;
    if (chain && (r[3] & 0x7FFFF)) {
        uint32_t cp = r[3];
        dma_load_tcb(s, r, cp, &d->pci);
    }
    d->rx = !((ctl >> 25) & 1);
    ilog(s, "SPORT%d%c DMA start %s ii=%05x im=%d c=%d cp=%05x", sp, 'A' + ch, d->rx ? "rx" : "tx",
         r[0], (int)r[1], r[2], r[3]);
}

SH_FAST static void sp_buf_flush(SharcSpBuf *b)
{
    b->n = 0;
    b->pack_have = false;
    b->derr = false;
}

SH_FAST static void sport_ctl_write(SharcIop *s, int sp, uint32_t old, uint32_t v)
{
    for (int ch = 0; ch < 2; ch++) {
        uint32_t en = ch ? (1u << 24) : 1u, den = ch ? (1u << 20) : (1u << 18);
        bool was = (old & en) && (old & den), now = (v & en) && (v & den);
        if (now && !was) sport_start(s, sp, ch);
        if (!now) {
            if (s->sp_dma[sp][ch].active) {
                ilog(s, "SPORT%d%c stopped (SPCTL %08x -> %08x, pc %06x)", sp, 'A' + ch, old, v,
                     s->core->pc);
            }
            s->sp_dma[sp][ch].active = false;
        }
        /* SPEN 1 -> 0 flushes the data buffers (HWR A-160); so does a direction change */
        if (((old & en) && !(v & en)) || ((old ^ v) & SPC_SPTRAN)) {
            sp_buf_flush(&s->spb[sp][ch]);
        }
    }
    s->route_dirty = true;
}

/* DERR: transmit underflow / receive overflow (HWR 11-54) */
SH_FAST static void sp_error(SharcIop *s, int sp, int ch)
{
    SharcSpBuf *b = &s->spb[sp][ch];
    uint32_t *e = &s->reg[sp_err_addr(sp)];
    b->derr = true;
    if (sport_ctl(s, sp) & SPC_SPTRAN) s->sp_err_unf++; else s->sp_err_ovf++;
    if ((*e & (1u << ch)) && !(*e & (1u << (4 + ch)))) {
        *e |= 1u << (4 + ch);                       /* DERRx_STAT */
        sharc_core_raise(s->core, SH_INT_SPERRI);
    }
}

/* DMA side of a channel: one buffer word read (TX) / written (RX); count / chain / interrupt */
SH_FAST static void sp_dma_advance(SharcIop *s, int sp, int ch)
{
    SharcDmaCh *d = &s->sp_dma[sp][ch];
    uint32_t *r = sport_dma_regs(s, sp, ch);
    r[0] += r[1];
    if (--r[2] == 0) {
        uint32_t ctl = sport_ctl(s, sp);
        bool chain = ch ? (ctl >> 21) & 1 : (ctl >> 19) & 1;
        bool irq = d->pci || !chain;
        if (chain && (r[3] & 0x7FFFF)) {
            uint32_t cp = r[3];
            dma_load_tcb(s, r, cp, &d->pci);
        } else {
            d->active = false;
            irq = true;
        }
        if (irq) iop_irq(s, sport_src[sp]);
    }
}

SH_FAST static inline uint32_t rev_bits(uint32_t v, int n)
{
    uint32_t r = 0;
    for (int k = 0; k < n; k++) r |= ((v >> k) & 1u) << (n - 1 - k);
    return r;
}

/* G.711 companding (HWR 11-16: A-law / mu-law per CCITT G.711 on the A channels in standard and
 * multichannel mode; DTYPE 10 = mu-law, 11 = A-law). Linear data: right-justified two's
 * complement, 14 bits (mu-law) / 13 bits (A-law) [G for the justification: the G.711 linear
 * ranges]; compressed: 8 bits. */
SH_FAST static uint32_t g711_compress(uint32_t w, bool alaw)
{
    int32_t v = (int32_t)w;
    if (alaw) {
        v = (int32_t)(w << 19) >> 19;               /* 13-bit */
        int sign = v < 0 ? 0 : 0x80;
        int mag = v < 0 ? (-v - 1) : v;            /* ones' complement for negatives */
        if (mag > 0xFFF) mag = 0xFFF;
        int seg = 0;
        for (int t = mag >> 5; t; t >>= 1) seg++;
        int man = seg ? (mag >> seg) & 0xF : (mag >> 1) & 0xF;
        return (uint32_t)((sign | (seg << 4) | man) ^ 0x55);
    }
    v = (int32_t)(w << 18) >> 18;                   /* 14-bit */
    int sign = v < 0 ? 0x80 : 0;
    int mag = v < 0 ? -v : v;
    if (mag > 8159) mag = 8159;
    mag += 33;
    int seg = 0;
    for (int t = mag >> 6; t; t >>= 1) seg++;
    int man = (mag >> (seg + 1)) & 0xF;
    return (uint32_t)(~(sign | (seg << 4) | man) & 0xFF);
}

SH_FAST static uint32_t g711_expand(uint32_t c, bool alaw)
{
    if (alaw) {
        c ^= 0x55;
        int seg = (c >> 4) & 7, man = c & 0xF;
        int mag = seg ? ((man << 1) | 0x21) << (seg - 1) : (man << 1) | 1;
        return (uint32_t)((c & 0x80) ? mag : -mag);
    }
    c = ~c & 0xFF;
    int seg = (c >> 4) & 7, man = c & 0xF;
    int mag = (((man << 1) | 0x21) << seg) - 33;
    return (uint32_t)((c & 0x80) ? -mag : mag);
}

/* buffer word -> pin slot (MSB first, SLEN bits left-aligned) */
SH_FAST static inline uint32_t sp_fmt_tx(uint32_t ctl, int ch, uint32_t w, int slen)
{
    if (!ch && !(ctl & SPC_OPMODE) && ((ctl >> 2) & 1)) w = g711_compress(w, (ctl >> 1) & 1);   /* A ch */
    uint32_t v = slen == 32 ? w : (w & ((1u << slen) - 1));
    if ((ctl & SPC_LSBF) && !(ctl & SPC_OPMODE)) v = rev_bits(v, slen);
    return slen == 32 ? v : v << (32 - slen);
}

/* pin slot -> right-justified buffer word (zero fill / sign extension, HWR A-160) */
SH_FAST static inline uint32_t sp_fmt_rx(uint32_t ctl, int ch, uint32_t slot, int slen)
{
    uint32_t v = slen == 32 ? slot : slot >> (32 - slen);
    if ((ctl & SPC_LSBF) && !(ctl & SPC_OPMODE)) v = rev_bits(v, slen);
    if (slen < 32 && !(ctl & SPC_OPMODE)) {
        int dt = (ctl >> 1) & 3;
        bool sext = ch ? (dt & 1) : (dt == 1 || dt == 3 ? (dt & 1) : 0);
        if (ch == 0 && dt >= 2) return g711_expand(v & 0xFF, dt & 1);   /* companding */
        if (sext && (v >> (slen - 1)) & 1) v |= ~0u << slen;
    }
    return v;
}

/* the 32-bit word the transmitter puts in the next slot; false = nothing (DMA idle) */
SH_FAST static bool sp_tx_word(SharcIop *s, int sp, int ch, uint32_t ctl, uint32_t *w)
{
    SharcSpBuf *b = &s->spb[sp][ch];
    SharcDmaCh *d = &s->sp_dma[sp][ch];
    if (sp_dma_mode(ctl, ch)) {
        uint32_t *r = sport_dma_regs(s, sp, ch);
        if (!d->active || r[2] == 0) {
            if (d->active) d->active = false;
            return false;
        }
        *w = sharc_dma_read32(s->core, dma_addr(r[0]));
        s->sp_txcount[sp][ch]++;
        sp_dma_advance(s, sp, ch);
        return true;
    }
    if (b->n == 0) {
        sp_error(s, sp, ch);                        /* underflow: the last word goes out again */
        *w = b->q[0];
        return true;
    }
    *w = b->q[0];
    b->q[0] = b->q[1];
    b->n--;
    s->sp_txcount[sp][ch]++;
    /* the shifter took the buffered word: the buffer has room (HWR 11-43) */
    if (b->n == 1) iop_irq(s, sport_src[sp]);
    return true;
}

SH_FAST static void sp_rx_word(SharcIop *s, int sp, int ch, uint32_t ctl, uint32_t w)
{
    SharcSpBuf *b = &s->spb[sp][ch];
    SharcDmaCh *d = &s->sp_dma[sp][ch];
    if (sp_dma_mode(ctl, ch)) {
        uint32_t *r = sport_dma_regs(s, sp, ch);
        if (!d->active || r[2] == 0) {
            if (d->active) d->active = false;
            return;
        }
        sharc_dma_write32(s->core, dma_addr(r[0]), w);
        sp_dma_advance(s, sp, ch);
        return;
    }
    if (b->n == 2) {
        sp_error(s, sp, ch);                        /* overflow: the new word is lost */
        return;
    }
    b->q[b->n++] = w;
    iop_irq(s, sport_src[sp]);                      /* receive buffer not empty */
}

/* host / loopback value of a receiver's pin for one slot */
SH_FAST static uint32_t sp_rx_slot(SharcIop *s, int sp, int ch)
{
    SharcSpRoute *r = &s->sproute[sp][ch];
    uint32_t w = 0;
    switch (r->rx_kind) {
    case 1:
        return 0xFFFFFFFFu;
    case 2: {
        int net = r->rx_net;
        SharcSportQ *q = &s->sp_rxq[net >> 1][net & 1];
        if (s->host.sport_rx && s->host.sport_rx(s->host.opaque, net >> 1, net & 1, &w)) {
            /* host stream */
        } else if (q->n) {
            w = q->buf[q->rd];
            q->rd = (q->rd + 1) % SHARC_SPQ;
            q->n--;
        }
        for (unsigned m = s->pin_thru[net], o = 0; m && s->host.sport_tx; m >>= 1, o++)     /* open705: pin-to-pin routes of this net */
            if (m & 1) s->host.sport_tx(s->host.opaque, (int)(o >> 1), (int)(o & 1), w);
        return w;
    }
    case 3:
        return s->spb[r->rx_net >> 1][r->rx_net & 1].last_slot;
    default:
        return 0;
    }
}

SH_FAST static void sp_tx_slot(SharcIop *s, int sp, int ch, uint32_t slot)
{
    SharcSpRoute *r = &s->sproute[sp][ch];
    s->spb[sp][ch].last_slot = slot;
    for (int k = 0; k < r->ntx; k++) {
        int net = r->tx_net[k];
        if (net >= 0 && s->host.sport_tx) s->host.sport_tx(s->host.opaque, net >> 1, net & 1, slot);
    }
}

/* one slot of an enabled channel */
SH_FAST static void sport_word(SharcIop *s, int sp, int ch)
{
    uint32_t ctl = sport_ctl(s, sp);
    SharcSpBuf *b = &s->spb[sp][ch];
    if (!sp_enabled(s, sp, ch, ctl)) return;
    int slen = ((ctl >> 4) & 31) + 1;
    bool fast = slen == 32 && !(ctl & (SPC_PACK | SPC_LSBF)) && ((ctl & SPC_OPMODE) || !(ctl & 4));
    if (ctl & SPC_SPTRAN) {
        uint32_t w;
        if ((ctl & SPC_PACK) && b->pack_have) {
            w = b->pack;
            b->pack_have = false;
        } else {
            if (!sp_tx_word(s, sp, ch, ctl, &w)) return;
            if (ctl & SPC_PACK) {
                b->pack = w >> 16;                  /* second slot: bits 31..16 */
                b->pack_have = true;
                w &= 0xFFFF;
            }
        }
        sp_tx_slot(s, sp, ch, fast ? w : sp_fmt_tx(ctl, ch, w, slen));
    } else {
        /* DMA-mode channels with an idle DMA take no data (and pull nothing from the board) */
        if (sp_dma_mode(ctl, ch) && !(s->sp_dma[sp][ch].active && sport_dma_regs(s, sp, ch)[2])) {
            return;
        }
        uint32_t slot = sp_rx_slot(s, sp, ch);
        uint32_t w = fast ? slot : sp_fmt_rx(ctl, ch, slot, slen);
        if (ctl & SPC_PACK) {
            if (!b->pack_have) {
                b->pack = w & 0xFFFF;
                b->pack_have = true;
                return;
            }
            w = b->pack | (w << 16);
            b->pack_have = false;
        }
        if (sp == s->sp_slip_sp && ch == s->sp_slip_ch && s->sp_slip_cnt++ == s->sp_slip_at) {
            return;                                 /* (23Q) SR_SPORT_SLIP: one word lost (an overrun): the L / R pairing slips */
        }
        sp_rx_word(s, sp, ch, ctl, w);
    }
}

SH_FAST void sharc_iop_sport_rx(SharcIop *s, int sp, int ch, uint32_t word)
{
    SharcSportQ *q = &s->sp_rxq[sp][ch];
    if (q->n == SHARC_SPQ) {
        q->rd = (q->rd + 1) % SHARC_SPQ;
        q->n--;
    }
    q->buf[(q->rd + q->n) % SHARC_SPQ] = word;
    q->n++;
}

/* words per frame of a channel */
SH_FAST static int sp_words(SharcIop *s, int sp, int ch, uint32_t ctl)
{
    if (sp_mce(s, sp, ch)) {
        uint32_t mc = s->reg[sp_mctl_addr(sp)];
        int nch = ((mc >> 5) & 0x7F) + 1, n = 0;
        for (int k = 0; k < nch; k++) {
            if ((s->reg[sp_cs_addr(sp) + k / 32] >> (k % 32)) & 1) n++;
        }
        return n;
    }
    return (ctl & SPC_OPMODE) ? 2 : 1;              /* I2S / left-justified: L and R */
}

SH_FAST static bool sp_has_data(SharcIop *s, int sp, int ch, uint32_t ctl)
{
    if (!sp_enabled(s, sp, ch, ctl)) return false;
    if (sp_dma_mode(ctl, ch)) return s->sp_dma[sp][ch].active && sport_dma_regs(s, sp, ch)[2];
    return (ctl & SPC_SPTRAN) ? s->spb[sp][ch].n > 0 : s->spb[sp][ch].n < 2;
}

SH_FAST static void sport_frame_one(SharcIop *s, int sp)
{
    uint32_t ctl = sport_ctl(s, sp);
    if (s->sp_clk[sp] == 1 && !(ctl & SPC_OPMODE) && !sp_mce(s, sp, 0) && !sp_mce(s, sp, 1) &&
        (ctl & SPC_IFS)) {
        /* internal FS, standard mode. DIFS = 0: data-dependent frame sync, FS only when the
         * transmit buffer holds data / the receive buffer has room (FS_BOTH: both channels)
         * (HWR A-162 bit 15, A-164 bit 22) */
        if (!(ctl & 0x8000)) {
            bool a = sp_has_data(s, sp, 0, ctl), b = sp_has_data(s, sp, 1, ctl);
            bool both = sp_enabled(s, sp, 0, ctl) && sp_enabled(s, sp, 1, ctl) && (ctl & (1u << 22));
            if (both ? !(a && b) : !(a || b)) return;
        }
        /* a word longer than the frame (SLEN > FSDIV) is a frame sync error (HWR 11-11) */
        int slen = ((ctl >> 4) & 31) + 1;
        if ((uint32_t)slen > (s->reg[sp_div_addr(sp)] >> 16)) {
            uint32_t *e = &s->reg[sp_err_addr(sp)];
            if ((*e & 4) && !(*e & 0x40)) {
                *e |= 0x40;                         /* FSERR_STAT */
                sharc_core_raise(s->core, SH_INT_SPERRI);
            }
        }
    }
    if (!(ctl & SPC_SPTRAN) && (ctl & (1u << 22)) && sp_enabled(s, sp, 0, ctl) && sp_enabled(s, sp, 1, ctl) &&
        !sp_dma_mode(ctl, 0) && !sp_dma_mode(ctl, 1) && (s->spb[sp][0].n == 2 || s->spb[sp][1].n == 2)) {
        /* (23O) receive with FS_BOTH and both channels on, core-read: a full buffer on EITHER channel stops both - the frame's words
         * are lost on both (DERR_A and DERR_B, sticky). Radio, 23M: SPCTL3 = E54189F1 (A full, DERR_A; B empty, DERR_B) after 2 B
         * words, SPORT3 A (the scope link) never read [G: our reading of FS_BOTH = 1 for both channels in I2S, HWR table 11-9] */
        sp_error(s, sp, 0);
        sp_error(s, sp, 1);
        return;
    }
    if ((ctl & SPC_SPTRAN) && (ctl & (1u << 22)) && !s->sp_fsbtx_off && s->sp_clk[sp] == 0 && sp_enabled(s, sp, 0, ctl) &&
        sp_enabled(s, sp, 1, ctl) && !sp_dma_mode(ctl, 0) && !sp_dma_mode(ctl, 1) && (s->spb[sp][0].n == 0 || s->spb[sp][1].n == 0)) {
        /* (25K) the transmit counterpart of 23O: SPORT2 in a TX image = A (DFX_TXIF) + B (the speaker, DAX_DET1) with FS_BOTH, as ICOM.
         * A channel with nothing buffered at the frame start suppresses the frame on BOTH: neither consumes a word (A's backlog grows by
         * a frame), both data pins send 0 for the frame's slots, DERR only on the empty channel [G: the mirror of the radio's 23M
         * receive picture; radio 20261215v04 / v06: E0000067 bit 31 (DERR_A) clear while the A ring's fewest words grew from the
         * model's 4 to 12, and ~5 ms clicks on every link reply in voice keys only]. SR_SPORT_FSBTX=0: independent channels (pre-25K). */
        for (int ch = 0; ch < 2; ch++) {
            int words = sp_words(s, sp, ch, ctl);
            if (s->spb[sp][ch].n == 0) sp_error(s, sp, ch);
            for (int k = 0; k < words; k++) sp_tx_slot(s, sp, ch, 0);
        }
        s->sp_fsbtx_skip++;
        return;
    }
    for (int ch = 0; ch < 2; ch++) {
        int words = sp_words(s, sp, ch, ctl);
        if (sp == s->sp_late_sp && ch == 0 && s->sp_late_n) {   /* (23K) SR_SPORT_LATE: channel A starts its first N frames late */
            if (!sp_enabled(s, sp, 0, ctl)) s->sp_late_armed = false;
            else {
                if (!s->sp_late_armed) { s->sp_late_armed = true; s->sp_late_left = s->sp_late_n; }
                if (s->sp_late_left > 0) { s->sp_late_left--; continue; }
            }
        }
        for (int k = 0; k < words; k++) sport_word(s, sp, ch);
    }
}

/* one serial frame (FS from the FPGA): every SPORT on the board clock moves its words */
SH_FAST static void sport_frame(SharcIop *s)
{
    if (s->route_dirty) sport_route(s);
    for (int sp = 0; sp < 8; sp++) {
        if (s->sp_clk[sp] == 0 && !(s->sp_noclk >> sp & 1)) sport_frame_one(s, sp);
    }
    /* open705: pin-to-pin routes of nets that no enabled receiver fetches (sp_rx_slot does the others): two slots per frame */
    for (int net = 0; net < 16; net++) {
        if (!s->pin_thru[net] || !s->host.sport_rx || !s->host.sport_tx) continue;
        bool taken = false;
        for (int sp = 0; sp < 8 && !taken; sp++) {
            uint32_t ctl = sport_ctl(s, sp);
            if (s->sp_clk[sp] != 0 || (s->sp_noclk >> sp & 1) || (ctl & SPC_SPTRAN)) continue;
            for (int ch = 0; ch < 2; ch++)
                if (sp_enabled(s, sp, ch, ctl) && s->sproute[sp][ch].rx_kind == 2 && s->sproute[sp][ch].rx_net == net) taken = true;
        }
        for (int slot = 0; slot < 2 && !taken; slot++) {
            uint32_t w = 0;
            s->host.sport_rx(s->host.opaque, net >> 1, net & 1, &w);
            for (unsigned m = s->pin_thru[net], o = 0; m; m >>= 1, o++)
                if (m & 1) s->host.sport_tx(s->host.opaque, (int)(o >> 1), (int)(o & 1), w);
        }
    }
    if (s->dai_frm_mask) dai_edges(s, s->dai_frm_mask);
}

/* SPCTLx with the read-only status bits (DXS, DERR) */
SH_FAST static uint32_t sport_ctl_read(SharcIop *s, int sp)
{
    uint32_t ctl = sport_ctl(s, sp), v = ctl & ~SPC_RO;
    for (int ch = 0; ch < 2; ch++) {
        SharcSpBuf *b = &s->spb[sp][ch];
        int n = b->n;
        if (sp_dma_mode(ctl, ch) && s->sp_dma[sp][ch].active) {
            n = (ctl & SPC_SPTRAN) ? 2 : 0;         /* the DMA keeps TX full / RX empty */
        }
        if ((s->sp_rxstuck >> sp & 1) && !(ctl & SPC_SPTRAN)) n = 2;
        uint32_t dxs = n == 0 ? 0 : n == 1 ? 2 : 3;
        if (ch == 0) v |= dxs << 30 | (uint32_t)b->derr << 29;
        else v |= dxs << 27 | (uint32_t)b->derr << 26;
    }
    return v;
}

SH_FAST static uint32_t sport_mctl_read(SharcIop *s, int sp)
{
    uint32_t v = s->reg[sp_mctl_addr(sp)] & 0x00FF1FFFu;
    int x = sp & ~1, y = x + 1;
    v &= ~(0x7Fu << 16);                            /* CHNL: slot 0 between frames [G] */
    v |= (uint32_t)s->sp_dma[x][0].active << 24 | (uint32_t)s->sp_dma[x][1].active << 25 |
         (uint32_t)s->sp_dma[y][0].active << 26 | (uint32_t)s->sp_dma[y][1].active << 27;
    uint32_t cx = sport_ctl(s, x), cy = sport_ctl(s, y);
    v |= (uint32_t)(s->sp_dma[x][0].active && (cx & SPC_SCHEN_A)) << 28 |
         (uint32_t)(s->sp_dma[x][1].active && (cx & SPC_SCHEN_B)) << 29 |
         (uint32_t)(s->sp_dma[y][0].active && (cy & SPC_SCHEN_A)) << 30 |
         (uint32_t)(s->sp_dma[y][1].active && (cy & SPC_SCHEN_B)) << 31;
    return v;
}

SH_FAST static uint32_t sport_errstat(SharcIop *s)
{
    uint32_t v = 0;
    for (int sp = 0; sp < 8; sp++) {
        uint32_t e = s->reg[sp_err_addr(sp)];
        v |= ((e >> 4) & 3) << (2 * sp) | ((e >> 6) & 1) << (16 + sp);
    }
    return v;
}

/* core access to a data buffer: TXSPxy write / RXSPxy read (HWR 11-46) */
SH_FAST static void sport_core_write(SharcIop *s, int sp, int ch, uint32_t v)
{
    uint32_t ctl = sport_ctl(s, sp);
    SharcSpBuf *b = &s->spb[sp][ch];
    if (!(ctl & SPC_SPTRAN)) return;                /* inactive buffer */
    if (b->n == 2) {
        /* full: BHD = 0 would hang the core until a slot frees it; the word overwrites the
         * buffered one either way here [G for BHD = 0] */
        if (!(ctl & SPC_BHD)) ilog(s, "SPORT%d%c: write to a full TX buffer (core hang on silicon)", sp, 'A' + ch);
        if (!(ctl & SPC_BHD) && (s->sp_noclk >> sp & 1) && sp_enabled(s, sp, ch, ctl)) {
            /* (23I) no clock: the write never completes - the core hangs (the runner reports CORE HANG and stops the core) */
            fprintf(stdout, "CORE HANG: write to the full TX buffer of the unclocked SPORT%d%c at pc %06x\n", sp, 'A' + ch, s->core->pc);
            s->core->halted = true;
        }
        b->q[1] = v;
        return;
    }
    b->q[b->n++] = v;
    if (b->n == 1 && sp_enabled(s, sp, ch, ctl) && !sp_dma_mode(ctl, ch)) {
        iop_irq(s, sport_src[sp]);                  /* went to the shifter: buffer empty again */
    }
}

SH_FAST static uint32_t sport_core_read(SharcIop *s, int sp, int ch)
{
    uint32_t ctl = sport_ctl(s, sp);
    SharcSpBuf *b = &s->spb[sp][ch];
    if (ctl & SPC_SPTRAN) return 0;
    if ((s->sp_rxstuck >> sp & 1) && b->n == 0) return b->last ^ 0x5A5A5A00u;   /* (24C) always another word */
    if (b->n == 0) {
        if (!(ctl & SPC_BHD)) ilog(s, "SPORT%d%c: read of an empty RX buffer (core hang on silicon)", sp, 'A' + ch);
        return b->last;
    }
    b->last = b->q[0];
    b->q[0] = b->q[1];
    b->n--;
    return b->last;
}

/* SPERRCTLx write: enables RW, status RW1C; clearing a status clears the channel's SPEN / MCE
 * and DERR (HWR A-160, 11-57) */
SH_FAST static void sport_err_write(SharcIop *s, int sp, uint32_t old, uint32_t v)
{
    uint32_t clr = v & old & 0x70u;
    uint32_t nv = (v & 7u) | (old & 0x70u & ~clr);
    s->reg[sp_err_addr(sp)] = nv;
    for (int ch = 0; ch < 2; ch++) {
        if (clr & (1u << (4 + ch)) || (clr & 0x40)) {
            uint32_t a = sp_ctl_addr(sp), oc = s->reg[a];
            s->reg[a] &= ~(ch ? SPC_SPEN_B : SPC_SPEN_A);
            s->reg[sp_mctl_addr(sp)] &= ~(1u << (ch ? 23 : 0));
            sport_ctl_write(s, sp, oc, s->reg[a]);
            s->spb[sp][ch].derr = false;
        }
    }
}

SH_FAST void sharc_iop_route_report(SharcIop *s, char *buf, int len)
{
    int o = 0;
    if (s->route_dirty) sport_route(s);
    for (int sp = 0; sp < 8 && o < len; sp++) {
        for (int ch = 0; ch < 2 && o < len; ch++) {
            SharcSpRoute *r = &s->sproute[sp][ch];
            o += snprintf(buf + o, len - o, "SP%d%c clk%d tx", sp, 'A' + ch, s->sp_clk[sp]);
            for (int k = 0; k < r->ntx && o < len; k++) o += snprintf(buf + o, len - o, " %d", r->tx_net[k]);
            if (o < len) o += snprintf(buf + o, len - o, " rx%d:%d; ", r->rx_kind, r->rx_net);
        }
    }
}

/* ---- SPIB: slave on the CPU command link -------------------------------------- */

static void spib_tx_refill(SharcIop *s);

SH_FAST static void spib_dma_start(SharcIop *s)
{
    uint32_t dmac = s->reg[IOP_SPIDMACB];
    uint32_t *r = &s->reg[IOP_IISPIB];
    s->spib_dma.active = true;
    s->spib_dma.rx = (dmac >> 1) & 1;
    s->spib_dma.pci = false;
    if ((dmac & 0x10) && (r[3] & 0x7FFFF)) {
        dma_load_tcb(s, r, r[3], &s->spib_dma.pci);
    }
    s->reg[IOP_SPIDMACB] |= 1u << 15;               /* SPIDMAS */
    s->spib_txq_n = 0;
    s->spib_txq_rd = 0;
    if (s->spib_in_frame) {
        s->spib_skip = true;                        /* resynchronise on the next SPIDS */
    }
    if (s->spib_dma.rx) {
        ilog(s, "SPIB DMA start rx ii=%05x c=%d cp=%05x", r[0], r[2], r[3]);
    } else {
        uint32_t a = dma_addr(r[0]);
        ilog(s, "SPIB DMA start tx ii=%05x c=%d cp=%05x: %08x %08x %08x %08x %08x %08x %08x %08x",
             r[0], r[2], r[3], sharc_mem_read32(s->core, a), sharc_mem_read32(s->core, a + 1),
             sharc_mem_read32(s->core, a + 2), sharc_mem_read32(s->core, a + 3),
             sharc_mem_read32(s->core, a + 4), sharc_mem_read32(s->core, a + 5),
             sharc_mem_read32(s->core, a + 6), sharc_mem_read32(s->core, a + 7));
        spib_tx_refill(s);
    }
}

SH_FAST static void spib_dma_advance(SharcIop *s)
{
    uint32_t *r = &s->reg[IOP_IISPIB];
    uint32_t dmac = s->reg[IOP_SPIDMACB];
    r[0] += r[1];
    if (--r[2] == 0) {
        bool chain = dmac & 0x10;
        bool irq = s->spib_dma.pci || ((dmac & 4) && !chain);
        if (chain && (r[3] & 0x7FFFF)) {
            dma_load_tcb(s, r, r[3], &s->spib_dma.pci);
        } else {
            s->spib_dma.active = false;
            s->reg[IOP_SPIDMACB] &= ~(1u << 15);
            if (dmac & 4) irq = true;
        }
        if (irq) iop_irq(s, SRC_SPIBLI);
    }
}

/* MISO word for the next frame (does not consume) */
/*
 * TX DMA prefetch: the DMA moves words into the SPI's FIFO/buffers ahead of the shifter, and
 * CSPIB counts those moves, not the words on the wire. The Icom program relies on this: its
 * TX-done test is (0x28 - CSPIB) >= 4 * (records - 1) + 9 (FUN 0x125c5b, records-1 at
 * DM 0xB2C9A): one 4-byte record on the wire per record queued, plus a constant 5 = what the DMA
 * holds ahead of the wire (4-deep DMA FIFO + TXSPIB [G]). With 5, a status-only block ends after
 * the CPU's single 32-bit read and an identity block after two, as the CPU's read FSM expects
 * (9 made status blocks end before the CPU read them).
 */
#define SPIB_TX_PREFETCH 5

SH_FAST static void spib_tx_refill(SharcIop *s)
{
    uint32_t *r = &s->reg[IOP_IISPIB];
    while (s->spib_dma.active && !s->spib_dma.rx && s->spib_txq_n < SPIB_TX_PREFETCH && r[2]) {
        s->spib_txq[(s->spib_txq_rd + s->spib_txq_n) % SPIB_TX_PREFETCH] =
            sharc_dma_read32(s->core, dma_addr(r[0]));
        s->spib_txq_n++;
        spib_dma_advance(s);
    }
}

SH_FAST static uint32_t spib_tx_word(SharcIop *s)
{
    uint32_t ctl = s->reg[IOP_SPICTLB];
    if (!(ctl & (1u << 14))) return 0xFFFFFFFFu;    /* SPIEN off: MISO not driven, the line idles high (24C; was 0) */
    if (s->spib_txq_n) {
        return s->spib_txq[s->spib_txq_rd];
    }
    if (s->reg[IOP_SPISTATB] & 8) return s->spib_txbuf;   /* TXS */
    return (ctl & 4) ? 0 : s->spib_txbuf;           /* SENDZ */
}

SH_FAST uint32_t sharc_iop_spib_frame(SharcIop *s, uint32_t mosi)
{
    uint32_t ctl = s->reg[IOP_SPICTLB];
    uint32_t miso = spib_tx_word(s);
    s->spib_frames++;
    if (!(ctl & (1u << 14))) return 0;
    if (s->spib_txq_n) {                            /* a prefetched TX word went out */
        s->spib_txq_rd = (s->spib_txq_rd + 1) % SPIB_TX_PREFETCH;
        s->spib_txq_n--;
        spib_tx_refill(s);
    } else if (s->spib_dma.active && s->spib_dma.rx && s->reg[IOP_IISPIB + 2]) {
        sharc_dma_write32(s->core, dma_addr(s->reg[IOP_IISPIB]), mosi);
        spib_dma_advance(s);
    } else if (s->spib_dma.active && !s->spib_dma.rx) {
        /* TX DMA ran dry: shift zeros (SENDZ) */
    } else {
        s->reg[IOP_RXSPIB] = mosi;
        if (s->reg[IOP_SPISTATB] & 0x20) s->reg[IOP_SPISTATB] |= 0x10;    /* ROVF */
        s->reg[IOP_SPISTATB] |= 0x20;               /* RXS */
        s->reg[IOP_SPISTATB] &= ~8u;                /* TX buffer consumed */
    }
    s->reg[IOP_SPISTATB] |= 1;                      /* SPIF */
    return miso;
}

SH_FAST uint32_t sharc_iop_spib_peek(SharcIop *s)
{
    return spib_tx_word(s);
}

/*
 * Byte-level SPIB slave: SPICTLB.WL sets the SPI word (8/16/32 bits, MSB first with MSBF).
 * The Icom program runs SPIB with WL = 8 bits (SPICTLB 0x4206), so each byte the CPU clocks is
 * one DMA word: a 32-bit RSPI3 frame lands as four DMA words, and the DSP's 40-word TX block
 * is ten 4-byte records (e.g. 10 00 00 00 = class-1 word 0x10000000).
 */
static uint8_t spib_byte(SharcIop *s, uint8_t mosi, bool cs_start);

/* one byte from the host; cs_start/cs_end mark the host frame (SPIDS low .. high) */
SH_FAST uint8_t sharc_iop_spib_byte(SharcIop *s, uint8_t mosi, bool cs_start, bool cs_end)
{
    /* open705 2026-12-08: the main CPU's RSPI3 runs SPCMD0 = 0xE70C (ICOM fw FUN_20119304, diag main/probes/dsp_common/dspfpga.h:412,
     * docs/DSP_FPGA_BOOT.md 3.5): 8-bit frames, SSLKP = 0 = SSL negated at the end of every frame, so DSPCS (SHARC DPI_P06,
     * ball L4, SM p81 crop 390 600 110 170) goes high after every byte; a SHARC SPI slave treats its slave select as a reset of
     * the internal SPI logic ([D] HWR rev 1.1 p.A-225, SPIEN). A word longer than 8 bits never completes (radio: 05A, WL 32,
     * never took 020000A0). ICOM runs SPIB with WL = 8 [I 12cd1c: SPICTLB 0x80206 + SPIEN]. */
    if (!s->spib_cs_word) cs_start = cs_end = true;
    if (cs_start) s->spib_in_frame = true;
    uint8_t r = spib_byte(s, mosi, cs_start);
    if (cs_end) s->spib_in_frame = false;
    return r;
}

SH_FAST static uint8_t spib_byte(SharcIop *s, uint8_t mosi, bool cs_start)
{
    uint32_t ctl = s->reg[IOP_SPICTLB];
    int wl = (ctl >> 7) & 3;
    int nb = wl == 0 ? 1 : (wl == 1 ? 2 : 4);
    /* SPIDS framing [G]: a DMA set up while a host frame (SPIDS low) is in progress starts with
     * the next frame; the rest of the current frame is not delivered to it. The program flips
     * its 40-byte RX/TX DMA blocks from its 12 kHz ISR at arbitrary byte positions; without
     * this the RX records (4 bytes = one 32-bit command) lose alignment. */
    if (cs_start) {
        s->spib_skip = false;
        s->spib_pos = 0;
    }
    if (s->spib_skip) {
        return 0;
    }
    if (s->spib_pos == 0 || s->spib_pos >= nb) {
        s->spib_pos = 0;
        s->spib_cur_tx = spib_tx_word(s);
        s->spib_acc = 0;
    }
    uint8_t miso = (s->spib_cur_tx >> (8 * (nb - 1 - s->spib_pos))) & 0xFF;
    s->spib_acc = (s->spib_acc << 8) | mosi;
    if (++s->spib_pos == nb) {
        s->spib_pos = 0;
        sharc_iop_spib_frame(s, s->spib_acc);
    }
    return miso;
}

/* ---- primary SPI: master, built-in SPI NOR on the DPI pins ---------------------- */

SH_FAST static uint8_t flash_byte(SharcIop *s, uint8_t mosi)
{
    if (!s->spi_cs) return 0xFF;
    if (s->flash_gate && s->flash_route != 2) {
        /* the FPGA does not connect the DSP's SPI master to IC553: MISO floats high */
        if (s->fl_offroute++ < 4) ilog(s, "flash: access with FPGA route %d (not 2): MISO high", s->flash_route);
        return 0xFF;
    }
    switch (s->fl_state) {
    case 0:
        s->fl_cmd = mosi;
        s->fl_addr = 0;
        s->fl_state = (mosi == 0x03 || mosi == 0x0B) ? 1 : 5;
        if (mosi == 0x05) s->fl_state = 6;          /* RDSR */
        return 0xFF;
    case 1: case 2: case 3:
        s->fl_addr = (s->fl_addr << 8) | mosi;
        s->fl_state++;
        if (s->fl_state == 4 && s->fl_cmd == 0x0B) s->fl_state = 7;  /* dummy byte */
        return 0xFF;
    case 7:
        s->fl_state = 4;
        return 0xFF;
    case 4: {
        uint8_t v = s->fl_addr < s->spi_flash_len ? s->spi_flash[s->fl_addr] : 0xFF;
        s->fl_addr++;
        s->fl_bytes++;
        return v;
    }
    case 6:
        return 0x00;                                /* not busy */
    default:
        return 0xFF;
    }
}

SH_FAST static void spi_set_cs(SharcIop *s, bool cs)
{
    if (cs != s->spi_cs) {
        if (!cs && s->fl_bytes) {
            ilog(s, "flash: read %u bytes up to %06x", s->fl_bytes, s->fl_addr);
        }
        s->spi_cs = cs;
        s->fl_state = 0;
        s->fl_bytes = 0;
    }
}

SH_FAST static uint64_t spi_word_cycles(uint32_t baud, uint32_t ctl)
{
    int wl = (ctl >> 7) & 3;
    uint64_t bits = wl == 2 ? 32 : wl == 1 ? 16 : 8;
    uint64_t br = (baud >> 1) & 0x7FFF;
    if (br < 2) br = 2;                             /* tSPICLKM >= 8 tPCLK (datasheet p.54) */
    return bits * 8 * br;                           /* bit = 4 BAUDR PCLK = 8 BAUDR CCLK */
}

SH_FAST static uint32_t spi_xfer_word(SharcIop *s, uint32_t tx)
{
    uint32_t ctl = s->reg[IOP_SPICTL];
    int wl = (ctl >> 7) & 3;
    int nb = wl == 2 ? 4 : (wl == 1 ? 2 : 1);
    if (s->host.spi_xfer) return s->host.spi_xfer(s->host.opaque, tx, nb * 8, s->spi_cs);
    uint32_t rx = 0;
    for (int k = nb - 1; k >= 0; k--) {
        rx = (rx << 8) | flash_byte(s, (tx >> (8 * k)) & 0xFF);
    }
    return rx;
}

SH_FAST static void spi_dma_run(SharcIop *s)
{
    uint32_t dmac = s->reg[IOP_SPIDMAC];
    uint32_t *r = &s->reg[IOP_IISPI];
    bool rx = (dmac >> 1) & 1, chain = dmac & 0x10, pci = false;
    if (chain && (r[3] & 0x7FFFF)) dma_load_tcb(s, r, r[3], &pci);
    for (;;) {
        while (r[2]) {
            uint32_t tx = rx ? 0xFFFFFFFF : sharc_dma_read32(s->core, dma_addr(r[0]));
            uint32_t v = spi_xfer_word(s, tx);
            if (rx) sharc_dma_write32(s->core, dma_addr(r[0]), v);
            r[0] += r[1];
            r[2]--;
            s->spi_dma_words++;
        }
        if (pci) iop_irq(s, SRC_SPIHI);
        if (chain && (r[3] & 0x7FFFF)) { dma_load_tcb(s, r, r[3], &pci); continue; }
        break;
    }
    sharc_core_flush_dcache(s->core);
    /* the data moved at once; SPIDMAS, SPIF and the interrupt come when the last word would
     * have been shifted at SPIBAUD (HWR 16: master SCK = PCLK / (4 BAUDR)) [G: no per-word
     * visibility] */
    s->spi_busy = 2;
    sched_set(s, SH_EV_SPI, iop_now(s) + ccyc(s, spi_word_cycles(s->reg[IOP_SPIBAUD], s->reg[IOP_SPICTL])) * s->spi_dma_words);
    s->spi_dma_words = 0;
}

/* core-driven master transfer (TIMOD 01: TXSPI write, 00: RXSPI read): the exchange is done at
 * the start, RXSPI / RXS / SPIF follow one word time later; a TXSPI write while busy waits in
 * the TX buffer (TXS) */
SH_FAST static void spi_core_start(SharcIop *s, uint32_t tx)
{
    s->spi_rx_pending = spi_xfer_word(s, tx);
    s->spi_busy = 1;
    s->reg[IOP_SPISTAT] &= ~1u;                     /* SPIF */
    sched_set(s, SH_EV_SPI, iop_now(s) + ccyc(s, spi_word_cycles(s->reg[IOP_SPIBAUD], s->reg[IOP_SPICTL])));
}

/* SPIB as master (SPICTLB.MS): the 705 wires SPIB to the CPU's RSPI3, which is itself the
 * master, so nothing drives MISO: it reads all ones (pull-up) [G]. Core transfers only. */
SH_FAST static void spib_event(SharcIop *s)
{
    uint32_t ctl = s->reg[IOP_SPICTLB];
    int wl = (ctl >> 7) & 3;
    s->due[SH_EV_SPIB] = UINT64_MAX;
    sched_update(s);
    if (s->reg[IOP_SPISTATB] & 0x20) s->reg[IOP_SPISTATB] |= 0x10;   /* ROVF */
    s->reg[IOP_RXSPIB] = wl == 2 ? 0xFFFFFFFFu : wl == 1 ? 0xFFFF : 0xFF;
    s->reg[IOP_SPISTATB] = (s->reg[IOP_SPISTATB] & ~8u) | 0x21;
}

SH_FAST static void spi_event(SharcIop *s)
{
    uint32_t dmac = s->reg[IOP_SPIDMAC], ctl = s->reg[IOP_SPICTL];
    s->due[SH_EV_SPI] = UINT64_MAX;
    sched_update(s);
    if (s->spi_busy == 2) {
        s->spi_busy = 0;
        s->reg[IOP_SPIDMAC] &= ~(1u << 15);
        s->reg[IOP_SPISTAT] |= 1;
        if (dmac & 4) iop_irq(s, SRC_SPIHI);
        return;
    }
    s->spi_busy = 0;
    if (s->reg[IOP_SPISTAT] & 0x20) {                /* RXS: the last word not read */
        s->reg[IOP_SPISTAT] |= 0x10;                 /* ROVF */
        if (ctl & 8) s->reg[IOP_RXSPI] = s->spi_rx_pending;   /* GM: overwrite */
    } else {
        s->reg[IOP_RXSPI] = s->spi_rx_pending;
    }
    s->reg[IOP_SPISTAT] |= 0x21;                     /* RXS, SPIF */
    if ((s->reg[IOP_SPISTAT] & 8) && (ctl & 3) == 1) { /* TXS: next word queued (TIMOD 01) */
        s->reg[IOP_SPISTAT] &= ~8u;
        spi_core_start(s, s->reg[IOP_TXSPI]);
    }
}

/* ---- primary SPI as slave: SPI-slave boot ------------------------------------------------
 * BOOT_CFG = 000 (the 705's straps): the boot ROM sets the primary SPI up as slave with a
 * receive DMA of 384 words into the IVT's 2-column alias and idles; the host (the CPU's RSPI4
 * clocking IC553 through the FPGA) shifts the words in. A received word goes RXSPI -> 4-word DMA
 * FIFO -> memory; with SPIDEN/SPIRCV set but the count at 0 the FIFO and then RXSPI still fill
 * (5 words, "SPICLK runs for an additional five word transfers"), and the next count load drains
 * them first (HWR 16 "Data Transfers", method 2: what ADI's SPI-slave kernel does: it reloads
 * II/IM/C per header and payload and polls SPIDMAS). Beyond that, or without receive DMA, RXSPI
 * overflows (ROVF; GM decides whether the new word replaces it; TIMOD = 00 interrupts on a full
 * receive buffer). HWR "SPI Port Booting", 16 "Reception Error", A-115. */
SH_FAST static uint32_t rev32_bits(uint32_t x)
{
    x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
    x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
    x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);
    x = ((x >> 8) & 0x00FF00FFu) | ((x & 0x00FF00FFu) << 8);
    return (x >> 16) | (x << 16);
}

SH_FAST static void spi_slave_dma_word(SharcIop *s, uint32_t w)
{
    uint32_t *r = &s->reg[IOP_IISPI];
    uint32_t dmac = s->reg[IOP_SPIDMAC];
    sharc_dma_write32(s->core, dma_addr(r[0]), w);
    s->spi_slave_dma++;
    r[0] += r[1];
    if (--r[2] == 0) {
        bool chain = dmac & 0x10;
        bool irq = s->spi_dma.pci;
        if (chain && (r[3] & 0x7FFFF)) {
            dma_load_tcb(s, r, r[3], &s->spi_dma.pci);
        } else {
            s->spi_dma.active = false;
            s->reg[IOP_SPIDMAC] &= ~(1u << 15);         /* SPIDMAS */
            s->reg[IOP_SPISTAT] |= 1;                   /* SPIF */
            if (dmac & 4) irq = true;
        }
        sharc_core_flush_dcache(s->core);
        if (irq) iop_irq(s, SRC_SPIHI);
    }
}

SH_FAST static void spi_slave_dma_start(SharcIop *s)
{
    uint32_t dmac = s->reg[IOP_SPIDMAC];
    uint32_t *r = &s->reg[IOP_IISPI];
    s->spi_dma.active = true;
    s->spi_dma.rx = (dmac >> 1) & 1;
    s->spi_dma.pci = false;
    if ((dmac & 0x10) && (r[3] & 0x7FFFF)) {
        dma_load_tcb(s, r, r[3], &s->spi_dma.pci);
    }
    s->reg[IOP_SPIDMAC] |= 1u << 15;                    /* SPIDMAS */
    if (s->spi_slave_words < 64 || s->verbose) {
        ilog(s, "SPI slave DMA %s ii=%05x c=%d (word %u, cycle %llu)", s->spi_dma.rx ? "rx" : "tx", r[0],
             r[2], s->spi_slave_words, (unsigned long long)s->core->cycles);
    }
    /* words already in the DMA FIFO and RXSPI are the first the DMA moves */
    while (s->spi_dma.rx && s->spi_dma.active && r[2] && s->spi_rxfifo_n) {
        uint32_t w = s->spi_rxfifo[0];
        memmove(s->spi_rxfifo, s->spi_rxfifo + 1, --s->spi_rxfifo_n * sizeof(uint32_t));
        spi_slave_dma_word(s, w);
    }
    if (s->spi_dma.rx && s->spi_dma.active && r[2] && (s->reg[IOP_SPISTAT] & 0x20)) {
        s->reg[IOP_SPISTAT] &= ~0x20u;
        spi_slave_dma_word(s, s->reg[IOP_RXSPI]);
    }
}

SH_FAST void sharc_iop_spi_slave_word(SharcIop *s, uint32_t wire)
{
    uint32_t ctl = s->reg[IOP_SPICTL];
    s->spi_slave_words++;
    if (!(ctl & (1u << 14)) || (ctl & (1u << 12)) || ((ctl >> 7) & 3) != 2) {
        /* not an enabled 32-bit slave (reconfigured as master, or off): nobody takes it */
        s->spi_slave_lost++;
        return;
    }
    uint32_t w = (ctl & (1u << 9)) ? wire : rev32_bits(wire);  /* MSBF */
    uint32_t dmac = s->reg[IOP_SPIDMAC];
    /* slave transmit: the word shifted out on MISO with this one (HWR 16 "Slave Mode"): the TX
     * DMA, else TXSPI (TXS), else an underflow (TUNF, TIMOD 01) with zeros (SENDZ) or the last
     * word */
    {
        uint32_t miso;
        uint32_t *r = &s->reg[IOP_IISPI];
        if (s->spi_dma.active && !s->spi_dma.rx && r[2]) {
            miso = sharc_dma_read32(s->core, dma_addr(r[0]));
            r[0] += r[1];
            if (--r[2] == 0) {
                s->spi_dma.active = false;
                s->reg[IOP_SPIDMAC] &= ~(1u << 15);
                s->reg[IOP_SPISTAT] |= 1;
                if (dmac & 4) iop_irq(s, SRC_SPIHI);
            }
        } else if (s->reg[IOP_SPISTAT] & 8) {
            miso = s->reg[IOP_TXSPI];
            s->reg[IOP_SPISTAT] &= ~8u;
        } else {
            if ((ctl & 3) == 1) s->reg[IOP_SPISTAT] |= 4;   /* TUNF */
            miso = (ctl & 4) ? 0 : s->reg[IOP_TXSPI];
        }
        s->spi_slave_miso = (ctl & (1u << 9)) ? miso : rev32_bits(miso);
    }
    if (s->spi_dma.active && s->spi_dma.rx && s->reg[IOP_IISPI + 2]) {
        spi_slave_dma_word(s, w);
        return;
    }
    if ((dmac & 3) == 3 && s->spi_rxfifo_n < 4 && !(s->reg[IOP_SPISTAT] & 0x20)) {
        s->spi_rxfifo[s->spi_rxfifo_n++] = w;       /* receive DMA enabled, count 0: FIFO */
        return;
    }
    if (s->reg[IOP_SPISTAT] & 0x20) {                   /* RXS: the last word was not read */
        s->reg[IOP_SPISTAT] |= 0x10;                    /* ROVF */
        if (s->spi_slave_ovf++ < 8) ilog(s, "SPI slave: receive overflow (word %u)", s->spi_slave_words);
        if (!(ctl & 8)) return;                         /* GM = 0: discard */
    }
    s->reg[IOP_RXSPI] = w;
    s->reg[IOP_SPISTAT] |= 0x21;                        /* RXS, SPIF */
    if ((ctl & 3) == 0) iop_irq(s, SRC_SPIHI);          /* TIMOD 00: receive buffer full */
}

SH_FAST void sharc_iop_boot_spi_slave(SharcIop *s)
{
    s->reg[IOP_SPICTL] = 0x4D22;            /* slave, LSB first, 32 bits, receive DMA (24-9) */
    s->reg[IOP_IISPI] = 0x92000;            /* IVT 0x8C000 as 2-column normal words (24-10) */
    s->reg[IOP_IISPI + 1] = 1;
    s->reg[IOP_IISPI + 2] = 0x180;          /* 384 x 32 bits = 256 x 48-bit instructions */
    s->reg[IOP_SPIDMAC] = 7;                /* SPIDEN, SPIRCV, INTEN (24-6) */
    s->spi_slave_words = s->spi_slave_dma = s->spi_slave_lost = s->spi_slave_ovf = 0;
    s->spi_rxfifo_n = 0;
    spi_slave_dma_start(s);
}

/* ---- FIR accelerator ---------------------------------------------------------------- */

/*
 * FIR accelerator (HWR ch. 7 "FIR Accelerator", TCB table 3-19, FIRCTL1/2 A-45/46). The TCB is
 * stored ascending and CPFIR points at its last word (as for the SPORT/SPI TCBs):
 *   CP-12 next CP, -11 CCFIR, -10 CMFIR, -9 CIFIR, -8 OBFIR, -7 OCFIR, -6 OMFIR, -5 OIFIR,
 *   -4 IBFIR, -3 ICFIR, -2 IMFIR, -1 IIFIR, 0 FIRCTL2
 * (checked against the program's TCB at 0xB2768: 199 taps, window 1, ICFIR = N - 1 + W).
 * Single rate / decimation: y[j] = sum_k c[k] x[n + j*M - k], x[n - (N-1)] at IIFIR (circular
 * in IBFIR/ICFIR), c[k] at CIFIR + k*CMFIR, M = FIR_RATIO + 1 when FIR_SRCEN (HWR A-46);
 * II += W*M. Interpolation (SRCEN + UPSAMP, L = RATIO + 1): L - 1 zeros between the inputs
 * (HWR 7-41), x[n - K] at IIFIR with K = ceil((N-1)/L), II += W/L. OI += W (fixed point: 3 W).
 * Float: 32-bit IEEE in, products summed in double and rounded once (RND modes not modelled).
 * Fixed point (FIRCTL1.FIR_FXD, FIR_TC signed / unsigned): 80-bit sums written as three words
 * LSW, MSW, bits 79..64 (HWR 7 "Fixed-Point Data Format"). The work is done at once when
 * FIR_EN|FIR_DMAEN are set (Icom's program does not poll) [timing G].
 */
#define FIR_GMAX 16384
SH_FAST static void fir_run(SharcIop *s, uint32_t ctl1)
{
    SharcCore *c = s->core;
    int nch = ((ctl1 >> 1) & 31) + 1;
    bool fxd = (ctl1 >> 12) & 1, tc = (ctl1 >> 13) & 1;
    uint32_t cp = s->reg[IOP_CPFIR];
    for (int chn = 0; chn < nch && (cp & 0x7FFFF); chn++) {
        uint32_t a = tcb_addr(cp);
        uint32_t ctl2 = sharc_dma_read32(c, a);
        uint32_t ii = sharc_dma_read32(c, a - 1), im = sharc_dma_read32(c, a - 2);
        uint32_t ic = sharc_dma_read32(c, a - 3), ib = sharc_dma_read32(c, a - 4);
        uint32_t oi = sharc_dma_read32(c, a - 5), om = sharc_dma_read32(c, a - 6);
        uint32_t oc = sharc_dma_read32(c, a - 7), ob = sharc_dma_read32(c, a - 8);
        uint32_t ci = sharc_dma_read32(c, a - 9), cm = sharc_dma_read32(c, a - 10);
        uint32_t next = sharc_dma_read32(c, a - 12);
        int n = (ctl2 & 0xFFF) + 1, w = ((ctl2 >> 14) & 0x3FF) + 1;
        int ratio = ((ctl2 >> 25) & 7) + 1;
        bool src = (ctl2 >> 29) & 1, up = (ctl2 >> 30) & 1;
        int m = src && !up ? ratio : 1, l = src && up ? ratio : 1;
        int kk = (n - 1 + l - 1) / l;               /* interpolation: K = ceil((N-1)/L) */
        static uint32_t coef[4096];
        if (ic == 0) ic = 1;
        for (int k = 0; k < n; k++) {
            coef[k] = sharc_mem_read32(c, dma_addr(ci + (uint32_t)((int32_t)cm * k)));
        }
        uint32_t base = dma_addr(ib), off0 = dma_addr(ii) - base;
        uint32_t ob_a = dma_addr(ob), oo = dma_addr(oi) - ob_a, ocl = oc ? oc : 1;
        int nout = 0;
        /* the whole channel moves in this core cycle: its buffers' blocks are DMA-accessed now
         * (both ends of each buffer); the words below go through the unmarked paths */
        dma_mark_range(c, dma_addr(ci), dma_addr(ci + (uint32_t)((int32_t)cm * (n - 1))));
        dma_mark_range(c, base, base + ic - 1);
        dma_mark_range(c, ob_a, ob_a + ocl - 1);
        /* Fast form for float single rate / decimation, same arithmetic: the n + (w - 1) m input
         * samples the window slides over are read once (one modulo each) instead of once per tap
         * and output. Only when the outputs cannot land in the input buffer (both in normal-word
         * space, disjoint ranges), so no later read could see an earlier output. */
        uint32_t span = (uint32_t)n + (uint32_t)(w - 1) * (uint32_t)m;
        if (!fxd && l == 1 && span <= FIR_GMAX && (uint64_t)base + ic <= 0x100000 &&
            (uint64_t)ob_a + ocl <= 0x100000 && ((uint64_t)ob_a + ocl <= base || (uint64_t)base + ic <= ob_a)) {
            static float xs[FIR_GMAX], cfs[4096];
            memcpy(cfs, coef, (size_t)n * 4);
            for (uint32_t p = 0; p < span; p++) {
                uint32_t v = sharc_mem_read32(c, base + (off0 + p * (uint32_t)(int32_t)im) % ic);
                memcpy(&xs[p], &v, 4);
            }
            for (int j = 0; j < w; j++, nout++) {
                const float *xe = &xs[n - 1 + j * m];
                double acc = 0;
                for (int k = 0; k < n; k++) {
                    acc += (double)cfs[k] * xe[-k];
                }
                float y = (float)acc;
                uint32_t yv;
                memcpy(&yv, &y, 4);
                sharc_mem_write32(c, ob_a + (oo + (uint32_t)nout * (int32_t)om) % ocl, yv);
            }
        } else
        for (int j = 0; j < w; j++) {
            double acc = 0;
            __int128 facc = 0;
            for (int k = 0; k < n; k++) {
                int32_t pos;
                if (l > 1) {
                    int t = j - k;                  /* upsampled time relative to x[n] */
                    if (((t % l) + l) % l) continue;   /* an inserted zero */
                    pos = kk + (t >= 0 ? t / l : -((-t) / l));
                } else {
                    pos = n - 1 + j * m - k;
                }
                uint32_t idx = (off0 + (uint32_t)pos * (int32_t)im) % ic;
                uint32_t v = sharc_mem_read32(c, base + idx);
                if (fxd) {
                    if (tc) facc += (__int128)((int64_t)(int32_t)coef[k] * (int32_t)v);
                    else facc += (__int128)((uint64_t)coef[k] * v);
                } else {
                    float x, cf;
                    memcpy(&x, &v, 4);
                    memcpy(&cf, &coef[k], 4);
                    acc += (double)cf * x;
                }
            }
            if (fxd) {
                unsigned __int128 u = (unsigned __int128)facc;
                uint32_t wv[3] = { (uint32_t)u, (uint32_t)(u >> 32), (uint32_t)(u >> 64) & 0xFFFF };
                for (int q = 0; q < 3; q++, nout++) {
                    sharc_mem_write32(c, ob_a + (oo + (uint32_t)nout * (int32_t)om) % ocl, wv[q]);
                }
            } else {
                float y = (float)acc;
                uint32_t yv;
                memcpy(&yv, &y, 4);
                sharc_mem_write32(c, ob_a + (oo + (uint32_t)nout * (int32_t)om) % ocl, yv);
                nout++;
            }
        }
        /* write-back of the indices (wrapped in their buffers) */
        uint32_t adv = l > 1 ? (uint32_t)(w / l) : (uint32_t)(w * m);
        uint32_t nii = (off0 + adv * (int32_t)im) % ic;
        sharc_dma_write32(c, a - 1, (base + nii) & (ii >= 0x80000 ? 0xFFFFFFFF : 0x7FFFF));
        uint32_t noi = (oo + (uint32_t)nout * (int32_t)om) % ocl;
        sharc_dma_write32(c, a - 5, (ob_a + noi) & (oi >= 0x80000 ? 0xFFFFFFFF : 0x7FFFF));
        s->fir_runs++;
        cp = next;
    }
    s->reg[0x5001] = 0;                         /* FIRDMASTAT: idle */
    iop_irq(s, SRC_ACC0);                       /* FIR_CCINTR: per channel would be finer [G] */
}

/*
 * IIR accelerator (HWR ch. 7 "IIR Accelerator", TCB table 3-20, IIRCTL1/2 A-50/51): up to 24
 * channels of up to 12 cascaded biquads, transposed direct form II (figure 7-10):
 *   y = A0 x + d1;  d1 = A1 x + B1 y + d2;  d2 = A2 x + B2 y
 * with the coefficients stored per biquad as Ak0, Ak1, Bk1, Ak2, Bk2, Dk2, Dk1 (= b0, b1, -a1,
 * b2, -a2 and the two states; which stored state feeds the output is [G]). TCB as the FIR's,
 * CPIIR at its last word: CP-12 next CP, -11 CCIIR, -10 CMIIR, -9 CIIIR, -8 OBIIR, -7 OCIIR,
 * -6 OMIIR, -5 OIIIR, -4 IBIIR, -3 ICIIR, -2 IMIIR, -1 IIIIR, 0 IIRCTL2 [G: the FIR's order,
 * the table lists the same registers]. Coefficients and initial states are loaded from memory
 * when the accelerator is enabled (IIR_EN 0 -> 1); the states then stay in the accelerator,
 * IIR_SS writes them back after each window. W samples per channel and run; 32-bit IEEE or
 * 40-bit (IIR_FORTYBIT: computed in double, stored as 32-bit floats [G]). Done at once; ACC0I
 * per channel (IIR_CCINTR) or at the end; IIRDMASTAT idle.
 */
SH_FAST static void iir_run(SharcIop *s, uint32_t ctl1, bool load)
{
    SharcCore *c = s->core;
    int nch = ((ctl1 >> 1) & 31) + 1;
    bool forty = (ctl1 >> 12) & 1, save = (ctl1 >> 10) & 1;
    uint32_t cp = s->reg[0x521C];
    if (nch > 24) nch = 24;
    for (int chn = 0; chn < nch && (cp & 0x7FFFF); chn++) {
        uint32_t a = tcb_addr(cp);
        uint32_t ctl2 = sharc_dma_read32(c, a);
        uint32_t ii = sharc_dma_read32(c, a - 1), im = sharc_dma_read32(c, a - 2);
        uint32_t ic = sharc_dma_read32(c, a - 3), ib = sharc_dma_read32(c, a - 4);
        uint32_t oi = sharc_dma_read32(c, a - 5), om = sharc_dma_read32(c, a - 6);
        uint32_t oc = sharc_dma_read32(c, a - 7), ob = sharc_dma_read32(c, a - 8);
        uint32_t ci = sharc_dma_read32(c, a - 9), cm = sharc_dma_read32(c, a - 10);
        uint32_t next = sharc_dma_read32(c, a - 12);
        int nbq = (ctl2 & 15) + 1, w = ((ctl2 >> 14) & 0x3FF) + 1;
        if (nbq > 12) nbq = 12;
        double (*bq)[7] = s->iir_coef[chn];
        /* the whole channel moves in this core cycle (see fir_run) */
        dma_mark_range(c, dma_addr(ci), dma_addr(ci + (uint32_t)((int32_t)cm * (nbq * 7 - 1))));
        dma_mark_range(c, dma_addr(ib), dma_addr(ib) + (ic ? ic : 1) - 1);
        dma_mark_range(c, dma_addr(ob), dma_addr(ob) + (oc ? oc : 1) - 1);
        if (load || !s->iir_loaded[chn]) {
            for (int q = 0; q < nbq * 7; q++) {
                uint32_t v = sharc_mem_read32(c, dma_addr(ci + (uint32_t)((int32_t)cm * q)));
                float f;
                memcpy(&f, &v, 4);
                bq[q / 7][q % 7] = f;
            }
            s->iir_loaded[chn] = true;
        }
        if (ic == 0) ic = 1;
        uint32_t base = dma_addr(ib), off0 = dma_addr(ii) - base;
        uint32_t ob_a = dma_addr(ob), oo = dma_addr(oi) - ob_a, ocl = oc ? oc : 1;
        for (int j = 0; j < w; j++) {
            uint32_t v = sharc_mem_read32(c, base + (off0 + (uint32_t)j * (int32_t)im) % ic);
            float xf;
            memcpy(&xf, &v, 4);
            double x = xf;
            for (int q = 0; q < nbq; q++) {
                double *b = bq[q];                  /* A0 A1 B1 A2 B2 D2 D1 */
                double y = b[0] * x + b[6];
                double d1 = b[1] * x + b[2] * y + b[5];
                double d2 = b[3] * x + b[4] * y;
                if (!forty) { y = (float)y; d1 = (float)d1; d2 = (float)d2; }
                b[6] = d1;
                b[5] = d2;
                x = y;
            }
            float yf = (float)x;
            uint32_t yv;
            memcpy(&yv, &yf, 4);
            sharc_mem_write32(c, ob_a + (oo + (uint32_t)j * (int32_t)om) % ocl, yv);
        }
        if (save) {
            for (int q = 0; q < nbq; q++) {
                for (int k = 5; k < 7; k++) {
                    float f = (float)bq[q][k];
                    uint32_t v;
                    memcpy(&v, &f, 4);
                    sharc_mem_write32(c, dma_addr(ci + (uint32_t)((int32_t)cm * (q * 7 + k))), v);
                }
            }
        }
        sharc_dma_write32(c, a - 1, (base + (off0 + (uint32_t)w * (int32_t)im) % ic) & (ii >= 0x80000 ? 0xFFFFFFFF : 0x7FFFF));
        sharc_dma_write32(c, a - 5, (ob_a + (oo + (uint32_t)w * (int32_t)om) % ocl) & (oi >= 0x80000 ? 0xFFFFFFFF : 0x7FFFF));
        if (ctl1 & (1u << 11)) iop_irq(s, SRC_ACC0);
        cp = next;
    }
    s->reg[0x5201] = 0;                         /* IIRDMASTAT: idle */
    if (!(ctl1 & (1u << 11))) iop_irq(s, SRC_ACC0);
}

/*
 * FFT accelerator (HWR ch. 7 "FFT Accelerator", TCBs tables 3-21 / 3-22, FFTCTL1/2 A-41..):
 * complex N-point FFT, N = 2^FFT_LOG2VDIM (16..256 in one step; for large FFTs, NOVER256 != 0,
 * N = V x H is computed in one step here: the accelerator's three-step vertical / special /
 * horizontal pass sequence with its intermediate buffers is not reproduced [G]).
 * Input DMA (CPIFFT chain, TCB: IIFFT at CP, IMFFT CP-1, ICFFT CP-2, ILFFT CP-3, IBFFT CP-4,
 * next CP at CP-5 [G: the order of the other validated TCBs]; ILFFT/IBFFT circular): after
 * FFT_RST / enable the first 2N words are the twiddle table Re(CF[k]), Im(CF[k]), -Im(CF[k]),
 * Re(CF[k]) for k < N/2 (HWR 7-8), the next 2N the data (FFT_CPACKIN: packed Re/Im, else all Re
 * then all Im); once the twiddles are loaded, input words are data. The transform uses the
 * loaded twiddles (W^k = CF[k], W^(k+N/2) = -CF[k]): X[k] = sum x[n] W^(nk), so cos / -sin gives
 * the forward FFT and cos / +sin the inverse (no scaling). Output DMA (CPOFFT chain, same TCB
 * layout) writes the 2N results (FFT_CPACKOUT). Done at once when FFT_EN | FFT_START |
 * FFT_DMAEN and both chains are set; ACC0I at the end.
 * Repeat mode (FFTCTL2.FFT_RPT, HWR 7-7 "Write State", 7-13 "Repeat Mode", 7-23 / 7-27): after
 * the write state the accelerator goes back to the read state for the next frame, "multiple
 * linked TCBs which were executed during the first iteration are re-used" and the twiddles are
 * not read again ("for successive FFT calculations the coefficient need not be read again"). The
 * model: frame 1 runs at once as above; every next frame starts the input chain again at the TCB
 * that delivered frame 1's first data word (re-read from memory, so the core may change it;
 * skipping the twiddle words if that TCB held both) and the output chain at frame 1's CPOFFT, and
 * runs one frame time after the previous one, from HWR 7-20 "FFT Performance": N <= 256: data
 * reads 2N x 2 + butterflies N log2 N + writes 2N x 1 PCLK; N >= 512: 28N + N log2 N + 4 (V + H)
 * PCLK (PCLK = CCLK / 2). ACC0I after every frame. Clearing FFT_EN, FFT_START or FFT_RPT, or
 * FFT_RST, ends the repetition; writing a chain pointer starts over at once. While repeating,
 * CPIFFT / CPOFFT read the TCBs the next frame starts from [G].
 */
#define FFTCTL1 0x5300
#define FFTCTL2 0x530C
#define CPIFFT 0x5315
#define CPOFFT 0x531D

SH_FAST static unsigned fft_n(SharcIop *s)
{
    uint32_t c2 = s->reg[FFTCTL2];
    unsigned v = 1u << ((c2 >> 3) & 15);
    unsigned nover = (c2 >> 21) & 0xFF;
    if (nover) v = 256u * nover;
    if (v < 2) v = 2;
    if (v > 4096) v = 4096;
    return v;
}

/* walk one DMA chain from cp, skipping the first `skip` words of the first TCB: read (input) or
 * write (output) up to `n` words; *mcp / *mj (if given): the TCB and its word index where word
 * `mark` of this walk came from */
SH_FAST static unsigned fft_chain(SharcIop *s, uint32_t cp, unsigned skip, float *buf, unsigned n, bool out,
                          unsigned mark, uint32_t *mcp, uint32_t *mj)
{
    SharcCore *c = s->core;
    unsigned k = 0;
    for (int guard = 0; guard < 64 && (cp & 0x7FFFF) && k < n; guard++) {
        uint32_t a = tcb_addr(cp);
        uint32_t ii = sharc_dma_read32(c, a), im = sharc_dma_read32(c, a - 1);
        uint32_t ic = sharc_dma_read32(c, a - 2), il = sharc_dma_read32(c, a - 3);
        uint32_t ib = sharc_dma_read32(c, a - 4), next = sharc_dma_read32(c, a - 5);
        uint32_t base = dma_addr(ib), off = dma_addr(ii) - base;
        for (uint32_t j = guard == 0 ? skip : 0; j < ic && k < n; j++, k++) {
            uint32_t ad = il ? base + (off + j * im) % il : dma_addr(ii + j * im);
            if (k == mark && mcp) {
                *mcp = cp;
                *mj = j;
            }
            if (out) {
                uint32_t v;
                memcpy(&v, &buf[k], 4);
                sharc_dma_write32(c, ad, v);
            } else {
                uint32_t v = sharc_dma_read32(c, ad);
                memcpy(&buf[k], &v, 4);
            }
        }
        cp = next;
    }
    return k;
}

/* one frame's transform of the 2N data words d into o */
SH_FAST static void fft_compute(SharcIop *s, const float *d, float *o, unsigned n, uint32_t c2)
{
    static double xr[4096], xi[4096];
    bool pin = (c2 >> 1) & 1, pout = (c2 >> 2) & 1;
    for (unsigned k = 0; k < n; k++) {
        xr[k] = pin ? d[2 * k] : d[k];
        xi[k] = pin ? d[2 * k + 1] : d[n + k];
    }
    /* radix-2 DIT with the loaded twiddles */
    unsigned bits = 0;
    while ((1u << bits) < n) bits++;
    for (unsigned k = 0; k < n; k++) {
        unsigned r = 0;
        for (unsigned b = 0; b < bits; b++) r |= ((k >> b) & 1u) << (bits - 1 - b);
        if (r > k) {
            double t = xr[k]; xr[k] = xr[r]; xr[r] = t;
            t = xi[k]; xi[k] = xi[r]; xi[r] = t;
        }
    }
    for (unsigned len = 2; len <= n; len <<= 1) {
        unsigned step = n / len;
        for (unsigned i = 0; i < n; i += len) {
            for (unsigned j = 0; j < len / 2; j++) {
                unsigned t = j * step;              /* W^t, t < N/2 */
                double wr = s->fft_tw[2 * t], wi = s->fft_tw[2 * t + 1];
                double br = xr[i + j + len / 2], bi = xi[i + j + len / 2];
                double pr = br * wr - bi * wi, pi = br * wi + bi * wr;
                xr[i + j + len / 2] = xr[i + j] - pr;
                xi[i + j + len / 2] = xi[i + j] - pi;
                xr[i + j] += pr;
                xi[i + j] += pi;
            }
        }
    }
    for (unsigned k = 0; k < n; k++) {
        if (pout) { o[2 * k] = (float)xr[k]; o[2 * k + 1] = (float)xi[k]; }
        else { o[k] = (float)xr[k]; o[n + k] = (float)xi[k]; }
    }
}

/* the accelerator's time for one repeated frame (no twiddle load), in core cycles (HWR 7-20) */
SH_FAST static uint64_t fft_frame_cycles(SharcIop *s, unsigned n)
{
    uint32_t c2 = s->reg[FFTCTL2];
    unsigned lg = 0;
    while ((1u << lg) < n) lg++;
    uint64_t pclk;
    if ((c2 >> 21) & 0xFF) {
        uint64_t v = 16ull * ((c2 >> 7) & 0x1F), h = 16ull * ((c2 >> 16) & 0x1F);
        pclk = 28ull * n + (uint64_t)n * lg + 4 * (v + h);
    } else {
        pclk = 2ull * n * 2 + (uint64_t)n * lg + 2ull * n;
    }
    return ccyc(s, 2 * pclk);
}

SH_FAST static void fft_run(SharcIop *s)
{
    uint32_t c1 = s->reg[FFTCTL1], c2 = s->reg[FFTCTL2];
    if (s->due[SH_EV_FFT] != UINT64_MAX) {          /* a start (or an end) replaces a repetition */
        s->due[SH_EV_FFT] = UINT64_MAX;
        sched_update(s);
        if ((c1 & 0xF) != 0xE) {
            s->reg[CPIFFT] = s->reg[CPOFFT] = 0;    /* stopped: no chain left */
            return;
        }
    }
    if ((c1 & 0xE) != 0xE || !(s->reg[CPIFFT] & 0x7FFFF) || !(s->reg[CPOFFT] & 0x7FFFF)) return;
    unsigned n = fft_n(s);
    static float in[2 * (4096 + 4096)];
    unsigned tw = s->fft_have_coef ? 0 : 2 * n;
    unsigned need = tw + 2 * n;
    uint32_t icp = s->reg[CPIFFT], iskip = 0, ocp = s->reg[CPOFFT];
    unsigned got = fft_chain(s, icp, 0, in, need, false, tw, &icp, &iskip);
    if (got < need) {
        ilog(s, "FFT: input chain gave %u of %u words", got, need);
        return;
    }
    const float *d = in;
    if (!s->fft_have_coef) {
        for (unsigned k = 0; k < n / 2; k++) {
            s->fft_tw[2 * k] = in[4 * k];
            s->fft_tw[2 * k + 1] = in[4 * k + 1];
        }
        s->fft_have_coef = true;
        d = in + 2 * n;
    }
    static float o[2 * 4096];
    fft_compute(s, d, o, n, c2);
    fft_chain(s, ocp, 0, o, 2 * n, true, 0, NULL, NULL);
    s->reg[0x5320] = 0;                             /* FFTDMASTAT: idle */
    s->fft_runs++;
    if (c2 & 1) {
        /* FFT_RPT: the next frame from the first data TCB and the first output TCB */
        s->fft_rpt_icp = icp;
        s->fft_rpt_iskip = iskip;
        s->fft_rpt_ocp = ocp;
        s->reg[CPIFFT] = icp;
        s->reg[CPOFFT] = ocp;
        sched_set(s, SH_EV_FFT, iop_now(s) + fft_frame_cycles(s, n));
    } else {
        s->reg[CPIFFT] = s->reg[CPOFFT] = 0;
    }
    iop_irq(s, SRC_ACC0);
}

/* FFT_RPT: the next frame */
SH_FAST static void fft_event(SharcIop *s)
{
    uint32_t c1 = s->reg[FFTCTL1], c2 = s->reg[FFTCTL2];
    s->due[SH_EV_FFT] = UINT64_MAX;
    sched_update(s);
    if ((c1 & 0xF) != 0xE || !(c2 & 1) || !s->fft_have_coef) return;
    unsigned n = fft_n(s);
    static float in[2 * 4096], o[2 * 4096];
    if (fft_chain(s, s->fft_rpt_icp, s->fft_rpt_iskip, in, 2 * n, false, 0, NULL, NULL) < 2 * n) {
        ilog(s, "FFT: repeat input chain short");
        return;
    }
    fft_compute(s, in, o, n, c2);
    fft_chain(s, s->fft_rpt_ocp, 0, o, 2 * n, true, 0, NULL, NULL);
    s->fft_runs++;
    s->due[SH_EV_FFT] = iop_now(s) + fft_frame_cycles(s, n);
    sched_update(s);
    iop_irq(s, SRC_ACC0);
}

/* ---- FLAGS (core) -> pins --------------------------------------------------------- */

static void irq_pins_sample(SharcIop *s);
static void dpi_update(SharcIop *s);

SH_FAST static void iop_flags_wr(void *opaque, uint32_t flags)
{
    SharcIop *s = opaque;
    /* FLAG8 = AMI ADDR0 = RBT_CS_IF (EPDATA = 011, HWR table 24-15), active low; or SPIFLG */
    bool cs8 = (flags & (1u << 17)) && !(flags & (1u << 16));
    spi_set_cs(s, cs8 || s->spiflg_cs);
    if (s->host.flags_changed && flags != s->last_flags) {
        s->host.flags_changed(s->host.opaque, flags);
    }
    s->last_flags = flags;
    dpi_update(s);                                  /* FLAG4-15 routed to DPI pins */
}

SH_FAST void sharc_iop_set_flag_in(SharcIop *s, int n, bool level)
{
    SharcCore *c = s->core;
    if (level) c->flags_ext |= 1u << (2 * n); else c->flags_ext &= ~(1u << (2 * n));   /* the board's level (FLAGS pin model) */
    if (c->flags & (1u << (2 * n + 1))) return;     /* configured as output */
    if (level) c->flags |= 1u << (2 * n); else c->flags &= ~(1u << (2 * n));
}

SH_FAST void sharc_iop_dpi_irq(SharcIop *s, int bit)
{
    s->reg[0x1C32] |= 1u << bit;                     /* DPI_IRPTL */
    if (s->reg[0x1C35] & (1u << bit)) iop_irq(s, SRC_DPI);
}

/* ---- DPI pins, SRU2, DPI interrupt controller ------------------------------------------
 * HWR A-246.. (SRU2 groups A/B/C), 2-6 (DPI SIC). DPI pin levels: a pin whose buffer is
 * enabled (SRU2_PBENx) carries its SRU2_PINx source; otherwise the board: DPI_P12 = PSVS, the
 * others idle high (SPI/SPIB/TWI lines with pull-ups or driven high when idle) [G for idle].
 * DPI_INT13-5 come from MISCB8-0 (SRU2_INPUT4/5) as waveforms (DPI_IMASK_RE / _FE per edge),
 * DPI_INT0 / 2 / 4 are the UART TX / RX and TWI interrupt events (rising edge, RE mask) [C,
 * HWR table 2-2, figure A-9; MISCBk -> DPI_INT(5+k) checked with Icom's PSVS (MISCB1, bit 6)].
 * DPI_IRPTL is read-to-clear; the DPII output is the OR of the latched bits, the core takes its
 * rising edge (PICR source 14). */

#define DPI_IRPTL     0x1C32
#define DPI_IRPTL_SH  0x1C33
#define DPI_IMASK_FE  0x1C34
#define DPI_IMASK_RE  0x1C35
#define SRU2_INPUT0   0x1C00
#define SRU2_PIN0     0x1C10
#define SRU2_PBEN0    0x1C20

static void tmr_input_edge(SharcIop *s, int x, bool level);

SH_FAST static inline int sru2_pin_field(SharcIop *s, uint32_t base, int p)     /* p = 1..14, 6 bits */
{
    return (s->reg[base + (p - 1) / 5] >> (6 * ((p - 1) % 5))) & 0x3F;
}

static bool uart_tx_pin(SharcIop *s);

/* level of a group B / group A source signal (DPI) */
SH_FAST static bool dpi_src_level(SharcIop *s, int code)
{
    switch (code) {
    case 0: return false;
    case 1: return true;
    case 0x10: return s->gpt[0].out;
    case 0x11: return s->gpt[1].out;
    case 0x13: return uart_tx_pin(s);
    default:
        if (code >= 0x23 && code <= 0x2E) {         /* FLAG4..15_O */
            return (s->core->flags >> (2 * (code - 0x23 + 4))) & 1;
        }
        return true;                                /* SPI / SPIB idle levels, PCG, MISC [G] */
    }
}

SH_FAST static bool dpi_pin_driven(SharcIop *s, int p)
{
    int e = sru2_pin_field(s, SRU2_PBEN0, p);
    switch (e) {
    case 0: return false;
    case 1: return true;
    case 5: return (s->reg[0x1401] & 3) == 1;       /* TIMER0_PBEN_O: PWM_OUT mode */
    case 6: return (s->reg[0x1409] & 3) == 1;
    case 8: return (s->reg[0x3F04] & 1) != 0;       /* UART0_TX_PBEN_O: TX enabled */
    default:
        if (e >= 0x18 && e <= 0x23) {               /* FLAG4..15_PBEN_O: flag is an output */
            return (s->core->flags >> (2 * (e - 0x18 + 4) + 1)) & 1;
        }
        return false;                               /* SPI / SPIB / TWI: handled by them [G] */
    }
}

SH_FAST static bool dpi_pin_level(SharcIop *s, int p)
{
    if (p >= 1 && p <= 14 && dpi_pin_driven(s, p)) {
        return dpi_src_level(s, sru2_pin_field(s, SRU2_PIN0, p));
    }
    if (p == 12) return s->psvs;
    return true;
}

/* a group A input (5-bit code) */
SH_FAST static bool dpi_in_level(SharcIop *s, int code)
{
    if (code >= 2 && code <= 0xF) return dpi_pin_level(s, code - 1);
    return dpi_src_level(s, code);
}

SH_FAST static void dpi_latch(SharcIop *s, uint32_t bits)
{
    uint32_t old = s->reg[DPI_IRPTL];
    s->reg[DPI_IRPTL] |= bits;
    if (!old && bits) iop_irq(s, SRC_DPI);
}

/* SPI mode fault (HWR 16-32 "Multimaster Error", A-118 MME, A-116 SPIMME): an enabled master
 * with ISSEN sees its SPI_DS_I (SRU2_INPUT0 bits 14-10) driven low: SPISTAT.MME, SPIDMAC.SPIMME
 * and the SPI interrupt. On the 705 nothing else drives the DPI pins as a master, so only a
 * routing to LOW or to a DSP-driven pin can do it */
SH_FAST static void spi_modf_check(SharcIop *s)
{
    uint32_t ctl = s->reg[IOP_SPICTL];
    if ((ctl & (1u << 14)) && (ctl & (1u << 12)) && (ctl & 0x10)) {
        bool ds = dpi_in_level(s, (s->reg[SRU2_INPUT0] >> 10) & 31);
        if (!ds && !s->spi_ds_low) {
            s->reg[IOP_SPISTAT] |= 2;
            s->reg[IOP_SPIDMAC] |= 1u << 11;
            iop_irq(s, SRC_SPIHI);
        }
        s->spi_ds_low = !ds;
    } else {
        s->spi_ds_low = false;
    }
}

/* re-evaluate everything that listens to DPI levels: MISCB -> DPI_INT13-5, timer inputs */
SH_FAST static void dpi_update(SharcIop *s)
{
    spi_modf_check(s);
    static const uint8_t mpos[9][2] = { { 4, 15 }, { 4, 20 }, { 4, 25 }, { 5, 0 }, { 5, 5 },
                                        { 5, 10 }, { 5, 15 }, { 5, 20 }, { 5, 25 } };
    uint16_t m = 0;
    for (int k = 0; k < 9; k++) {
        int code = (s->reg[SRU2_INPUT0 + mpos[k][0]] >> mpos[k][1]) & 31;
        if (dpi_in_level(s, code)) m |= 1u << k;
    }
    uint16_t rise = m & ~s->dpi_misc, fall = ~m & s->dpi_misc & 0x1FF;
    s->dpi_misc = m;
    uint32_t lat = (((uint32_t)rise << 5) & s->reg[DPI_IMASK_RE]) |
                   (((uint32_t)fall << 5) & s->reg[DPI_IMASK_FE]);
    if (lat) dpi_latch(s, lat & 0x3FE0);
    for (int x = 0; x < 2; x++) {
        int code = (s->reg[SRU2_INPUT0 + 2] >> (5 * x)) & 31;
        bool l = dpi_in_level(s, code);
        if (l != s->gpt[x].in_level) {
            s->gpt[x].in_level = l;
            tmr_input_edge(s, x, l);
        }
    }
}

/* DPI event sources (UART TX = bit 0, UART RX = bit 2, TWI = bit 4): rising edge only */
SH_FAST static void dpi_event(SharcIop *s, int bit, bool level)
{
    bool old = (s->dpi_evt >> bit) & 1;
    if (level) s->dpi_evt |= 1u << bit; else s->dpi_evt &= ~(1u << bit);
    if (level && !old && (s->reg[DPI_IMASK_RE] & (1u << bit))) dpi_latch(s, 1u << bit);
}

SH_FAST void sharc_iop_psvs(SharcIop *s, bool level)
{
    s->psvs = level;
    dpi_update(s);
}

SH_FAST void sharc_iop_set_flag_pin(SharcIop *s, int n, bool level)
{
    if (level) s->flag_pins |= 1u << n; else s->flag_pins &= ~(1u << n);
    irq_pins_sample(s);
}

/* ---- IRQ2-0 on the FLAG2-0 pins, TMREXP on FLAG3 (HWR 24-28, PGR 4-121) -----------------
 * IRQ2-0 and TMREXP are functions of the dedicated FLAG3-0 balls (HWR figure 24-9, table
 * 24-14), not of the AMI pins that carry FLAG15-0 with EPDATA = 011. On the IC-705 those four
 * balls are not connected (SM p.81: F13, B13, E14, C12 marked X), so on this board IRQ2-0 never
 * fire and TMREXP drives nothing; sharc_iop_set_flag_pin() is for other boards and the
 * bare-metal tests. The core FLAGS inputs keep coming from the board (AMI DATA / ADDR). */

#define SYSCTL_IRQ0EN   (1u << 16)
#define SYSCTL_TMREXPEN (1u << 19)
#define SYSCTL_MSEN     (1u << 20)

SH_FAST static void irq_pins_sample(SharcIop *s)
{
    SharcCore *c = s->core;
    uint32_t sys = s->reg[IOP_SYSCTL];
    bool lvl_pending = false;
    for (int n = 0; n < 3; n++) {
        bool en = (sys >> (16 + n)) & 1;
        if (n == 2 && (sys & SYSCTL_MSEN)) en = false;      /* FLAG2 = MS2 */
        bool pin = (s->flag_pins >> n) & 1;
        bool was = (s->irq_pin >> n) & 1;
        if (pin) s->irq_pin |= 1u << n; else s->irq_pin &= ~(1u << n);
        if (!en) continue;
        int irq = SH_INT_IRQ0 - n;                  /* IRQ0I = 10, IRQ1I = 9, IRQ2I = 8 */
        if ((c->mode2 >> n) & 1) {                  /* edge-sensitive: falling edge */
            if (was && !pin) sharc_core_raise(c, irq);
        } else if (!pin) {                          /* level-sensitive: active low */
            int r = irq;
            bool latched = (c->irptl >> r) & 1, busy = (c->imaskp >> r) & 1;
            if (!latched && !busy) sharc_core_raise(c, irq);
            lvl_pending = true;
        }
    }
    /* a level request still active after its RTI is a new request: sample again (PCLK/2 in
     * silicon; every 64 cycles here) */
    uint64_t want = lvl_pending ? iop_now(s) + 64 : UINT64_MAX;
    if (want != s->due[SH_EV_IRQLVL]) sched_set(s, SH_EV_IRQLVL, want);
}

#ifdef SHARC_HAS_IOP_HOOKS
/* the core timer reached zero: TMREXP pulses on the FLAG3 pin when SYSCTL.TMREXPEN */
SH_FAST static void iop_tmr_expired(void *opaque)
{
    SharcIop *s = opaque;
    uint32_t sys = s->reg[IOP_SYSCTL];
    if (!(sys & SYSCTL_TMREXPEN) || (sys & SYSCTL_MSEN)) return;
    s->tmrexp_pulses++;                         /* the FLAG3 ball: not connected on the 705 */
}
#endif

/* ---- GP timers 0/1 (HWR 17, A-264..A-267) ----------------------------------------------
 * The counters run at PCLK / 2 = CCLK / 4 [HWR: "2 x TMxPRD is the period" in PCLK cycles]:
 * PWM_OUT period 4 x PRD, width 4 x W core cycles (TMxPRD / TMxW re-read at each period start,
 * "TMxW written last" is not enforced), PRDCNT = 0 single pulse; WDTH_CAP captures period and
 * width in the same unit from the TIMERx_I edges (SRU2_INPUT2: DPI pins, the other timer's
 * output, ...); EXT_CLK counts TIMERx_I rising edges. TMSTAT TIMxIRQ / TIMxOVF sticky RW1C,
 * TIMxEN / TIMxDIS write-1 enable / disable, read back the state on both bits. Interrupts:
 * GPTMR0I / GPTMR1I (PICR sources 2 / 10). */

#define TMSTAT 0x1400
static inline uint32_t tm_reg(int x, int k) { return 0x1401 + 8 * x + k; }  /* 0 CTL 1 CNT 2 PRD 3 W */

SH_FAST static void tmr_irq(SharcIop *s, int x, bool err)
{
    uint32_t ctl = s->reg[tm_reg(x, 0)];
    if (err) s->reg[TMSTAT] |= 1u << (4 + x);
    if ((ctl & 0x10) || err) s->reg[TMSTAT] |= 1u << x;
    if (ctl & 0x10) iop_irq(s, x ? SRC_GPT1 : SRC_GPT0);
}

SH_FAST static void tmr_set_out(SharcIop *s, int x, bool asserted)
{
    bool pulse = (s->reg[tm_reg(x, 0)] >> 2) & 1;
    bool lvl = asserted ? pulse : !pulse;
    if (lvl != s->gpt[x].out) {
        s->gpt[x].out = lvl;
        dpi_update(s);
    }
}

SH_FAST static void tmr_stop(SharcIop *s, int x)
{
    s->gpt[x].en = false;
    if (s->due[SH_EV_TMR0 + x] != UINT64_MAX) {
        s->due[SH_EV_TMR0 + x] = UINT64_MAX;
        sched_update(s);
    }
}

/* PWM_OUT: (re)start a period at `t`; false = invalid width / period (TIMxOVF + TIMxIRQ) */
SH_FAST static bool tmr_pwm_period(SharcIop *s, int x, uint64_t t)
{
    SharcGpTimer *g = &s->gpt[x];
    g->prd = s->reg[tm_reg(x, 2)];
    g->w = s->reg[tm_reg(x, 3)];
    if (g->w == 0 || g->prd < g->w || g->prd == g->w) {
        tmr_irq(s, x, true);
        tmr_stop(s, x);
        return false;
    }
    g->t0 = t;
    g->phase = 0;
    tmr_set_out(s, x, true);
    sched_set(s, SH_EV_TMR0 + x, t + ccyc(s, 4ull * g->w));
    return true;
}

SH_FAST static void tmr_enable(SharcIop *s, int x)
{
    SharcGpTimer *g = &s->gpt[x];
    if (g->en) return;
    g->en = true;
    g->t0 = iop_now(s);
    switch (s->reg[tm_reg(x, 0)] & 3) {
    case 1:
        tmr_pwm_period(s, x, iop_now(s));
        break;
    case 2:
        g->cap_state = 0;
        s->reg[tm_reg(x, 1)] = 1;
        break;
    case 3:
        g->cap_state = 0;                           /* waits for the first rising edge */
        break;
    default:
        g->en = false;                              /* TIMODE 00: reset state */
        break;
    }
}

SH_FAST static void tmr_event(SharcIop *s, int x)
{
    SharcGpTimer *g = &s->gpt[x];
    uint64_t t = s->due[SH_EV_TMR0 + x];
    s->due[SH_EV_TMR0 + x] = UINT64_MAX;
    sched_update(s);
    if (!g->en) return;
    uint32_t mode = s->reg[tm_reg(x, 0)] & 3, ctl = s->reg[tm_reg(x, 0)];
    if (mode == 1) {
        if (g->phase == 0) {                        /* end of the width */
            tmr_set_out(s, x, false);
            if (!(ctl & 8)) {                       /* PRDCNT = 0: single pulse, then stop */
                tmr_irq(s, x, false);
                tmr_stop(s, x);
                return;
            }
            g->phase = 1;
            g->t0 = t;
            sched_set(s, SH_EV_TMR0 + x, t + ccyc(s, 4ull * (g->prd - g->w)));
        } else {                                    /* end of the period */
            tmr_irq(s, x, false);
            tmr_pwm_period(s, x, t);
        }
    } else if (mode == 2) {                         /* WDTH_CAP: count overflow */
        s->reg[tm_reg(x, 1)] = 0xFFFFFFFF;
        tmr_irq(s, x, true);
        tmr_stop(s, x);
    }
}

SH_FAST static void tmr_input_edge(SharcIop *s, int x, bool level)
{
    SharcGpTimer *g = &s->gpt[x];
    if (!g->en) return;
    uint32_t ctl = s->reg[tm_reg(x, 0)];
    uint64_t now = iop_now(s);
    if ((ctl & 3) == 2) {
        bool lead = ((ctl >> 2) & 1) ? level : !level;
        uint32_t ticks = (uint32_t)(cdiv(s, now - g->t0) / 4);
        if (lead) {
            if (g->cap_state == 2) {                /* next leading edge: the period */
                s->reg[tm_reg(x, 2)] = ticks;
                if (ctl & 8) tmr_irq(s, x, false);
            }
            if (g->cap_state != 1) {
                g->t0 = now;
                g->cap_state = 1;
                sched_set(s, SH_EV_TMR0 + x, now + 4ull * 0xFFFFFFFEull);
            }
        } else if (g->cap_state == 1) {             /* trailing edge: the width */
            s->reg[tm_reg(x, 3)] = ticks;
            g->cap_state = 2;
            if (!(ctl & 8)) tmr_irq(s, x, false);
        }
    } else if ((ctl & 3) == 3 && level) {          /* EXT_CLK: rising edges */
        if (g->cap_state == 0 || g->cnt == 0xFFFFFFFEu) {
            g->cnt = 0xFFFFFFFFu - s->reg[tm_reg(x, 2)];
            g->cap_state = 1;
        } else {
            g->cnt++;
        }
        if (g->cnt == 0xFFFFFFFEu) tmr_irq(s, x, false);
    }
}

SH_FAST static uint32_t tmr_count(SharcIop *s, int x)
{
    SharcGpTimer *g = &s->gpt[x];
    uint32_t mode = s->reg[tm_reg(x, 0)] & 3;
    uint64_t el = cdiv(s, iop_now(s) - g->t0) / 4;
    if (!g->en) return s->reg[tm_reg(x, 1)];
    if (mode == 1) {
        uint32_t len = g->phase ? g->prd - g->w : g->w;
        return 0xFFFFFFFFu - len + (uint32_t)el;
    }
    if (mode == 2) return g->cap_state ? 1 + (uint32_t)el : 1;
    if (mode == 3) return g->cnt;
    return s->reg[tm_reg(x, 1)];
}

SH_FAST static void tmstat_write(SharcIop *s, uint32_t v)
{
    s->reg[TMSTAT] &= ~(v & 3);                     /* TIMxIRQ RW1C */
    for (int x = 0; x < 2; x++) {
        bool en = (v >> (8 + 2 * x)) & 1, dis = (v >> (9 + 2 * x)) & 1;
        if (dis) {
            if (s->gpt[x].en) s->reg[tm_reg(x, 1)] = tmr_count(s, x);
            tmr_stop(s, x);
        } else if (en) {
            s->reg[TMSTAT] &= ~(1u << (4 + x));
            tmr_enable(s, x);
        }
    }
}

SH_FAST static uint32_t tmstat_read(SharcIop *s)
{
    uint32_t v = s->reg[TMSTAT] & 0x33;
    for (int x = 0; x < 2; x++) {
        if (s->gpt[x].en) v |= 3u << (8 + 2 * x);
    }
    return v;
}

/* ---- TWI master + the board's AK4951 codecs (HWR 22, A-248..A-259; AK4951 datasheet) ----
 * Bit time from TWIMITR.PRESCALE (PCLK periods per reference tick) and TWIDIV (CLKHI + CLKLO
 * ticks per SCL period); a byte (8 bits + ACK) takes 9 SCL periods, START / STOP half a period
 * each [G for the start / stop margins]. Transfers: TWIMCTL.MEN starts (address byte from
 * TWIMADDR), DCNT data bytes (0xFF = until STOP), MDIR receive, RSTART, STOP, MEN = 0 aborts.
 * TX / RX FIFOs 2 bytes (TXTWI8/16, RXTWI8/16, TWIFIFOCTL flush, TWIFIFOSTAT), TWIMSTAT
 * (MPROG, ANAK, DNAK, RERR = TX FIFO empty when a byte was needed, BUSBUSY), TWIIRPTL RW1C
 * (MCOM, MERR, TXINT, RXINT) & TWIIMASK -> TWII (PICR 0x17) and DPI_INT4.
 * Board: the two TWI buses are SRU2 routes: SCL/SDAT = DPI_P13/P14 (AK4951 IC251), SCL2/SDAT2 =
 * DPI_P10/P11 (AK4951 IC301) [C, sharc.md 5]: a bus is connected when SRU2_PBEN of its SDA pin is
 * TWI_DATA_PBEN_O (0x24) and its SCL pin TWI_CLK_PBEN_O (0x25). Both AK4951 answer at 0x12
 * (CAD0 = 0); write: register address, then data with auto-increment; read: from the pointer.
 * The register files are twi_regs[0][bus] (sharc.c applies the gains). Anything else NAKs. */

#define TWIDIV      0x4400
#define TWIMITR     0x4404
#define TWIMCTL     0x4414
#define TWIMSTAT    0x4418
#define TWIMADDR    0x441C
#define TWIIRPTL    0x4420
#define TWIIMASK    0x4424
#define TWIFIFOCTL  0x4428
#define TWIFIFOSTAT 0x442C
#define TXTWI8      0x4480
#define TXTWI16     0x4484
#define RXTWI8      0x4488
#define RXTWI16     0x448C

SH_FAST static int twi_bus_routed(SharcIop *s)
{
    if (sru2_pin_field(s, SRU2_PBEN0, 14) == 0x24 && sru2_pin_field(s, SRU2_PBEN0, 13) == 0x25) return 0;
    if (sru2_pin_field(s, SRU2_PBEN0, 11) == 0x24 && sru2_pin_field(s, SRU2_PBEN0, 10) == 0x25) return 1;
    /* SDA routed alone (the SCL enable elsewhere): the bus of the data pin [G] */
    if (sru2_pin_field(s, SRU2_PBEN0, 14) == 0x24) return 0;
    if (sru2_pin_field(s, SRU2_PBEN0, 11) == 0x24) return 1;
    return -1;
}

SH_FAST static uint64_t twi_bit_cycles(SharcIop *s)
{
    uint32_t pre = s->reg[TWIMITR] & 0x7F, div = s->reg[TWIDIV];
    uint32_t ticks = (div & 0xFF) + ((div >> 8) & 0xFF);
    if (!pre) pre = 1;
    if (!ticks) ticks = 2;
    return ccyc(s, 2ull * pre * ticks);                      /* PCLK = CCLK / 2 */
}

SH_FAST static void twi_irq_update(SharcIop *s)
{
    bool out = (s->reg[TWIIRPTL] & s->reg[TWIIMASK] & 0xFF) != 0;
    if (out && !s->twi_irq_out) iop_irq(s, SRC_TWI);
    s->twi_irq_out = out;
    dpi_event(s, 4, out);
}

SH_FAST static void twi_latch(SharcIop *s, uint32_t bits)
{
    s->reg[TWIIRPTL] |= bits;
    twi_irq_update(s);
}

SH_FAST static void twi_fifo_irqs(SharcIop *s)
{
    uint32_t fc = s->reg[TWIFIFOCTL];
    if (s->twi_state && !(s->reg[TWIMCTL] & 4)) {   /* master transmit: room in the TX FIFO */
        if ((fc & 4) ? s->twi_txn == 0 : s->twi_txn < 2) twi_latch(s, 1u << 6);
    }
    if ((fc & 8) ? s->twi_rxn == 2 : s->twi_rxn > 0) twi_latch(s, 1u << 7);
}

/* the board's slaves: true = ACK */
SH_FAST static bool twi_dev(SharcIop *s, int bus, int addr, int phase, bool rd, uint8_t *val)
{
    if (s->host.twi_byte) return s->host.twi_byte(s->host.opaque, bus, addr, phase, rd, val);
    if (bus < 0 || addr != 0x12) return false;      /* AK4951, CAD0 = 0 */
    if (phase == 0) return true;
    if (rd) {
        uint8_t r = s->twi_reg_ptr[bus];
        *val = r < 0x50 ? s->twi_regs[0][bus][r] : 0;
        s->twi_reg_ptr[bus] = r >= 0x4F ? 0 : r + 1;   /* rolls over after 4Fh (datasheet p.73) */
        return true;
    }
    if (phase == 1) {
        s->twi_reg_ptr[bus] = *val & 0x7F;
        return true;
    }
    uint8_t r = s->twi_reg_ptr[bus] & 0x7F;
    if (s->twi_regs[0][bus][r] != *val || !s->twi_set[0][bus]) {
        ilog(s, "codec %s reg %02x = %02x", bus ? "IC301" : "IC251", r, *val);
    }
    s->twi_regs[0][bus][r] = *val;
    s->twi_set[0][bus] = true;
    s->twi_writes++;
    s->twi_reg_ptr[bus] = r >= 0x4F ? 0 : r + 1;
    return true;
}

SH_FAST static void twi_finish(SharcIop *s, uint32_t err)
{
    uint32_t mc = s->reg[TWIMCTL];
    s->twi_state = 0;
    s->reg[TWIMSTAT] &= ~1u;                        /* MPROG */
    s->reg[TWIMSTAT] |= err;
    s->reg[TWIMSTAT] &= ~(1u << 8);                 /* BUSBUSY: STOP sent */
    if (s->due[SH_EV_TWI] != UINT64_MAX) {
        s->due[SH_EV_TWI] = UINT64_MAX;
        sched_update(s);
    }
    if (err) {
        s->reg[TWIMCTL] = mc & ~1u;
        twi_latch(s, 1u << 5);                      /* MERR */
    } else if ((mc & (1u << 5)) && (mc & 1)) {
        twi_latch(s, 1u << 4);                      /* repeated START: MEN stays */
    } else {
        s->reg[TWIMCTL] = mc & ~1u;                 /* MEN clears itself */
        twi_latch(s, 1u << 4);                      /* MCOM */
    }
}

SH_FAST static void twi_start(SharcIop *s)
{
    if (!(s->reg[TWIMITR] & 0x80)) return;          /* TWIEN */
    s->twi_bus = twi_bus_routed(s);
    s->twi_state = 1;
    s->twi_byte_n = 0;
    s->twi_xfers++;
    s->reg[TWIMSTAT] |= 1u | (1u << 8);             /* MPROG, BUSBUSY */
    uint64_t b = twi_bit_cycles(s);
    sched_set(s, SH_EV_TWI, iop_now(s) + b / 2 + 9 * b);   /* START + address byte */
    twi_fifo_irqs(s);
}

SH_FAST static void twi_event(SharcIop *s)
{
    uint32_t mc = s->reg[TWIMCTL];
    bool rx = (mc >> 2) & 1;
    int dcnt = (mc >> 6) & 0xFF;
    uint64_t t = s->due[SH_EV_TWI], b = twi_bit_cycles(s);
    s->due[SH_EV_TWI] = UINT64_MAX;
    sched_update(s);
    if (s->twi_state == 3) {                        /* STOP condition done */
        twi_finish(s, 0);
        return;
    }
    if (s->twi_state == 1) {                        /* address byte went out */
        uint8_t a = (uint8_t)(s->reg[TWIMADDR] & 0x7F);
        if (!twi_dev(s, s->twi_bus, a, 0, rx, &a)) {
            s->twi_naks++;
            twi_finish(s, 1u << 2);                 /* ANAK */
            return;
        }
        s->twi_state = 2;
    } else if (s->twi_state == 2) {                 /* a data byte completed */
        s->twi_byte_n++;
        if (dcnt != 0xFF && dcnt) {
            dcnt--;
            s->reg[TWIMCTL] = (mc & ~(0xFFu << 6)) | ((uint32_t)dcnt << 6);
        }
    }
    if ((dcnt == 0 && s->twi_state == 2) || (mc & 0x10)) {
        sched_set(s, SH_EV_TWI, t + b / 2);
        s->twi_state = 3;
        return;
    }
    /* next data byte */
    uint8_t v = 0;
    if (!rx) {
        if (s->twi_txn == 0) {
            twi_finish(s, 1u << 4);                 /* RERR: nothing to send */
            return;
        }
        v = s->twi_txf[0];
        s->twi_txf[0] = s->twi_txf[1];
        s->twi_txn--;
        if (!twi_dev(s, s->twi_bus, s->reg[TWIMADDR] & 0x7F, s->twi_byte_n + 1, false, &v)) {
            twi_finish(s, 1u << 3);                 /* DNAK */
            return;
        }
    } else {
        if (s->twi_rxn == 2) {
            twi_finish(s, 1u << 5);                 /* WERR */
            return;
        }
        twi_dev(s, s->twi_bus, s->reg[TWIMADDR] & 0x7F, s->twi_byte_n + 1, true, &v);
        s->twi_rxf[s->twi_rxn++] = v;
    }
    twi_fifo_irqs(s);
    sched_set(s, SH_EV_TWI, t + 9 * b);
}

SH_FAST static void twi_mctl_write(SharcIop *s, uint32_t old, uint32_t v)
{
    if (!(v & 1) && s->twi_state) {
        twi_finish(s, 0);                           /* MEN cleared: the transfer is aborted */
        s->reg[TWIMCTL] = v;
        return;
    }
    if ((v & 1) && !(old & 1) && !s->twi_state) twi_start(s);
}

/* ---- UART0 (HWR 21, A-232..A-242) --------------------------------------------------------
 * 16550-style: THR / RBR / DLL / DLH (DLAB), IER, IIR (priority encoder, THRE cleared by an IIR
 * read or a THR write), LCR (5-8 data bits, parity, 1/2 stop bits, break), LSR (DR, OE, THRE,
 * TEMT; PE/FE/BI never set: the line model has no errors), SCR, UART0TXCTL / RXCTL.UARTEN.
 * Baud = PCLK / (16 x divisor); a character takes (1 + data + parity + stop) bit times. TX goes
 * to the host hook; UART0_RX_I (SRU2_INPUT1 14-10) routed from UART0_TX_O loops back. Interrupts:
 * UART0TxI / UART0RxI (PICR 0x15 / 0x13) and DPI_INT0 / DPI_INT2. DMA (UART0TXCTL.UARTDEN) is not
 * modelled. */

#define UART0THR   0x3C00
#define UART0IER   0x3C01
#define UART0IIR   0x3C02
#define UART0LCR   0x3C03
#define UART0MODE  0x3C04
#define UART0LSR   0x3C05
#define UART0SCR   0x3C07
#define UART0IIRSH 0x3C09
#define UART0LSRSH 0x3C0A
#define UART0RXCTL 0x3E04
#define UART0TXCTL 0x3F04

SH_FAST static bool uart_tx_pin(SharcIop *s)
{
    return !((s->reg[UART0LCR] >> 6) & 1);          /* idle high, break = low (levels only) */
}

SH_FAST static uint64_t uart_char_cycles(SharcIop *s)
{
    uint32_t lcr = s->reg[UART0LCR];
    uint32_t div = (s->reg[0x3D00] & 0xFF) | ((s->reg[0x3D01] & 0xFF) << 8);   /* DLL/DLH store */
    int bits = 1 + 5 + (lcr & 3) + ((lcr >> 3) & 1) + 1 + ((lcr >> 2) & 1);
    if (!div) div = 65536;
    /* anomaly 15000029 (all revisions): with a divisor of 3 or more the stop bit is 14 PCLK
     * short */
    return ccyc(s, 2ull * 16 * div * bits - (div >= 3 ? 28 : 0));   /* PCLK = CCLK / 2 */
}

SH_FAST static uint32_t uart_iir(SharcIop *s)
{
    uint32_t ier = s->reg[UART0IER], lsr = s->reg[UART0LSR];
    if ((ier & 4) && (s->uart_lsr_sticky & 0x1E)) return 0x6;      /* line status */
    if ((ier & 1) && s->uart_dr) return 0x4;                        /* receive data */
    if ((ier & 2) && (lsr & 0x20) && !s->uart_thre_ack) return 0x2; /* THR empty */
    if ((ier & 8) && (lsr & 0x40) && !s->uart_thre_ack) return 0x0; /* TEMT */
    return 0x1;
}

SH_FAST static void uart_update(SharcIop *s)
{
    uint32_t lsr = 0;
    if (s->uart_dr) lsr |= 1;
    lsr |= s->uart_lsr_sticky & 0x1E;
    if (!s->uart_thr_full) lsr |= 0x20;
    if (!s->uart_thr_full && !s->uart_tsr_busy) lsr |= 0x40;
    s->reg[UART0LSR] = s->reg[UART0LSRSH] = lsr;
    uint32_t iir = uart_iir(s);
    s->reg[UART0IIR] = s->reg[UART0IIRSH] = iir;
    bool tx_int = !(iir & 1) && ((iir >> 1) & 7) <= 1;
    bool rx_int = !(iir & 1) && ((iir >> 1) & 7) >= 2;
    bool out = tx_int || rx_int;
    if (out && !s->uart_irq_out) {
        if (tx_int) iop_irq(s, 0x15);
        if (rx_int) iop_irq(s, 0x13);
    }
    s->uart_irq_out = out;
    dpi_event(s, 0, tx_int);
    dpi_event(s, 2, rx_int);
}

/* UART DMA (HWR 21 "DMA Transfers"): TXI/TXM/TXC/TXCP_UAC0 at 0x3F00, RXI/RXM/RXC/RXCP at
 * 0x3E00; UARTDEN in UART0TXCTL / RXCTL starts it, UARTCHEN chains (TCB as the other
 * peripherals [G]); the DMA status in UART0TXSTAT / RXSTAT bit 1 (bit 2 chaining); the end of a
 * block raises the channel's interrupt (UART0TxI / UART0RxI, DPI_INT0 / 2). Packing and 9-bit
 * mode are not modelled. */
SH_FAST static bool uart_dma_word(SharcIop *s, uint32_t base, bool rx, uint32_t *w)
{
    uint32_t *r = &s->reg[base];
    uint32_t ctl = s->reg[base + 4];
    if (!(ctl & 2) || !(s->reg[base + 5] & 2) || !r[2]) return false;
    if (rx) sharc_dma_write32(s->core, dma_addr(r[0]), *w);
    else *w = sharc_dma_read32(s->core, dma_addr(r[0]));
    r[0] += r[1];
    if (--r[2] == 0) {
        bool pci = false;
        if ((ctl & 4) && (r[3] & 0x7FFFF)) {
            dma_load_tcb(s, r, r[3], &pci);
        } else {
            s->reg[base + 5] &= ~6u;
        }
        iop_irq(s, rx ? 0x13 : 0x15);
        dpi_latch(s, (s->reg[DPI_IMASK_RE] & (rx ? 4u : 1u)));
    }
    return true;
}

SH_FAST static void uart_tx_start(SharcIop *s)
{
    if (!(s->reg[UART0TXCTL] & 1) || s->uart_tsr_busy) return;
    if (!s->uart_thr_full) {
        uint32_t w;
        if (!uart_dma_word(s, 0x3F00, false, &w)) return;
        s->uart_thr = (uint8_t)w;
        s->uart_thr_full = true;
    }
    s->uart_tsr = s->uart_thr;
    s->uart_thr_full = false;
    s->uart_tsr_busy = true;
    s->uart_thre_ack = false;
    sched_set(s, SH_EV_UART_TX, iop_now(s) + uart_char_cycles(s));
}

SH_FAST void sharc_iop_uart_rx(SharcIop *s, uint32_t ch)
{
    if (!(s->reg[UART0RXCTL] & 1)) return;
    {
        uint32_t w = ch & ((1u << (5 + (s->reg[UART0LCR] & 3))) - 1);
        if (uart_dma_word(s, 0x3E00, true, &w)) return;
    }
    if (s->uart_dr) s->uart_lsr_sticky |= 2;        /* OE */
    s->uart_rbr = (uint8_t)(ch & ((1u << (5 + (s->reg[UART0LCR] & 3))) - 1));
    s->uart_dr = true;
    uart_update(s);
}

SH_FAST static void uart_tx_event(SharcIop *s)
{
    s->due[SH_EV_UART_TX] = UINT64_MAX;
    sched_update(s);
    uint32_t ch = s->uart_tsr & ((1u << (5 + (s->reg[UART0LCR] & 3))) - 1);
    s->uart_tsr_busy = false;
    s->uart_chars++;
    if (s->host.uart_tx) s->host.uart_tx(s->host.opaque, ch);
    if (((s->reg[SRU2_INPUT0 + 1] >> 10) & 31) == 0x13) sharc_iop_uart_rx(s, ch);  /* loopback */
    uart_tx_start(s);
    uart_update(s);
}

SH_FAST static uint32_t uart_read(SharcIop *s, uint32_t a)
{
    bool dlab = (s->reg[UART0LCR] >> 7) & 1;
    switch (a) {
    case UART0THR:
        if (dlab) return s->reg[0x3D00];
        s->uart_dr = false;
        uart_update(s);
        return s->uart_rbr;
    case UART0IER:
        return dlab ? s->reg[0x3D01] : s->reg[UART0IER];
    case UART0IIR: {
        uint32_t v = s->reg[UART0IIR];
        if (v == 0x2 || v == 0x0) {                 /* reading IIR clears THRE / TEMT */
            s->uart_thre_ack = true;
            uart_update(s);
        }
        return v;
    }
    case UART0LSR: {
        uint32_t v = s->reg[UART0LSR];
        s->uart_lsr_sticky = 0;                     /* OE/PE/FE/BI clear on read */
        uart_update(s);
        return v;
    }
    default:
        return s->reg[a];
    }
}

SH_FAST static void uart_write(SharcIop *s, uint32_t a, uint32_t old, uint32_t v)
{
    bool dlab = (s->reg[UART0LCR] >> 7) & 1;
    switch (a) {
    case UART0THR:
        s->reg[a] = 0;
        if (dlab) { s->reg[0x3D00] = v & 0xFF; return; }
        s->uart_thr = (uint8_t)v;
        s->uart_thr_full = true;
        s->uart_thre_ack = false;
        uart_tx_start(s);
        break;
    case UART0IER:
        if (dlab) { s->reg[0x3D01] = v & 0xFF; s->reg[a] = old; return; }
        s->reg[a] = v & 0x1F;
        break;
    case UART0IIR: case UART0LSR: case UART0IIRSH: case UART0LSRSH:
        s->reg[a] = old;                            /* read-only */
        return;
    case UART0MODE:
        s->reg[a] = v & 0x7D;                       /* PKSYN reads 0 */
        break;
    case UART0TXCTL: case UART0RXCTL: {
        uint32_t base = a == UART0TXCTL ? 0x3F00 : 0x3E00;
        uint32_t *r = &s->reg[base];
        if ((v & 2) && !(old & 2)) {              /* UARTDEN: start (chained: the TCB at CP) */
            bool pci;
            if ((v & 4) && (r[3] & 0x7FFFF)) dma_load_tcb(s, r, r[3], &pci);
            s->reg[base + 5] |= 2 | ((v & 4) ? 4 : 0);
        }
        if (!(v & 2)) s->reg[base + 5] &= ~6u;
        if (a == UART0TXCTL && !(v & 1)) s->uart_thr_full = false;  /* disable flushes */
        if (a == UART0RXCTL && !(v & 1)) s->uart_dr = false;
        uart_tx_start(s);
        break;
    }
    default:
        break;
    }
    uart_update(s);
}

/* ---- MTM DMA (HWR 6, A-65) ----------------------------------------------------------------
 * MTMCTL.MTMDEN moves CMTMR words from IIMTMR (+IMMTMR) to IIMTMW (+IMMTMW), normal-word
 * internal memory; the data is copied when the DMA starts, MTMDMAxACT reads 1 and MTMI
 * (PICR source 15) is raised after 4 core cycles per word [G: two-stage buffer over the IOD
 * bus]. MTMDMA0ACT = bit 17 (write), MTMDMA1ACT = bit 16 (read) [G: figure A-31]. */

#define MTMCTL 0x2C01
#define IMMTMW 0x2C0E
#define IMMTMR 0x2C0F
#define IIMTMW 0x2C10
#define IIMTMR 0x2C11
#define CMTMW  0x2C16
#define CMTMR  0x2C17

SH_FAST static void mtm_start(SharcIop *s)
{
    uint32_t n = s->reg[CMTMR];
    if (n == 0) return;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t v = sharc_dma_read32(s->core, dma_addr(s->reg[IIMTMR]));
        sharc_dma_write32(s->core, dma_addr(s->reg[IIMTMW]), v);
        s->reg[IIMTMR] += s->reg[IMMTMR];
        s->reg[IIMTMW] += s->reg[IMMTMW];
    }
    s->reg[CMTMR] = 0;
    s->reg[CMTMW] = 0;
    sharc_core_flush_dcache(s->core);
    s->reg[MTMCTL] |= 3u << 16;
    sched_set(s, SH_EV_MTM, iop_now(s) + ccyc(s, 4ull * n));
}

SH_FAST static void mtm_event(SharcIop *s)
{
    s->due[SH_EV_MTM] = UINT64_MAX;
    sched_update(s);
    s->reg[MTMCTL] &= ~(3u << 16);
    iop_irq(s, SRC_MTM);
}

/* ---- watchdog (HWR 20, A-112..A-115) -----------------------------------------------------
 * WDTUNLOCK = 0xAD21AD21 opens the configuration space (WDTCTL, WDTCNT, WDTCURCNT, WDTTRIP,
 * WDTCLKSEL); a write there while locked expires the watchdog (WDT_ERR). WDTCNT loads WDTCURCNT,
 * a write to WDTCURCNT reloads it from WDTCNT (service). WDTCTL bit 0 enables (reads 1 while
 * enabled; only a hardware reset clears it). The count clock: the internal RC oscillator
 * (WDTCLKSEL bit 0 = 1, typically 2 MHz) or WDT_CLKIN (nothing connected on the board [G]: no
 * count). Expiry: WDT_ROLL_OVER + WDT_ERR, trip counter, the host's wdt_expired hook (the
 * WDTRSTO reset). */

#define WDTCTL    0x5400
#define WDTCURCNT 0x5401
#define WDTTRIP   0x5402
#define WDTCNT    0x5403
#define WDTSTATUS 0x5404
#define WDTUNLOCK 0x5405
#define WDTCLKSEL 0x5408
#define WDT_CYC_PER_TICK 123        /* 245.76 MHz / 2 MHz (122.88) [G: RC typical] */

SH_FAST static bool wdt_clocked(SharcIop *s)
{
    uint32_t cs = s->reg[WDTCLKSEL];
    return (cs & 1) && !(cs & 2);
}

SH_FAST static uint32_t wdt_cur(SharcIop *s)
{
    if (!s->wdt_en || !wdt_clocked(s)) return s->wdt_cur0;
    uint64_t t = (iop_now(s) - s->wdt_t0) / WDT_CYC_PER_TICK;
    return t >= s->wdt_cur0 ? 0 : s->wdt_cur0 - (uint32_t)t;
}

SH_FAST static void wdt_sched(SharcIop *s)
{
    uint64_t at = UINT64_MAX;
    if (s->wdt_en && wdt_clocked(s)) at = s->wdt_t0 + (uint64_t)s->wdt_cur0 * WDT_CYC_PER_TICK + 1;
    s->due[SH_EV_WDT] = at;
    sched_update(s);
}

SH_FAST static void wdt_expire(SharcIop *s)
{
    s->reg[WDTSTATUS] |= 3;
    s->wdt_expiries++;
    uint32_t trip = s->reg[WDTTRIP];
    uint32_t cur = (trip >> 4) & 15;
    if (cur < 15) cur++;
    s->reg[WDTTRIP] = (trip & 0xF) | (cur << 4);
    ilog(s, "watchdog expired (%u)", s->wdt_expiries);
    if (s->host.wdt_expired) s->host.wdt_expired(s->host.opaque);
    s->wdt_t0 = iop_now(s);
    s->wdt_cur0 = s->reg[WDTCNT];                   /* keeps counting from the reload [G] */
    wdt_sched(s);
}

SH_FAST static void wdt_write(SharcIop *s, uint32_t a, uint32_t old, uint32_t v)
{
    if (a == WDTUNLOCK) {
        s->wdt_unlocked = v == 0xAD21AD21u;
        s->reg[a] = 0;
        return;
    }
    if (a == WDTSTATUS) {
        s->reg[a] = old & ~(v & 3);
        return;
    }
    s->reg[a] = old;
    if (!s->wdt_unlocked) {
        wdt_expire(s);                              /* write without the unlock command */
        return;
    }
    switch (a) {
    case WDTCTL:
        if (v & 1 && !s->wdt_en) {
            s->wdt_en = true;
            s->wdt_t0 = iop_now(s);
        }
        s->reg[a] = s->wdt_en ? 1 : 0;
        break;
    case WDTCNT:
        if (!s->wdt_en) {
            s->reg[a] = v;
            s->wdt_cur0 = v;
            s->wdt_t0 = iop_now(s);
        }
        break;
    case WDTCURCNT:                                 /* service: reload from WDTCNT */
        s->wdt_cur0 = s->reg[WDTCNT];
        s->wdt_t0 = iop_now(s);
        break;
    case WDTTRIP:
        if (!s->wdt_en) s->reg[a] = (old & 0xF0) | (v & 0xF);
        break;
    case WDTCLKSEL:
        if (!s->wdt_en) s->reg[a] = v & 7;
        break;
    default:
        break;
    }
    wdt_sched(s);
}

/* ---- PICR software interrupts, illegal IOP access ----------------------------------------- */

SH_FAST static void picr_write(SharcIop *s, uint32_t a, uint32_t old, uint32_t v)
{
    int r = a - PICR0;
    for (int k = 0; k < 6; k++) {
        int p = r * 6 + k;
        if (p > 18) break;
        uint32_t f = (v >> (5 * k)) & 31, fo = (old >> (5 * k)) & 31;
        if (f == 31 && fo != 31) {
            sharc_core_raise(s->core, SH_INT_P0 + p);   /* 11111 = logic high: software */
            s->nirq[p]++;
        }
    }
}

/* MODE2.IIRAE: every core access to an IOP register raises IICDI and STKYx.IIRA (PGR 7-25) */
SH_FAST static inline void iop_iirae(SharcIop *s)
{
    SharcCore *c = s->core;
    if (__builtin_expect((c->mode2 >> 20) & 1, 0)) {
        c->stky[0] |= ST_IIRA;
        sharc_core_raise(c, SH_INT_IICDI);
    }
}

/* ---- register access --------------------------------------------------------------- */

SH_FAST void sharc_iop_init(SharcIop *s, SharcCore *core)
{
    memset(s, 0, sizeof(*s));
    s->core = core;
    s->reg = calloc(SHARC_IOP_WORDS, 4);
    s->nrd = calloc(SHARC_IOP_WORDS, 4);
    s->nwr = calloc(SHARC_IOP_WORDS, 4);
    s->core_hz = 245760000;          /* CLKIN 12.288 MHz (FPGA MCLK) x PLLM 20 [G] */
    s->frame_hz = 48000;             /* SPORT FS from the FPGA [G] */
    s->clkin_hz = 12288000;          /* CLKIN = MCLK from the FPGA */
    {   /* (23I) SR_SPORT_NOCLK=mask: these SPORTs get no SCLK / FS (bit n = SPORTn): their buffers never move, and a core write into a
         * full transmit buffer (BHD = 0) holds the core for good, as on silicon [D HWR 11-44 "core processor hang"] */
        const char *e = getenv("SR_SPORT_NOCLK");
        s->sp_noclk = e ? (unsigned)strtoul(e, NULL, 0) : 0;
        s->sp_late_sp = -1;
        if ((e = getenv("SR_SPORT_LATE")) && *e) sscanf(e, "%d:%u", &s->sp_late_sp, &s->sp_late_n);   /* (23K) "sport:frames" */
        s->sp_slip_sp = -1;
        if ((e = getenv("SR_SPORT_SLIP")) && *e) sscanf(e, "%d:%d:%u", &s->sp_slip_sp, &s->sp_slip_ch, &s->sp_slip_at);   /* (23Q) */
        e = getenv("SR_SPORT_RXSTUCK");     /* (24C) these SPORTs' receive buffers never run empty (a word always waits) */
        s->sp_rxstuck = e ? (unsigned)strtoul(e, NULL, 0) : 0;
        e = getenv("SR_SPORT_FSBTX");       /* (25K) "0": the two transmit channels of an FS_BOTH SPORT independent (the pre-25K model) */
        s->sp_fsbtx_off = e && *e == '0';
    }
    s->cclk_hz = s->core_hz;
    core->opaque = s;
    core->iop_read = sharc_iop_read;
    core->iop_write = sharc_iop_write;
    core->flags_wr = iop_flags_wr;
#ifdef SHARC_HAS_IOP_HOOKS
    core->tmr_expired = iop_tmr_expired;
#endif
    for (int k = 0; k < SH_EV_N; k++) s->due[k] = UINT64_MAX;
    s->next_due = UINT64_MAX;
}

/* non-zero reset values of the memory-mapped IOP registers, HWR rev 1.1 appendix B (register list
 * with reset values; the rest reset to 0): SPI, external port, PICR, SRU / SRU2 routing and pin
 * enables, pin status, PWM [C, HWR] */
static const struct { uint32_t addr, val; } iop_reset_vals[] = {
    { 0x01000, 0x00000400 },   /* SPICTL */
    { 0x01001, 0x00000f80 },   /* SPIFLG */
    { 0x01002, 0x00000001 },   /* SPISTAT */
    { 0x01800, 0x0102000a },   /* SDCTL */
    { 0x01801, 0x000000f0 },   /* EPCTL */
    { 0x01802, 0x0003081a },   /* SDRRC */
    { 0x01803, 0x00000008 },   /* SDSTAT0 */
    { 0x0180a, 0x00000001 },   /* AMISTAT */
    { 0x01812, 0x18000018 },   /* DDR2CTL0 */
    { 0x01813, 0x94523466 },   /* DDR2CTL1 */
    { 0x01814, 0x00000422 },   /* DDR2CTL2 */
    { 0x01815, 0x00004780 },   /* DDR2CTL3 */
    { 0x01816, 0x00008000 },   /* DDR2CTL4 */
    { 0x01817, 0x0000c000 },   /* DDR2CTL5 */
    { 0x0181d, 0x02800614 },   /* DDR2RRC */
    { 0x0181e, 0x00000009 },   /* DDR2STAT0 */
    { 0x01841, 0x02000000 },   /* DDR2PADCTL0 */
    { 0x01842, 0x00008020 },   /* DDR2PADCTL1 */
    { 0x01c00, 0x00021462 },   /* SRU2_INPUT0 */
    { 0x01c01, 0x1ac02c00 },   /* SRU2_INPUT1 */
    { 0x01c10, 0x18017556 },   /* SRU2_PIN0 */
    { 0x01c11, 0x004db699 },   /* SRU2_PIN1 */
    { 0x01c12, 0x00450000 },   /* SRU2_PIN2 */
    { 0x01c20, 0x0d00c28b },   /* SRU2_PBEN0 */
    { 0x01c21, 0x002103ce },   /* SRU2_PBEN1 */
    { 0x01c22, 0x00185964 },   /* SRU2_PBEN2 */
    { 0x01c31, 0x00003fff },   /* DPI_PIN_STAT */
    { 0x02200, 0x0a418820 },   /* PICR0 */
    { 0x02201, 0x16a4a0e6 },   /* PICR1 */
    { 0x02202, 0x2307b9ac },   /* PICR2 */
    { 0x02203, 0x00000012 },   /* PICR3 */
    { 0x02430, 0x252630c2 },   /* SRU_CLK0 */
    { 0x02431, 0x3def7bde },   /* SRU_CLK1 */
    { 0x02432, 0x3def7bde },   /* SRU_CLK2 */
    { 0x02433, 0x3def7bde },   /* SRU_CLK3 */
    { 0x02434, 0x3def7bde },   /* SRU_CLK4 */
    { 0x02435, 0x3def7bde },   /* SRU_CLK5 */
    { 0x02440, 0x08144040 },   /* SRU_DAT0 */
    { 0x02441, 0x0f38b289 },   /* SRU_DAT1 */
    { 0x02442, 0x00000450 },   /* SRU_DAT2 */
    { 0x02446, 0x00fbefbe },   /* SRU_DAT6 */
    { 0x02450, 0x2736b4e3 },   /* SRU_FS0 */
    { 0x02451, 0x3def7bde },   /* SRU_FS1 */
    { 0x02452, 0x3def7bde },   /* SRU_FS2 */
    { 0x02453, 0x01ef7bde },   /* SRU_FS3 */
    { 0x02454, 0x000003de },   /* SRU_FS4 */
    { 0x02460, 0x04c80a94 },   /* SRU_PIN0 */
    { 0x02461, 0x04e84b96 },   /* SRU_PIN1 */
    { 0x02462, 0x03668c98 },   /* SRU_PIN2 */
    { 0x02463, 0x03a714a3 },   /* SRU_PIN3 */
    { 0x02464, 0x05694f9e },   /* SRU_PIN4 */
    { 0x02470, 0x3def7bde },   /* SRU_EXT_MISCA */
    { 0x02471, 0x3def7bde },   /* SRU_EXT_MISCB */
    { 0x02478, 0x0e2482ca },   /* SRU_PBEN0 */
    { 0x02479, 0x1348d30f },   /* SRU_PBEN1 */
    { 0x0247a, 0x1a5545d6 },   /* SRU_PBEN2 */
    { 0x0247b, 0x1d71f79b },   /* SRU_PBEN3 */
    { 0x024b2, 0x0000ffff },   /* IDP_CTL1 */
    { 0x024b9, 0x000fffff },   /* DAI_PIN_STAT */
    { 0x024f1, 0x00000272 },   /* SRU_CLK_SHREG */
    { 0x024f2, 0x00000012 },   /* SRU_DAT_SHREG */
    { 0x02800, 0x00000400 },   /* SPICTLB */
    { 0x02801, 0x00000f00 },   /* SPIFLGB */
    { 0x02802, 0x00000001 },   /* SPISTATB */
    { 0x03001, 0x00000009 },   /* PWMSTAT0 */
    { 0x0300f, 0x000000ff },   /* PWMPOL0 */
    { 0x03011, 0x00000009 },   /* PWMSTAT1 */
    { 0x0301f, 0x000000ff },   /* PWMPOL1 */
    { 0x03401, 0x00000009 },   /* PWMSTAT2 */
    { 0x0340f, 0x000000ff },   /* PWMPOL2 */
    { 0x03411, 0x00000009 },   /* PWMSTAT3 */
    { 0x0341f, 0x000000ff },   /* PWMPOL3 */
    /* 2026-11-23 additions (HWR appendix B): */
    { 0x02000, 0x00020010 },   /* PMCTL: CLK_CFG = 10 (R208 pull-up, sharc.md 3): PLLM 16, CRAT 10 */
    { 0x02498, 0x80008000 },   /* SRCRAT0 */
    { 0x02499, 0x80008000 },   /* SRCRAT1 */
    { 0x024a9, 0x00000020 },   /* DIRSTAT */
    { 0x03c02, 0x00000001 },   /* UART0IIR: no interrupt */
    { 0x03c04, 0x00000020 },   /* UART0MODE: UARTPST 01 = TX three-stated (bit table A-122; the
                                * register list says 0x1, which would set UARTPACK [conflict]) */
    { 0x03c05, 0x00000060 },   /* UART0LSR: THRE, TEMT */
    { 0x03c09, 0x00000001 },   /* UART0IIRSH */
    { 0x03c0a, 0x00000060 },   /* UART0LSRSH */
    { 0x020ff, 0x00000001 },   /* ROMID: silicon 0.2 (ROMID[3:0] = 0001) [G: the board's revision is
                                * not known; 0.2 is the current one, anomaly list NR004019I p.1] */
    { 0x30026, 0x00000007 },   /* REVPID: PROCID 0111 = ADSP-2147x, SIREV 0000 (HWR table 24-17) */
};

/* IOP addresses that are not registers of the ADSP-21478 (the 2146x DDR2 controller and link
 * ports, the 2148x/2146x-only blocks keep their storage; this only feeds the IIRAE check) */

SH_FAST void sharc_iop_reset(SharcIop *s)
{
    memset(s->reg, 0, SHARC_IOP_WORDS * 4);
    for (unsigned k = 0; k < sizeof(iop_reset_vals) / sizeof(iop_reset_vals[0]); k++) {
        s->reg[iop_reset_vals[k].addr] = iop_reset_vals[k].val;
    }
    /* SYSCTL after reset in a valid boot mode (BOOT_CFG 000 on the IC-705): IIVT = 1 [D PGR table A-14 bit 2; HWR "IVT"] */
    s->reg[IOP_SYSCTL] |= 4;
    if (s->core) s->core->ivt_rom = false;
    s->fl_state = 0;
    s->spi_cs = false;
    s->spiflg_cs = false;
    s->fl_offroute = 0;
    s->spi_rxfifo_n = 0;
    s->spib_pos = 0; s->spib_txq_n = 0; s->spib_txq_rd = 0;
    memset(&s->spi_dma, 0, sizeof(s->spi_dma));
    memset(&s->spib_dma, 0, sizeof(s->spib_dma));
    memset(s->sp_dma, 0, sizeof(s->sp_dma));
    memset(s->sp_rxq, 0, sizeof(s->sp_rxq));
    memset(s->twi_regs, 0, sizeof(s->twi_regs));
    memset(s->twi_set, 0, sizeof(s->twi_set));
    s->frame_acc = 0;
    /* datasheet-level state */
    for (int k = 0; k < SH_EV_N; k++) s->due[k] = UINT64_MAX;
    s->next_due = UINT64_MAX;
    memset(s->spb, 0, sizeof(s->spb));
    memset(s->iir_loaded, 0, sizeof(s->iir_loaded));
    s->fft_have_coef = false;
    s->spi_ds_low = false;
    s->pll_m = 16; s->pll_d = 2; s->pll_indiv = false; s->pll_bp = false;   /* CLK_CFG = 10 */
    s->stall_acc = 0;
    s->cclk_hz = 0;
    pll_update(s);
    s->spi_busy = 0;
    s->spi_dma_words = 0;
    s->route_dirty = true;
    memset(s->sp_clk, 2, sizeof(s->sp_clk));
    memset(s->gpt, 0, sizeof(s->gpt));
    s->twi_state = 0; s->twi_txn = s->twi_rxn = 0; s->twi_irq_out = false;
    memset(s->twi_reg_ptr, 0, sizeof(s->twi_reg_ptr));
    s->uart_thr_full = s->uart_tsr_busy = s->uart_dr = s->uart_irq_out = false;
    s->uart_lsr_sticky = 0; s->uart_thre_ack = false;
    s->wdt_unlocked = s->wdt_en = false; s->wdt_cur0 = 0;
    s->dpi_evt = 0;
    s->flag_pins = 0xF;                         /* not connected: idle high [G] */
    s->irq_pin = 7;
    /* the current DPI levels are the reference for edges (no edge at reset) */
    {
        uint32_t m = s->reg[DPI_IMASK_RE], f = s->reg[DPI_IMASK_FE];
        s->reg[DPI_IMASK_RE] = s->reg[DPI_IMASK_FE] = 0;
        s->gpt[0].in_level = s->gpt[1].in_level = false;
        dpi_update(s);
        s->reg[DPI_IMASK_RE] = m; s->reg[DPI_IMASK_FE] = f;
        s->reg[DPI_IRPTL] = 0;
    }
}

SH_FAST void sharc_iop_report(SharcIop *s)
{
    printf("IOP accesses (addr reads writes last):\n");
    for (uint32_t a = 0; a < SHARC_IOP_WORDS; a++) {
        if (s->nrd[a] || s->nwr[a]) {
            printf("  %05x r%-6u w%-6u = %08x\n", a, s->nrd[a], s->nwr[a], s->reg[a]);
        }
    }
    for (int p = 0; p < 19; p++) if (s->nirq[p]) printf("  P%dI raised %u\n", p, s->nirq[p]);
    for (int sp = 0; sp < 8; sp++)
        for (int ch = 0; ch < 2; ch++)
            if (s->sp_txcount[sp][ch]) printf("  SPORT%d%c tx words %u\n", sp, 'A' + ch, s->sp_txcount[sp][ch]);
    printf("  SPIB frames %u, FIR channel runs %llu\n", s->spib_frames, (unsigned long long)s->fir_runs);
    if (getenv("SHARC_IOP_REPORT2")) {
        static char buf[2048];
        sharc_iop_route_report(s, buf, sizeof(buf));
        printf("  ROUTES %s\n", buf);
        printf("  TWI transfers %u NAKs %u, UART chars %u, SPORT underflows %u overflows %u, "
               "TMREXP pulses %u, WDT expiries %u\n", s->twi_xfers, s->twi_naks, s->uart_chars,
               s->sp_err_unf, s->sp_err_ovf, s->tmrexp_pulses, s->wdt_expiries);
        printf("  SPORT FS_BOTH transmit frames suppressed %u\n", s->sp_fsbtx_skip);
        for (int t = 0; t < 2; t++) {
            for (int b = 0; b < 2; b++) {
                if (!s->twi_set[t][b]) continue;
                printf("  CODEC t%d bus%d:", t, b);
                for (int r = 0; r < 0x50; r++) printf(" %02x", s->twi_regs[t][b][r]);
                printf("\n");
            }
        }
    }
}

/* SPORT register decode: sp, kind (0 SPCTL, 1 data TX A, 2 RX A, 3 TX B, 4 RX B, 5 SPMCTL,
 * 6 SPERRCTL, 7 routing-relevant DIV / CS / SPCTLN), or -1 */
SH_FAST static int sport_reg(uint32_t a, int *sp)
{
    uint32_t base;
    switch (a & ~0xFFu) {
    case 0xC00: base = 0xC00; break;
    case 0x400: base = 0x400; break;
    case 0x800: base = 0x800; break;
    case 0x4800: base = 0x4800; break;
    default: return -1;
    }
    int pair = base == 0xC00 ? 0 : base == 0x400 ? 2 : base == 0x800 ? 4 : 6;
    uint32_t o = a - base;
    if (o <= 1) { *sp = pair + o; return 0; }
    if (o >= 0x60 && o <= 0x67) {
        *sp = pair + ((o - 0x60) >> 2);
        return 1 + ((o - 0x60) & 3);
    }
    if (o == 0x04 || o == 0x17) { *sp = pair + (o == 0x17); return 5; }
    if (o == 0x18 || o == 0x19) { *sp = pair + (o - 0x18); return 6; }
    if ((o >= 2 && o <= 0x0C) || o == 0x1A || o == 0x1B) { *sp = pair; return 7; }
    return -1;
}

SH_FAST uint32_t sharc_iop_read(void *opaque, uint32_t a)
{
    SharcIop *s = opaque;
    a &= SHARC_IOP_WORDS - 1;
    s->nrd[a]++;
    iop_iirae(s);
    int sp, k = sport_reg(a, &sp);
    if (k >= 0) {
        switch (k) {
        case 0: return sport_ctl_read(s, sp);
        case 2: return sport_core_read(s, sp, 0);
        case 4: return sport_core_read(s, sp, 1);
        case 5: return sport_mctl_read(s, sp);
        default: return s->reg[a];
        }
    }
    switch (a) {
    case IOP_RXSPIB: {
        uint32_t v = s->reg[a];
        s->reg[IOP_SPISTATB] &= ~0x20u;
        return v;
    }
    case IOP_RXSPI: {
        uint32_t v = s->reg[a];
        uint32_t ctl = s->reg[IOP_SPICTL];
        s->reg[IOP_SPISTAT] &= ~0x20u;
        /* TIMOD = 00: a read of RXSPI starts the next transfer (HWR A-115); the master clocks
         * out zeros (SENDZ) or the last TX word */
        if ((ctl & (1u << 14)) && (ctl & (1u << 12)) && (ctl & 3) == 0 && !s->spi_busy) {
            spi_core_start(s, (ctl & 4) ? 0 : s->reg[IOP_TXSPI]);
        }
        return v;
    }
    case IOP_RXSPI_SHADOW:
        return s->reg[IOP_RXSPI];                   /* no side effect */
    case 0x2806:                                    /* RXSPIB_SHADOW */
        return s->reg[IOP_RXSPIB];
    case 0x2300:                                    /* SPERRSTAT */
        return sport_errstat(s);
    case TMSTAT: case TMSTAT + 8:
        return tmstat_read(s);
    case 0x1402: return tmr_count(s, 0);
    case 0x140A: return tmr_count(s, 1);
    case TWIMSTAT: {
        uint32_t v = s->reg[TWIMSTAT] & 0x13F;
        return v | ((uint32_t)!!s->twi_state);
    }
    case TWIFIFOSTAT: {
        uint32_t tx = s->twi_txn == 0 ? 0 : s->twi_txn == 1 ? 1 : 3;
        uint32_t rx = s->twi_rxn == 0 ? 0 : s->twi_rxn == 1 ? 1 : 3;
        return tx | rx << 2;
    }
    case RXTWI8: case RXTWI16: {
        uint32_t v = 0;
        int nb = a == RXTWI16 ? 2 : 1;
        for (int k2 = 0; k2 < nb && s->twi_rxn; k2++) {
            v |= (uint32_t)s->twi_rxf[0] << (8 * k2);
            s->twi_rxf[0] = s->twi_rxf[1];
            s->twi_rxn--;
        }
        if (!s->twi_rxn) s->reg[TWIIRPTL] &= ~(1u << 7);
        twi_irq_update(s);
        return v;
    }
    case UART0THR: case UART0IER: case UART0IIR: case UART0LSR:
        return uart_read(s, a);
    case WDTCURCNT:
        return wdt_cur(s);
    case DPI_IRPTL: {                               /* read clears (ROC) */
        uint32_t v = s->reg[a];
        s->reg[a] = 0;
        return v;
    }
    case DPI_IRPTL_SH:
        return s->reg[DPI_IRPTL];
    case 0x1C31:                                    /* DPI_PIN_STAT */
    {
        uint32_t v = 0;
        for (int p = 1; p <= 14; p++) v |= (uint32_t)dpi_pin_level(s, p) << (p - 1);
        return v;
    }
    case 0x2488: case 0x2489: {                     /* DAI_IRPTL_H / _L: read clears */
        uint32_t v = s->reg[a];
        s->reg[a] = 0;
        return v;
    }
    case 0x248C: return s->reg[0x2488];             /* shadows */
    case 0x248D: return s->reg[0x2489];
    case 0x3800: {                                  /* PWMGCTL: enable status on both bits */
        uint32_t en = s->reg[0x3802], v = 0;        /* (enables kept at 0x3802, unmapped) */
        for (int g = 0; g < 4; g++) if (en & (1u << g)) v |= 3u << (2 * g);
        return v;
    }
    case IOP_PMCTL:
    default:
        return s->reg[a];
    }
}

SH_FAST void sharc_iop_write(void *opaque, uint32_t a, uint32_t v)
{
    SharcIop *s = opaque;
    a &= SHARC_IOP_WORDS - 1;
    uint32_t old = s->reg[a];
    s->nwr[a]++;
    iop_iirae(s);
    s->reg[a] = v;
    int sp, k = sport_reg(a, &sp);
    if (k >= 0) {
        switch (k) {
        case 0:
            s->reg[a] = v & ~SPC_RO;
            sport_ctl_write(s, sp, old, s->reg[a]);
            break;
        case 1: s->reg[a] = old; sport_core_write(s, sp, 0, v); break;
        case 3: s->reg[a] = old; sport_core_write(s, sp, 1, v); break;
        case 2: case 4: s->reg[a] = old; break;    /* RX buffers: read-only */
        case 5:
            s->reg[a] = v & 0x00FF1FFFu;
            for (int ch = 0; ch < 2; ch++) {        /* MCEx 1 -> 0 clears the buffer and DERR */
                if (((old >> (ch ? 23 : 0)) & 1) && !((v >> (ch ? 23 : 0)) & 1)) sp_buf_flush(&s->spb[sp][ch]);
            }
            s->route_dirty = true;
            break;
        case 6:
            sport_err_write(s, sp, old, v);
            break;
        default:
            s->route_dirty = true;
            break;
        }
        /* control changes: frame clocks and routes at once (a master starts its frames from
         * here); SRU writes are taken lazily at the next frame */
        if (k == 0 || k == 5 || k == 7) sport_route(s);
        return;
    }
    for (int sp2 = 0; sp2 < 8; sp2++) {
        for (int ch = 0; ch < 2; ch++) {
            if (a == sport_base[sp2] + 0x40 + (sp2 & 1) * 8 + ch * 4 + 3) {    /* CPSPx A/B */
                uint32_t ctl = sport_ctl(s, sp2);
                uint32_t en = ch ? (1u << 24) : 1u, den = ch ? (1u << 20) : (1u << 18);
                uint32_t chen = ch ? (1u << 21) : (1u << 19);
                if ((ctl & en) && (ctl & den) && (ctl & chen) && !s->sp_dma[sp2][ch].active &&
                    (v & 0x7FFFF)) {
                    sport_start(s, sp2, ch);
                }
                return;
            }
        }
    }
    if (a >= 0x2400 && a < 0x2500) s->route_dirty = true;   /* DAI SRU, PCG */
    switch (a) {
    case 0x2300:                                    /* SPERRSTAT: read-only */
        s->reg[a] = old;
        break;
    case IOP_SPICTLB:
        if (v & (1u << 18)) { s->reg[IOP_SPISTATB] &= ~8u; }   /* TXFLSH */
        if (v & (1u << 19)) { s->reg[IOP_SPISTATB] &= ~0x20u; } /* RXFLSH */
        s->reg[a] = v & ~((1u << 18) | (1u << 19));
        break;
    case IOP_TXSPIB: {
        uint32_t ctl = s->reg[IOP_SPICTLB];
        s->spib_txbuf = v;
        s->reg[IOP_SPISTATB] |= 8;
        if ((ctl & (1u << 14)) && (ctl & (1u << 12)) && (ctl & 3) == 1 && s->due[SH_EV_SPIB] == UINT64_MAX) {
            s->reg[IOP_SPISTATB] &= ~1u;
            sched_set(s, SH_EV_SPIB, iop_now(s) + ccyc(s, spi_word_cycles(s->reg[IOP_SPIBAUDB], ctl)));
        }
        break;
    }
    case IOP_SPISTATB:
        s->reg[a] = old & ~(v & 0x56);              /* RW1C bits */
        break;
    case IOP_SPIDMACB:
        if (v & 0x80) {                             /* FIFOFLSH */
            s->spib_dma.active = false; s->spib_txq_n = 0;
            s->reg[a] = v & ~0x80u & ~(1u << 15);
        }
        if ((v & 1) && !(old & 1)) spib_dma_start(s);
        if (!(v & 1)) { s->spib_dma.active = false; s->spib_txq_n = 0; s->reg[a] &= ~(1u << 15); }
        break;
    case IOP_SPISTAT:
        s->reg[a] = old & ~(v & 0x56);
        break;
    case IOP_SYSCTL:
        /* IIVT (bit 2): 1 = interrupt vector table in internal RAM 0x8C000, 0 = in the internal ROM 0x80000 [D PGR rev 2.4
         * table A-14 p.A-45; HWR rev 1.1 p.4-17 "Interrupt Vector Table", "for all boot modes except the reserved boot mode, the default IIVT bit setting
         * is 1"]. open705 2026-12-08: an absolute SYSCTL write without bit 2 moves the vectors into the ROM (radio: 04A never
         * raised HSK1 after 020000A0 - its interrupts did not reach its handlers). See sharc_core.c, interrupt dispatch. */
        s->core->ivt_rom = !(v & 4);
        s->core->imdw_next = (v >> 9) & 0xF;        /* IMDW0..3: 40-bit normal-word blocks, */
        s->core->imdw_pend = true;                  /* from the next instruction on */
        s->core->irq_dirty = true;
        irq_pins_sample(s);                         /* IRQxEN may have changed */
        iop_flags_wr(s, s->core->flags);            /* TMREXPEN changes the FLAG3 pin */
        break;
    case IOP_SPICTL:
        spi_modf_check(s);
        break;
    case IOP_SPIFLG:
        /* DSxEN bits 3..0, SPIFLGx values bits 11..8 (low = selected) */
        s->spiflg_cs = (v & 1) && !(v & 0x100);
        spi_set_cs(s, s->spiflg_cs || ((s->core->flags & (1u << 17)) && !(s->core->flags & (1u << 16))));
        break;
    case IOP_TXSPI: {
        uint32_t ctl = s->reg[IOP_SPICTL];
        bool master = (ctl & (1u << 14)) && (ctl & (1u << 12));
        if (master && (ctl & 3) == 1 && !s->spi_busy) {
            spi_core_start(s, v);                   /* TIMOD 01: the write starts it */
        } else {
            s->reg[IOP_SPISTAT] |= 8;               /* TXS: waits (busy, TIMOD 00, slave) */
        }
        break;
    }
    case IOP_IISPI + 2: {
        /* slave: loading a count with SPIDEN set restarts the receive DMA (SPIDMAS set while it
         * runs); ADI's SPI-slave kernel reloads II/IM/C for every header and payload and polls
         * SPIDMAS, never toggling SPIDEN */
        uint32_t ctl = s->reg[IOP_SPICTL];
        if (v && (s->reg[IOP_SPIDMAC] & 1) && (ctl & (1u << 14)) && !(ctl & (1u << 12))) {
            spi_slave_dma_start(s);
        }
        break;
    }
    case IOP_SPIDMAC:
        if (v & 0x80) { s->reg[a] = v & ~0x80u; s->spi_rxfifo_n = 0; }
        if ((v & 1) && !(old & 1)) {
            uint32_t ctl = s->reg[IOP_SPICTL];
            if ((ctl & (1u << 14)) && !(ctl & (1u << 12))) {
                spi_slave_dma_start(s);             /* slave: the host shifts the words in */
            } else {
                s->reg[IOP_SPIDMAC] |= 1u << 15;
                spi_dma_run(s);
            }
        }
        if (!(v & 1)) {
            s->spi_dma.active = false;
            s->reg[IOP_SPIDMAC] &= ~(1u << 15);
        }
        break;
    /* TWI */
    case TWIMITR:
        if (!(v & 0x80) && (old & 0x80)) { s->twi_txn = s->twi_rxn = 0; }   /* TWIEN off flushes */
        break;
    case TWIMCTL:
        twi_mctl_write(s, old, v);
        break;
    case TWIMSTAT:
        s->reg[a] = old & ~(v & 0x3E);              /* LOST, ANAK, DNAK, RERR, WERR: RW1C */
        break;
    case TWIIRPTL:
        s->reg[a] = old & ~v;
        twi_irq_update(s);
        twi_fifo_irqs(s);
        break;
    case TWIIMASK:
        twi_irq_update(s);
        break;
    case TWIFIFOCTL:
        if (v & 1) s->twi_txn = 0;
        if (v & 2) s->twi_rxn = 0;
        s->reg[a] = v & 0x1C;
        break;
    case TWIFIFOSTAT:
        s->reg[a] = old;
        break;
    case TXTWI8: case TXTWI16: {
        int nb = a == TXTWI16 ? 2 : 1;
        for (int k2 = 0; k2 < nb; k2++) {
            if (s->twi_txn < 2) {
                s->twi_txf[s->twi_txn++] = (uint8_t)(v >> (8 * k2));
            } else if (s->reg[TWIFIFOCTL] & 0x10) {
                /* TWIBHD: "core write happens irrespective of FIFO status" [HWR A-257]: into a
                 * full 2-byte FIFO the byte replaces the oldest [G which slot]. Icom's codec
                 * writes rely on it: after the AK4951's NAKed dummy command (AK4951 datasheet
                 * p.36) its two bytes stay in the FIFO (flushed only by TWITXFLUSH, HWR 22-16)
                 * and the next register write (TX8 address, TX8 data, no flush) replaces them */
                s->twi_txf[0] = s->twi_txf[1];
                s->twi_txf[1] = (uint8_t)(v >> (8 * k2));
            }
        }
        s->reg[TWIIRPTL] &= ~(1u << 6);             /* TXINT re-evaluated */
        if (getenv("SHARC_TWI_LOG")) ilog(s, "TWI TX8 %02x (pc %06x)", v, s->core->pc);
        twi_irq_update(s);
        break;
    }
    case RXTWI8: case RXTWI16:
        s->reg[a] = old;
        break;
    /* GP timers */
    case TMSTAT: case TMSTAT + 8:
        s->reg[a] = old;
        tmstat_write(s, v);
        break;
    case 0x1401: case 0x1409: {                     /* TMxCTL: only while the timer is disabled */
        int x = a == 0x1409;
        if (s->gpt[x].en) s->reg[a] = old;
        dpi_update(s);
        break;
    }
    case 0x1402: case 0x140A:                       /* TMxCNT: read-only */
        s->reg[a] = old;
        break;
    /* UART0 */
    case UART0THR: case UART0IER: case UART0IIR: case UART0LSR: case UART0IIRSH: case UART0LSRSH:
    case UART0MODE: case UART0TXCTL: case UART0RXCTL:
        uart_write(s, a, old, v);
        break;
    case UART0LCR:
        uart_update(s);
        dpi_update(s);
        break;
    /* MTM */
    case MTMCTL:
        s->reg[a] = (v & 1) | (old & (3u << 16));   /* MTMFLUSH (RW1S) reads 0 */
        if ((v & 1) && !(old & 1)) mtm_start(s);
        break;
    /* watchdog */
    case WDTCTL: case WDTCURCNT: case WDTTRIP: case WDTCNT: case WDTSTATUS: case WDTUNLOCK:
    case WDTCLKSEL:
        wdt_write(s, a, old, v);
        break;
    /* interrupt controllers */
    case PICR0: case PICR0 + 1: case PICR0 + 2: case PICR0 + 3:
        picr_write(s, a, old, v);
        break;
    case DPI_IRPTL: case DPI_IRPTL_SH: case 0x2488: case 0x2489: case 0x248C: case 0x248D:
        s->reg[a] = old;                            /* latches: read-only */
        break;
    case 0x020FF: case IOP_REVPID:                  /* ROMID, REVPID: read-only */
    case 0x1C31: case 0x24B9:                       /* DPI / DAI_PIN_STAT: read-only */
        s->reg[a] = old;
        break;
    case IOP_PMCTL:
        /* CRAT (17-16) read-only, DIVEN (9) self-clearing; the PLL settings read back. The
         * model's CCLK stays 245.76 MHz (the 705's setting, PLLM 20 / PLLD 2) [G-simplification] */
        s->reg[a] = (v & ~((3u << 16) | (1u << 9))) | (old & (3u << 16));
        /* PLLM and INDIV take effect at once (the PLL relocks while the program keeps it in
         * bypass), PLLD only with DIVEN, PLLBP switches CCLK to fINPUT (HWR A-8 table A-3,
         * datasheet p.25) [G: no lock time] */
        s->pll_m = (v & 0x3F) ? (v & 0x3F) : 128;
        s->pll_indiv = (v >> 8) & 1;
        s->pll_bp = (v >> 15) & 1;
        if (v & (1u << 9)) s->pll_d = 2u << ((v >> 6) & 3);
        pll_update(s);
        break;
    case 0x3800: {                                  /* PWMGCTL: write-1 enable / disable pairs */
        uint32_t en = s->reg[0x3802];
        for (int g = 0; g < 4; g++) {
            if (v & (2u << (2 * g))) en &= ~(1u << g);
            else if (v & (1u << (2 * g))) en |= 1u << g;
        }
        s->reg[0x3802] = en;
        s->reg[a] = 0;
        break;
    }
    case 0x3001: case 0x3011: case 0x3401: case 0x3411:    /* PWMSTATx: read-only */
        s->reg[a] = old;
        break;
    case 0x1C32 + 2: case 0x1C35:                   /* DPI_IMASK_FE / _RE */
        break;
    case IOP_FIRCTL1:
        if ((v & 0x101) == 0x101) {
            fir_run(s, v);
        }
        break;
    case FFTCTL1:
        if ((v & 1) || !(v & 2)) s->fft_have_coef = false;   /* FFT_RST, disable: memories cleared */
        fft_run(s);
        break;
    case CPIFFT: case CPOFFT:
        fft_run(s);
        break;
    case 0x5200:                                    /* IIRCTL1 */
        if (!(v & 1)) memset(s->iir_loaded, 0, sizeof(s->iir_loaded));
        if ((v & 0x101) == 0x101) iir_run(s, v, !(old & 1));
        break;
    default:
        if (a >= 0x1C00 && a < 0x1C30) dpi_update(s);   /* SRU2 routing */
        break;
    }
}

SH_FAST static void iop_events(SharcIop *s)
{
    uint64_t now = iop_now(s);
    s->in_events = true;
    while (s->next_due <= now) {
        for (int k = 0; k < SH_EV_N; k++) {
            if (s->due[k] > now) continue;
            if (k < 8) {
                uint64_t t = s->due[k];
                if (s->route_dirty) sport_route(s);
                if (s->due[k] != t) continue;       /* the route change rescheduled it */
                s->due[k] = s->sp_clk[k] == 1 && s->sp_period[k] ? t + s->sp_period[k] : UINT64_MAX;
                sched_update(s);
                sport_frame_one(s, k);
                if (s->dai_spfs_mask[k]) dai_edges(s, s->dai_spfs_mask[k]);
                s->frames++;
            } else if (k < 10) {
                tmr_event(s, k - 8);
            } else if (k == SH_EV_TWI) {
                twi_event(s);
            } else if (k == SH_EV_UART_TX) {
                uart_tx_event(s);
            } else if (k == SH_EV_MTM) {
                mtm_event(s);
            } else if (k == SH_EV_WDT) {
                s->due[k] = UINT64_MAX;
                sched_update(s);
                wdt_expire(s);
            } else if (k == SH_EV_SPI) {
                spi_event(s);
            } else if (k == SH_EV_SPIB) {
                spib_event(s);
            } else if (k == SH_EV_FFT) {
                fft_event(s);
            } else if (k == SH_EV_IRQLVL) {
                s->due[k] = UINT64_MAX;
                sched_update(s);
                irq_pins_sample(s);
            } else {
                s->due[k] = UINT64_MAX;
                sched_update(s);
            }
        }
    }
    s->in_events = false;
}

SH_FAST void sharc_iop_tick(SharcIop *s, uint64_t cycles)
{
    if (__builtin_expect(s->cclk_hz != s->core_hz, 0)) {
        /* CCLK below the time base: every executed instruction holds the core for the rest of
         * its tick (IDLE time is time, not instructions) [G: branch stalls not scaled] */
        uint64_t ex = s->core->insns - s->last_insns;
        s->stall_acc += ex * (uint64_t)(s->core_hz - s->cclk_hz);
        uint64_t extra = s->stall_acc / s->cclk_hz;
        s->stall_acc -= extra * s->cclk_hz;
        s->core->cycles += extra;
        cycles += extra;
    }
    s->last_insns = s->core->insns;
    s->now += cycles;
    /* SPORT frames at frame_hz in core cycles */
    s->frame_acc += cycles * (uint64_t)s->frame_hz;
    uint64_t per = s->core_hz;
    while (s->frame_acc >= per) {
        s->frame_acc -= per;
        sport_frame(s);
        s->frames++;
    }
    if (__builtin_expect(s->next_due <= s->core->cycles, 0)) iop_events(s);
}

SH_FAST uint64_t sharc_iop_cycles_to_next_event(SharcIop *s)
{
    uint64_t per = s->core_hz;
    uint64_t need = per - s->frame_acc;
    uint64_t n = (need + s->frame_hz - 1) / s->frame_hz;
    /* slow CCLK: the hold is applied per instruction (every instruction ends a run), so the state
     * at any cycle does not depend on where runs are cut (the DSP thread relies on that); an idle
     * core with nothing pending runs on as usual */
    if (s->cclk_hz != s->core_hz && !(s->core->idle && !sharc_core_irq_pending(s->core))) n = 1;
    if (s->next_due != UINT64_MAX) {
        uint64_t c = s->core->cycles;
        uint64_t e = s->next_due > c ? s->next_due - c : 1;
        if (e < n) n = e;
    }
    return n;
}
