/*
 * TMS320C5517 peripherals (I/O space). See c55x_periph.h.
 *
 * Every I/O word has a backing register (io[]) so that firmware sees stored values and reset
 * values for blocks without behaviour; blocks with behaviour are decoded in c55p_read/write.
 * References: [TRM] SPRUH16B chapter per block, [DS] SPRS727C 6.2.4.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
/* speed: no zeroing of locals / stack guards from QEMU's hardening flags (see c55x_core.c) */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC optimize("no-stack-protector", "trivial-auto-var-init=uninitialized")
#endif
#include <string.h>
#include <stdio.h>
#include "c55x_periph.h"

/* ---- system control ([TRM] 1, [DS] Table 6-3) ---- */
#define R_ICR       0x0001
#define R_ISTR      0x0002
#define R_EBSR      0x1C00
#define R_PCGCR1    0x1C02
#define R_PCGCR2    0x1C03
#define R_PCGCR1_SYSCLKDIS 0x8000
#define R_PSRCR     0x1C04
#define R_PRCR      0x1C05
#define R_CCR2      0x1C1F
#define R_PMR       0x1C20
#define R_PICR      0x1C21
#define R_PCR       0x1C22
#define R_PODCR     0x1C23
#define R_BMR       0x1C34
/* peripheral clock stop request / acknowledge ([TRM] 1.5.3.2.2, Figures 1-17 / 1-18): the
 * request bits are R/W, each acknowledge bit is read-only and set once the module has finished
 * its bus transactions. The modelled modules have no pending transactions at a register access,
 * so the acknowledge follows the request at once [G: the hardware's handshake latency is not
 * given]. CLKSTOP1: ack = req << 1 for EMIF (0/1), USB (2/3), UART (4/5), McBSP (6/7), UHPI
 * (10/11). CLKSTOP2: McSPI ack field 2-1 = 1 (bit 1) for req bit 0, McSPI bridge ack bit 4 for
 * req bit 3. Icom's program sets CLKSTOP1 = 0x10 / CLKSTOP2 = 9 and polls the acks before IDLE
 * when the CPU raises DSP_PD (app 0x17e91..0x17ea9). */
#define R_CLKSTOP1  0x1C3A
#define R_CLKSTOP2  0x1C3B
#define CLKSTOP1_REQ 0x0455
#define CLKSTOP2_REQ 0x0009
/* GPIO ([TRM] 5) */
#define R_IODIR1    0x1C06
#define R_IODIR2    0x1C07
#define R_IOINDATA1 0x1C08
#define R_IOINDATA2 0x1C09
#define R_IODATAOUT1 0x1C0A
#define R_IODATAOUT2 0x1C0B
#define R_IOINTEDG1 0x1C0C
#define R_IOINTEDG2 0x1C0D
#define R_IOINTEN1  0x1C0E
#define R_IOINTEN2  0x1C0F
#define R_IOINTFLG1 0x1C10
#define R_IOINTFLG2 0x1C11
/* SPI ([TRM] 13) */
#define R_SPICDR    0x3000
#define R_SPICCR    0x3001
#define R_SPIDCR1   0x3002
#define R_SPIDCR2   0x3003
#define R_SPICMD1   0x3004
#define R_SPICMD2   0x3005
#define R_SPISTAT1  0x3006
#define R_SPISTAT2  0x3007
#define R_SPIDAT1   0x3008
#define R_SPIDAT2   0x3009

static void plog(C55Periph *p, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#include <stdarg.h>
C55_FAST static void plog(C55Periph *p, const char *fmt, ...)
{
    if (!p->host.log) return;
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    p->host.log(p->host.opaque, b);
}

C55_FAST double c55p_sysclk_hz(const C55Periph *p)
{
    double in = p->clksel ? p->clkin_hz : 12000000.0;
    if (!(p->io[R_CCR2] & 1)) return in;                   /* bypass */
    if (p->io[R_PCR] & 0x6000) return in;                  /* PLL reset / powered down */
    double ref = in / ((p->io[R_PICR] & 0x3F) + 1);
    uint32_t m = ((uint32_t)(p->io[R_PICR] >> 15) << 16) | p->io[R_PMR];
    double vco = ref * (m / 256.0 + 1.0);
    int od = (p->io[R_PODCR] & 7) + 1;
    double f = vco / od;
    if (!(p->io[R_PODCR] & 0x20)) f /= 2.0 * (((p->io[R_PODCR] >> 11) & 0x1F) + 1);
    return f;
}

/* ---- clock domains ([TRM] 1.5.3.2.1, Tables 1-23 / 1-24): bit n of C55Periph.gmask ---- */
enum { CG_I2S3 = 0, CG_SPI = 1, CG_UART = 2, CG_DMA0 = 3, CG_MMC0 = 4, CG_MCBSP = 5, CG_I2C = 6,
       CG_MMC1 = 7, CG_I2S0 = 8, CG_MCSPI = 9, CG_TMR0 = 10, CG_EMIF = 11, CG_TMR1 = 12,
       CG_TMR2 = 13, CG_I2S2 = 14, CG_MSOP = 15 /* McSPI operation: functional or bridge clock off */,
       CG_UHPI = 16, CG_SAR = 17, CG_USB = 18, CG_DMA1 = 19, CG_DMA2 = 20, CG_DMA3 = 21,
       CG_ANAREG = 22, CG_MSBRIDGE = 23, CG_ANA = 24 /* 7000h-70FFh registers: SARCG and ANAREGCG */ };
#define GATED(p, d) (((p)->gmask >> (d)) & 1u)
/* time of a register access: inside c55p_advance the deadline being processed (a DMA service
 * reaching a register happens then), else the CPU cycle */
static inline uint64_t pnow(const C55Periph *p) { return p->in_adv ? p->adv_t : p->cpu->cycles; }
static const int cg_tmr[3] = { CG_TMR0, CG_TMR1, CG_TMR2 };
static const int cg_i2s[3] = { CG_I2S0, CG_I2S2, CG_I2S3 };
static const int cg_dma[4] = { CG_DMA0, CG_DMA1, CG_DMA2, CG_DMA3 };
static void clk_update(C55Periph *p);

/* IDLE instruction ([TRM] 1.5.3.1): ICR is copied to ISTR and takes effect; the CPU domain stops
 * only with ICR.CPUI = 1. Invalid configurations (1.5.3.1.2): DPORTI / XPORTI / IPORTI / MPORTI
 * without IDLECFG = 0111b, or DPORTI / XPORTI / IPORTI without CPUI: bus error (BERR, interrupt
 * 24 = IFR1 bit 8) and the idle command does not take effect (ISTR unchanged). The CPU, DPORT,
 * XPORT and IPORT domains wake on an unmasked interrupt (1.5.3.1.3: ISTR bits 0/5/6/8 cleared,
 * applied when ISTR is read: the CPU runs then); MPORT and HWA stay idle until an IDLE with their
 * bits clear. MPORTIS stops the DMA controllers' memory accesses (Table 1-22) [G: the channel
 * waits]; HWA (FFT coprocessor) is not modelled. */
C55_FAST static bool idle_req(void *opaque)
{
    C55Periph *p = opaque;
    uint16_t icr = p->io[R_ICR];
    if (((icr & 0x01E0) && (icr & 0x001E) != 0x000E) || ((icr & 0x0160) && !(icr & 1))) {
        c55_core_irq(p->cpu, 24);                   /* BERR */
        plog(p, "c55x: IDLE with invalid ICR %04x: bus error", icr);
        return false;
    }
    uint16_t old = p->io[R_ISTR];
    p->io[R_ISTR] = icr & 0x03E1;
    if ((old ^ icr) & 0x0080) {
        p->cpu->ev_at = 0;                          /* MPORT changed: re-plan the DMA */
    }
    return (icr & 1) != 0;
}

static void mcspi_reset(C55Periph *p, bool soft);
static void mcspi_advance(C55Periph *p, uint64_t now);
static void sar_reset(C55Periph *p);
static void i2s_reset(C55Periph *p, int n);
static void blk_regs_reset(C55Periph *p, unsigned grp);
static void periph_event(void *opaque);
static void schedule(C55Periph *p);
static void dma_reset(C55Periph *p);
static void uart_reset(C55Periph *p);
static void i2c_reset(C55Periph *p);
static void rtc_regs_reset(C55Periph *p);
static void dma_event(C55Periph *p, int n, int evt, uint64_t t);
static uint64_t dma_next(const C55Periph *p);
static void dma_advance(C55Periph *p, uint64_t now);
static void uart_advance(C55Periph *p, uint64_t now);
static void i2c_advance(C55Periph *p, uint64_t now);
static void rtc_advance(C55Periph *p, uint64_t now);
static void rtc_set_ratio(C55Periph *p);
static void dma_update_any(C55Periph *p);

/* I/O reads that neither change state nor depend on time, for the core's repeated-pass skip
 * (c55x_run.inc "loop passes"): the GPIO input data registers (pins set by the host while
 * the core does not run, or the core's own outputs). The read still runs c55p_advance, which
 * does nothing before the next deadline (the skip stops below it). */
C55_FAST static bool io_pure(void *opaque, uint16_t a)
{
    (void)opaque;
    return a == R_IOINDATA1 || a == R_IOINDATA2;
}

C55_FAST void c55p_init(C55Periph *p, C55Core *cpu, const C55Host *host)
{
    memset(p, 0, sizeof(*p));
    p->cpu = cpu;
    if (host) p->host = *host;
    p->clkin_hz = 12288000.0;
    p->clksel = true;
    p->uart_cts_pin = true;     /* UART CTS: floating test pad, taken as active [G] */
    p->bmr = 0x02C0;        /* IC-705 straps: 010110b ([SM] p.84, c55x_core.md 1) */
    cpu->opaque = p;
    cpu->io_rd = c55p_read;
    cpu->io_wr = c55p_write;
    cpu->idle_req = idle_req;
    cpu->ev_fn = periph_event;
    cpu->io_pure = io_pure;
    c55p_reset(p);
    rtc_regs_reset(p);                          /* RTC power-up (its own POR, [TRM] 11.2.7.2) */
    p->rtc.cyc = cpu->cycles;
    p->rtc.next_at = UINT64_MAX;
}

C55_FAST void c55p_reset(C55Periph *p)
{
    /* the RTC domain (1902h-196Fh) keeps its registers and time: neither RESETN nor the
     * watchdog resets it ([TRM] 11.2.7, 14.3.1); c55p_init sets its power-up values */
    uint16_t rtc_keep[0x1970 - 0x1902];
    if (p->rtc.num) {
        rtc_advance(p, p->cpu->cycles);         /* counted at the old SYSCLK up to the reset */
    }
    memcpy(rtc_keep, &p->io[0x1902], sizeof(rtc_keep));
    memset(p->io, 0, sizeof(p->io));
    memcpy(&p->io[0x1902], rtc_keep, sizeof(rtc_keep));
    p->rtc.line = false;
    p->rtc.next_at = UINT64_MAX;
    dma_reset(p);
    blk_regs_reset(p, 0x1F);                    /* EMIF, McBSP, MMC/SD, UHPI, USB */
    uart_reset(p);
    i2c_reset(p);
    p->io[R_PCR] = 0xE000;          /* PLLBYP, PLLRST, PLLPWRDN ([TRM] Table 1-14) */
    p->io[R_BMR] = p->bmr;
    p->io[R_CCR2] = p->clksel ? 0x0004 : 0;
    p->spi_frame = false;
    p->spi_ccnt = 0;
    p->gpio_irq_line = false;
    p->gmask = 0;                               /* PCGCR1/2 = 0: all clocks on ([TRM] 1.5.3.2.1) */
    p->sysclk_off = false;
    p->cpu->clkoff = false;
    memset(p->last_rd, 0, sizeof(p->last_rd));
    p->io[0x1C3C] = 0x4000;                     /* MSPIFCDR: OCDIV = 1 (Figure 1-64) */
    mcspi_reset(p, false);
    for (int n = 0; n < 3; n++) {
        static const uint16_t b[3] = { 0x1810, 0x1850, 0x1890 };
        for (int k = 2; k < 6; k++) p->io[b[n] + k] = 0xFFFF;   /* TIMxPRD/CNT reset FFFFh */
        p->tim[n].run = false;
        p->tim[n].cnt0 = 0xFFFFFFFFu;
        p->tim[n].exp_at = UINT64_MAX;
    }
    sar_reset(p);
    for (int n = 0; n < C55_I2S_N; n++) {
        i2s_reset(p, n);
    }
    memset(p->wd.keys, 0, sizeof(p->wd.keys));
    memset(p->wd.open, 0, sizeof(p->wd.open));
    p->wd.exp_at = UINT64_MAX;                  /* disabled after a hardware reset */
    rtc_set_ratio(p);                           /* SYSCLK back to the bypass clock */
    schedule(p);
}

/* ---------------------------------------------------------------------------------------
 * SPI master ([TRM] 13.2)
 * ------------------------------------------------------------------------------------- */
C55_FAST static void spi_char(C55Periph *p, uint16_t cmd2)
{
    int clen = ((cmd2 >> 3) & 0x1F) + 1;
    int cs = (cmd2 >> 12) & 3;
    int cmd = cmd2 & 3;
    uint16_t flen = p->io[R_SPICMD1] & 0xFFF;
    if (!p->spi_frame) {
        p->spi_frame = true;
        p->spi_cs = cs;
        p->spi_ccnt = 0;
        if (p->host.spi_cs) p->host.spi_cs(p->host.opaque, cs, true);
    }
    uint32_t sh = ((uint32_t)p->io[R_SPIDAT2] << 16) | p->io[R_SPIDAT1];
    /* bits leave from the MSB of SPIDAT2, enter at the LSB of SPIDAT1 */
    int left = clen;
    while (left > 0) {
        int n = left >= 8 ? 8 : left;
        uint8_t out = (uint8_t)(sh >> (32 - n)) << (8 - n);
        uint8_t in = 0xFF;
        if (cmd == 1 || cmd == 2) {
            if (p->io[R_SPIDCR2] & 0x8000) in = out;            /* loopback */
            else if (p->host.spi_xfer) in = p->host.spi_xfer(p->host.opaque, cs, out);
        }
        sh = (n == 32) ? 0 : sh << n;
        sh |= (uint32_t)(in >> (8 - n));
        left -= n;
    }
    p->io[R_SPIDAT2] = (uint16_t)(sh >> 16);
    p->io[R_SPIDAT1] = (uint16_t)sh;
    p->spi_ccnt++;
    p->io[R_SPISTAT2] = p->spi_ccnt & 0xFFF;
    /* the character takes clen SPI_CLK periods of (CLKDV + 1) system clocks */
    uint32_t div = (uint32_t)p->io[R_SPICDR] + 1;
    p->spi_busy_until = p->cpu->cycles + (uint64_t)clen * div;
    p->io[R_SPISTAT1] = 0x0002 | 0x0001;                         /* CC, BSY */
    if (p->spi_ccnt >= (uint32_t)flen + 1) {
        p->io[R_SPISTAT1] |= 0x0004;                             /* FC */
        p->spi_frame = false;
        if (p->host.spi_cs) p->host.spi_cs(p->host.opaque, cs, false);
    }
    if ((p->io[R_SPICMD1] & 0x4000) || ((p->io[R_SPICMD1] & 0x8000) && (p->io[R_SPISTAT1] & 4))) {
        c55_core_irq(p->cpu, 19);                                /* SPI interrupt */
    }
}

/* Blocks without behaviour (registers only; none of them is wired on the IC-705: EMIF, McBSP
 * (the I2S0 balls), MMC/SD0/1, UHPI, USB, [SM] p.84): their nonzero reset values ([TRM] 4.4,
 * 8.3.11/12, 10.4/10.5, 16.6, 17.3.2) and read-only identification / status registers. Applied
 * at a hardware reset and by the PRCR group reset (EMIF_RST, McBSP_RST, PG3 MMC/SD, PG4 UHPI,
 * USB_RST). Their state machines (EMIF accesses, McBSP frames, MMC commands, host port, USB) are
 * not modelled. */
enum { RG_EMIF = 1, RG_MCBSP = 2, RG_MMC = 4, RG_UHPI = 8, RG_USB = 16 };
static const struct { uint16_t a, v; uint8_t grp, ro; } blk_reset[] = {
    { 0x1000, 0x0205, RG_EMIF, 1 }, { 0x1001, 0xC000, RG_EMIF, 0 }, { 0x1004, 0x0040, RG_EMIF, 0 },
    { 0x1005, 0xF0E4, RG_EMIF, 0 }, { 0x1008, 0x0620, RG_EMIF, 0 }, { 0x100C, 0x007D, RG_EMIF, 0 },
    { 0x1010, 0x7FFC, RG_EMIF, 0 }, { 0x1011, 0x3FFF, RG_EMIF, 0 }, { 0x1014, 0x7FFD, RG_EMIF, 0 },
    { 0x1015, 0x3FFF, RG_EMIF, 0 }, { 0x1018, 0x7FFC, RG_EMIF, 0 }, { 0x1019, 0x3FFF, RG_EMIF, 0 },
    { 0x101C, 0x7FFD, RG_EMIF, 0 }, { 0x101D, 0x3FFF, RG_EMIF, 0 }, { 0x1020, 0x5820, RG_EMIF, 0 },
    { 0x1021, 0x4221, RG_EMIF, 0 }, { 0x103C, 0x0005, RG_EMIF, 0 }, { 0x1068, 0xFCFE, RG_EMIF, 0 },
    { 0x1069, 0xFCFC, RG_EMIF, 0 },
    { 0x4014, 0x0001, RG_MCBSP, 0 }, { 0x4015, 0x2000, RG_MCBSP, 0 },
    { 0x3A04, 0x00FF, RG_MMC, 0 }, { 0x3A08, 0x0200, RG_MMC, 1 }, { 0x3A0C, 0x0002, RG_MMC, 1 },
    { 0x3A1C, 0x0200, RG_MMC, 0 }, { 0x3A24, 0xFFFF, RG_MMC, 0 }, { 0x3A68, 0x0003, RG_MMC, 1 },
    { 0x3B04, 0x00FF, RG_MMC, 0 }, { 0x3B08, 0x0200, RG_MMC, 1 }, { 0x3B0C, 0x0002, RG_MMC, 1 },
    { 0x3B1C, 0x0200, RG_MMC, 0 }, { 0x3B24, 0xFFFF, RG_MMC, 0 }, { 0x3B68, 0x0003, RG_MMC, 1 },
    { 0x2E00, 0x010A, RG_UHPI, 1 }, { 0x2E01, 0x4421, RG_UHPI, 1 }, { 0x2E30, 0x00C0, RG_UHPI, 0 },
    { 0x8000, 0x0800, RG_USB, 1 }, { 0x8001, 0x4EA1, RG_USB, 1 },
};
static const struct { uint16_t lo, hi; } blk_win[] = {
    { 0x1000, 0x10DE }, { 0x4000, 0x4080 }, { 0x6000, 0x6100 }, { 0x3A00, 0x3A80 }, { 0x3B00, 0x3B80 },
    { 0x2E00, 0x2E82 }, { 0x8000, 0x0000 },
};
static const uint8_t blk_win_grp[] = { RG_EMIF, RG_MCBSP, RG_MCBSP, RG_MMC, RG_MMC, RG_UHPI, RG_USB };

C55_FAST static void blk_regs_reset(C55Periph *p, unsigned grp)
{
    for (unsigned w = 0; w < sizeof(blk_win) / sizeof(blk_win[0]); w++) {
        if (!(blk_win_grp[w] & grp)) continue;
        uint32_t hi = blk_win[w].hi ? blk_win[w].hi : 0x10000;
        for (uint32_t a = blk_win[w].lo; a < hi; a++) p->io[a] = 0;
    }
    for (unsigned i = 0; i < sizeof(blk_reset) / sizeof(blk_reset[0]); i++) {
        if (blk_reset[i].grp & grp) p->io[blk_reset[i].a] = blk_reset[i].v;
    }
}

C55_FAST static bool blk_ro(uint16_t a)
{
    if (a != 0x1000 && (a & 0xFF00) != 0x3A00 && (a & 0xFF00) != 0x3B00 && a != 0x2E00 && a != 0x2E01 &&
        a != 0x8000 && a != 0x8001) {
        return false;
    }
    for (unsigned i = 0; i < sizeof(blk_reset) / sizeof(blk_reset[0]); i++) {
        if (blk_reset[i].a == a) return blk_reset[i].ro;
    }
    return false;
}

/* peripheral software reset ([TRM] 1.7.5): PRCR bits 7..0 held for PSRCR SYSCLK cycles,
 * self-clearing unless the matching CLRDIS bit (15..8) is set */
C55_FAST static void prcr_write(C55Periph *p, uint16_t v)
{
    uint16_t old = p->io[R_PRCR];
    uint16_t rst = old & 0xFF;
    uint16_t dis = v >> 8;
    rst |= v & 0xFF;
    rst &= (uint16_t)~(dis & ~v & 0xFF);       /* CLRDIS mode: writing 0 releases */
    if (v & 0x80) {                             /* PG4_RST: UHPI, I2S2, I2S3, UART, SPI (1.7.5.2) */
        p->io[R_SPISTAT1] = 0; p->io[R_SPISTAT2] = 0;
        p->spi_frame = false; p->spi_ccnt = 0;
        uart_reset(p);
        i2s_reset(p, 1);
        i2s_reset(p, 2);
        blk_regs_reset(p, RG_UHPI);
    }
    if (v & 0x20) {                             /* PG3_RST: MMC/SD0, MMC/SD1, I2S0, McSPI */
        i2s_reset(p, 0);
        mcspi_reset(p, false);
        blk_regs_reset(p, RG_MMC);
    }
    if (v & 0x40) blk_regs_reset(p, RG_MCBSP);  /* McBSP_RST */
    if (v & 0x08) blk_regs_reset(p, RG_USB);    /* USB_RST */
    if (v & 0x02) blk_regs_reset(p, RG_EMIF);   /* EMIF_RST */
    if (v & 0x10) dma_reset(p);                 /* DMA_RST: all four controllers (3.2.12) */
    if (v & 0x04) sar_reset(p);                 /* SAR_ANA_RST: SAR and analog registers */
    if (v & 0x01) i2c_reset(p);                 /* I2C_RST */
    p->io[R_PRCR] = (uint16_t)((v & 0xFF00) | rst);
    p->prcr_until = p->cpu->cycles + (p->io[R_PSRCR] ? p->io[R_PSRCR] : 1);
}

/* ---------------------------------------------------------------------------------------
 * general-purpose timers 0-2 ([TRM] 14.2, 14.6; TIAFR/TISR [TRM] 1.6.3)
 * TxCR: TIMEN (15), PSCDIV (5-2: divide by 2^(PSCDIV+1), 0000 = /2 .. 1100 = /8192),
 * AUTORELOAD (1), START (0, reads 1 while counting). TIMxPRD1/2 = period LSW/MSW,
 * TIMxCNT1/2 = counter, TxINSR: TIMRST (15), TINSEL (2-0: 0 SYSCLK, 7 PLL input clock).
 * The counter is loaded with the period on START and counts down; reaching 0 sets the TIAFR
 * flag and requests TINT (or NMI with TISR). First expiry: PRD ticks + 4 input clocks of
 * synchronisation ([TRM] 14.2 note: "delayed by 4 or 5"); with AUTORELOAD every PRD + 1
 * ticks after that (reload on the tick after 0) [G: count of the reload tick].
 * ------------------------------------------------------------------------------------- */
#define R_TIAFR     0x1C14
#define R_TISR      0x1C3E
static const uint16_t tim_base[3] = { 0x1810, 0x1850, 0x1890 };

C55_FAST static double tim_cpt(C55Periph *p, int n, double *in_cycles)
{
    uint16_t cr = p->io[tim_base[n]];
    uint16_t sel = p->io[tim_base[n] + 6] & 7;
    double sys = c55p_sysclk_hz(p);
    double inclk;
    if (sel == 0) inclk = sys;
    else if (sel == 7) inclk = p->clksel ? p->clkin_hz : 12000000.0;
    else inclk = 0;                     /* GPIO / USB oscillator inputs: no clock on this board */
    if (inclk <= 0) return 0;
    *in_cycles = sys / inclk;
    int psc = (cr >> 2) & 0xF;
    if (psc > 12) psc = 12;
    return *in_cycles * (double)(2u << psc);
}

C55_FAST static uint32_t tim_prd(C55Periph *p, int n)
{
    return ((uint32_t)p->io[tim_base[n] + 3] << 16) | p->io[tim_base[n] + 2];
}

C55_FAST static uint32_t tim_count(C55Periph *p, int n)
{
    if (!p->tim[n].run || p->tim[n].cpt <= 0) return p->tim[n].cnt0;
    /* a stopped clock holds the count ([TRM] 1.5.3.2: state preserved) */
    uint64_t now = GATED(p, cg_tmr[n]) ? p->gate_at[cg_tmr[n]] : p->cpu->cycles;
    if (now <= p->tim[n].t0) return p->tim[n].cnt0;
    double ticks = (double)(now - p->tim[n].t0) / p->tim[n].cpt;
    return ticks >= p->tim[n].cnt0 ? 0 : p->tim[n].cnt0 - (uint32_t)ticks;
}

C55_FAST static void tim_start(C55Periph *p, int n)
{
    double inc = 1;
    p->tim[n].cpt = tim_cpt(p, n, &inc);
    p->tim[n].cnt0 = tim_prd(p, n);
    p->tim[n].t0 = p->cpu->cycles + (uint64_t)(4 * inc);
    bool en = (p->io[tim_base[n]] & 0x8000) && !(p->io[tim_base[n] + 6] & 0x8000);
    p->tim[n].run = true;
    p->tim[n].exp_at = (en && p->tim[n].cpt > 0)
        ? p->tim[n].t0 + (uint64_t)(p->tim[n].cnt0 * p->tim[n].cpt) : UINT64_MAX;
}

C55_FAST static void tim_expire(C55Periph *p, int n)
{
    p->io[R_TIAFR] |= 1u << n;
    dma_event(p, -1, 12 + n, p->tim[n].exp_at);     /* timer n event, every DMA (Table 1-68) */
    if (p->io[R_TISR] & (1u << n)) {
        c55_core_irq(p->cpu, 1);                    /* NMI ([TRM] 14.5: TISR) */
    } else {
        c55_core_irq(p->cpu, 4);                    /* TINT */
    }
    if (p->io[tim_base[n]] & 0x0002) {              /* AUTORELOAD */
        p->tim[n].t0 = p->tim[n].exp_at;
        p->tim[n].cnt0 = tim_prd(p, n);
        uint64_t per = (uint64_t)((p->tim[n].cnt0 + 1.0) * p->tim[n].cpt);
        p->tim[n].exp_at += per ? per : 1;
    } else {
        p->tim[n].run = false;
        p->tim[n].cnt0 = 0;
        p->tim[n].exp_at = UINT64_MAX;
    }
}

C55_FAST static void tim_write(C55Periph *p, int n, uint16_t off, uint16_t v)
{
    uint16_t a = tim_base[n] + off;
    switch (off) {
    case 0:                                         /* TxCR */
        if (p->tim[n].run) {                        /* keep the count when TIMEN/PSC change */
            p->tim[n].cnt0 = tim_count(p, n);
            p->tim[n].t0 = p->cpu->cycles;
        }
        p->io[a] = v & 0x803F;
        if (v & 1) {
            tim_start(p, n);
        } else if (p->tim[n].run) {
            double inc = 1;
            p->tim[n].cpt = tim_cpt(p, n, &inc);
            bool en = (v & 0x8000) && !(p->io[tim_base[n] + 6] & 0x8000);
            p->tim[n].exp_at = (en && p->tim[n].cpt > 0)
                ? p->tim[n].t0 + (uint64_t)(p->tim[n].cnt0 * p->tim[n].cpt) : UINT64_MAX;
            if (!en) p->tim[n].run = false;
        }
        return;
    case 4: case 5: {                               /* TIMxCNT1/2: RW (Tables 14-6 / 14-7) */
        uint32_t c = tim_count(p, n);
        c = off == 4 ? (c & 0xFFFF0000u) | v : (c & 0xFFFFu) | ((uint32_t)v << 16);
        p->tim[n].cnt0 = c;
        p->tim[n].t0 = p->cpu->cycles;
        if (p->tim[n].run) {                        /* counts down from the written value [G] */
            p->tim[n].exp_at = p->tim[n].exp_at == UINT64_MAX ? UINT64_MAX
                : p->tim[n].t0 + (uint64_t)(c * p->tim[n].cpt);
        }
        p->io[a] = v;
        return;
    }
    case 6:                                         /* TxINSR */
        p->io[a] = v & 0x8007;
        if (v & 0x8000) {                           /* TIMRST: module held in reset */
            p->tim[n].run = false;
            p->tim[n].exp_at = UINT64_MAX;
            p->io[tim_base[n]] &= ~1;
        }
        return;
    default:
        p->io[a] = v;
        return;
    }
}

C55_FAST static uint16_t tim_read(C55Periph *p, int n, uint16_t off)
{
    uint16_t a = tim_base[n] + off;
    switch (off) {
    case 0: return (p->io[a] & ~1) | (p->tim[n].run ? 1 : 0);
    case 4: return (uint16_t)tim_count(p, n);
    case 5: return (uint16_t)(tim_count(p, n) >> 16);
    default: return p->io[a];
    }
}

/* ---------------------------------------------------------------------------------------
 * SAR A/D converter ([TRM] 12): SARCTRL 7012 (ADCSTRT 15, CHSEL 14-12, MULTICH 11,
 * SNGLCONV 10), SARDATA 7014 (ADCBUSY 15, CHAN 14-12, ADCDAT 9-0), SARCLKCTRL 7016
 * (ADCCLKDIV 14-0: SAR clock = SYSCLK / (div + 1)), SARPINCTRL 7018, SARGPOCTRL 701A.
 * ADCBUSY rises 3 SAR clocks after ADCSTRT, a conversion takes 32 SAR clocks; at the end the
 * data and CHAN are latched, the SAR interrupt (vector 13) is requested and, in single
 * conversion mode, ADCSTRT and ADCBUSY clear; otherwise the next conversion follows.
 * Channels [G: Figure 12-1 simplified]: CH0/CH1 = GPAIN0 (CH0 grounded and CH1 = GPAIN0/8
 * with GNDON), CH2/CH3 = GPAIN1 (CH3 = VDD_ANA with AVDDMEAS), CH4 = GPAIN2, CH5 = GPAIN3.
 * ------------------------------------------------------------------------------------- */
#define R_SARCTRL   0x7012
#define R_SARDATA   0x7014
#define R_SARCLK    0x7016
#define R_SARPIN    0x7018
#define VDDA_ANA_MV 1300

/* hardware reset / PRCR SAR_ANA_RST: SAR and analog registers ([TRM] 1.7.5.2, 12.3) */
C55_FAST static void sar_reset(C55Periph *p)
{
    for (int a = 0x7000; a < 0x7100; a++) p->io[a] = 0;
    p->io[0x7014] = 0x7000;                     /* SARDATA: CHAN resets to 111b */
    p->io[0x7016] = 0x7FFF;                     /* SARCLKCTRL */
    p->sar_conv = false;
}

C55_FAST static uint64_t sar_clk_cycles(C55Periph *p)
{
    return (uint64_t)(p->io[R_SARCLK] & 0x7FFF) + 1;
}

C55_FAST static uint16_t sar_convert(C55Periph *p, int ch)
{
    uint16_t pin = p->io[R_SARPIN];
    if ((pin & 0x3000) != 0x3000) return 0;         /* not powered (SARPWRUP, PWRUPBIAS) [G] */
    double mv = 0;
    switch (ch) {
    case 0: mv = (pin & 2) ? 0 : p->sar_mv[0]; break;
    case 1: mv = (pin & 2) ? p->sar_mv[0] / 8.0 : p->sar_mv[0]; break;
    case 2: mv = p->sar_mv[1]; break;
    case 3: mv = (pin & 8) ? VDDA_ANA_MV : p->sar_mv[1]; break;
    case 4: mv = p->sar_mv[2]; break;
    case 5: mv = p->sar_mv[3]; break;
    default: return 0;
    }
    if (pin & 1) mv /= 2.0;                         /* HALF */
    double ref = (pin & 0x0100) ? VDDA_ANA_MV : (pin & 0x0200) ? 1000.0 : 800.0;
    double code = mv * 1024.0 / ref;
    if (code > 1023) code = 1023;
    return (uint16_t)code;
}

C55_FAST static void sar_start(C55Periph *p, uint64_t t)
{
    uint64_t k = sar_clk_cycles(p);
    p->sar_conv = true;
    p->sar_busy_at = t + 3 * k;
    p->sar_done_at = p->sar_busy_at + 32 * k;
}

C55_FAST static void sar_finish(C55Periph *p)
{
    int ch = (p->io[R_SARCTRL] >> 12) & 7;
    p->io[R_SARDATA] = (uint16_t)((ch & 7) << 12) | sar_convert(p, ch);
    c55_core_irq(p->cpu, 13);
    dma_event(p, 2, 3, p->sar_done_at);             /* SAR A/D event (DMA2, Table 1-68) */
    if (p->io[R_SARCTRL] & 0x0400) {                /* SNGLCONV */
        p->io[R_SARCTRL] &= ~0x8000;
        p->sar_conv = false;
    } else {
        sar_start(p, p->sar_done_at - 3 * sar_clk_cycles(p));
    }
}

C55_FAST static uint16_t sar_read_data(C55Periph *p)
{
    uint16_t v = p->io[R_SARDATA];
    if (p->sar_conv && p->cpu->cycles >= p->sar_busy_at) {
        v = (uint16_t)((v & 0x03FF) | 0x8000 | (p->io[R_SARCTRL] & 0x7000));
    }
    if (p->io[R_SARPIN] & 0x4000) v &= 0x0FFF;     /* STATUSMASK */
    return v;
}

C55_FAST static void sar_write_ctrl(C55Periph *p, uint16_t v)
{
    uint16_t old = p->io[R_SARCTRL];
    p->io[R_SARCTRL] = v & 0xFC00;
    if ((v & 0x8000) && (!(old & 0x8000) || !p->sar_conv)) {
        sar_start(p, p->cpu->cycles);
    } else if (!(v & 0x8000)) {
        p->sar_conv = false;
    }
}

/* ---------------------------------------------------------------------------------------
 * I2S0 / I2S2 / I2S3 ([TRM] 7). Frame-level model: once per frame-sync period the module
 * shifts one word per channel out of the transmit pipeline and in from the pins.
 *  - Slave (MODE = 0, the IC-705: BCLK / FRM from the FPGA): the period is the board's
 *    frame-sync rate (c55p_i2s_set_ext_fs); master: SYSCLK / 2^(CLKDIV+1) / 2^(FSDIV+3)
 *    (Table 7-15 dividers; FSDIV 6/7 reserved, taken as 256 [G]).
 *  - Transmit (7.2.6, 7.2.7.1): the data registers are copied to the transmit buffer at the
 *    event (every frame, every 2 or 4 frames with PACK) and reach I2Sn_DX three frames after the
 *    first event (two zero words ahead of them in the pipeline after ENABLE). Not written since
 *    the previous event: OUERRFL (with the OUERR mask bit), the old data is sent again [G].
 *  - Receive (7.2.6, 7.2.7.2): the samples of a frame (pack group) pass the receive buffer
 *    register and land in the data registers one group later [G: TRM gives 1-2 frames]; not
 *    read since the previous event: OUERRFL.
 *  - Events: stereo (MONO = 0) after the right channel, mono after the left. INTFL bits are set
 *    at every event and cleared by reading INTFL (7.2.15.2); the CPU interrupt needs the
 *    INTMASK bit: I2S0 TX -> PROG0 (5), RX -> PROG1 (7) with EBSR SP0MODE = 01 ([TRM] 1.6
 *    IFR0 bits 5/7), I2S2 -> XMT2/RCV2 (14/15), I2S3 -> XMT3/RCV3 (16/17).
 *  - Data register formats (7.2.8, Tables 7-2..7-10): Data 1 = offset +1 (MSW, "LT2/RT2"),
 *    Data 0 = offset +0; W = 8..32 per WDLNGTH, PACK for W <= 16, SIGN_EXT.
 *  - Pins (Table 7-14) against a partner in standard framing [G]: FSPOL = 1 in I2S/LJ format
 *    swaps the slots, DATADLY = 1 shifts the words by one bit; FRMT (DSP format) and CLKPOL do
 *    not change words exchanged whole. PCGCR I2SnCG stops the module (see clock gating).
 *  - Not modelled: frame-sync errors (FERR: the board's clocks are clean).
 * ------------------------------------------------------------------------------------- */
static const uint16_t i2s_base[C55_I2S_N] = { 0x2800, 0x2A00, 0x2B00 };
static const int i2s_wl[16] = { 8, 10, 12, 14, 16, 18, 20, 24, 32, 32, 32, 32, 32, 32, 32, 32 };
enum { I2S_SCTRL = 0, I2S_SRATE = 4, I2S_TXL = 8, I2S_TXR = 0xC, I2S_INTFL = 0x10,
       I2S_INTMASK = 0x14, I2S_RXL = 0x28, I2S_RXR = 0x2C };

C55_FAST static inline int i2s_index(uint16_t a)
{
    for (int n = 0; n < C55_I2S_N; n++) {
        if (a >= i2s_base[n] && a < i2s_base[n] + 0x30) return n;
    }
    return -1;
}

/* samples per data-register pair: 1, or 2 (W 10..16) / 4 (W 8) with PACK */
C55_FAST static int i2s_group(uint16_t sctrl, int wl)
{
    if (!(sctrl & 0x0080) || wl > 16) return 1;
    return wl == 8 ? 4 : 2;
}

C55_FAST static double i2s_period(C55Periph *p, int n)
{
    uint16_t sc = p->io[i2s_base[n] + I2S_SCTRL];
    if (sc & 0x0002) {                              /* master */
        uint16_t sr = p->io[i2s_base[n] + I2S_SRATE];
        int fsd = (sr >> 3) & 7;
        if (fsd > 5) fsd = 5;
        return (double)(2u << (sr & 7)) * (double)(8u << fsd);
    }
    if (p->i2s[n].ext_fs <= 0) return 0;
    return c55p_sysclk_hz(p) / p->i2s[n].ext_fs;
}

C55_FAST static void i2s_irq(C55Periph *p, int n, bool rx)
{
    static const int vec[C55_I2S_N][2] = { { 5, 7 }, { 14, 15 }, { 16, 17 } };
    if (n == 0 && ((p->io[R_EBSR] >> 8) & 3) != 1) {
        return;                                     /* serial port 0 not in I2S0 mode */
    }
    c55_core_irq(p->cpu, vec[n][rx]);
}

/* W-bit sample <-> data-register halves (d1 = MSW register, d0 = LSW) */
C55_FAST static uint32_t i2s_sext(uint32_t v, int w)
{
    return w >= 32 ? v : (uint32_t)((int32_t)(v << (32 - w)) >> (32 - w));
}

C55_FAST static void i2s_pack_rx(uint16_t sctrl, int wl, const uint32_t *s, uint16_t *d1, uint16_t *d0)
{
    bool sx = (sctrl & 0x0040) != 0;
    int g = i2s_group(sctrl, wl);
    if (wl > 16) {
        uint32_t v = sx ? i2s_sext(s[0], wl) : s[0] << (32 - wl);
        *d1 = (uint16_t)(v >> 16);
        *d0 = (uint16_t)v;
    } else if (g == 4) {                            /* 8-bit packed: no sign extension */
        *d1 = (uint16_t)(((s[0] & 0xFF) << 8) | (s[1] & 0xFF));
        *d0 = (uint16_t)(((s[2] & 0xFF) << 8) | (s[3] & 0xFF));
    } else {
        uint16_t f0 = (uint16_t)(sx ? i2s_sext(s[0], wl) : s[0] << (16 - wl));
        uint16_t f1 = (uint16_t)(sx ? i2s_sext(s[1], wl) : s[1] << (16 - wl));
        *d1 = f0;
        *d0 = g == 2 ? f1 : 0;
    }
}

C55_FAST static void i2s_unpack_tx(uint16_t sctrl, int wl, uint16_t d1, uint16_t d0, uint32_t *s)
{
    bool sx = (sctrl & 0x0040) != 0;
    int g = i2s_group(sctrl, wl);
    uint32_t m = wl >= 32 ? 0xFFFFFFFFu : (1u << wl) - 1;
    if (wl > 16) {
        uint32_t v = ((uint32_t)d1 << 16) | d0;
        s[0] = (sx ? v : v >> (32 - wl)) & m;
    } else if (g == 4) {
        s[0] = d1 >> 8; s[1] = d1 & 0xFF; s[2] = d0 >> 8; s[3] = d0 & 0xFF;
    } else {
        s[0] = (sx ? d1 : (uint32_t)d1 >> (16 - wl)) & m;
        s[1] = (sx ? d0 : (uint32_t)d0 >> (16 - wl)) & m;
    }
}

/* hardware reset / PRCR PG3_RST (I2S0) / PG4_RST (I2S2, I2S3): registers 0, stopped; the
 * board's frame clock (ext_fs) stays */
C55_FAST static void i2s_reset(C55Periph *p, int n)
{
    for (int a = i2s_base[n]; a < i2s_base[n] + 0x41; a++) p->io[a] = 0;
    p->i2s[n].on = false;
    p->i2s[n].next_at = -1;
}

C55_FAST static void i2s_start(C55Periph *p, int n)
{
    C55I2S *s = &p->i2s[n];
    memset(s->txq, 0, sizeof(s->txq));
    s->txn = 2;                                     /* two zero words ahead of the first data */
    s->pk = 0;
    s->rxbuf_full = false;
    s->tx_written = false;
    s->rx_read = true;
    s->on = true;
    double per = i2s_period(p, n);
    s->next_at = per > 0 ? (double)p->cpu->cycles + per : -1;
}

C55_FAST static void i2s_frame(C55Periph *p, int n)
{
    C55I2S *s = &p->i2s[n];
    uint16_t b = i2s_base[n], sc = p->io[b + I2S_SCTRL];
    int wl = i2s_wl[(sc >> 2) & 0xF], g = i2s_group(sc, wl);
    bool mono = (sc & 0x1000) != 0;
    int nch = mono ? 1 : 2;
    uint16_t mask = p->io[b + I2S_INTMASK];
    s->frames++;
    /* transmit event at the start of a group: data registers -> transmit buffer */
    if (s->pk == 0) {
        if (!s->tx_written && (mask & 1)) {
            p->io[b + I2S_INTFL] |= 0x0001;
            s->ouerr++;
        }
        uint32_t smp[2][4];
        i2s_unpack_tx(sc, wl, p->io[b + I2S_TXL + 1], p->io[b + I2S_TXL], smp[0]);
        i2s_unpack_tx(sc, wl, p->io[b + I2S_TXR + 1], p->io[b + I2S_TXR], smp[1]);
        for (int k = 0; k < g && s->txn < 8; k++, s->txn++) {
            for (int ch = 0; ch < 2; ch++) {
                s->txq[ch][s->txn] = ch < nch ? (wl >= 32 ? smp[ch][k] : smp[ch][k] << (32 - wl)) : 0;
            }
        }
        s->tx_written = false;
        s->tx_events++;
        p->io[b + I2S_INTFL] |= mono ? 0x0010 : 0x0020;
        if (mask & (mono ? 0x0010 : 0x0020)) i2s_irq(p, n, false);
        dma_event(p, n, n == 2 ? 4 : 1, (uint64_t)s->next_at);   /* TX event ([TRM] 7.2.11) */
    }
    /* the pins: one word per channel out of the pipeline, one in */
    uint32_t tx[2] = { s->txq[0][0], s->txq[1][0] }, rx[2] = { 0, 0 };
    if (s->txn > 0) {
        memmove(&s->txq[0][0], &s->txq[0][1], 7 * sizeof(uint32_t));
        memmove(&s->txq[1][0], &s->txq[1][1], 7 * sizeof(uint32_t));
        s->txn--;
    }
    if (mono) tx[1] = 0;
    if (sc & 0x0800) {                              /* LOOPBACK: shift register to shift register */
        rx[0] = tx[0];
        rx[1] = tx[1];
    } else {
        /* the pins against a partner in standard framing (I2S: FS low = left, 1-bit delay) [G]:
         * FSPOL = 1 in I2S/LJ format puts the left word in the FS-high (right) slot (Table 7-14);
         * DATADLY = 1 (2-bit delay) puts each word one bit late on DX and samples RX one bit late
         * (the bit before the word is taken as 0) */
        int sw = (sc & 0x0401) == 0x0400;
        bool dly = (sc & 0x0100) != 0;
        uint32_t ptx[2] = { tx[sw], tx[!sw] }, prx[2] = { 0, 0 };
        if (dly) { ptx[0] >>= 1; ptx[1] >>= 1; }
        s->pin[0] = ptx[0];
        s->pin[1] = ptx[1];
        if (p->host.i2s_frame) {
            p->host.i2s_frame(p->host.opaque, n, ptx, prx);
        }
        if (dly) { prx[0] <<= 1; prx[1] <<= 1; }
        rx[0] = prx[sw];
        rx[1] = prx[!sw];
    }
    for (int ch = 0; ch < 2; ch++) {
        s->rxacc[ch][s->pk] = ch < nch ? (wl >= 32 ? rx[ch] : rx[ch] >> (32 - wl)) : 0;
    }
    if (++s->pk < g) {
        return;
    }
    s->pk = 0;
    /* receive: buffer register -> data registers (event), the new group -> buffer */
    if (s->rxbuf_full) {
        if (!s->rx_read && (mask & 1)) {
            p->io[b + I2S_INTFL] |= 0x0001;
            s->ouerr++;
        }
        i2s_pack_rx(sc, wl, s->rxbuf[0], &p->io[b + I2S_RXL + 1], &p->io[b + I2S_RXL]);
        if (!mono) i2s_pack_rx(sc, wl, s->rxbuf[1], &p->io[b + I2S_RXR + 1], &p->io[b + I2S_RXR]);
        s->rx_read = false;
        s->rx_events++;
        p->io[b + I2S_INTFL] |= mono ? 0x0004 : 0x0008;
        if (mask & (mono ? 0x0004 : 0x0008)) i2s_irq(p, n, true);
        dma_event(p, n, n == 2 ? 5 : 2, (uint64_t)s->next_at);   /* RX event */
    }
    memcpy(s->rxbuf, s->rxacc, sizeof(s->rxbuf));
    s->rxbuf_full = true;
}

C55_FAST static void i2s_advance(C55Periph *p, uint64_t now)
{
    for (int n = 0; n < C55_I2S_N; n++) {
        C55I2S *s = &p->i2s[n];
        int guard = 0;
        while (s->on && s->next_at >= 0 && s->next_at <= (double)now && guard++ < 64) {
            if (GATED(p, cg_i2s[n])) {
                /* clock stopped ([TRM] 7.2.12, 1.5.3.2): the module does nothing and keeps its
                 * state; a slave's frame clock still comes from the board, DX holds its level
                 * [G: the last word on the pin], RX is not sampled. A master makes no frames. */
                if (!(p->io[i2s_base[n] + I2S_SCTRL] & 0x0002) && p->host.i2s_frame) {
                    uint32_t rx[2];
                    p->host.i2s_frame(p->host.opaque, n, s->pin, rx);
                }
            } else {
                i2s_frame(p, n);
            }
            double per = i2s_period(p, n);
            s->next_at = per > 0 ? s->next_at + per : -1;
        }
        if (guard >= 64 && s->next_at >= 0 && s->next_at < (double)now) {
            s->next_at = (double)now;               /* far behind (host stalled): resync */
        }
    }
}

/* GPIO ([TRM] 5.2): pins configured as inputs with IOINTEN latch IOINTFLG on the IOINTEDG edge
 * (0 rising, 1 falling, 5.2.7.3); the flags are cleared by writing 1. "The interrupt signal to
 * the CPU will be kept low until all flag bits in IOINTFLG1 and IOINTFLG2 are cleared" (5.2.7.4):
 * CPU interrupt 21 (GPIO, Table 1-35) is requested when the first flag sets, not again while any
 * flag stays set. IOINDATA (5.2.5.2): an input's synchronized level, an output's driven value.
 * A pin's level is taken from outside only while it is an input. Only a hardware reset resets
 * the GPIO (5.2.6). */
C55_FAST static void gpio_line(C55Periph *p)
{
    bool line = (p->io[R_IOINTFLG1] | p->io[R_IOINTFLG2]) != 0;
    if (line && !p->gpio_irq_line) c55_core_irq(p->cpu, 21);
    p->gpio_irq_line = line;
}

C55_FAST void c55p_gpio_set_in(C55Periph *p, uint32_t mask, uint32_t level)
{
    c55p_advance(p);
    uint32_t old = p->gpio_in;
    p->gpio_in = (old & ~mask) | (level & mask);
    uint32_t dir = ((uint32_t)p->io[R_IODIR2] << 16) | p->io[R_IODIR1];
    uint32_t en = ((uint32_t)p->io[R_IOINTEN2] << 16) | p->io[R_IOINTEN1];
    uint32_t edg = ((uint32_t)p->io[R_IOINTEDG2] << 16) | p->io[R_IOINTEDG1];
    uint32_t ch = (old ^ p->gpio_in) & ~dir & en;
    uint32_t hit = ch & ((p->gpio_in & ~edg) | (~p->gpio_in & edg));
    if (hit) {
        p->io[R_IOINTFLG1] |= (uint16_t)hit;
        p->io[R_IOINTFLG2] |= (uint16_t)(hit >> 16);
        gpio_line(p);
    }
}

/* ---------------------------------------------------------------------------------------
 * Watchdog ([TRM] 14.3, Table 14-1): each control register (WDKICK 1882h, WDSVR 1886h,
 * WDEN 188Ah, WDPS 188Eh) opens for one write after its key sequence on the lock register
 * (1880h: 5555h AAAAh; 1884h: 6666h BBBBh; 1888h: 7777h CCCCh DDDDh; 188Ch: 5A5Ah A5A5h); a
 * wrong key restarts the sequence. With WDEN.EN = 1 a write to WDKICK (re)starts the count
 * down from WDSVR with the WDPS prescaler: timeout after (WDSVR + 1) x (WDPS + 1) SYSCLK cycles
 * [G: the TRM gives the 2^32 maximum, not the exact off-by-one, and not the input clock], then
 * the chip resets (host wd_reset). WDEN.EN = 0 stops it.
 * ------------------------------------------------------------------------------------- */
#define R_WDBASE 0x1880
static const uint16_t wd_key[4][3] = {
    { 0x5555, 0xAAAA, 0 }, { 0x6666, 0xBBBB, 0 }, { 0x7777, 0xCCCC, 0xDDDD }, { 0x5A5A, 0xA5A5, 0 }
};

C55_FAST static void wd_write(C55Periph *p, uint16_t a, uint16_t v)
{
    int r = (a - R_WDBASE) >> 2, ctl = (a - R_WDBASE) & 2;
    if (a & 1) {
        return;                                     /* reserved */
    }
    if (!ctl) {                                     /* lock register: next key */
        int k = p->wd.keys[r];
        int nkeys = wd_key[r][2] ? 3 : 2;
        if (v == wd_key[r][k]) {
            if (++p->wd.keys[r] == nkeys) {
                p->wd.keys[r] = 0;
                p->wd.open[r] = true;
            }
        } else {
            p->wd.keys[r] = v == wd_key[r][0] ? 1 : 0;
        }
        p->io[a] = v;
        return;
    }
    if (!p->wd.open[r]) {
        return;                                     /* locked: the write is ignored */
    }
    p->wd.open[r] = false;                          /* locks again after the write */
    p->io[a] = v;
    if (r == 2 && !(v & 1)) {
        p->wd.exp_at = UINT64_MAX;                  /* disabled */
    } else if (r == 0 && (p->io[R_WDBASE + 0xA] & 1)) {
        uint64_t n = ((uint64_t)p->io[R_WDBASE + 6] + 1) * ((uint64_t)p->io[R_WDBASE + 0xE] + 1);
        p->wd.exp_at = p->cpu->cycles + n;          /* kick: count down from the start value */
    }
}

C55_FAST static void wd_expire(C55Periph *p)
{
    p->wd.exp_at = UINT64_MAX;
    p->wd.timeouts++;
    plog(p, "c55x: watchdog timeout: chip reset");
    if (p->host.wd_reset) {
        p->host.wd_reset(p->host.opaque);
    }
}

C55_FAST void c55p_i2s_set_ext_fs(C55Periph *p, int n, double fs_hz)
{
    if (n < 0 || n >= C55_I2S_N) return;
    C55I2S *s = &p->i2s[n];
    if (s->ext_fs == fs_hz) return;
    s->ext_fs = fs_hz;
    if (s->on) {
        double per = i2s_period(p, n);
        s->next_at = per > 0 ? (double)p->cpu->cycles + per : -1;
    }
    schedule(p);
}

C55_FAST static uint16_t i2s_read(C55Periph *p, int n, uint16_t off)
{
    uint16_t b = i2s_base[n];
    switch (off) {
    case I2S_INTFL: {
        uint16_t v = p->io[b + off];
        p->io[b + off] = 0;                         /* read clears ([TRM] 7.2.15.2) */
        return v;
    }
    case I2S_RXL: case I2S_RXL + 1: case I2S_RXR: case I2S_RXR + 1:
        p->i2s[n].rx_read = true;
        return p->io[b + off];
    default:
        return p->io[b + off];
    }
}

C55_FAST static void i2s_write(C55Periph *p, int n, uint16_t off, uint16_t v)
{
    uint16_t b = i2s_base[n];
    C55I2S *s = &p->i2s[n];
    switch (off) {
    case I2S_SCTRL: {
        bool was = (p->io[b] & 0x8000) != 0;
        p->io[b] = v & 0x9FFF;
        if ((v & 0x8000) && !was) {
            i2s_start(p, n);
        } else if (!(v & 0x8000)) {
            s->on = false;
            s->next_at = -1;
        }
        break;
    }
    case I2S_SRATE:
        p->io[b + off] = v & 0x003F;
        break;
    case I2S_TXL: case I2S_TXL + 1: case I2S_TXR: case I2S_TXR + 1:
        p->io[b + off] = v;
        s->tx_written = true;
        break;
    case I2S_INTFL: case I2S_RXL: case I2S_RXL + 1: case I2S_RXR: case I2S_RXR + 1:
        break;                                      /* read-only */
    case I2S_INTMASK:
        p->io[b + off] = v & 0x003F;
        break;
    default:
        break;                                      /* reserved */
    }
}

/* ---------------------------------------------------------------------------------------
 * time: peripheral deadlines are delivered through the core's event hook
 * ------------------------------------------------------------------------------------- */
C55_FAST static uint64_t deadline(C55Periph *p)
{
    uint64_t t = UINT64_MAX;
    const uint32_t g = p->gmask;
    for (int n = 0; n < 3; n++) {
        if (p->tim[n].exp_at < t && !((g >> cg_tmr[n]) & 1)) t = p->tim[n].exp_at;
    }
    for (int n = 0; n < C55_I2S_N; n++) {
        if (p->i2s[n].on && p->i2s[n].next_at >= 0) {
            uint64_t e = (uint64_t)p->i2s[n].next_at + 1;
            if (e < t) t = e;
        }
    }
    if (p->wd.exp_at < t) t = p->wd.exp_at;
    if (p->sar_conv && p->sar_done_at < t && !((g >> CG_SAR) & 1)) t = p->sar_done_at;
    uint64_t d = dma_next(p);
    if (d < t) t = d;
    if (!((g >> CG_UART) & 1)) {
        if (p->uart.tsr_end < t) t = p->uart.tsr_end;
        if (p->uart.to_at < t) t = p->uart.to_at;
        if (p->uart.brk_at < t) t = p->uart.brk_at;
    }
    if (p->i2c.at < t && !((g >> CG_I2C) & 1)) t = p->i2c.at;
    if (p->rtc.next_at < t) t = p->rtc.next_at;
    if (p->mcspi.end_at < t && !((g >> CG_MSOP) & 1)) t = p->mcspi.end_at;
    return t;
}

C55_FAST static void schedule(C55Periph *p)
{
    /* SYSCLK stopped: the core checks its clkoff flag at every packet (ev_at due) */
    p->cpu->ev_at = p->sysclk_off ? 0 : deadline(p);
}

C55_FAST static void advance_to(C55Periph *p, uint64_t now)
{
    if ((p->io[R_PRCR] & 0xFF) && now >= p->prcr_until) {
        uint16_t selfclr = (uint16_t)~(p->io[R_PRCR] >> 8) & 0xFF;
        p->io[R_PRCR] &= (uint16_t)~selfclr;
    }
    if ((p->io[R_SPISTAT1] & 1) && now >= p->spi_busy_until && !GATED(p, CG_SPI)) {
        p->io[R_SPISTAT1] &= ~1;
    }
    for (int n = 0; n < 3; n++) {
        int guard = 0;
        while (p->tim[n].exp_at <= now && guard++ < 1000 && !GATED(p, cg_tmr[n])) {
            tim_expire(p, n);
        }
    }
    while (p->sar_conv && p->sar_done_at <= now && !GATED(p, CG_SAR)) {
        sar_finish(p);
    }
    i2s_advance(p, now);
    if (!GATED(p, CG_UART)) uart_advance(p, now);
    if (!GATED(p, CG_I2C)) i2c_advance(p, now);
    rtc_advance(p, now);
    if (!GATED(p, CG_MSOP)) mcspi_advance(p, now);
    dma_advance(p, now);
}

C55_FAST void c55p_advance(C55Periph *p)
{
    uint64_t now = p->cpu->cycles;
    if (p->in_adv) {
        return;                                     /* a DMA access inside the advance */
    }
    p->in_adv = true;
    /* deadlines before now in time order: one block's event feeds another (DMA) */
    for (int g = 0; g < 100000; g++) {
        uint64_t t = deadline(p);
        if (t >= now || t >= p->wd.exp_at) break;
        p->adv_t = t;
        advance_to(p, t);
        if (deadline(p) == t) break;
    }
    p->adv_t = now;
    advance_to(p, now);
    p->in_adv = false;
    if (p->wd.exp_at <= now) {
        wd_expire(p);
        return;                                     /* the host reset everything */
    }
    schedule(p);
}

/* c55p_advance before a CPU I/O read (~0.9 M per DSP second in DV RX). When nothing is due
 * before now + 1 (an I2S frame is due once now reaches next_at, i.e. deadline - 1), c55p_advance
 * would change nothing but the deadline: the blocks' advance_to(now) only act on their own
 * deadlines, the lazy PRCR / SPI busy flags are tested here, and the RTC's count is a
 * function of the cycle (rtc_advance is exact however the time is split; RTC registers are
 * read with the full advance). */
C55_FAST static void advance_for_read(C55Periph *p, uint16_t a)
{
    uint64_t now = p->cpu->cycles;
    if (!p->in_adv && !(a >= 0x1900 && a < 0x1970) &&
        !((p->io[R_PRCR] & 0xFF) && now >= p->prcr_until) &&
        !((p->io[R_SPISTAT1] & 1) && now >= p->spi_busy_until)) {
        dma_update_any(p);
        uint64_t d = deadline(p);
        if (d > now + 1 && d < p->wd.exp_at) {
            p->cpu->ev_at = d;
            return;
        }
    }
    p->cpu->sk_track = false;       /* something may be due: not a repeatable loop pass */
    c55p_advance(p);
}

C55_FAST static void periph_event(void *opaque)
{
    c55p_advance(opaque);
}

C55_FAST uint64_t c55p_next_event(const C55Periph *p)
{
    /* SYSCLK stopped: ev_at is held due for the core's clkoff check; the hosts skip idle time
     * to the next real deadline (RTC) or the end of their step */
    return p->sysclk_off ? deadline((C55Periph *)p) : p->cpu->ev_at;
}

/* ---------------------------------------------------------------------------------------
 * McSPI ([TRM] 9; OMAP-style 32-bit registers as L/U 16-bit halves, 3500h-35A1h). Channels
 * 0-2 (CHxCONF / STAT / CTRL / TX / RX at 352Ch + 14h x); slave mode: channel 0 only (9.4.2.1).
 *  - 32-bit registers: a word is committed to the transmitter by the write of its last half and
 *    taken from the receiver by the read of its last half: CHxTXL / CHxRXL for WL <= 16 bits,
 *    CHxTXU / CHxRXU above [G: the bridge's access order is not given; the DMA moves L then U,
 *    Icom's 8-bit link uses the L halves only].
 *  - Master (MODULCTRL.MS = 0, 9.4.1): the shift register is granted to the enabled channels in
 *    round robin (9.4.1.2 rule 1 enabled, rule 2 TX register full, rule 3 RX register not full;
 *    transmit-only drops rule 3, receive-only drops rule 2 after one dummy TX write that stays
 *    loaded, 9.4.1.3/4; turbo, with SINGLE and one enabled channel, starts a word with RX full and
 *    holds it in the shift register until RX is read, 9.4.1.5.3). At the grant the TX register
 *    moves to the shift register (TXS = 1, EOT = 0, TXx_EMPTY, DMA write request); at the end of
 *    the word RX <- SOMI (RXS, RXx_FULL, DMA read request; transmit-only: overwritten without
 *    event or request, 9.4.1.3) and EOT = 1. A channel loaded since its enable and found empty
 *    when a word ends: TXx_UNDERFLOW (9.4.4.1.2, "harmless warning in master mode") [G: when].
 *    Word time: (WL + SBE) McSPI_CLK periods; McSPI_CLK = SYSCLK / MSPIFCDR (OCDIV 1 / 2 / 4 x
 *    FCDIV 1, 2, 4 .. 30, [TRM] 1.7.8) / Fratio (CLKG = 0: 2^CLKD, CLKG = 1: EXTCLK:CLKD + 1,
 *    9.4.1.8.1); with automatic chip select (SINGLE = 0) TCS + 0.5 periods before and after the
 *    word (9.4.1.7) [G: no further gap]; MODULCTRL.INITDLY 4 .. 32 periods before the first word
 *    after an enable. SOMI comes from the host (mcspi_xfer); IS selecting a data line the master
 *    drives itself (DPE0 / DPE1 = 0) reads back its own output [G]; no device: all ones [G].
 *  - Slave (9.4.2): one word per transfer of the external master (c55p_mcspi_slave_xfer): the
 *    TX register is always loaded into the shift register (empty: the previous word again [G],
 *    and TX0_UNDERFLOW if TX was written since the enable, 9.4.4.2.2); TX0_EMPTY; RX <- SIMO
 *    (not in transmit-only), RX0_FULL, RX0_OVERFLOW if RX was still full (overwritten,
 *    9.4.4.2.4); EOT = 1. DMA0 events per word with DMAR / DMAW.
 *  - FIFO (9.4.3): 128 bytes for the one channel with FFER / FFEW (several channels: the buffer
 *    is not used), 64 + 64 with both directions; a word takes 1 / 2 / 4 bytes for WL 4-8 / 9-16 /
 *    17-32 bits (Table 9-5). TXx_EMPTY when AEL + 1 bytes are free, RXx_FULL when AFL + 1 bytes
 *    are held; neither rises again before AEL + 1 (AFL + 1) bytes have been written (read)
 *    (9.4.4.1.1/3, 9.4.4.2.1/3); with DMAW / DMAR the DMA request takes the place of the status
 *    bit (9.4.3.1/2 notes). XFERLEVELU.WCNT words -> IRQSTATUSU.EOW and the FIFO channel halts
 *    until re-enabled or WCNT rewritten (9.4.3.3, 9.4.4.1.4). The pointers reset at the channel
 *    enable and when the FIFO configuration (FFER / FFEW) changes. CHxSTAT TXFFE / TXFFF / RXFFE
 *    / RXFFF; TXS = FIFO not full, RXS = FIFO not empty [G]; a write to a full FIFO is lost, a read
 *    of an empty one gives the last word [G]; a slave word into a full RX FIFO overwrites the
 *    newest entry [G: "corrupted"]. MODULCTRL.FDAA: DAFTX / DAFRX (3580h / 35A0h) reach the FIFO.
 *  - Interrupt (9.4.4): IRQSTATUS bits W1C; line = (IRQSTATUS & IRQENABLE) != 0; its rising edge
 *    sets MSIAFR.MSINTFLAG and, with MSIAER.MSINTEN, CPU interrupt PROG2 (9) ([TRM] 1.6.6).
 *    Enabling a channel raises TXx_EMPTY (not in master receive-only, 9.4.4.1.1 / 9.4.4.2.1).
 *    Wake-up (9.4.6, 1.6.6): a transfer of the external master while the module's clock is
 *    stopped, with SYSCONFIG.ENAWAKEUP and WAKEUPENABLE.WKEN, sets MSIAFR.MSWAKEUPFLAG (PROG2 with
 *    MSIAER.MSWAKEUPEN) [G: the word itself is lost].
 *  - Clock stop (9.4.6.2, CLKSTOP2): SIDLEMODE force-idle acknowledges at once, smart-idle when
 *    no master word is in progress, no-idle never [G]; the bridge request is acknowledged at once.
 *  - Reset values (9.6): REVISION 2Bh, SYSCONFIG 15h (not changed by SOFTRESET), SYSSTATUS
 *    RESETDONE, MODULCTRL 4 (slave), CHxCONFU 6, the rest 0; PRCR PG3_RST resets the module.
 *  Not modelled: the start-bit value on the wire (SBE adds one bit time), chip-select polarity and
 *  clock phase / polarity (words are exchanged whole), MOA multi-word bridge accesses.
 * ------------------------------------------------------------------------------------- */
#define MS_REVISIONL    0x3500
#define MS_SYSCONFIGL   0x3510
#define MS_SYSSTATUSL   0x3514
#define MS_IRQSTATUSL   0x3518
#define MS_IRQSTATUSU   0x3519
#define MS_IRQENABLEL   0x351C
#define MS_IRQENABLEU   0x351D
#define MS_WAKEUPENL    0x3520
#define MS_MODULCTRLL   0x3528
#define MS_CH0CONFL     0x352C
#define MS_XFERLEVELL   0x357C
#define MS_XFERLEVELU   0x357D
#define MS_DAFTXL       0x3580
#define MS_DAFTXU       0x3581
#define MS_DAFRXL       0x35A0
#define MS_DAFRXU       0x35A1
enum { MS_CONFL = 0, MS_CONFU = 1, MS_STATL = 4, MS_CTRLL = 8, MS_TXL = 0xC, MS_TXU = 0xD,
       MS_RXL = 0x10, MS_RXU = 0x11 };
#define R_MSIAFR        0x1C15
#define R_MSPIFCDR      0x1C3C
#define R_MSIAER        0x1C3D
static const uint8_t ms_dma_rd[3] = { 3, 9, 11 }, ms_dma_wr[3] = { 4, 10, 15 };  /* Table 1-68 */

static void mcspi_try_start(C55Periph *p, uint64_t t, bool at_end);

static inline uint16_t ms_reg(int x, int off) { return (uint16_t)(MS_CH0CONFL + 0x14 * x + off); }
C55_FAST static inline bool ms_slave(const C55Periph *p) { return (p->io[MS_MODULCTRLL] & 4) != 0; }
C55_FAST static inline bool ms_en(const C55Periph *p, int x) { return p->io[ms_reg(x, MS_CTRLL)] & 1; }
C55_FAST static inline int ms_wl(const C55Periph *p, int x) { return ((p->io[ms_reg(x, MS_CONFL)] >> 7) & 0x1F) + 1; }
C55_FAST static inline uint32_t ms_mask(int wl) { return wl >= 32 ? 0xFFFFFFFFu : (1u << wl) - 1; }
C55_FAST static inline int ms_trm(const C55Periph *p, int x)
{
    int t = (p->io[ms_reg(x, MS_CONFL)] >> 12) & 3;
    return t == 3 ? 0 : t;                          /* 3 reserved: as transmit-and-receive [G] */
}
C55_FAST static inline int ms_wbytes(const C55Periph *p, int x)
{
    int f = ms_wl(p, x) - 1;                        /* the WL field (Table 9-5) */
    return f <= 7 ? 1 : f <= 15 ? 2 : 4;
}
C55_FAST static inline bool ms_ffw(const C55Periph *p, int x)
{
    return p->mcspi.fch == x && (p->io[ms_reg(x, MS_CONFU)] & 0x0800);
}
C55_FAST static inline bool ms_ffr(const C55Periph *p, int x)
{
    return p->mcspi.fch == x && (p->io[ms_reg(x, MS_CONFU)] & 0x1000);
}
/* words one FIFO direction holds */
C55_FAST static int ms_fcap(const C55Periph *p)
{
    int x = p->mcspi.fch;
    if (x < 0) return 0;
    bool both = (p->io[ms_reg(x, MS_CONFU)] & 0x1800) == 0x1800;
    return (both ? 64 : 128) / ms_wbytes(p, x);
}
C55_FAST static inline void ms_status(C55Periph *p, uint16_t bits) { p->io[MS_IRQSTATUSL] |= bits; }

C55_FAST static void mcspi_irq_update(C55Periph *p)
{
    bool line = (p->io[MS_IRQSTATUSL] & p->io[MS_IRQENABLEL]) ||
                (p->io[MS_IRQSTATUSU] & p->io[MS_IRQENABLEU] & 0x0002);
    if (line && !p->mcspi.line) {
        p->io[R_MSIAFR] |= 1;                       /* MSINTFLAG ([TRM] 1.6.6) */
        if (p->io[R_MSIAER] & 1) c55_core_irq(p->cpu, 9);   /* PROG2 */
    }
    p->mcspi.line = line;
}

C55_FAST static void ms_cs(C55Periph *p, int x, bool on)
{
    if (p->mcspi.cs[x] == on) return;
    p->mcspi.cs[x] = on;
    if (p->host.mcspi_cs) p->host.mcspi_cs(p->host.opaque, x, on);
}

/* manual chip select (SINGLE = 1, 9.4.1.5.2): CSx follows FORCE while the channel is enabled */
C55_FAST static void ms_manual_cs(C55Periph *p)
{
    if (ms_slave(p) || !(p->io[MS_MODULCTRLL] & 1)) return;
    for (int x = 0; x < 3; x++) {
        ms_cs(p, x, (p->io[ms_reg(x, MS_CONFU)] & 0x0010) != 0);
    }
}

/* FIFO thresholds: TXx_EMPTY / RXx_FULL or the DMA requests (9.4.3.1/2, 9.4.4.1.1/3) */
C55_FAST static void ms_fifo_levels(C55Periph *p, uint64_t t)
{
    int x = p->mcspi.fch;
    if (x < 0 || !ms_en(p, x)) return;
    uint16_t confl = p->io[ms_reg(x, MS_CONFL)], xl = p->io[MS_XFERLEVELL];
    int wb = ms_wbytes(p, x), cap = ms_fcap(p);
    if (ms_ffw(p, x) && p->mcspi.tx_armed && (cap - p->mcspi.ftx_n) * wb >= (xl & 0xFF) + 1 &&
        !(ms_trm(p, x) == 1 && !ms_slave(p))) {
        p->mcspi.tx_armed = false;
        p->mcspi.tx_left = ((xl & 0xFF) + wb) / wb;
        if (confl & 0x4000) dma_event(p, 0, ms_dma_wr[x], t);
        else ms_status(p, (uint16_t)(1u << (4 * x)));
    }
    if (ms_ffr(p, x) && p->mcspi.rx_armed && p->mcspi.frx_n * wb >= (xl >> 8) + 1) {
        p->mcspi.rx_armed = false;
        p->mcspi.rx_left = ((xl >> 8) + wb) / wb;
        if (confl & 0x8000) dma_event(p, 0, ms_dma_rd[x], t);
        else ms_status(p, (uint16_t)(4u << (4 * x)));
    }
}

C55_FAST static void ms_fifo_reset(C55Periph *p)
{
    int f = -1, n = 0;
    for (int x = 0; x < 3; x++) {
        if (p->io[ms_reg(x, MS_CONFU)] & 0x1800) { f = x; n++; }
    }
    p->mcspi.fch = n == 1 ? f : -1;                 /* several channels: not used (9.4.3) */
    p->mcspi.ftx_r = p->mcspi.ftx_n = p->mcspi.frx_r = p->mcspi.frx_n = 0;
    p->mcspi.tx_armed = p->mcspi.rx_armed = true;
    p->mcspi.tx_left = p->mcspi.rx_left = 0;
    p->mcspi.wdone = 0;
    p->mcspi.eow = false;
}

C55_FAST static void mcspi_reset(C55Periph *p, bool soft)
{
    uint16_t sc = p->io[MS_SYSCONFIGL];
    for (int a = 0x3400; a < 0x3750; a++) p->io[a] = 0;
    p->io[MS_SYSCONFIGL] = soft ? sc : 0x0015;      /* not sensitive to soft reset (9.6.2) */
    p->io[MS_MODULCTRLL] = 0x0004;                  /* MS = 1 (slave) */
    for (int x = 0; x < 3; x++) p->io[ms_reg(x, MS_CONFU)] = 0x0006;     /* IS = 1, DPE1 = 1 */
    for (int x = 0; x < 3; x++) {
        if (p->mcspi.cs[x] && p->host.mcspi_cs) p->host.mcspi_cs(p->host.opaque, x, false);
    }
    memset(&p->mcspi, 0, sizeof(p->mcspi));
    p->mcspi.fch = -1;
    p->mcspi.rr = 2;                                /* channel 0 first */
    p->mcspi.end_at = UINT64_MAX;
    p->mcspi.tx_armed = p->mcspi.rx_armed = true;
}

/* a word in the transmitter: register or FIFO */
C55_FAST static void ms_tx_commit(C55Periph *p, int x, uint32_t w, uint64_t t)
{
    if (ms_slave(p) && x != 0) return;              /* slave: other channels unused (9.4.2.1) */
    p->mcspi.ch[x].loaded = true;
    if (ms_ffw(p, x)) {
        if (p->mcspi.ftx_n < ms_fcap(p)) {
            p->mcspi.ftx[(p->mcspi.ftx_r + p->mcspi.ftx_n) & 127] = w;
            p->mcspi.ftx_n++;
        }
        if (!p->mcspi.tx_armed && --p->mcspi.tx_left <= 0) p->mcspi.tx_armed = true;
        ms_fifo_levels(p, t);
    } else {
        p->mcspi.ch[x].tx = w;
        p->mcspi.ch[x].txf = true;
    }
    mcspi_try_start(p, t, false);
}

/* the word at the head of the receiver (register or FIFO) */
C55_FAST static uint32_t ms_rx_peek(C55Periph *p, int x)
{
    if (ms_ffr(p, x) && p->mcspi.frx_n) return p->mcspi.frx[p->mcspi.frx_r];
    return p->mcspi.ch[x].rx;
}

static void ms_word_done(C55Periph *p, int x, uint64_t t);
static bool ms_rx_put(C55Periph *p, int x, uint32_t w, uint64_t t);

C55_FAST static uint32_t ms_rx_take(C55Periph *p, int x, uint64_t t)
{
    uint32_t w;
    if (ms_ffr(p, x)) {
        if (p->mcspi.frx_n) {
            w = p->mcspi.frx[p->mcspi.frx_r];
            p->mcspi.frx_r = (p->mcspi.frx_r + 1) & 127;
            p->mcspi.frx_n--;
            p->mcspi.ch[x].rx = w;
        } else {
            w = p->mcspi.ch[x].rx;                  /* empty: the last word [G] */
        }
        if (!p->mcspi.rx_armed && --p->mcspi.rx_left <= 0) p->mcspi.rx_armed = true;
        ms_fifo_levels(p, t);
    } else {
        w = p->mcspi.ch[x].rx;
        p->mcspi.ch[x].rxf = false;
    }
    if (p->mcspi.held && p->mcspi.cur == x && ms_rx_put(p, x, p->mcspi.held_rx, t)) {
        p->mcspi.held = false;                      /* turbo: the held word moves in */
        ms_word_done(p, x, t);
    }
    mcspi_try_start(p, t, false);
    return w;
}

/* master: channel x eligible for the shift register; *under: loaded but empty (rule 2) */
C55_FAST static bool ms_eligible(C55Periph *p, int x, bool *under)
{
    *under = false;
    if (!ms_en(p, x) || (p->mcspi.eow && p->mcspi.fch == x)) return false;
    int trm = ms_trm(p, x), ne = 0;
    for (int k = 0; k < 3; k++) ne += ms_en(p, k);
    bool turbo = (p->io[ms_reg(x, MS_CONFU)] & 0x0008) && (p->io[MS_MODULCTRLL] & 1) && ne == 1;
    bool txr = ms_ffw(p, x) ? p->mcspi.ftx_n > 0 : p->mcspi.ch[x].txf;
    bool rxr = ms_ffr(p, x) ? p->mcspi.frx_n < ms_fcap(p) : !p->mcspi.ch[x].rxf;
    if (trm == 1) return p->mcspi.ch[x].loaded && (rxr || turbo);
    if (!txr) {
        *under = p->mcspi.ch[x].loaded;
        return false;
    }
    return trm == 2 || rxr || turbo;
}

C55_FAST static uint64_t ms_bit_cycles(C55Periph *p, int x)
{
    uint16_t fc = p->io[R_MSPIFCDR];
    int oc = (fc >> 14) & 3, fd = fc & 0xF;
    uint64_t pre = oc == 0 ? 1 : oc == 1 ? 2 : 4;  /* 3 reserved: 4 [G] */
    uint64_t div = fd ? 2 * (uint64_t)fd : 1;
    uint16_t cl = p->io[ms_reg(x, MS_CONFL)], cu = p->io[ms_reg(x, MS_CONFU)];
    uint64_t clkd = (cl >> 2) & 0xF;
    uint64_t fr = (cu & 0x2000) ? (((uint64_t)(p->io[ms_reg(x, MS_CTRLL)] >> 8) << 4) | clkd) + 1
                                : 1ull << clkd;
    return pre * div * fr;
}

C55_FAST static void ms_start(C55Periph *p, int x, uint64_t t)
{
    int trm = ms_trm(p, x), wl = ms_wl(p, x);
    uint16_t confl = p->io[ms_reg(x, MS_CONFL)], confu = p->io[ms_reg(x, MS_CONFU)];
    uint32_t w;
    if (trm == 1) {
        w = p->mcspi.ch[x].tx;                      /* receive-only: the dummy word stays */
    } else if (ms_ffw(p, x)) {
        w = p->mcspi.ftx[p->mcspi.ftx_r];
        p->mcspi.ftx_r = (p->mcspi.ftx_r + 1) & 127;
        p->mcspi.ftx_n--;
        ms_fifo_levels(p, t);
    } else {
        w = p->mcspi.ch[x].tx;
        p->mcspi.ch[x].txf = false;
        ms_status(p, (uint16_t)(1u << (4 * x)));    /* TXx_EMPTY */
        if (confl & 0x4000) dma_event(p, 0, ms_dma_wr[x], t);
    }
    p->mcspi.ch[x].eot = false;
    uint64_t n = (uint64_t)wl + ((confu >> 7) & 1);     /* SBE: the start bit */
    if (!(p->io[MS_MODULCTRLL] & 1)) {                  /* automatic chip select */
        n += 2 * (uint64_t)((confu >> 9) & 3) + 1;      /* TCS + 0.5 before and after */
        ms_cs(p, x, true);
    }
    if (p->mcspi.ch[x].first) {
        int d = (p->io[MS_MODULCTRLL] >> 4) & 7;
        if (d) n += 2u << (d > 4 ? 4 : d);              /* INITDLY 4 .. 32 clocks */
        p->mcspi.ch[x].first = false;
    }
    p->mcspi.busy = true;
    p->mcspi.held = false;
    p->mcspi.cur = x;
    p->mcspi.rr = x;
    p->mcspi.sh = w & ms_mask(wl);
    p->mcspi.end_at = t + n * ms_bit_cycles(p, x);
}

C55_FAST static bool ms_rx_put(C55Periph *p, int x, uint32_t w, uint64_t t)
{
    if (ms_ffr(p, x)) {
        if (p->mcspi.frx_n >= ms_fcap(p)) return false;
        p->mcspi.frx[(p->mcspi.frx_r + p->mcspi.frx_n) & 127] = w;
        p->mcspi.frx_n++;
        ms_fifo_levels(p, t);
        return true;
    }
    if (p->mcspi.ch[x].rxf) return false;
    p->mcspi.ch[x].rx = w;
    p->mcspi.ch[x].rxf = true;
    ms_status(p, (uint16_t)(4u << (4 * x)));        /* RXx_FULL */
    if (p->io[ms_reg(x, MS_CONFL)] & 0x8000) dma_event(p, 0, ms_dma_rd[x], t);
    return true;
}

/* end of a word (both modes): EOT, the FIFO word count */
C55_FAST static void ms_word_done(C55Periph *p, int x, uint64_t t)
{
    p->mcspi.ch[x].eot = true;
    p->mcspi.busy = false;
    p->mcspi.end_at = UINT64_MAX;
    p->mcspi_words++;
    if (p->mcspi.fch == x && p->io[MS_XFERLEVELU] && ++p->mcspi.wdone >= p->io[MS_XFERLEVELU] &&
        !p->mcspi.eow) {
        p->mcspi.eow = true;
        p->io[MS_IRQSTATUSU] |= 0x0002;             /* EOW */
    }
    (void)t;
}

C55_FAST static void ms_finish(C55Periph *p, uint64_t t)
{
    int x = p->mcspi.cur, wl = ms_wl(p, x);
    uint16_t confu = p->io[ms_reg(x, MS_CONFU)];
    uint32_t mosi = p->mcspi.sh, miso = 0xFFFFFFFFu;
    if (p->host.mcspi_xfer) miso = p->host.mcspi_xfer(p->host.opaque, x, wl, mosi);
    bool own = (confu & 0x0004) ? !(confu & 0x0002) : !(confu & 0x0001);
    if (own) miso = mosi;                           /* the input line is our own output [G] */
    miso &= ms_mask(wl);
    if (!(p->io[MS_MODULCTRLL] & 1)) ms_cs(p, x, false);
    if (ms_trm(p, x) == 2) {
        if (!ms_ffr(p, x)) {                        /* transmit-only: overwritten, no event */
            p->mcspi.ch[x].rx = miso;
            p->mcspi.ch[x].rxf = true;
        }
    } else if (!ms_rx_put(p, x, miso, t)) {
        p->mcspi.held = true;                       /* turbo: waits in the shift register */
        p->mcspi.held_rx = miso;
        p->mcspi.end_at = UINT64_MAX;
        return;
    }
    ms_word_done(p, x, t);
    mcspi_try_start(p, t, true);
}

C55_FAST static void mcspi_try_start(C55Periph *p, uint64_t t, bool at_end)
{
    if (!p->mcspi.busy && !ms_slave(p) && !GATED(p, CG_MSOP)) {
        for (int k = 1; k <= 3; k++) {
            int x = (p->mcspi.rr + k) % 3;
            bool under;
            if (ms_eligible(p, x, &under)) {
                ms_start(p, x, t);
                break;
            }
            if (under && at_end) ms_status(p, (uint16_t)(2u << (4 * x)));   /* TXx_UNDERFLOW */
        }
    }
    mcspi_irq_update(p);
}

C55_FAST static void mcspi_advance(C55Periph *p, uint64_t now)
{
    for (int g = 0; g < 256 && p->mcspi.busy && !p->mcspi.held && p->mcspi.end_at <= now; g++) {
        ms_finish(p, p->mcspi.end_at);
    }
}

/* one word clocked by the external master (slave mode): returns the word shifted out */
C55_FAST uint32_t c55p_mcspi_slave_xfer(C55Periph *p, uint32_t mosi)
{
    c55p_advance(p);
    if (GATED(p, CG_MSOP)) {
        if (ms_slave(p) && (p->io[MS_SYSCONFIGL] & 0x0004) && (p->io[MS_WAKEUPENL] & 1)) {
            p->io[R_MSIAFR] |= 2;                   /* MSWAKEUPFLAG */
            if (p->io[R_MSIAER] & 2) c55_core_irq(p->cpu, 9);
        }
        return 0xFFFFFFFFu;
    }
    if (!ms_slave(p) || !ms_en(p, 0) || (p->mcspi.eow && p->mcspi.fch == 0)) {
        return 0xFFFFFFFFu;                         /* not a slave / channel disabled / halted */
    }
    uint64_t t = pnow(p);
    int wl = ms_wl(p, 0);
    uint32_t mask = ms_mask(wl), miso;
    int trm = ms_trm(p, 0);
    uint16_t confl = p->io[MS_CH0CONFL];
    /* TX: the register (FIFO) is always loaded into the shift register (9.4.2.2-4) */
    if (ms_ffw(p, 0)) {
        if (p->mcspi.ftx_n) {
            miso = p->mcspi.ftx[p->mcspi.ftx_r] & mask;
            p->mcspi.ftx_r = (p->mcspi.ftx_r + 1) & 127;
            p->mcspi.ftx_n--;
        } else {
            miso = p->mcspi.last_tx;
            if (p->mcspi.ch[0].loaded) ms_status(p, 0x0002);    /* TX0_UNDERFLOW */
        }
        ms_fifo_levels(p, t);
    } else {
        if (p->mcspi.ch[0].txf) {
            miso = p->mcspi.ch[0].tx & mask;
            p->mcspi.ch[0].txf = false;
        } else {
            miso = p->mcspi.last_tx;                /* underflow: the shift register repeats [G] */
            if (p->mcspi.ch[0].loaded) ms_status(p, 0x0002);
        }
        ms_status(p, 0x0001);                       /* TX0_EMPTY */
        if ((confl & 0x4000) && trm != 1) dma_event(p, 0, 4, t);
    }
    p->mcspi.last_tx = miso;
    if (trm != 2) {
        uint32_t v = mosi & mask;
        if (ms_ffr(p, 0)) {
            if (p->mcspi.frx_n >= ms_fcap(p)) {
                ms_status(p, 0x0008);               /* RX0_OVERFLOW: data corrupted */
                p->mcspi.frx[(p->mcspi.frx_r + p->mcspi.frx_n - 1) & 127] = v;
            } else {
                p->mcspi.frx[(p->mcspi.frx_r + p->mcspi.frx_n) & 127] = v;
                p->mcspi.frx_n++;
            }
            ms_fifo_levels(p, t);
        } else {
            if (p->mcspi.ch[0].rxf) ms_status(p, 0x0008);       /* RX0_OVERFLOW */
            p->mcspi.ch[0].rx = v;
            p->mcspi.ch[0].rxf = true;
            ms_status(p, 0x0004);                   /* RX0_FULL */
            if (confl & 0x8000) dma_event(p, 0, 3, t);
        }
    }
    ms_word_done(p, 0, t);
    mcspi_irq_update(p);
    return miso;
}

C55_FAST static uint16_t ms_stat(C55Periph *p, int x)
{
    uint16_t s = p->mcspi.ch[x].eot ? 0x0004 : 0;
    int cap = ms_fcap(p);
    if (ms_ffw(p, x)) {
        if (p->mcspi.ftx_n < cap) s |= 0x0002;
        if (p->mcspi.ftx_n == 0) s |= 0x0008;       /* TXFFE */
        if (p->mcspi.ftx_n >= cap) s |= 0x0010;     /* TXFFF */
    } else if (ms_en(p, x) && !p->mcspi.ch[x].txf) {
        s |= 0x0002;                                /* TXS [G: 0 while disabled, the reset value] */
    }
    if (ms_ffr(p, x)) {
        if (p->mcspi.frx_n) s |= 0x0001;
        if (p->mcspi.frx_n == 0) s |= 0x0020;       /* RXFFE */
        if (p->mcspi.frx_n >= cap) s |= 0x0040;     /* RXFFF */
    } else if (p->mcspi.ch[x].rxf) {
        s |= 0x0001;
    }
    return s;
}

/* channel of a TX / RX data address: CHxTX/RX, or DAFTX/DAFRX with FDAA (-1: none) */
C55_FAST static int ms_daf_ch(C55Periph *p)
{
    return (p->io[MS_MODULCTRLL] & 0x0100) ? p->mcspi.fch : -1;
}

C55_FAST static uint16_t mcspi_read(C55Periph *p, uint16_t a)
{
    int x = -1, off = 0;
    if (a >= MS_CH0CONFL && a < MS_CH0CONFL + 3 * 0x14) {
        x = (a - MS_CH0CONFL) / 0x14;
        off = (a - MS_CH0CONFL) % 0x14;
    } else if (a == MS_DAFRXL || a == MS_DAFRXU) {
        x = ms_daf_ch(p);
        if (x < 0) return 0;
        off = a == MS_DAFRXL ? MS_RXL : MS_RXU;
    }
    if (x >= 0) {
        switch (off) {
        case MS_STATL:
            return ms_stat(p, x);
        case MS_RXL: case MS_RXU: {
            if (ms_slave(p) && x != 0) return 0;    /* slave: channel 0 only (9.4.2.1) */
            bool last = (off == MS_RXU) == (ms_wl(p, x) > 16);
            uint32_t w = last ? ms_rx_take(p, x, pnow(p)) : ms_rx_peek(p, x);
            return (uint16_t)(off == MS_RXU ? w >> 16 : w);
        }
        case MS_TXL: case MS_TXU: case MS_CONFL: case MS_CONFU: case MS_CTRLL:
            return p->io[a];
        default:
            return 0;                               /* reserved */
        }
    }
    switch (a) {
    case MS_REVISIONL: return 0x002B;
    case MS_SYSCONFIGL: return p->io[a] & ~0x0002;  /* SOFTRESET reads 0 */
    case MS_SYSSTATUSL: return 0x0001;              /* RESETDONE */
    default: return p->io[a];
    }
}

C55_FAST static void mcspi_write(C55Periph *p, uint16_t a, uint16_t v)
{
    uint64_t t = pnow(p);
    int x = -1, off = 0;
    if (a >= MS_CH0CONFL && a < MS_CH0CONFL + 3 * 0x14) {
        x = (a - MS_CH0CONFL) / 0x14;
        off = (a - MS_CH0CONFL) % 0x14;
    } else if (a == MS_DAFTXL || a == MS_DAFTXU) {
        p->io[a] = v;
        x = ms_daf_ch(p);
        if (x < 0) return;
        off = a == MS_DAFTXL ? MS_TXL : MS_TXU;
        a = ms_reg(x, off);
    }
    if (x >= 0) {
        uint16_t old = p->io[a];
        switch (off) {
        case MS_CONFL:
            p->io[a] = v;
            return;
        case MS_CONFU:
            p->io[a] = v & 0x3FFF;
            if ((old ^ v) & 0x1800) ms_fifo_reset(p);  /* FIFO configuration changed (9.4.3) */
            ms_manual_cs(p);
            mcspi_try_start(p, t, false);
            return;
        case MS_CTRLL:
            p->io[a] = v & 0xFF01;
            if ((v & 1) && !(old & 1)) {
                if (ms_slave(p) && x != 0) return;  /* no effect (9.4.2.1) */
                p->mcspi.ch[x].loaded = false;
                p->mcspi.ch[x].first = true;
                if (p->mcspi.fch == x) ms_fifo_reset(p);
                if (!(ms_trm(p, x) == 1 && !ms_slave(p))) {     /* TXx_EMPTY on enable */
                    if (ms_ffw(p, x)) {
                        ms_fifo_levels(p, t);
                    } else if (!p->mcspi.ch[x].txf) {
                        ms_status(p, (uint16_t)(1u << (4 * x)));
                        if (p->io[ms_reg(x, MS_CONFL)] & 0x4000) dma_event(p, 0, ms_dma_wr[x], t);
                    }
                }
                ms_manual_cs(p);
            }
            mcspi_try_start(p, t, false);
            return;
        case MS_TXL: case MS_TXU: {
            p->io[a] = v;
            if ((off == MS_TXU) == (ms_wl(p, x) > 16)) {
                uint32_t w = ((uint32_t)p->io[ms_reg(x, MS_TXU)] << 16) | p->io[ms_reg(x, MS_TXL)];
                ms_tx_commit(p, x, w & ms_mask(ms_wl(p, x)), t);
            }
            return;
        }
        default:
            return;                                 /* STAT, RX: read-only; reserved */
        }
    }
    switch (a) {
    case MS_SYSCONFIGL:
        if (v & 0x0002) {                           /* SOFTRESET */
            mcspi_reset(p, true);
            return;
        }
        p->io[a] = v & 0x031D;
        return;
    case MS_REVISIONL: case MS_SYSSTATUSL:
        return;
    case MS_IRQSTATUSL: case MS_IRQSTATUSU:
        p->io[a] &= (uint16_t)~v;                   /* write 1 to clear */
        mcspi_irq_update(p);
        return;
    case MS_IRQENABLEL:
        p->io[a] = v & 0x777F;
        mcspi_irq_update(p);
        return;
    case MS_IRQENABLEU:
        p->io[a] = v & 0x0002;
        mcspi_irq_update(p);
        return;
    case MS_WAKEUPENL:
        p->io[a] = v & 1;
        return;
    case MS_MODULCTRLL:
        p->io[a] = v & 0x01F5;
        ms_manual_cs(p);
        mcspi_try_start(p, t, false);
        return;
    case MS_XFERLEVELL:
        p->io[a] = v;
        ms_fifo_levels(p, t);
        mcspi_irq_update(p);
        return;
    case MS_XFERLEVELU:
        p->io[a] = v;
        p->mcspi.wdone = 0;                         /* WCNT reloaded: the channel goes on */
        p->mcspi.eow = false;
        mcspi_try_start(p, t, false);
        return;
    default:
        p->io[a] = v;
        return;
    }
}

/* ---------------------------------------------------------------------------------------
 * DMA controllers 0-3 ([TRM] 3; system registers [TRM] 1.7.4)
 *  - Channel m of controller n: DMACHmSSAL/U, DSAL/U, TCRL (LENGTH, bytes), TCRU at
 *    0C00h + 100h n + 20h m + 0..5 (Tables 3-5..3-8). Event sources DMAnCESR1/2 (1C1Ah/1Bh,
 *    1C1Ch/1Dh, 1C36h/37h, 1C38h/39h; Table 1-68), DMAIFR 1C30h / DMAIER 1C31h (1.7.4.2.1).
 *  - Byte addresses (Table 3-1, 3.2.4): DARAM = CPU byte address + 01 0000h, SARAM = CPU byte
 *    address + 08 0000h; I/O windows per controller (DMA0: I2S0, McSPI, MMC/SD0/1; DMA1: UART,
 *    I2S2; DMA2: I2C, I2S3, SAR; DMA3: McBSP, EMIF) at DMA byte address = CPU I/O word address.
 *    Other addresses: nothing is accessed (reads 0) [G]. EMIF / McBSP: not on this board.
 *  - A transfer element is a double word (3.2.6). Memory holds it MSW first (the I2S example,
 *    [TRM] 7.2.8.3 Figure 7-11: Data 1 lands at the lower word address), the 32-bit I/O
 *    registers LSW first (I2S Data 0 = offset 0, Data 1 = offset 1), so the 32-bit value is
 *    kept: mem[w] = io[B + 1], mem[w + 1] = io[B]. The UART takes each double word as one
 *    character (Table 3-3 note): one access to RBR/THR (bits 7-0) [G: which half].
 *  - Each service moves 2^BURSTMODE double words (3.2.6; > 16 reserved, taken as 16 [G]);
 *    SRC/DSTAMODE 0 = +4 per double word, 2 = constant (3.2.5, Table 3-14; 1/3 reserved: as 0
 *    [G]); the address registers follow the transfer (3.4.1 "the channel updates the source
 *    start address registers every time it is serviced"). A service takes 2N + 6 SYSCLK
 *    cycles from memory, 2N + 4 from a peripheral, N = words (3.2.11 minimum latency; no bus
 *    contention modelled); the data moves at its start [G], the channel is busy until its
 *    end, and a synchronization event while busy is dropped (3.2.7 "not buffered").
 *  - SYNCMODE = 0: services back to back from EN = 1 (3.2.7); SYNCMODE = 1: one service per
 *    CHmEVT event (Table 1-68; I2S [TRM] 7.2.11 regardless of I2SINTMASK, UART 15.2.10, I2C
 *    6.2.14, SAR, timers, McSPI ch0 with DMAR/DMAW).
 *  - STATUS (3.2.10): set by a nonzero LENGTH write and by a TCRU write with LENGTH != 0,
 *    cleared when the block is done or LENGTH = 0 is written. Block done: EN = 0 unless
 *    AUTORLD (3.2.8: addresses and length reloaded, the channel runs again); Ping-Pong
 *    (3.2.9): an interrupt after each half, LAST_XFER = 0 after the ping, 1 after the pong.
 *  - Interrupt (3.2.10, 3.2.14): at a block (or half) end with INTEN (Table 3-14) and the
 *    DMAIER bit: DMAIFR bit set (write 1 to clear) and CPU interrupt DMA (8, Table 1-35);
 *    without the DMAIER bit "the status bit is not affected".
 *  Round-robin arbitration between a controller's channels and PCGCR DMAnCG / MPORT idle: see
 *  dma_pick and the clock gating section. Not modelled: the CPU's priority on shared memory
 *  banks and the switched central resource between controllers (3.2.11).
 * ------------------------------------------------------------------------------------- */
#define R_DMAIFR    0x1C30
#define R_DMAIER    0x1C31
static const uint16_t dma_cesr[4] = { 0x1C1A, 0x1C1C, 0x1C36, 0x1C38 };
static inline uint16_t dma_reg(int n, int m) { return (uint16_t)(0x0C00 + 0x100 * n + 0x20 * m); }
enum { DMA_SSAL = 0, DMA_SSAU = 1, DMA_DSAL = 2, DMA_DSAU = 3, DMA_TCRL = 4, DMA_TCRU = 5 };

/* DMA byte address -> 1: memory word, 2: I/O word, 3: UART character, 0: nothing */
C55_FAST static int dma_map(int n, uint32_t b, uint32_t *a)
{
    if (b >= 0x100C0 && b < 0x20000) { *a = ((b - 0x10000) >> 1) & ~1u; return 1; }     /* DARAM */
    if (b >= 0x90000 && b < 0xD0000) { *a = ((b - 0x80000) >> 1) & ~1u; return 1; }     /* SARAM */
    static const struct { uint16_t lo, hi; uint8_t ctrl; } win[] = {
        { 0x2800, 0x2900, 0 }, { 0x3400, 0x3800, 0 }, { 0x3A00, 0x3C00, 0 },          /* I2S0 McSPI MMC */
        { 0x1B00, 0x1C00, 1 }, { 0x2A00, 0x2B00, 1 },                                  /* UART I2S2 */
        { 0x1A00, 0x1B00, 2 }, { 0x2B00, 0x2C00, 2 }, { 0x7000, 0x7100, 2 },          /* I2C I2S3 SAR */
    };
    for (unsigned i = 0; i < sizeof(win) / sizeof(win[0]); i++) {
        if (win[i].ctrl == n && b >= win[i].lo && b < win[i].hi) {
            *a = b;
            return b >= 0x1B00 && b < 0x1C00 ? 3 : 2;
        }
    }
    return 0;
}

C55_FAST static uint32_t dma_rd32(C55Periph *p, int n, uint32_t b)
{
    uint32_t a;
    switch (dma_map(n, b, &a)) {
    case 1: return ((uint32_t)c55_dread(p->cpu, a) << 16) | c55_dread(p->cpu, a + 1);
    case 2: { uint16_t lo = c55p_read(p, (uint16_t)a); return ((uint32_t)c55p_read(p, (uint16_t)(a + 1)) << 16) | lo; }
    case 3: return c55p_read(p, (uint16_t)a) & 0xFF;
    default: return 0;
    }
}

C55_FAST static void dma_wr32(C55Periph *p, int n, uint32_t b, uint32_t v)
{
    uint32_t a;
    switch (dma_map(n, b, &a)) {
    case 1: c55_dwrite(p->cpu, a, (uint16_t)(v >> 16)); c55_dwrite(p->cpu, a + 1, (uint16_t)v); break;
    case 2: c55p_write(p, (uint16_t)a, (uint16_t)v); c55p_write(p, (uint16_t)(a + 1), (uint16_t)(v >> 16)); break;
    case 3: c55p_write(p, (uint16_t)a, (uint16_t)(v & 0xFF)); break;
    default: break;
    }
}

C55_FAST static void dma_update_any(C55Periph *p)
{
    bool any = false;
    for (int n = 0; n < 4; n++)
        for (int m = 0; m < 4; m++)
            any |= p->dma[n][m].run || p->dma[n][m].end_at != UINT64_MAX;
    p->dma_any = any;
}

C55_FAST static void dma_start(C55Periph *p, int n, int m, uint64_t t)
{
    C55DmaCh *c = &p->dma[n][m];
    uint16_t r = dma_reg(n, m);
    c->src = c->ssa0 = ((uint32_t)p->io[r + DMA_SSAU] << 16) | p->io[r + DMA_SSAL];
    c->dst = c->dsa0 = ((uint32_t)p->io[r + DMA_DSAU] << 16) | p->io[r + DMA_DSAL];
    c->done = 0;
    c->run = true;
    c->busy_until = t;
    c->end_at = UINT64_MAX;
    c->pend = !(p->io[r + DMA_TCRU] & 0x0004);          /* SYNCMODE = 0: runs at once */
    c->next_at = t;
}

/* one service of channel (n, m) at cycle t (the controller is free then) */
C55_FAST static void dma_burst(C55Periph *p, int n, int m, uint64_t t)
{
    C55DmaCh *c = &p->dma[n][m];
    p->dma_rr[n] = m;
    uint16_t r = dma_reg(n, m), tcru = p->io[r + DMA_TCRU];
    uint32_t len = p->io[r + DMA_TCRL] & ~3u;
    int bm = (tcru >> 3) & 7;
    uint32_t ndw = 1u << (bm > 4 ? 4 : bm);
    bool sfix = ((tcru >> 6) & 3) == 2, dfix = ((tcru >> 8) & 3) == 2;
    bool pp = tcru & 1;
    uint32_t stop = (pp && c->done < len / 2) ? len / 2 : len;   /* ping half first */
    uint32_t k = 0, srcb = c->src;
    c->pend = false;
    for (; k < ndw && c->done < stop; k++) {
        dma_wr32(p, n, c->dst, dma_rd32(p, n, c->src));
        if (!sfix) c->src += 4;
        if (!dfix) c->dst += 4;
        c->done += 4;
    }
    p->io[r + DMA_SSAL] = (uint16_t)c->src; p->io[r + DMA_SSAU] = (uint16_t)(c->src >> 16);
    p->io[r + DMA_DSAL] = (uint16_t)c->dst; p->io[r + DMA_DSAU] = (uint16_t)(c->dst >> 16);
    uint32_t dummy;
    uint64_t cost = 2 * (2 * (uint64_t)k) + (dma_map(n, srcb, &dummy) == 1 ? 6 : 4);
    c->busy_until = t + cost;
    p->dma_ctl_busy[n] = t + cost;                       /* one channel at a time (3.1.3) */
    c->bursts++;
    if (c->done >= stop) {
        c->end_at = t + cost;
        c->end_kind = c->done >= len ? 2 : 1;
    } else if (!(tcru & 0x0004)) {
        c->pend = true;                                  /* free running: next service */
        c->next_at = t + cost;
    }
}

C55_FAST static void dma_irq(C55Periph *p, int n, int m)
{
    uint16_t bit = (uint16_t)(1u << (4 * n + m));
    if ((p->io[dma_reg(n, m) + DMA_TCRU] & 0x2000) && (p->io[R_DMAIER] & bit)) {
        p->io[R_DMAIFR] |= bit;
        c55_core_irq(p->cpu, 8);
    }
}

C55_FAST static void dma_end(C55Periph *p, int n, int m, uint64_t t)
{
    C55DmaCh *c = &p->dma[n][m];
    uint16_t r = dma_reg(n, m), tcru = p->io[r + DMA_TCRU];
    c->end_at = UINT64_MAX;
    if (c->end_kind == 1) {                              /* ping buffer full */
        p->io[r + DMA_TCRU] &= ~0x0002;                  /* LAST_XFER = 0 */
        dma_irq(p, n, m);
        if (!(tcru & 0x0004)) { c->pend = true; c->next_at = t; }
        return;
    }
    if (tcru & 1) p->io[r + DMA_TCRU] |= 0x0002;         /* pong done: LAST_XFER = 1 */
    p->io[r + DMA_TCRU] &= ~0x4000;                      /* STATUS = 0 */
    dma_irq(p, n, m);
    if (tcru & 0x1000) {                                 /* AUTORLD (3.2.8) */
        c->src = c->ssa0; c->dst = c->dsa0; c->done = 0;
        p->io[r + DMA_SSAL] = (uint16_t)c->src; p->io[r + DMA_SSAU] = (uint16_t)(c->src >> 16);
        p->io[r + DMA_DSAL] = (uint16_t)c->dst; p->io[r + DMA_DSAU] = (uint16_t)(c->dst >> 16);
        p->io[r + DMA_TCRU] |= 0x4000;
        if (!(tcru & 0x0004)) { c->pend = true; c->next_at = t; }
        return;
    }
    p->io[r + DMA_TCRU] &= ~0x8000;                      /* EN = 0 */
    c->run = false;
    c->pend = false;
}

/* synchronization event code evt (Table 1-68) of controller n (n < 0: all four) at cycle t */
C55_FAST static void dma_event(C55Periph *p, int n, int evt, uint64_t t)
{
    if (!p->dma_any) return;
    for (int k = n < 0 ? 0 : n; k <= (n < 0 ? 3 : n); k++) {
        if (GATED(p, cg_dma[k])) continue;              /* controller clock stopped: not seen [G] */
        for (int m = 0; m < 4; m++) {
            C55DmaCh *c = &p->dma[k][m];
            uint16_t tcru = p->io[dma_reg(k, m) + DMA_TCRU];
            int sel = (p->io[dma_cesr[k] + (m >> 1)] >> (8 * (m & 1))) & 0xF;
            if (!c->run || !(tcru & 0x0004) || sel != evt) continue;
            if (c->pend || t < c->busy_until || c->end_at != UINT64_MAX) { c->dropped++; continue; }
            c->pend = true;
            c->next_at = t;
        }
    }
    schedule(p);
}

C55_FAST static void dma_write(C55Periph *p, uint16_t a, uint16_t v)
{
    int n = (a - 0x0C00) >> 8, m = (a >> 5) & 7, off = a & 0x1F;
    if (m > 3 || off > 5) { p->io[a] = v; return; }
    uint16_t r = dma_reg(n, m);
    C55DmaCh *c = &p->dma[n][m];
    if (off == DMA_TCRL) {
        p->io[a] = v;
        if (v) p->io[r + DMA_TCRU] |= 0x4000; else p->io[r + DMA_TCRU] &= ~0x4000;
        return;
    }
    if (off != DMA_TCRU) { p->io[a] = v; return; }
    uint16_t old = p->io[a];
    uint16_t nv = (uint16_t)((v & 0xB3FD) | (old & 0x0002));     /* LAST_XFER, STATUS: hardware */
    if (p->io[r + DMA_TCRL]) nv |= 0x4000; else nv &= ~0x4000;
    p->io[a] = nv;
    if ((nv & 0x8000) && !(old & 0x8000)) {
        dma_start(p, n, m, p->cpu->cycles);
    } else if (!(nv & 0x8000)) {
        c->run = false;                                  /* the burst in progress completes */
        c->pend = false;
        c->end_at = UINT64_MAX;
    }
    dma_update_any(p);
}

/* Arbitration ([TRM] 3.1.3, 3.2.6, 3.2.11): a controller services one channel at a time (its
 * FIFO is shared by the four channels) and picks among the channels with a pending request in
 * round-robin order after the last one serviced; a burst starts when the controller is free.
 * The four controllers run in parallel [G: the switched central resource's arbitration between
 * controllers, and the CPU's priority on a shared memory bank, are not modelled]. A channel
 * whose burst touches SARAM / DARAM waits while MPORT is idled (ISTR.MPORTIS, Table 1-22) [G].
 * Returns the start cycle of the next burst of controller n (UINT64_MAX none) and its channel. */
C55_FAST static bool dma_mem(int n, uint32_t b)
{
    uint32_t a;
    return dma_map(n, b, &a) == 1;
}

C55_FAST static uint64_t dma_pick(const C55Periph *p, int n, int *mo)
{
    uint64_t bs = UINT64_MAX;
    bool mport_off = (p->io[R_ISTR] & 0x0080) != 0;
    for (int k = 1; k <= 4; k++) {
        int m = (p->dma_rr[n] + k) & 3;
        const C55DmaCh *c = &p->dma[n][m];
        if (!c->run || !c->pend) continue;
        if (mport_off && (dma_mem(n, c->src) || dma_mem(n, c->dst))) continue;
        uint64_t s = c->next_at > p->dma_ctl_busy[n] ? c->next_at : p->dma_ctl_busy[n];
        if (s < bs) { bs = s; *mo = m; }
    }
    return bs;
}

C55_FAST static void dma_advance(C55Periph *p, uint64_t now)
{
    for (int guard = 0; guard < 100000; guard++) {
        uint64_t best = UINT64_MAX;
        int bn = -1, bm = -1, kind = 0;
        for (int n = 0; n < 4; n++) {
            if (GATED(p, cg_dma[n])) continue;
            for (int m = 0; m < 4; m++) {
                C55DmaCh *c = &p->dma[n][m];
                if (c->end_at <= now && c->end_at < best) { best = c->end_at; bn = n; bm = m; kind = 2; }
            }
            int m = -1;
            uint64_t s = dma_pick(p, n, &m);
            if (s <= now && s < best) { best = s; bn = n; bm = m; kind = 1; }
        }
        if (bn < 0) break;
        if (kind == 2) dma_end(p, bn, bm, best);
        else dma_burst(p, bn, bm, best);
    }
    dma_update_any(p);
}

C55_FAST static uint64_t dma_next(const C55Periph *p)
{
    uint64_t t = UINT64_MAX;
    if (!p->dma_any) return t;
    for (int n = 0; n < 4; n++) {
        if (GATED(p, cg_dma[n])) continue;
        for (int m = 0; m < 4; m++) {
            if (p->dma[n][m].end_at < t) t = p->dma[n][m].end_at;
        }
        int m;
        uint64_t s = dma_pick(p, n, &m);
        if (s < t) t = s;
    }
    return t;
}

/* controller n's clock ran again after dt stopped cycles: its times move with it */
C55_FAST static void dma_shift(C55Periph *p, int n, uint64_t dt)
{
    for (int m = 0; m < 4; m++) {
        C55DmaCh *c = &p->dma[n][m];
        c->next_at += dt;
        c->busy_until += dt;
        if (c->end_at != UINT64_MAX) c->end_at += dt;
    }
    p->dma_ctl_busy[n] += dt;
}

C55_FAST static void dma_reset(C55Periph *p)
{
    for (int n = 0; n < 4; n++) {
        for (int m = 0; m < 6 * 4; m++) p->io[0x0C00 + 0x100 * n + 0x20 * (m / 6) + m % 6] = 0;
        for (int m = 0; m < 4; m++) {
            memset(&p->dma[n][m], 0, sizeof(C55DmaCh));
            p->dma[n][m].end_at = UINT64_MAX;
        }
        p->dma_ctl_busy[n] = 0;
        p->dma_rr[n] = 3;                               /* channel 0 first after a reset [G] */
    }
    p->dma_any = false;
}

/* ---------------------------------------------------------------------------------------
 * UART ([TRM] 15). 16-byte TX / RX FIFOs (FCR.FIFOEN) or one-character THR / RBR.
 *  - Bit clock: SYSCLK / (16 x divisor), divisor = DLH:DLL (15.2.1); divisor 0: the baud clock
 *    does not run, nothing is shifted (15.2.6.1). A character is 1 start + 5..8 data + parity
 *    (PEN) + 1 or 2 stop bits (LCR STB; 1.5 for 5-bit words) [LCR, Table 15-13].
 *  - TX: THR -> TX FIFO -> TSR when the shifter is idle; THRE = THR / FIFO empty, TEMT = THRE
 *    and TSR empty (LSR, Table 15-15). MCR.LOOP connects TX to RX inside the module (15.2.5.5),
 *    else the character goes to the host (the pin).
 *  - RX: DR while data is in RBR / the FIFO; a character with the FIFO full (or RBR unread)
 *    is an overrun (OE; the new character is lost in FIFO mode, overwrites RBR otherwise).
 *    Table 15-15: an LSR read clears OE; BI / FE / PE belong to the character at the top of the
 *    FIFO (in RBR) and change when it is read; RXFIFOE = an error character in the FIFO (RBR).
 *    No parity / framing errors arise (the sources are the loopback and a clean host).
 *  - Break (LCR.BC, Table 15-13; LSR.BI): BC holds TX low; characters shifted out meanwhile do
 *    not reach the line [G]. The receiver takes a break (host c55p_uart_rx_break, or BC in
 *    loopback one character time after it is set) as a 00h character with BI [G: no FE; one
 *    character per break].
 *  - Autoflow (15.2.5.4, MCR AFE / RTS, Table 15-14): with AFE the transmitter starts the next
 *    character only while CTS is active (pin from the host, c55p_uart_cts; in loopback the
 *    module's own RTS [G: as a 16550's MCR loop]); with AFE and RTS, RTS goes inactive when the
 *    RX FIFO reaches the trigger level and active again when it is empty (trigger 1 / 4 / 8) or
 *    below the trigger (14). Without AFE the pin follows MCR.RTS [G]. Host callback uart_rts.
 *  - Time-out (FIFO mode, 15.2.5.3.1): data in the FIFO and no character in or out for four
 *    character times of Table 15-5 (n + 3 bits each) -> CTI; cleared by an RBR read or a new
 *    character.
 *  - Interrupts (15.2.9, IIR Table 15-11): RLS (OE..BI with ELSI) > RDA (trigger level in FIFO
 *    mode, DR otherwise, with ERBI) = CTI > THRE (with ETBEI); IIR.IPEND = 0 while one is
 *    pending; reading IIR with THRE as the source clears the THRE request until THRE rises again
 *    [G: 16550 behaviour, the TRM only says "cleared when THR is loaded"]. CPU interrupt
 *    UART (6) on the rising edge of the request. IIR bits 7-6 read 11b with FIFOs [G].
 *  - DMA (15.2.10, FIFO mode only): UTXEVT when the last FIFO byte moved to TSR and when
 *    UTRST goes 1; URXEVT at the trigger level and at a time-out (DMA1 events 5 / 6).
 *  - PWREMU_MGMT: UTRST / URRST hold the transmitter / receiver state machines in reset
 *    (registers kept, 15.2.7.1); after a hardware reset both are 0 (15.2.7.2).
 *  Not modelled: parity / framing errors on the host link, PWREMU_MGMT.FREE (no emulator).
 * ------------------------------------------------------------------------------------- */
#define U_RBR   0x1B00
#define U_IER   0x1B02
#define U_IIR   0x1B04
#define U_LCR   0x1B06
#define U_MCR   0x1B08
#define U_LSR   0x1B0A
#define U_SCR   0x1B0E
#define U_DLL   0x1B10
#define U_DLH   0x1B12
#define U_PWR   0x1B18

C55_FAST static void uart_reset(C55Periph *p)
{
    for (int a = 0x1B00; a < 0x1B20; a++) p->io[a] = 0;
    p->io[U_LSR] = 0x60;                        /* THRE, TEMT (Table 15-15) */
    bool rts = p->uart.rts;
    memset(&p->uart, 0, sizeof(p->uart));
    p->uart.to_at = UINT64_MAX;
    p->uart.tsr_end = UINT64_MAX;
    p->uart.brk_at = UINT64_MAX;
    if (rts && p->host.uart_rts) p->host.uart_rts(p->host.opaque, false);   /* MCR = 0 */
}

static inline bool uart_fifo(C55Periph *p) { return p->uart.fcr & 1; }
static void uart_kick(C55Periph *p, uint64_t t);
static int uart_trig(C55Periph *p);

/* CTS seen by the transmitter: the pin, or the module's own RTS in loopback [G] */
C55_FAST static bool uart_cts(C55Periph *p)
{
    return (p->io[U_MCR] & 0x10) ? p->uart.rts : p->uart_cts_pin;
}

/* RX error bits of the character at the top of the receiver -> LSR BI / FE / PE, RXFIFOE */
C55_FAST static void uart_lsr_err(C55Periph *p)
{
    uint16_t e = p->uart.rxn ? p->uart.rxe[0] : 0, any = 0;
    for (int i = 0; i < p->uart.rxn; i++) any |= p->uart.rxe[i];
    p->io[U_LSR] = (uint16_t)((p->io[U_LSR] & ~0x009C) | (e & 0x1C) | (any ? 0x80 : 0));
}

/* RTS output (15.2.5.4.1) */
C55_FAST static void uart_rts_update(C55Periph *p, uint64_t t)
{
    uint16_t mcr = p->io[U_MCR];
    bool r;
    if ((mcr & 0x22) == 0x22) {
        int trig = uart_trig(p);
        if (p->uart.rxn >= trig) p->uart.rts_off = true;
        else if (p->uart.rts_off && (trig == 14 ? p->uart.rxn < trig : p->uart.rxn == 0)) {
            p->uart.rts_off = false;
        }
        r = !p->uart.rts_off;
    } else {
        p->uart.rts_off = false;
        r = (mcr & 0x02) != 0;
    }
    if (r == p->uart.rts) return;
    p->uart.rts = r;
    if (mcr & 0x10) {
        if (r) uart_kick(p, t);                     /* loopback: CTS follows */
    } else if (p->host.uart_rts) {
        p->host.uart_rts(p->host.opaque, r);
    }
}

/* character time in half bits (frame on the line) and the cycles per half bit */
C55_FAST static uint64_t uart_halfbit(C55Periph *p)
{
    uint32_t div = ((uint32_t)(p->io[U_DLH] & 0xFF) << 8) | (p->io[U_DLL] & 0xFF);
    return (uint64_t)div * 8;                   /* 16 BCLK per bit, BCLK = SYSCLK / div */
}

C55_FAST static uint64_t uart_char_cyc(C55Periph *p)
{
    uint16_t lcr = p->io[U_LCR];
    int n = 5 + (lcr & 3);
    int half = 2 * (1 + n + ((lcr >> 3) & 1)) + ((lcr & 4) ? (n == 5 ? 3 : 4) : 2);
    return (uint64_t)half * uart_halfbit(p);
}

C55_FAST static int uart_trig(C55Periph *p)
{
    static const int lv[4] = { 1, 4, 8, 14 };
    return uart_fifo(p) ? lv[(p->uart.fcr >> 6) & 3] : 1;
}

C55_FAST static int uart_intid(C55Periph *p)
{
    uint16_t ier = p->io[U_IER];
    if ((ier & 4) && (p->io[U_LSR] & 0x1E)) return 3;
    if ((ier & 1) && p->uart.rxn >= uart_trig(p)) return 2;
    if ((ier & 1) && p->uart.cti) return 6;
    if ((ier & 2) && (p->io[U_LSR] & 0x20) && !p->uart.thre_ack) return 1;
    return 0;
}

C55_FAST static void uart_irq_update(C55Periph *p)
{
    bool line = uart_intid(p) != 0;
    if (line && !p->uart.line) c55_core_irq(p->cpu, 6);
    p->uart.line = line;
}

/* one character received; err = its LSR error bits (BI 10h) */
C55_FAST static void uart_rx_char(C55Periph *p, uint8_t ch, uint8_t err, uint64_t t)
{
    if (!(p->io[U_PWR] & 0x2000)) return;       /* receiver in reset */
    int cap = uart_fifo(p) ? 16 : 1;
    if (p->uart.rxn >= cap) {
        p->io[U_LSR] |= 0x02;                   /* OE */
        if (!uart_fifo(p)) { p->uart.rxf[0] = ch; p->uart.rxe[0] = err; }
    } else {
        p->uart.rxe[p->uart.rxn] = err;
        p->uart.rxf[p->uart.rxn++] = ch;
    }
    uart_lsr_err(p);
    p->uart.rx_chars++;
    p->io[U_LSR] |= 0x01;                       /* DR */
    p->uart.cti = false;
    if (uart_fifo(p)) {
        p->uart.to_at = t + 4 * 2 * (uint64_t)(3 + 5 + (p->io[U_LCR] & 3)) * uart_halfbit(p);
        if (p->uart.rxn == uart_trig(p)) dma_event(p, 1, 6, t);
    }
    uart_rts_update(p, t);
    uart_irq_update(p);
}

C55_FAST static void uart_kick(C55Periph *p, uint64_t t)
{
    if (p->uart.tsr_busy || !p->uart.txn || !(p->io[U_PWR] & 0x4000) || !uart_halfbit(p)) return;
    if ((p->io[U_MCR] & 0x20) && !uart_cts(p)) return;      /* AFE: waits for CTS */
    p->uart.tsr = p->uart.txf[0];
    memmove(p->uart.txf, p->uart.txf + 1, 15);
    p->uart.txn--;
    p->uart.tsr_busy = true;
    p->uart.tsr_end = t + uart_char_cyc(p);
    p->io[U_LSR] &= ~0x40;                      /* TEMT */
    if (!p->uart.txn) {
        p->io[U_LSR] |= 0x20;                   /* THRE */
        p->uart.thre_ack = false;
        if (uart_fifo(p)) dma_event(p, 1, 5, t);
    }
    uart_irq_update(p);
}

C55_FAST static void uart_advance(C55Periph *p, uint64_t now)
{
    for (int g = 0; g < 64 && p->uart.tsr_busy && p->uart.tsr_end <= now; g++) {
        uint64_t t = p->uart.tsr_end;
        uint8_t ch = p->uart.tsr;
        p->uart.tsr_busy = false;
        p->uart.tsr_end = UINT64_MAX;
        p->uart.tx_chars++;
        if (p->io[U_LCR] & 0x40) {
            /* break: the line is held low, the character does not get out [G] */
        } else if (p->io[U_MCR] & 0x10) {
            uart_rx_char(p, ch, 0, t);                               /* LOOP */
        } else if (p->host.uart_tx) {
            p->host.uart_tx(p->host.opaque, ch);
        }
        uart_kick(p, t);
        if (!p->uart.tsr_busy && !p->uart.txn) p->io[U_LSR] |= 0x40;   /* TEMT */
    }
    if (p->uart.brk_at <= now) {                    /* loopback break detected */
        uint64_t t = p->uart.brk_at;
        p->uart.brk_at = UINT64_MAX;
        uart_rx_char(p, 0, 0x10, t);
    }
    if (p->uart.to_at <= now) {
        p->uart.to_at = UINT64_MAX;
        if (p->uart.rxn) {
            p->uart.cti = true;
            dma_event(p, 1, 6, now);
            uart_irq_update(p);
        }
    }
}

C55_FAST static uint16_t uart_read(C55Periph *p, uint16_t a)
{
    bool dlab = p->io[U_LCR] & 0x80;
    switch (a) {
    case U_RBR: {
        if (dlab) return p->io[U_DLL];
        uint8_t v = p->uart.rxn ? p->uart.rxf[0] : (p->uart.fcr & 1 ? 0 : p->uart.rxf[0]);
        if (p->uart.rxn) {
            memmove(p->uart.rxf, p->uart.rxf + 1, 15);
            memmove(p->uart.rxe, p->uart.rxe + 1, 15);
            p->uart.rxn--;
        }
        if (!p->uart.rxn) p->io[U_LSR] &= ~0x01;
        uart_lsr_err(p);                        /* the next character's BI / FE / PE */
        p->uart.cti = false;
        p->uart.to_at = (p->uart.rxn && uart_fifo(p))
            ? pnow(p) + 4 * 2 * (uint64_t)(3 + 5 + (p->io[U_LCR] & 3)) * uart_halfbit(p) : UINT64_MAX;
        uart_rts_update(p, pnow(p));
        uart_irq_update(p);
        return v;
    }
    case U_IER: return dlab ? p->io[U_DLH] : p->io[U_IER];
    case U_IIR: {
        int id = uart_intid(p);
        if (id == 1) p->uart.thre_ack = true;
        uart_irq_update(p);
        return (uint16_t)((uart_fifo(p) ? 0xC0 : 0) | (id ? id << 1 : 1));
    }
    case U_LSR: {
        uint16_t v = p->io[U_LSR];
        p->io[U_LSR] &= ~0x02;                  /* OE: cleared by the read (Table 15-15) */
        uart_irq_update(p);
        return v;
    }
    default: return p->io[a];
    }
}

C55_FAST static void uart_write(C55Periph *p, uint16_t a, uint16_t v)
{
    bool dlab = p->io[U_LCR] & 0x80;
    uint64_t t = pnow(p);
    switch (a) {
    case U_RBR:
        if (dlab) { p->io[U_DLL] = v & 0xFF; return; }
        if (uart_fifo(p) ? p->uart.txn < 16 : true) {
            if (!uart_fifo(p)) p->uart.txn = 0;             /* THR overwritten [G] */
            p->uart.txf[p->uart.txn++] = (uint8_t)v;
        }
        p->io[U_LSR] &= ~0x60;
        uart_kick(p, t);
        uart_irq_update(p);
        return;
    case U_IER:
        if (dlab) { p->io[U_DLH] = v & 0xFF; return; }
        if ((v & 2) && !(p->io[U_IER] & 2)) p->uart.thre_ack = false;
        p->io[U_IER] = v & 7;
        uart_irq_update(p);
        return;
    case U_IIR:                                  /* FCR (Table 15-12) */
        if (!(v & 1)) {
            p->uart.fcr = 0;
            p->uart.rxn = p->uart.txn = 0;
        } else {
            p->uart.fcr = (uint8_t)(v & 0xC9);
            if (v & 2) p->uart.rxn = 0;
            if (v & 4) p->uart.txn = 0;
        }
        if (!p->uart.rxn) { p->io[U_LSR] &= ~0x01; p->uart.cti = false; p->uart.to_at = UINT64_MAX; }
        if (!p->uart.txn) {
            if (!(p->io[U_LSR] & 0x20)) p->uart.thre_ack = false;
            p->io[U_LSR] |= 0x20;
            if (!p->uart.tsr_busy) p->io[U_LSR] |= 0x40;
        }
        uart_lsr_err(p);
        uart_rts_update(p, t);
        uart_irq_update(p);
        return;
    case U_LSR:
        return;                                  /* read-only */
    case U_LCR: {
        uint16_t old = p->io[a];
        p->io[a] = v & 0xFF;
        if ((old ^ v) & 0x40) {                  /* BC changed */
            bool on = (v & 0x40) != 0;
            if (p->io[U_MCR] & 0x10) {
                p->uart.brk_at = (on && uart_halfbit(p)) ? t + uart_char_cyc(p) : UINT64_MAX;
            } else if (p->host.uart_break) {
                p->host.uart_break(p->host.opaque, on);
            }
        }
        return;
    }
    case U_MCR:
        p->io[a] = v & 0x0032;                   /* AFE, LOOP, RTS (Table 15-14) */
        uart_rts_update(p, t);
        uart_kick(p, t);
        uart_irq_update(p);
        return;
    case U_DLL: case U_DLH:
        p->io[a] = v & 0xFF;
        return;
    case U_PWR: {
        uint16_t old = p->io[U_PWR];
        p->io[U_PWR] = v & 0x6001;
        if ((v & 0x4000) && !(old & 0x4000)) {
            if (uart_fifo(p)) dma_event(p, 1, 5, t);       /* UTXEVT on leaving reset */
            uart_kick(p, t);
        } else if (!(v & 0x4000)) {
            p->uart.tsr_busy = false;                      /* transmitter state machine reset */
            p->uart.tsr_end = UINT64_MAX;
        }
        if (!(v & 0x2000)) { p->uart.cti = false; p->uart.to_at = UINT64_MAX; }
        uart_irq_update(p);
        return;
    }
    default:
        p->io[a] = v & 0xFF;
        return;
    }
}

C55_FAST void c55p_uart_rx(C55Periph *p, uint8_t ch)
{
    c55p_advance(p);
    if (GATED(p, CG_UART)) return;              /* clock stopped: not received [G] */
    uart_rx_char(p, ch, 0, p->cpu->cycles);
    schedule(p);
}

C55_FAST void c55p_uart_rx_break(C55Periph *p)
{
    c55p_advance(p);
    if (GATED(p, CG_UART) || (p->io[U_MCR] & 0x10)) return;    /* loopback: the pin is cut off */
    uart_rx_char(p, 0, 0x10, p->cpu->cycles);   /* 00h with BI */
    schedule(p);
}

C55_FAST void c55p_uart_cts(C55Periph *p, bool active)
{
    c55p_advance(p);
    p->uart_cts_pin = active;
    if (!GATED(p, CG_UART)) uart_kick(p, p->cpu->cycles);
    schedule(p);
}

/* ---------------------------------------------------------------------------------------
 * I2C ([TRM] 6): master transmitter / receiver with 7-bit (10-bit: XA) addressing, the
 * internal data counter (ICCNT, 0 = 65536), STT / STP / RM, digital loopback (DLB) and bus
 * devices through the host callbacks (none: every address is NACKed).
 *  - SCL period = (IPSC + 1) x (ICCL + d + ICCH + d) SYSCLK cycles, latched when IRS goes 1
 *    (6.2.2); d = 7 / 6 / 5 for IPSC = 0 / 1 / > 1 [G: d is not given in SPRUH16B, the value
 *    is TI's other I2C guides]. START, STOP: one SCL period each [G]; a word + ACK = BC + 1
 *    periods (BC = 0: 8 bits).
 *  - Address NACK or data NACK (6.2.9.1): STP cleared, SCL held, ICSTR.NACK; the program sets
 *    STP to send the STOP (6.2.9.2); STOP: SCD, BB = 0, MST = 0 (ICMDR MST "changed from 1 to 0
 *    when the master generates a STOP"). STT with BB = 1 and the bus not ours: AL, MST/STP
 *    cleared (ICSTR AL).
 *  - TX: ICDXR -> ICXSR at the start of each word (ICXRDY, DMA ICXEVT even without an ACK,
 *    Table 6-3); ICDXR not written since the last copy: XSMT = 0, the clock is held until it is.
 *  - RX: ICRSR -> ICDRR (ICRRDY, ICREVT); ICDRR still unread: RSFULL, held until ICDRR is
 *    read. The master NACKs the last word of the count (NACKMOD earlier).
 *  - Non-repeat mode (RM = 0): at count 0, STOP if STP = 1, else ARDY and the clock held for
 *    a repeated START / STOP. Repeat mode: ARDY after each word, STOP when STP is set.
 *  - DLB (ICMDR): the transmitted words come back in ICDRR, the address is ICOAR, all ACKed.
 *  - Flags (ICSTR, Table 6-7): SDIR/NACKSNT/BB/SCD/ICXRDY/ICRRDY/ARDY/NACK/AL write 1 to clear;
 *    IRS = 0 restores the reset value 0410h. ICIVR (Table 6-15): the highest-priority enabled
 *    flag (AL 1 .. AAS 7); the read clears it except ARDY, ICRRDY, ICXRDY, AAS. CPU interrupt
 *    I2C (23) on the rising edge of (ICSTR & ICIMR).
 *  Not modelled: slave mode (no other master on the board), free data format, START byte,
 *  arbitration against another master, IGNACK, BCM.
 * ------------------------------------------------------------------------------------- */
#define I_OAR   0x1A00
#define I_IMR   0x1A04
#define I_STR   0x1A08
#define I_CLKL  0x1A0C
#define I_CLKH  0x1A10
#define I_CNT   0x1A14
#define I_DRR   0x1A18
#define I_SAR   0x1A1C
#define I_DXR   0x1A20
#define I_MDR   0x1A24
#define I_IVR   0x1A28
#define I_EMDR  0x1A2C
#define I_PSC   0x1A30
#define I_PID1  0x1A34
#define I_PID2  0x1A38
enum { I2C_IDLE, I2C_ADDR, I2C_WORD, I2C_STOP, I2C_HOLD, I2C_WAITDXR, I2C_WAITDRR };

C55_FAST static void i2c_reset_status(C55Periph *p)
{
    p->io[I_STR] = 0x0410;
    p->io[I_IVR] = 0;
    p->i2c.st = I2C_IDLE;
    p->i2c.at = UINT64_MAX;
    p->i2c.dxr_full = false;
    p->i2c.rsr_full = false;
}

C55_FAST static void i2c_reset(C55Periph *p)
{
    for (int a = 0x1A00; a < 0x1A40; a++) p->io[a] = 0;
    p->io[I_SAR] = 0x03FF;
    p->io[I_EMDR] = 0x0001;
    p->io[I_PID1] = 0x0106;
    p->io[I_PID2] = 0x0005;
    memset(&p->i2c, 0, sizeof(p->i2c));
    i2c_reset_status(p);
    p->i2c.bit_cyc = 1;
}

C55_FAST static void i2c_irq_update(C55Periph *p)
{
    uint16_t s = p->io[I_STR], m = p->io[I_IMR];
    bool line = (s & m & 0x3F) || ((m & 0x40) && (s & 0x0200));
    if (line && !p->i2c.line) c55_core_irq(p->cpu, 23);
    p->i2c.line = line;
}

C55_FAST static int i2c_bits(C55Periph *p)
{
    int bc = p->io[I_MDR] & 7;
    return bc ? bc : 8;
}

C55_FAST static void i2c_word_start(C55Periph *p, uint64_t t)
{
    if (!p->i2c.rx) {
        if (!p->i2c.dxr_full) {
            p->io[I_STR] &= ~0x0400;                    /* XSMT = 0: underflow, SCL held */
            p->i2c.st = I2C_WAITDXR;
            p->i2c.at = UINT64_MAX;
            return;
        }
        p->i2c.xsr = (uint8_t)p->io[I_DXR];
        p->i2c.dxr_full = false;
        p->io[I_STR] |= 0x0010;                         /* ICXRDY */
        dma_event(p, 2, 1, t);
    }
    p->i2c.st = I2C_WORD;
    p->i2c.at = t + (uint64_t)(i2c_bits(p) + 1) * p->i2c.bit_cyc;
}

C55_FAST static void i2c_stop(C55Periph *p, uint64_t t)
{
    p->i2c.st = I2C_STOP;
    p->i2c.at = t + p->i2c.bit_cyc;
}

C55_FAST static void i2c_nack(C55Periph *p)
{
    p->io[I_MDR] &= ~0x0800;                            /* STP cleared, SCL held (6.2.9.1) */
    p->io[I_STR] |= 0x0002;                             /* NACK */
    p->i2c.st = I2C_HOLD;
    p->i2c.at = UINT64_MAX;
}

/* a word (or the address) is complete: decide what comes next */
C55_FAST static void i2c_after_word(C55Periph *p, uint64_t t)
{
    uint16_t mdr = p->io[I_MDR];
    bool rm = mdr & 0x0080;
    if (!rm && p->i2c.cnt) p->i2c.cnt--;
    if (rm) p->io[I_STR] |= 0x0004;                     /* ARDY after each word */
    if ((!rm && p->i2c.cnt == 0) || (rm && (mdr & 0x0800))) {
        if (mdr & 0x0800) {
            i2c_stop(p, t);
        } else {
            p->io[I_STR] |= 0x0004;                     /* ARDY, SCL held */
            p->i2c.st = I2C_HOLD;
            p->i2c.at = UINT64_MAX;
        }
        return;
    }
    i2c_word_start(p, t);
}

C55_FAST static void i2c_step(C55Periph *p, uint64_t t)
{
    uint16_t mdr = p->io[I_MDR];
    bool dlb = mdr & 0x0040;
    switch (p->i2c.st) {
    case I2C_ADDR: {
        uint16_t addr = (mdr & 0x0100) ? (p->io[I_SAR] & 0x3FF) : (p->io[I_SAR] & 0x7F);
        bool ack = dlb ? true
                 : p->host.i2c_start ? p->host.i2c_start(p->host.opaque, addr, p->i2c.rx) : false;
        if (!p->i2c.rx) {                               /* first ICDXR -> ICXSR copy */
            if (p->i2c.dxr_full) {
                p->i2c.xsr = (uint8_t)p->io[I_DXR];
                p->i2c.dxr_full = false;
                p->io[I_STR] |= 0x0010;
                dma_event(p, 2, 1, t);
            } else {
                p->io[I_STR] &= ~0x0400;
            }
        }
        if (!ack) {
            i2c_nack(p);
            break;
        }
        if (!p->i2c.rx && !(p->io[I_STR] & 0x0400)) {
            p->i2c.st = I2C_WAITDXR;
            p->i2c.at = UINT64_MAX;
            break;
        }
        p->i2c.st = I2C_WORD;
        p->i2c.at = t + (uint64_t)(i2c_bits(p) + 1) * p->i2c.bit_cyc;
        break;
    }
    case I2C_WORD:
        p->i2c.bytes++;
        if (!p->i2c.rx) {
            bool ack = dlb ? true
                     : p->host.i2c_write ? p->host.i2c_write(p->host.opaque, p->i2c.xsr) : false;
            if (dlb) {                                  /* the word comes back in ICDRR */
                p->i2c.rsr = p->i2c.xsr;
                if (p->io[I_STR] & 0x0008) {
                    p->io[I_STR] |= 0x0800;             /* RSFULL */
                    p->i2c.rsr_full = true;
                } else {
                    p->io[I_DRR] = p->i2c.rsr;
                    p->io[I_STR] |= 0x0008;
                    dma_event(p, 2, 2, t);
                }
            }
            if (!ack) { i2c_nack(p); break; }
            i2c_after_word(p, t);
        } else {
            uint8_t b = p->host.i2c_read ? p->host.i2c_read(p->host.opaque) : 0xFF;
            p->io[I_MDR] &= ~0x8000;                    /* NACKMOD: used for this word */
            if (p->io[I_STR] & 0x0008) {                /* ICDRR unread: overrun, SCL held */
                p->i2c.rsr = b;
                p->i2c.rsr_full = true;
                p->io[I_STR] |= 0x0800;
                p->i2c.st = I2C_WAITDRR;
                p->i2c.at = UINT64_MAX;
                break;
            }
            p->io[I_DRR] = b;
            p->io[I_STR] |= 0x0008;                     /* ICRRDY */
            dma_event(p, 2, 2, t);
            i2c_after_word(p, t);
        }
        break;
    case I2C_STOP:
        p->io[I_STR] = (uint16_t)((p->io[I_STR] | 0x0020) & ~0x1000);   /* SCD, BB = 0 */
        p->io[I_STR] &= ~0x0300;                        /* AAS, AD0 */
        p->io[I_MDR] &= ~0x0C00;                        /* MST, STP */
        p->i2c.st = I2C_IDLE;
        p->i2c.at = UINT64_MAX;
        if (p->host.i2c_stop && !dlb) p->host.i2c_stop(p->host.opaque);
        break;
    default:
        p->i2c.at = UINT64_MAX;
        break;
    }
    i2c_irq_update(p);
}

C55_FAST static void i2c_advance(C55Periph *p, uint64_t now)
{
    for (int g = 0; g < 64 && p->i2c.at <= now; g++) {
        i2c_step(p, p->i2c.at);
    }
}

C55_FAST static void i2c_write(C55Periph *p, uint16_t a, uint16_t v)
{
    uint64_t t = pnow(p);
    switch (a) {
    case I_STR:
        p->io[a] &= (uint16_t)~(v & 0x703F);            /* write 1 to clear */
        break;
    case I_DXR:
        p->io[a] = v & 0xFF;
        p->i2c.dxr_full = true;
        p->io[I_STR] = (uint16_t)((p->io[I_STR] & ~0x0010) | 0x0400);   /* ICXRDY = 0, XSMT = 1 */
        if (p->i2c.st == I2C_WAITDXR) i2c_word_start(p, t);
        break;
    case I_DRR: case I_IVR: case I_PID1: case I_PID2:
        break;                                          /* read-only */
    case I_PSC:
        p->io[a] = v & 0xFF;
        break;
    case I_IMR:
        p->io[a] = v & 0x7F;
        break;
    case I_MDR: {
        uint16_t old = p->io[a];
        p->io[a] = v & 0xEFFF;
        if (!(v & 0x0020)) {                            /* IRS = 0: reset, status to defaults */
            i2c_reset_status(p);
            break;
        }
        if (!(old & 0x0020)) {                          /* leaving reset: latch the clock */
            int psc = p->io[I_PSC] & 0xFF, d = psc == 0 ? 7 : psc == 1 ? 6 : 5;
            p->i2c.bit_cyc = (uint32_t)(psc + 1) *
                             ((uint32_t)p->io[I_CLKL] + d + (uint32_t)p->io[I_CLKH] + d);
        }
        bool ours = p->i2c.st == I2C_HOLD || p->i2c.st == I2C_WAITDXR;
        if ((v & 0x2000) && (v & 0x0400)) {             /* STT as master */
            if ((p->io[I_STR] & 0x1000) && !ours) {     /* bus busy: arbitration lost */
                p->io[I_STR] |= 0x0001;
                p->io[a] &= ~0x2C00;
                break;
            }
            p->io[I_STR] = (uint16_t)((p->io[I_STR] | 0x1000) & ~0x0006);  /* BB; ARDY, NACK */
            p->io[a] &= ~0x2000;                        /* STT clears after the START */
            p->i2c.rx = !(v & 0x0200);
            p->i2c.cnt = p->io[I_CNT] ? p->io[I_CNT] : 65536;
            p->i2c.st = I2C_ADDR;
            int abits = (v & 0x0100) ? 18 : 9;          /* 10-bit: two address words */
            p->i2c.at = t + (uint64_t)(1 + abits) * p->i2c.bit_cyc;
        } else if ((v & 0x0800) && ours) {              /* STP while SCL is held */
            i2c_stop(p, t);
        }
        break;
    }
    default:
        p->io[a] = v;
        break;
    }
    i2c_irq_update(p);
}

C55_FAST static uint16_t i2c_read(C55Periph *p, uint16_t a)
{
    switch (a) {
    case I_DRR: {
        uint16_t v = p->io[I_DRR];
        p->io[I_STR] &= ~0x0008;                        /* ICRRDY */
        if (p->i2c.rsr_full) {                          /* the held word moves in */
            p->i2c.rsr_full = false;
            p->io[I_STR] &= ~0x0800;                    /* RSFULL */
            p->io[I_DRR] = p->i2c.rsr;
            p->io[I_STR] |= 0x0008;
            if (p->i2c.st == I2C_WAITDRR) i2c_after_word(p, pnow(p));
        }
        i2c_irq_update(p);
        return v;
    }
    case I_IVR: {
        uint16_t s = p->io[I_STR], m = p->io[I_IMR];
        int code = 0;
        for (int k = 0; k < 6 && !code; k++) {
            if (s & m & (1u << k)) code = k + 1;
        }
        if (!code && (m & 0x40) && (s & 0x0200)) code = 7;
        if (code == 1 || code == 2 || code == 6) p->io[I_STR] &= (uint16_t)~(1u << (code - 1));
        i2c_irq_update(p);
        return (uint16_t)code;
    }
    default:
        return p->io[a];
    }
}

/* ---------------------------------------------------------------------------------------
 * RTC ([TRM] 11; isolation / gate-keeper [TRM] 1.5.4.3). Its own 32.768 kHz clock (taken from
 * the CPU's time base here), a tick = 32 RTC clocks = 1/1024 s: RTCMIL counts 0..1023, then
 * seconds, minutes, hours (24 h), day, month, year 00..99 with leap years (11.1.2, 11.2.4.1).
 *  - Registers in the RTC domain (all but RTCINTEN 1900h / RTCUPDATE 1901h) are blocked while
 *    RSCR.RTC_ISO = 0 (Table 1-30: reads and writes) and written only with the gate-keeper
 *    key 95A4_F1E0h in RGKR_MSW:RGKR_LSW (Tables 1-31/32, 11-32/33) and the oscillator on
 *    (11.3.1); a blocked read returns 0 [G]. (11.2.3 names the two halves the other way round;
 *    the 32-bit value and the 11.2.6.5 example agree on LSW = F1E0h.)
 *  - Time / alarm writes go to buffers; RTCUPDATE.TIMEUPDT / ALARMUPDT load them (11.2.4.2,
 *    11.2.5.2) and read back 0 once done (Table 11-7). Reads give the counters / active alarm.
 *  - Events (11.2.6): with the RTCINTREG enable bit the flag in RTCINTFL is set when that unit
 *    increments (ms, s, min, h, day: Table 11-4) or when the time equals the alarm (all
 *    fields, ALARMINTEN); EXTFL on a WAKEUP rising edge (EXTINTEN, WU_DIR = 0). RTCINTFL is
 *    write 1 to clear; the CPU's RTC interrupt (18) is requested while RTCINTEN = 1 and a flag
 *    is set (rising edge).
 *  - RTCDRIFT: COMP ms added each hour, DRIFT = 1 subtracts [U: the sign convention is not
 *    stated]. RTCOSC.RTCRESET: RTC registers to their reset values (11.2.7.1); OSC32KPWD stops
 *    the clock. Not reset by the chip reset or the watchdog (11.2.7, 14.3.1).
 * ------------------------------------------------------------------------------------- */
#define RT_INTEN    0x1900
#define RT_UPDATE   0x1901
#define RT_INTFL    0x1920
#define RT_NOPWR    0x1921
#define RT_INTREG   0x1924
#define RT_DRIFT    0x1928
#define RT_OSC      0x192C
#define RT_PMGT     0x1930
#define RT_GKL      0x196C
#define RT_GKM      0x196D
#define R_RSCR      0x1C27
static const uint16_t rtc_treg[7] = { 0x1904, 0x1908, 0x190C, 0x1910, 0x1914, 0x1918, 0x191C };
static const uint16_t rtc_tmask[7] = { 0x1FFF, 0x7F, 0x7F, 0x3F, 0x3F, 0x1F, 0xFF };

static uint16_t bcd(unsigned v) { return (uint16_t)((v / 1000 % 10) << 12 | (v / 100 % 10) << 8 | (v / 10 % 10) << 4 | v % 10); }
static unsigned unbcd(uint16_t v) { return (v >> 12 & 15) * 1000 + (v >> 8 & 15) * 100 + (v >> 4 & 15) * 10 + (v & 15); }

C55_FAST static unsigned rtc_mdays(unsigned mon, unsigned year)
{
    static const uint8_t d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (mon < 1 || mon > 12) return 31;
    return d[mon - 1] + (mon == 2 && year % 4 == 0);
}

C55_FAST static void rtc_publish(C55Periph *p)
{
    const uint16_t v[7] = { p->rtc.ms, p->rtc.sec, p->rtc.min, p->rtc.hour, p->rtc.day, p->rtc.mon, p->rtc.year };
    for (int i = 0; i < 7; i++) p->io[rtc_treg[i]] = bcd(v[i]) & rtc_tmask[i];
}

C55_FAST static void rtc_irq_update(C55Periph *p)
{
    bool line = (p->io[RT_INTEN] & 1) && p->io[RT_INTFL];
    if (line && !p->rtc.line) c55_core_irq(p->cpu, 18);
    p->rtc.line = line;
}

C55_FAST static void rtc_tick(C55Periph *p)
{
    uint16_t en = p->io[RT_INTREG], fl = 0;
    fl |= 0x01;
    if (++p->rtc.ms >= 1024) {
        p->rtc.ms = 0; fl |= 0x02;
        if (++p->rtc.sec >= 60) {
            p->rtc.sec = 0; fl |= 0x04;
            if (++p->rtc.min >= 60) {
                p->rtc.min = 0; fl |= 0x08;
                uint16_t dr = p->io[RT_DRIFT];
                unsigned comp = unbcd(dr & 0x1FFF);
                if (comp) {                              /* hourly compensation [U: sign] */
                    int ms = (int)p->rtc.ms + ((dr & 0x8000) ? -(int)comp : (int)comp);
                    p->rtc.ms = (uint16_t)(ms < 0 ? 0 : ms > 1023 ? 1023 : ms);
                }
                if (++p->rtc.hour >= 24) {
                    p->rtc.hour = 0; fl |= 0x10;
                    if (++p->rtc.day > rtc_mdays(p->rtc.mon, p->rtc.year)) {
                        p->rtc.day = 1;
                        if (++p->rtc.mon > 12) { p->rtc.mon = 1; p->rtc.year = (p->rtc.year + 1) % 100; }
                    }
                }
            }
        }
    }
    uint16_t set = fl & en & 0x1F;
    if (en & 0x8000) {
        const uint16_t now[7] = { p->rtc.ms, p->rtc.sec, p->rtc.min, p->rtc.hour, p->rtc.day, p->rtc.mon, p->rtc.year };
        bool eq = true;
        for (int i = 0; i < 7 && eq; i++) eq = unbcd(p->io[rtc_treg[i] + 1]) == now[i];
        if (eq) set |= 0x8000;
    }
    p->io[RT_INTFL] |= set;
}

/* SYSCLK as an exact ratio num / den Hz (the same formula as c55p_sysclk_hz) */
C55_FAST static void sysclk_ratio(const C55Periph *p, uint64_t *num, uint64_t *den)
{
    uint64_t in = p->clksel ? (uint64_t)p->clkin_hz : 12000000u;
    if (!(p->io[R_CCR2] & 1) || (p->io[R_PCR] & 0x6000)) {
        *num = in;
        *den = 1;
        return;
    }
    uint64_t r = (p->io[R_PICR] & 0x3F) + 1;
    uint64_t m = ((uint64_t)(p->io[R_PICR] >> 15) << 16) | p->io[R_PMR];
    uint64_t od = (p->io[R_PODCR] & 7) + 1;
    uint64_t dv = (p->io[R_PODCR] & 0x20) ? 1 : 2 * (((p->io[R_PODCR] >> 11) & 0x1F) + 1);
    *num = in * (m + 256);                  /* vco = in / r * (m / 256 + 1) */
    *den = 256 * r * od * dv;
}

/* the RTC's count follows SYSCLK from now on (counted up to now with the old ratio first) */
C55_FAST static void rtc_set_ratio(C55Periph *p)
{
    uint64_t num, den;
    sysclk_ratio(p, &num, &den);
    if (p->rtc.num && (num != p->rtc.num || den != p->rtc.den)) {
        p->rtc.acc = (uint64_t)((unsigned __int128)p->rtc.acc * num / p->rtc.num);
    }
    p->rtc.num = num;
    p->rtc.den = den;
}

/* CPU cycle of the RTC tick k ticks ahead of the last one counted */
C55_FAST static uint64_t rtc_cycles_ahead(C55Periph *p, uint64_t k)
{
    unsigned __int128 need = (unsigned __int128)k * p->rtc.num - p->rtc.acc;
    unsigned __int128 step = (unsigned __int128)1024 * p->rtc.den;
    return p->rtc.cyc + (uint64_t)((need + step - 1) / step);
}

C55_FAST static void rtc_plan(C55Periph *p)
{
    uint16_t en = p->io[RT_INTREG];
    p->rtc.next_at = UINT64_MAX;
    if (p->io[RT_OSC] & 0x0010) return;                 /* oscillator powered down */
    if (en & 0x8001) {
        p->rtc.next_at = rtc_cycles_ahead(p, 1);
    } else if (en & 0x001E) {
        p->rtc.next_at = rtc_cycles_ahead(p, 1024 - p->rtc.ms);
    }
}

C55_FAST static void rtc_advance(C55Periph *p, uint64_t now)
{
    if (now < p->rtc.cyc) p->rtc.cyc = now;             /* the host restarted the cycle count */
    if (now == p->rtc.cyc) return;
    if (p->io[RT_OSC] & 0x0010) { p->rtc.cyc = now; return; }
    /* exact: splitting [cyc, now) at any call gives the same count (the caller may be an I/O
     * read, the run's end, a deadline) */
    unsigned __int128 tot = (unsigned __int128)(now - p->rtc.cyc) * 1024 * p->rtc.den + p->rtc.acc;
    uint64_t n = (uint64_t)(tot / p->rtc.num);
    p->rtc.acc = (uint64_t)(tot % p->rtc.num);
    p->rtc.cyc = now;
    for (uint64_t i = 0; i < n; i++) rtc_tick(p);
    if (n) {
        rtc_publish(p);
        rtc_irq_update(p);
    }
    rtc_plan(p);
}

C55_FAST static void rtc_regs_reset(C55Periph *p)
{
    for (int a = 0x1904; a < 0x1970; a++) p->io[a] = 0;
    p->rtc.ms = p->rtc.sec = p->rtc.min = p->rtc.hour = p->rtc.year = 0;
    p->rtc.day = 1;
    p->rtc.mon = 1;                                     /* RTCDAY / RTCMONTH reset 1 */
    memset(p->rtc.tbuf, 0, sizeof(p->rtc.tbuf));
    memset(p->rtc.abuf, 0, sizeof(p->rtc.abuf));
    p->rtc.tbuf[4] = 1;                                 /* the buffer holds the reset time [G] */
    p->rtc.tbuf[5] = 1;
    p->io[RT_NOPWR] = 1;                                /* PWRUP (Table 11-23) */
    p->io[RT_OSC] = 0x000B;                             /* OSCRES (Table 11-26) */
    p->io[RT_PMGT] = 0x0010;                            /* WU_DOUT (Table 11-27) */
    rtc_publish(p);
}

C55_FAST static bool rtc_writable(C55Periph *p)
{
    return (p->io[R_RSCR] & 1) && p->io[RT_GKL] == 0xF1E0 && p->io[RT_GKM] == 0x95A4 &&
           !(p->io[RT_OSC] & 0x0010);
}

C55_FAST static uint16_t rtc_read(C55Periph *p, uint16_t a)
{
    if (a > RT_UPDATE && !(p->io[R_RSCR] & 1)) return 0;   /* isolated */
    return p->io[a];
}

C55_FAST static void rtc_write(C55Periph *p, uint16_t a, uint16_t v)
{
    if (a == RT_INTEN) {
        p->io[a] = v & 1;
    } else if (a == RT_UPDATE) {
        /* the loads write the RTC domain: gated like its registers [G] */
        if ((v & 0x8000) && rtc_writable(p)) {           /* TIMEUPDT: the buffer loads */
            p->rtc.ms = (uint16_t)unbcd(p->rtc.tbuf[0]); p->rtc.sec = (uint16_t)unbcd(p->rtc.tbuf[1]);
            p->rtc.min = (uint16_t)unbcd(p->rtc.tbuf[2]); p->rtc.hour = (uint16_t)unbcd(p->rtc.tbuf[3]);
            p->rtc.day = (uint16_t)unbcd(p->rtc.tbuf[4]); p->rtc.mon = (uint16_t)unbcd(p->rtc.tbuf[5]);
            p->rtc.year = (uint16_t)unbcd(p->rtc.tbuf[6]);
            p->rtc.acc = 0;
            rtc_publish(p);
        }
        if ((v & 0x4000) && rtc_writable(p)) {           /* ALARMUPDT */
            for (int i = 0; i < 7; i++) p->io[rtc_treg[i] + 1] = p->rtc.abuf[i];
        }
        p->io[a] = 0;                                   /* done within one RTC cycle [G] */
    } else if (a == RT_GKL || a == RT_GKM) {
        if (p->io[R_RSCR] & 1) p->io[a] = v;
    } else if (!rtc_writable(p) && !(a == RT_OSC && (p->io[R_RSCR] & 1) &&
                                     p->io[RT_GKL] == 0xF1E0 && p->io[RT_GKM] == 0x95A4)) {
        return;                                         /* silently blocked */
    } else if (a == RT_OSC) {
        if (v & 0x8000) {                               /* RTCRESET */
            rtc_regs_reset(p);
            p->io[RT_INTFL] = 0;
            p->io[RT_INTREG] = 0;
        } else {
            p->io[a] = v & 0x001F;
        }
    } else if (a == RT_INTFL) {
        p->io[a] &= (uint16_t)~v;                       /* write 1 to clear */
    } else if (a == RT_NOPWR) {
        return;
    } else if (a == RT_INTREG) {
        p->io[a] = v & 0x803F;
    } else if (a >= 0x1904 && a < 0x1920 && (a & 3) < 2) {
        int i = (a - 0x1904) >> 2;
        if (a & 1) p->rtc.abuf[i] = v & rtc_tmask[i];
        else p->rtc.tbuf[i] = v & rtc_tmask[i];
    } else if (a == RT_DRIFT) {
        p->io[a] = v & 0x9FFF;
    } else if (a == RT_PMGT) {
        p->io[a] = v & 0x1F;
    } else {
        p->io[a] = v;                                   /* scratch registers */
    }
    rtc_irq_update(p);
    rtc_plan(p);
}

C55_FAST void c55p_rtc_wakeup(C55Periph *p, bool level)
{
    c55p_advance(p);
    if (level && !p->rtc.wakeup && !(p->io[RT_PMGT] & 0x0008) && (p->io[RT_INTREG] & 0x0020)) {
        p->io[RT_INTFL] |= 0x0020;                      /* EXTFL */
        rtc_irq_update(p);
    }
    if (level && !p->rtc.wakeup && p->sysclk_off) {
        /* "Setting the WAKEUP pin high enables the system clock" (Table 1-23 SYSCLKDIS) [G: the
         * bit reads 0 again]; the CPU goes on after the PCGCR1 write */
        p->sysclk_off = false;
        p->cpu->clkoff = false;
        p->cpu->idle = false;
        p->io[R_PCGCR1] &= ~R_PCGCR1_SYSCLKDIS;
        p->rtc.wakeup = level;
        clk_update(p);
        return;
    }
    p->rtc.wakeup = level;
}

/* ---------------------------------------------------------------------------------------
 * Peripheral clock gating ([TRM] 1.5.3.2, 1.2.2)
 *  - PCGCR1 / PCGCR2 (Tables 1-23 / 1-24) stop a module's clock "within 6 SYSCLK cycles" [G: at
 *    once]. A stopped module keeps its state and resumes from the stopping point (1.5.3.2): its
 *    timers, shifters, conversions and DMA services stand still and their deadlines move by the
 *    stopped time; events from outside are not seen (DMA synchronization events, UART RX
 *    characters, McSPI slave words: lost [G]); a slave I2S still gets its frame clock from the
 *    board (its DX holds, RX is not sampled [G]).
 *  - Register access (1.2.2): "Accessing a peripheral whose clocks are gated will either return
 *    the value of the last address read from the peripheral (when the clocks were last ON) or it
 *    may possibly hang the DSP": a read returns the last value read from that module while its
 *    clock ran, a write is lost [G]; the hang is not modelled (the first accesses are logged).
 *    Domains of the register windows ([DS] Table 6-3): DMAn 0C00h + 100h n (80h), EMIF
 *    1000h-10DDh, timers 0-2 (1810h / 1850h / 1890h, 8 words; the watchdog is not gated), I2C
 *    1A00h, UART 1B00h, I2S0/2/3 2800h / 2A00h / 2B00h (41h), UHPI 2E00h, SPI 3000h, McSPI
 *    3400h-374Fh (the bridge clock, PCGCR2 bit 7; the functional clock PCGCR1 bit 9 stops the
 *    transfers), MMC/SD0/1 3A00h / 3B00h, McBSP 4000h / 6000h, analog 7000h-70FFh (SARCG and
 *    ANAREGCG both set, Table 1-24 note), USB 8000h-FFFFh.
 *  - CLKSTOP1 (1.5.3.2.2): once the UART, McBSP or UHPI acknowledge their stop request "the
 *    corresponding clock is also idle at the same time" (no PCGCR bit needed); the acknowledge
 *    follows the request at once (no bus transaction is ever pending at a register access) [G].
 *    McSPI: the same paragraph's list leaves it out while the 1.5.3.2.3 note includes it [U]:
 *    its clock follows PCGCR only.
 *  - PCGCR1.SYSCLKDIS with WAKEUP low: the system clock stops for the CPU and every module (the
 *    RTC runs on) until the WAKEUP pin rises (c55p_rtc_wakeup) [G: the watchdog keeps counting].
 *  - After the boot ROM ([DS] 5.7.3.5.4, 5.7.4.2.1): "all peripheral clocks will be off and all
 *    domains in the ICR, except the CPU domain, will be idled": PCGCR1 = 7FFFh, PCGCR2 = 00FFh,
 *    ICR = 028Eh, ISTR = 0280h (MPORT and HWA idle; DPORT / XPORT / IPORT cannot be idled
 *    without the CPU, 1.5.3.1.2) [G: the exact values; [DS] says the state depends on the boot
 *    mode].
 * ------------------------------------------------------------------------------------- */

C55_FAST static int clk_dom(uint16_t a)
{
    if (a < 0x0C00) return -1;
    if (a < 0x1000) return (a & 0xFF) < 0x80 ? cg_dma[(a - 0x0C00) >> 8] : -1;
    if (a < 0x10DE) return CG_EMIF;
    if (a < 0x1800) return -1;
    if (a < 0x18A0) {
        int k = (a - 0x1800) >> 6, o = a & 0x3F;
        return (o >= 0x10 && o < 0x18) ? cg_tmr[k] : -1;
    }
    if (a < 0x1A00) return -1;                      /* RTC: its own domain */
    if (a < 0x1A6D) return CG_I2C;
    if (a < 0x1B00) return -1;
    if (a < 0x1B20) return CG_UART;
    if (a < 0x2800) return -1;                      /* system control */
    if (a <= 0x2840) return CG_I2S0;
    if (a >= 0x2A00 && a <= 0x2A40) return CG_I2S2;
    if (a >= 0x2B00 && a <= 0x2B40) return CG_I2S3;
    if (a >= 0x2E00 && a <= 0x2E81) return CG_UHPI;
    if (a >= 0x3000 && a < 0x3010) return CG_SPI;
    if (a >= 0x3400 && a < 0x3750) return CG_MSBRIDGE;
    if (a >= 0x3A00 && a < 0x3A80) return CG_MMC0;
    if (a >= 0x3B00 && a < 0x3B80) return CG_MMC1;
    if ((a >= 0x4000 && a < 0x4080) || (a >= 0x6000 && a < 0x6100)) return CG_MCBSP;
    if (a >= 0x7000 && a < 0x7100) return CG_ANA;
    if (a >= 0x8000) return CG_USB;
    return -1;
}

C55_FAST static uint32_t clk_mask(const C55Periph *p)
{
    uint32_t m = (p->io[R_PCGCR1] & 0x7FFF) | ((uint32_t)(p->io[R_PCGCR2] & 0x00FF) << 16);
    uint16_t cs1 = p->io[R_CLKSTOP1];               /* acknowledged requests (see above) */
    if (cs1 & 0x0010) m |= 1u << CG_UART;
    if (cs1 & 0x0040) m |= 1u << CG_MCBSP;
    if (cs1 & 0x0400) m |= 1u << CG_UHPI;
    if (p->sysclk_off) m |= 0x00FF7FFFu;
    m &= ~(1u << CG_MSOP);
    if ((m >> CG_MCSPI & 1) || (m >> CG_MSBRIDGE & 1)) m |= 1u << CG_MSOP;
    if ((m >> CG_SAR & 1) && (m >> CG_ANAREG & 1)) m |= 1u << CG_ANA;
    return m;
}

/* domain d's clock runs again after dt stopped cycles: its deadlines move with it */
C55_FAST static void clk_shift(C55Periph *p, int d, uint64_t dt)
{
    switch (d) {
    case CG_TMR0: case CG_TMR1: case CG_TMR2: {
        int n = d == CG_TMR0 ? 0 : d == CG_TMR1 ? 1 : 2;
        p->tim[n].t0 += dt;
        if (p->tim[n].exp_at != UINT64_MAX) p->tim[n].exp_at += dt;
        break;
    }
    case CG_UART:
        if (p->uart.tsr_end != UINT64_MAX) p->uart.tsr_end += dt;
        if (p->uart.to_at != UINT64_MAX) p->uart.to_at += dt;
        if (p->uart.brk_at != UINT64_MAX) p->uart.brk_at += dt;
        break;
    case CG_I2C:
        if (p->i2c.at != UINT64_MAX) p->i2c.at += dt;
        break;
    case CG_SAR:
        if (p->sar_conv) { p->sar_busy_at += dt; p->sar_done_at += dt; }
        break;
    case CG_SPI:
        p->spi_busy_until += dt;
        break;
    case CG_DMA0: dma_shift(p, 0, dt); break;
    case CG_DMA1: dma_shift(p, 1, dt); break;
    case CG_DMA2: dma_shift(p, 2, dt); break;
    case CG_DMA3: dma_shift(p, 3, dt); break;
    case CG_MSOP:
        if (p->mcspi.end_at != UINT64_MAX) p->mcspi.end_at += dt;
        break;
    default:
        break;
    }
}

/* PCGCR1/2, CLKSTOP1 or SYSCLKDIS changed */
C55_FAST static void clk_update(C55Periph *p)
{
    uint64_t now = p->cpu->cycles;
    uint32_t old = p->gmask, nw = clk_mask(p);
    p->gmask = nw;
    for (int d = 0; d < C55_CG_N; d++) {
        uint32_t b = 1u << d;
        if ((nw & b) && !(old & b)) {
            p->gate_at[d] = now;
        } else if ((old & b) && !(nw & b)) {
            clk_shift(p, d, now - p->gate_at[d]);
        }
    }
    if (!GATED(p, CG_MSOP)) mcspi_try_start(p, now, false);
    schedule(p);
}

/* PCGCR1 write: SYSCLKDIS stops everything while WAKEUP is low */
C55_FAST static void pcgcr1_write(C55Periph *p, uint16_t v)
{
    p->io[R_PCGCR1] = v;
    if ((v & R_PCGCR1_SYSCLKDIS) && !p->rtc.wakeup) {
        p->sysclk_off = true;
        p->cpu->clkoff = true;
        plog(p, "c55x: SYSCLKDIS: system clock stopped until WAKEUP");
    }
    clk_update(p);
}

C55_FAST static void gated_access(C55Periph *p, uint16_t a, bool wr)
{
    if (p->gated_acc++ < 8) {
        plog(p, "c55x: %s %04x while the module's clock is stopped (PCGCR) at pc %06x",
             wr ? "write" : "read", a, p->cpu->last_pc);
    }
}

/* ---------------------------------------------------------------------------------------
 * I/O bus
 * ------------------------------------------------------------------------------------- */
C55_FAST static uint16_t read_reg(C55Periph *p, uint16_t a)
{
    if (a >= 0x1B00 && a < 0x1B20) return uart_read(p, a);
    if (a >= 0x1A00 && a < 0x1A40) return i2c_read(p, a);
    if (a >= 0x1900 && a < 0x1970) return rtc_read(p, a);
    for (int n = 0; n < 3; n++) {
        if (a >= tim_base[n] && a < tim_base[n] + 8) return tim_read(p, n, a - tim_base[n]);
    }
    int si = i2s_index(a);
    if (si >= 0) {
        return i2s_read(p, si, a - i2s_base[si]);
    }
    if (a >= 0x3400 && a < 0x3750) {
        return mcspi_read(p, a);
    }
    switch (a) {
    case R_ISTR:
        /* the CPU runs, so an interrupt has woken CPU / DPORT / XPORT / IPORT (1.5.3.1.3) */
        p->io[R_ISTR] &= ~0x0161;
        return p->io[R_ISTR];
    case R_SARDATA:
        return sar_read_data(p);
    case R_BMR:
        return p->bmr;
    case R_CCR2:
        return (p->io[R_CCR2] & ~0x0004) | (p->clksel ? 0x0004 : 0);
    case R_SPISTAT1: {
        uint16_t v = p->io[R_SPISTAT1];
        p->io[R_SPISTAT1] &= ~0x0006;   /* CC / FC cleared by the read ([TRM] 13.2.3) */
        return v;
    }
    case R_IOINDATA1:
        return (uint16_t)((p->gpio_in & ~p->io[R_IODIR1]) | (p->io[R_IODATAOUT1] & p->io[R_IODIR1]));
    case R_IOINDATA2:
        return (uint16_t)(((p->gpio_in >> 16) & ~p->io[R_IODIR2]) | (p->io[R_IODATAOUT2] & p->io[R_IODIR2]));
    case R_CLKSTOP1: {
        uint16_t r = p->io[a] & CLKSTOP1_REQ;
        return r | (uint16_t)(r << 1);
    }
    case R_CLKSTOP2: {
        /* McSPI clock stop (9.4.6.2): SIDLEMODE 0 force-idle acknowledges, 2 smart-idle when no
         * word is in progress, 1 no-idle ignores the request [G]; the bridge at once */
        uint16_t r = p->io[a] & CLKSTOP2_REQ;
        int sid = (p->io[MS_SYSCONFIGL] >> 3) & 3;
        bool ack = (r & 1) && (sid == 0 || ((sid & 2) && !p->mcspi.busy));
        return r | (ack ? 0x0002 : 0) | ((r & 8) << 1);
    }
    default:
        return p->io[a];
    }
}

C55_FAST uint16_t c55p_read(void *opaque, uint16_t a)
{
    C55Periph *p = opaque;
    p->io_reads++;
    advance_for_read(p, a);
    int d = clk_dom(a);
    if (d < 0) {
        return read_reg(p, a);
    }
    if (GATED(p, d)) {
        gated_access(p, a, false);
        return p->last_rd[d];
    }
    uint16_t v = read_reg(p, a);
    p->last_rd[d] = v;
    return v;
}

static void c55p_write_reg(C55Periph *p, uint16_t a, uint16_t v);

/* SYSCLK changed from f0 to f1 at this cycle: a slave I2S frame clock comes from the board (the
 * FPGA's FRM / BCLK), not from SYSCLK, so the time to its next frame stays the same; only its
 * length in cycles changes. (Before, the old cycle count ran on at the new rate: entering
 * DSP_PD, 122.88 -> 12.288 MHz, lost up to 9 frames, ~7 measured.) */
C55_FAST static void i2s_sysclk_changed(C55Periph *p, double f0, double f1)
{
    for (int n = 0; n < C55_I2S_N; n++) {
        C55I2S *s = &p->i2s[n];
        uint16_t sc = p->io[i2s_base[n] + I2S_SCTRL];
        if (!s->on || s->next_at < 0 || (sc & 0x0002) || f0 <= 0) {
            continue;
        }
        double rem = s->next_at - (double)p->cpu->cycles;
        s->next_at = (double)p->cpu->cycles + (rem > 0 ? rem * f1 / f0 : 0);
    }
}

C55_FAST void c55p_write(void *opaque, uint16_t a, uint16_t v)
{
    C55Periph *p = opaque;
    if (a >= R_CCR2 && a <= R_PODCR) {
        double f0 = c55p_sysclk_hz(p);
        c55p_write_reg(p, a, v);                /* (advances everything to now first) */
        rtc_set_ratio(p);
        double f1 = c55p_sysclk_hz(p);
        if (f1 != f0) {
            i2s_sysclk_changed(p, f0, f1);
            schedule(p);
        }
        return;
    }
    c55p_write_reg(p, a, v);
}

C55_FAST static void c55p_write_reg(C55Periph *p, uint16_t a, uint16_t v)
{
    p->io_writes++;
    if (p->iolog) plog(p, "io w %04x = %04x (pc %06x)", a, v, p->cpu->last_pc);
    c55p_advance(p);
    if (a >= R_CCR2 && a <= R_PODCR) {
        /* clock generator: SYSCLK may change here; the host re-bases its time scale at this
         * cycle (cut-independent) and the core returns at the next packet boundary */
        p->clk_gen++;
        p->clk_cyc = p->cpu->cycles;
        p->cpu->stop_req = true;
    }
    if (p->gmask) {
        int d = clk_dom(a);
        if (d >= 0 && GATED(p, d)) {
            gated_access(p, a, true);               /* lost ([TRM] 1.2.2) [G] */
            return;
        }
    }
    if (a >= 0x3400 && a < 0x3750) {
        mcspi_write(p, a, v);
        schedule(p);
        return;
    }
    if (a >= 0x0C00 && a < 0x1000) {
        dma_write(p, a, v);
        schedule(p);
        return;
    }
    if (a >= 0x1B00 && a < 0x1B20) {
        uart_write(p, a, v);
        schedule(p);
        return;
    }
    if (a >= 0x1A00 && a < 0x1A40) {
        i2c_write(p, a, v);
        schedule(p);
        return;
    }
    if (a >= 0x1900 && a < 0x1970) {
        rtc_write(p, a, v);
        schedule(p);
        return;
    }
    int si = i2s_index(a);
    if (si >= 0) {
        i2s_write(p, si, a - i2s_base[si], v);
        schedule(p);
        return;
    }
    if (a >= R_WDBASE && a < R_WDBASE + 0x10) {
        wd_write(p, a, v);
        schedule(p);
        return;
    }
    for (int n = 0; n < 3; n++) {
        if (a >= tim_base[n] && a < tim_base[n] + 8) {
            tim_write(p, n, a - tim_base[n], v);
            schedule(p);
            return;
        }
    }
    switch (a) {
    case R_TIAFR:
        p->io[a] &= (uint16_t)~(v & 7);         /* write 1 to clear */
        if (p->io[a] & 7 & ~p->io[R_TISR]) {
            c55_core_irq(p->cpu, 4);            /* flags left: TINT again ([TRM] 1.6.3) */
        }
        return;
    case R_SARCTRL:
        sar_write_ctrl(p, v);
        schedule(p);
        return;
    case R_SARDATA:
        return;
    case R_SARCLK:
        p->io[a] = v & 0x7FFF;
        return;
    case R_MSIAFR:
        p->io[a] &= (uint16_t)~v;               /* write 1 to clear */
        return;
    case R_DMAIFR:
        p->io[a] &= (uint16_t)~v;               /* write 1 to clear ([TRM] 1.7.4.2.1) */
        return;
    case 0x1C1A: case 0x1C1B: case 0x1C1C: case 0x1C1D:
    case 0x1C36: case 0x1C37: case 0x1C38: case 0x1C39:
        p->io[a] = v & 0x0F0F;                  /* DMAnCESR1/2: CHmEVT fields (Table 1-72/73) */
        return;
    case R_RSCR:
        p->io[a] = v & 1;
        return;
    case R_IOINTFLG1: case R_IOINTFLG2:
        p->io[a] &= (uint16_t)~v;               /* W1toCl ([TRM] 5.3.11) */
        gpio_line(p);
        return;
    case R_BMR: case R_SPISTAT1: case R_SPISTAT2: case R_IOINDATA1: case R_IOINDATA2:
        return;                                 /* read-only */
    case R_CCR2:
        p->io[a] = v & 0x0001;
        return;
    case R_CLKSTOP1:
        p->io[a] = v & CLKSTOP1_REQ;
        clk_update(p);
        return;
    case R_CLKSTOP2:
        p->io[a] = v & CLKSTOP2_REQ;
        return;
    case R_PCGCR1:
        pcgcr1_write(p, v);
        return;
    case R_PCGCR2:
        p->io[a] = v & 0x00FF;
        clk_update(p);
        return;
    case R_ICR:
        p->io[a] = v & 0x03FF;
        return;
    case R_ISTR:
        return;                                 /* read-only (Table 1-21) */
    case R_MSIAER:
        p->io[a] = v & 3;
        return;
    case R_MSPIFCDR:
        p->io[a] = v & 0xC00F;
        return;
    case R_PRCR:
        prcr_write(p, v);
        return;
    case R_SPICCR:
        if (v & 0x4000) {                       /* soft reset */
            p->io[R_SPISTAT1] = 0;
            p->io[R_SPISTAT2] = 0;
            if (p->spi_frame && p->host.spi_cs) p->host.spi_cs(p->host.opaque, p->spi_cs, false);
            p->spi_frame = false;
            p->spi_ccnt = 0;
        }
        p->io[a] = v & 0x8000;
        return;
    case R_SPICMD2:
        p->io[a] = v;
        if ((v & 3) == 1 || (v & 3) == 2) spi_char(p, v);
        return;
    case R_IODATAOUT1: case R_IODATAOUT2: case R_IODIR1: case R_IODIR2:
        p->io[a] = v;
        if (p->host.gpio_out) {
            p->host.gpio_out(p->host.opaque,
                             ((uint32_t)p->io[R_IODATAOUT2] << 16) | p->io[R_IODATAOUT1],
                             ((uint32_t)p->io[R_IODIR2] << 16) | p->io[R_IODIR1]);
        }
        return;
    default:
        if (!blk_ro(a)) p->io[a] = v;           /* ID / status registers of register-only blocks */
        return;
    }
}

/* ---------------------------------------------------------------------------------------
 * boot ROM model
 * ------------------------------------------------------------------------------------- */
typedef struct {
    C55Periph *p;
    uint64_t bytes;
} BootRd;

C55_FAST static uint16_t boot_word(BootRd *b)
{
    C55Periph *p = b->p;
    uint8_t h = p->host.spi_xfer ? p->host.spi_xfer(p->host.opaque, 0, 0xFF) : 0xFF;
    uint8_t l = p->host.spi_xfer ? p->host.spi_xfer(p->host.opaque, 0, 0xFF) : 0xFF;
    b->bytes += 2;
    return (uint16_t)((h << 8) | l);
}

C55_FAST int32_t c55p_boot_rom(C55Periph *p, uint32_t *ncycles_out)
{
    C55Core *c = p->cpu;
    BootRd b = { p, 0 };
    /* SPI boot, 24-bit addressing: READ 03 00 00 00 on SPI_CS0 ([BL] 2.2.4) */
    if (p->host.spi_cs) p->host.spi_cs(p->host.opaque, 0, true);
    if (p->host.spi_xfer) {
        p->host.spi_xfer(p->host.opaque, 0, 0x03);
        for (int i = 0; i < 3; i++) p->host.spi_xfer(p->host.opaque, 0, 0x00);
    }
    b.bytes = 4;
    uint16_t sig = boot_word(&b);
    if (sig != 0x09AA) {
        if (p->host.spi_cs) p->host.spi_cs(p->host.opaque, 0, false);
        plog(p, "c55 boot ROM: no 09AA signature (read %04x)", sig);
        return -1;
    }
    uint32_t entry = (uint32_t)boot_word(&b) << 16;
    entry |= boot_word(&b);
    uint16_t nreg = boot_word(&b);
    uint64_t delay = 0;
    for (unsigned i = 0; i < nreg; i++) {
        uint16_t a = boot_word(&b), v = boot_word(&b);
        if (a == 0xFFFF) delay += v;
        else c55p_write(p, a, v);
    }
    unsigned nsec = 0;
    for (;;) {
        uint16_t n = boot_word(&b);
        if (n == 0) break;
        uint32_t dst = (uint32_t)boot_word(&b) << 16;
        dst |= boot_word(&b);
        uint32_t m = ((uint32_t)n + 2 + 3) & ~3u;     /* M = round_up(size + 2, 4) words */
        for (uint32_t i = 0; i < m - 2; i++) {
            uint16_t w = boot_word(&b);
            if (i < n) c55_dwrite(c, dst + i, w);
        }
        nsec++;
        if (nsec > 4096) break;
    }
    if (p->host.spi_cs) p->host.spi_cs(p->host.opaque, 0, false);
    /* ROM side effects: XF low ([BL] 2.5), CLKOUT off (ST3 CLKOFF) */
    c->r.st1 &= ~ST1_XF;
    c->r.st3 |= ST3_CLKOFF;
    /* Interrupt vector pointers: the ROM's own vectors are at 0xFFFF00, i.e. IVPD = IVPH =
     * 0xFFFF, the [CPU] reset value; nothing in [BL] says the ROM changes them [G: ROM not
     * published]. Icom's 2nd-stage loader relies on it (0xF0E4: IVPD = IVPH = 0xFFFF means
     * "entered from the ROM"; it then checks "ICOM" at flash 0x3FFFC and boots the application
     * from the table at 0x10000 (0xE249); otherwise it is the flash-update loader waiting for
     * the CPU on McSPI). */
    c->r.ivpd = 0xFFFF;
    c->r.ivph = 0xFFFF;
    /* clocks off, CPU-domain ports idled at the hand-over (see "Peripheral clock gating") */
    p->io[R_PCGCR1] = 0x7FFF;
    p->io[R_PCGCR2] = 0x00FF;
    p->io[R_ICR] = 0x028E;
    p->io[R_ISTR] = 0x0280;
    clk_update(p);
    /* time: SPI at < 10 MHz with the PLL at CLKIN x 3 [G: divider], at least 200 ms */
    double t = b.bytes * 8.0 / 9.216e6;
    if (t < 0.2) t = 0.2;
    if (ncycles_out) *ncycles_out = (uint32_t)(t * c55p_sysclk_hz(p)) + (uint32_t)delay;
    plog(p, "c55 boot ROM: entry 0x%06x, %u register writes, %u sections, %llu bytes",
         entry, nreg, nsec, (unsigned long long)b.bytes);
    return (int32_t)(entry & 0xFFFFFF);
}
