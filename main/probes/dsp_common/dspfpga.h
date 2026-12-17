/* open705 probes - FPGA (IC521, Cyclone 10 LP, Passive Serial) + DSP (SHARC IC202, C5517 IC602) side
 * of the IC-705 main CPU, shared by main/probes/fpga_cfg and main/probes/dsp_boot (header-only: static code).
 *
 * Every sequence below is the stock firmware's own (705E 1.40, function addresses in comments,
 * full description + service-manual pages in docs/DSP_FPGA_BOOT.md), only polled instead of
 * interrupt/DMA driven.
 *
 * HARD RULES of this file
 *  - IC553 (IS25LP016D, the DSP/FPGA flash) is only ever READ: df_flash_begin() refuses every
 *    opcode except 0x03 (READ) and 0x9F (RDID). There is no write/erase code in this file.
 *  - No access to SPIBSC (main flash), RIIC (EEPROMs, RTC, charger), SCIF3 / SCRES (sub-CPU).
 *  - The transmit request line SCTXS (P4_9) is driven LOW before the switched rails come up and
 *    stays low until they are off again; RXS/VRXS/URXS stay low; no word is ever sent to the
 *    sub-CPU, which is the only device that can raise TXS/VTXS/UTXS (SM p86).
 *  - df_rails_off() is the only way out: every probe step that called df_rails_on() ends there.
 *  - While PWRS is on nothing blocks and the watchdog is never stopped (common/probe.c, pr_rails):
 *    SD-log lines are written after the rails are off, console lines only when they fit the queue.
 *  - Every wait has its own bound (time and / or count) and polls the keys; no step that can
 *    switch PWRS runs without the hardware watchdog.
 */
#ifndef DSPFPGA_H
#define DSPFPGA_H
#include "probe.h"
#include "rails.h"
#pragma GCC diagnostic ignored "-Wunused-function"   /* header-only: each probe uses a part */

/* ---------------------------------------------------------------- pins (SM p85, net names) */
#define B(n) (1u << (n))
/* port 2 */
#define P2_WI_PWS   B(0)
#define P2_WI_NHIB  B(1)
#define P2_RBT_CFG  B(2)        /* FPGA nCONFIG (R582 100k to GND)            out */
#define P2_RBT_ST   B(3)        /* FPGA nSTATUS (R581 10k to 3R3V)            in  */
#define P2_WI_NRST  B(4)
#define P2_RBT_BT   B(7)        /* FPGA CONF_DONE (R587 10k to 3R3V, LED DS521) in */
#define P2_DCR_PLAY B(11)
#define P2_DSP_CK   B(12)       /* RSPI0 to the C5517 (through the FPGA)      */
#define P2_DSP_STB  B(13)
#define P2_DSP_SO   B(14)
#define P2_DSP_SI   B(15)
/* port 3 */
#define P3_DSPCK    B(0)        /* RSPI3 to the FPGA / IF-DSP                 */
#define P3_DSPCS    B(1)
#define P3_DSPR     B(2)
#define P3_DSPX     B(3)
#define P3_DSP_REQ  B(8)        /* C5517 request line                         in  */
#define P3_RXS      B(13)
#define P3_VRXS     B(14)
#define P3_URXS     B(15)
/* port 4 */
#define P4_RBT_CK   B(0)        /* RSPI4: IC553 SCK + FPGA DCLK               */
#define P4_RBT_CS   B(1)        /* IC553 CE#                                  */
#define P4_RBT_DO   B(2)        /* IC553 SI                                   */
#define P4_RBT_DI   B(3)        /* IC553 SO + FPGA DATA0                      */
#define P4_DRESDD   B(8)        /* C5517 reset, low = reset                   */
#define P4_SCTXS    B(9)        /* TX request to the sub-CPU, high = transmit */
#define P4_BTPWS    B(10)
#define P4_BTRST    B(11)
#define P4_ESTA     B(12)
/* port 5 */
#define P5_TRAS     B(0)        /* SEND output of the accessory connector, stock idle = low */
/* port 6 */
#define P6_MDAT     B(0)
#define P6_MCK      B(1)
#define P6_RFSTB    B(2)
#define P6_PASTB    B(5)
/* port 7 */
#define P7_PSVS     B(3)
#define P7_DRESD    B(5)        /* SHARC reset, low = reset                   */
#define P7_HSK0     B(6)        /* IF-DSP handshake 0 (boot: "send more", run: "reply ready") */
#define P7_HSK1     B(7)        /* IF-DSP handshake 1 (boot done / running)   */
#define P7_DSP_PD   B(14)
#define P7_PWRS     B(15)       /* switched rails enable                      */
/* port 1 / 10 */
#define P1_SCEN     B(7)        /* FPGA I/O, read by stock before it configures: high = configure */
#define P10_RESL    B(6)        /* RF/PA unit logic reset, low = reset        */

#define STBCR10     0xFCFE043Cu /* bit 7 RSPI0, bit 4 RSPI3, bit 3 RSPI4 (0 = clock on) */
#define RSPI0       0xE800C800u
#define RSPI3       0xE800E000u
#define RSPI4       0xE800E800u
#define SPCR(b)     REG8((b) + 0x00)
#define SSLP(b)     REG8((b) + 0x01)
#define SPPCR(b)    REG8((b) + 0x02)
#define SPSR(b)     REG8((b) + 0x03)
#define SPDR8(b)    REG8((b) + 0x04)
#define SPDR32(b)   REG32((b) + 0x04)
#define SPSCR(b)    REG8((b) + 0x08)
#define SPBR(b)     REG8((b) + 0x0A)
#define SPDCR(b)    REG8((b) + 0x0B)
#define SPCKD(b)    REG8((b) + 0x0C)
#define SSLND(b)    REG8((b) + 0x0D)
#define SPND(b)     REG8((b) + 0x0E)
#define SPCMD0(b)   REG16((b) + 0x10)
#define SPBFCR(b)   REG8((b) + 0x20)
#define SPBFDR(b)   REG16((b) + 0x22)
#define RX_COUNT(b) (SPBFDR(b) & 0x3Fu)

static inline void psr(unsigned port, uint32_t mask, uint32_t val) { REG32(GPIO_PSR(port)) = (mask << 16) | (val & mask); }
static inline uint32_t pin(unsigned port, uint32_t mask) { return (REG16(GPIO_PPR(port)) & mask) ? 1u : 0u; }
static inline void rmw16(uint32_t a, uint32_t clr, uint32_t set) { REG16(a) = (uint16_t)((REG16(a) & ~clr) | set); }

/* a wait on a pin level, bounded by `ms`; the keys / [POWER] / the time limit are polled once per
 * millisecond (pr_poll feeds the watchdog - nothing else here does). 1 = level seen, 0 = timeout or quit.
 * A CALLER THAT LOOPS OVER THIS MUST HAVE ITS OWN TOTAL BOUND (see sharc_boot). */
static int df_wait_pin(unsigned port, uint32_t mask, uint32_t level, uint32_t ms)
{
    uint32_t t0 = pr_ms(), last = t0, now;
    for (;;) {
        if (pin(port, mask) == level) return 1;
        now = pr_ms();
        if (now - t0 >= ms) return 0;
        if (now != last) { last = now; if (pr_poll() != PR_RUN) return 0; }
    }
}

/* ---------------------------------------------------------------- pin report (read-only) */
static int df_rails(void) { return !(REG16(GPIO_PM(7)) & P7_PWRS) && (REG16(GPIO_P(7)) & P7_PWRS); }

static void df_report(const char *when)
{
    uint32_t p1 = REG16(GPIO_PPR(1)), p2 = REG16(GPIO_PPR(2)), p3 = REG16(GPIO_PPR(3)), p4 = REG16(GPIO_PPR(4)), p7 = REG16(GPIO_PPR(7));
    pr_printf("%s: PWRS=%s nCONFIG=%u nSTATUS=%u CONF_DONE=%u SCEN=%u | DRESD=%u HSK0=%u HSK1=%u | DRESDD=%u DSP_PD=%u DSP_REQ=%u | SCTXS=%u",
              when, df_rails() ? "on" : "off", !!(p2 & P2_RBT_CFG), !!(p2 & P2_RBT_ST), !!(p2 & P2_RBT_BT), !!(p1 & P1_SCEN),
              !!(p7 & P7_DRESD), !!(p7 & P7_HSK0), !!(p7 & P7_HSK1), !!(p4 & P4_DRESDD), !!(p7 & P7_DSP_PD), !!(p3 & P3_DSP_REQ),
              !!(p4 & P4_SCTXS));
    pr_printf("  PM2=%04x PM3=%04x PM4=%04x PM7=%04x PMC2=%04x PMC3=%04x PMC4=%04x PIBC2=%04x PIBC7=%04x STBCR10=%02x",
              REG16(GPIO_PM(2)), REG16(GPIO_PM(3)), REG16(GPIO_PM(4)), REG16(GPIO_PM(7)), REG16(GPIO_PMC(2)), REG16(GPIO_PMC(3)),
              REG16(GPIO_PMC(4)), REG16(GPIO_PIBC(2)), REG16(GPIO_PIBC(7)), REG8(STBCR10));
}

/* ---------------------------------------------------------------- switched rails
 * The pins that are DRIVEN before PWRS rises are the shared stock idle set of common/rails.c (stock
 * power-on port set-up FUN_2011c458(0); the table and what each level is for: common/rails.h). This file
 * adds only the INPUTS of its own subsystem (input buffers, as stock PIBC2 = 0x87E8, PIBC3 = 0x1BC8,
 * PIBC4 = 0x2088, PIBC7 = 0x17D0). Pins the bootloader owns (SD, LED, [POWER], UPWS, VBUS, SPIBSC),
 * the sub-CPU UART pins and the display / touch pins of the other probes are not touched.
 * What each rail feeds and why this state cannot transmit: docs/DSP_FPGA_BOOT.md, "Rails". */
#define DF_P2_IN   (P2_RBT_ST | P2_RBT_BT | P2_DSP_SI)      /* of stock's 0x87E8 only the pins of this subsystem */
#define DF_P3_IN   (P3_DSPX | P3_DSP_REQ)
#define DF_P4_IN   P4_RBT_DI
#define DF_P7_IN   (P7_HSK0 | P7_HSK1)

static void df_port_in(unsigned port, uint32_t in, int on)
{
    if (on) { rmw16(GPIO_PMC(port), in, 0); rmw16(GPIO_PIPC(port), in, 0); rmw16(GPIO_PBDC(port), in, 0); rmw16(GPIO_PM(port), 0, in); rmw16(GPIO_PIBC(port), 0, in); }
    else rmw16(GPIO_PIBC(port), in, 0);
}

static int df_rails_on(void)
{
    if (df_rails()) { pr_printf("rails: PWRS is already on (left over from an aborted run?) - switching everything off, start again"); return 0; }
    if (!pr_wdt_enabled()) { pr_printf("rails: refused - PWRS is not switched without the hardware watchdog (a2 bit 0)"); return 0; }
    pr_sdlog("rails: stock power-on pin levels (nCONFIG=0 DRESD=0 DRESDD=0 SCTXS=0 TRAS=0 RESL=0), then PWRS high");  /* last SD write until the rails are off */
    df_port_in(2, DF_P2_IN, 1); df_port_in(3, DF_P3_IN, 1); df_port_in(4, DF_P4_IN, 1); df_port_in(7, DF_P7_IN, 1);
    rmw16(GPIO_PIBC(1), 0, P1_SCEN);                        /* input buffer only (SCEN is an FPGA output) */
    if (!rails_pwrs_on()) return 0;                         /* the shared idle set, SCTXS read back on the pin, PWRS + PSVS high */
    pr_delay_ms(30);                                        /* stock waits 0x14 x 0.5 ms + 20 ms before it uses the rails */
    return 1;
}

/* everything this file may have switched goes back to the service image's state (inputs) */
static void df_rspi_off(uint32_t base);
static void df_rails_off(void)
{
    df_rspi_off(RSPI4); df_rspi_off(RSPI3); df_rspi_off(RSPI0);
    psr(2, P2_RBT_CFG, 0);                                  /* FPGA back to reset */
    psr(7, P7_DRESD, 0);                                    /* SHARC reset */
    psr(4, P4_DRESDD, 0); rmw16(GPIO_PM(4), P4_DRESDD, 0);  /* C5517 reset (driven low again) */
    pr_delay_us(1000);
    rails_pwrs_off();                                       /* PWRS low, high pins low, 100 ms, the idle set back to inputs */
    rmw16(GPIO_PM(4), 0, 0xFu);                             /* the four RBT pins */
    df_port_in(2, DF_P2_IN, 0); df_port_in(3, DF_P3_IN, 0); df_port_in(4, DF_P4_IN | P4_DRESDD, 0); df_port_in(7, DF_P7_IN, 0);
    rmw16(GPIO_PIBC(1), P1_SCEN, 0);
    pr_rails(0);                                            /* every pin released: now the deferred SD-log lines may be written (blocking) */
    pr_sdlog("rails: PWRS off, all pins of this probe are inputs again");
}

/* ---------------------------------------------------------------- RSPI helpers */
static void df_rspi_off(uint32_t base)
{
    unsigned port = base == RSPI4 ? 4u : base == RSPI3 ? 3u : 2u;
    uint32_t pins = base == RSPI0 ? 0xF000u : 0x000Fu, stb = base == RSPI4 ? B(3) : base == RSPI3 ? B(4) : B(7);
    if (REG8(STBCR10) & stb) return;                        /* module clock off: never used */
    SPCR(base) = 0;
    rmw16(GPIO_PMC(port), pins, 0);                         /* stock FUN_2011d128: pins back to port mode */
    rmw16(GPIO_PBDC(port), pins, 0); rmw16(GPIO_PFC(port), pins, 0); rmw16(GPIO_PFCE(port), pins, 0);
    rmw16(GPIO_PFCAE(port), pins, 0); rmw16(GPIO_PIPC(port), pins, 0);
    REG8(STBCR10) |= (uint8_t)stb; (void)REG8(STBCR10);
}

/* RSPI4 = IC553 + FPGA configuration port. Stock FUN_2011cdec(mode): mode 0 = 8-bit frames at
 * SPBR 0 (FPGA bitstream), mode 1 = 32-bit frames at SPBR 1 (SHARC boot stream). SSL is kept
 * asserted between frames (SPCMD0.SSLKP) until SPCR.SPE is cleared. */
static void df_rspi4_setup(int mode)
{
    REG8(STBCR10) &= (uint8_t)~B(3); (void)REG8(STBCR10);
    SPCR(RSPI4) = 0; SSLP(RSPI4) = 0; SPPCR(RSPI4) = 0x20;
    SPCKD(RSPI4) = 0; SSLND(RSPI4) = 0; SPND(RSPI4) = 0; SPSCR(RSPI4) = 0;
    if (mode) { SPBR(RSPI4) = 1; SPDCR(RSPI4) = 0x60; SPCMD0(RSPI4) = 0x0380; }
    else      { SPBR(RSPI4) = 0; SPDCR(RSPI4) = 0x20; SPCMD0(RSPI4) = 0x0780; }
    SPBFCR(RSPI4) = 0xF0; SPBFCR(RSPI4) = 0x30;
    rmw16(GPIO_PBDC(4), 0xF, 0); rmw16(GPIO_PFC(4), 0xF, 0);
    rmw16(GPIO_PFCE(4), 0, 0xF); rmw16(GPIO_PFCAE(4), 0, 0xF);  /* alternative 7 = RSPCK4 / SSL40 / MOSI4 / MISO4 */
    rmw16(GPIO_PIPC(4), 0, 0xF); rmw16(GPIO_PMC(4), 0, 0xF);
}
static void df_rspi4_end(void) { SPCR(RSPI4) = 0; }         /* SSL released = IC553 deselected */

static int df_wait_rx(uint32_t base, uint32_t n)
{
    uint32_t guard = 200000u;                               /* a frame takes microseconds; never near the watchdog period */
    while (RX_COUNT(base) < n) if (!--guard) return 0;
    return 1;
}

/* ---------------------------------------------------------------- IC553, read-only */
static uint32_t df_crc_t[16];
static uint32_t df_crc(uint32_t c, const uint8_t *p, uint32_t n)
{
    if (!df_crc_t[1]) for (uint32_t i = 0; i < 16; i++) { uint32_t v = i; for (int k = 0; k < 4; k++) v = (v >> 1) ^ (0xEDB88320u & (0u - (v & 1u))); df_crc_t[i] = v; }
    while (n--) { c ^= *p++; c = df_crc_t[c & 15] ^ (c >> 4); c = df_crc_t[c & 15] ^ (c >> 4); }
    return c;
}

/* start a flash transaction in 32-bit frames: one word = opcode + 24-bit address (stock FUN_2011cf84
 * mode 1). ONLY read opcodes pass. */
static int df_flash_begin(uint32_t opcode, uint32_t addr)
{
    if (opcode != 0x03u && opcode != 0x9Fu) { pr_printf("flash: opcode %02x REFUSED (read-only probe)", opcode); return 0; }
    df_rspi4_setup(1);
    SPDR32(RSPI4) = (opcode << 24) | (addr & 0xFFFFFFu);
    SPCR(RSPI4) = 0x48;                                     /* SPE | MSTR (stock 0xC8/0xE8: + interrupt enables) */
    if (!df_wait_rx(RSPI4, 1)) { df_rspi4_end(); pr_printf("flash: RSPI4 does not shift"); return 0; }
    return 1;
}
static int df_flash_stuck;                                 /* set when RSPI4 stopped shifting during a read */
static uint32_t df_flash_word(void) { SPDR32(RSPI4) = 0xFFFFFFFFu; if (!df_wait_rx(RSPI4, 1)) { df_flash_stuck = 1; return 0xFFFFFFFFu; } return SPDR32(RSPI4); }

static uint32_t df_flash_id(void)
{
    uint32_t v;
    if (!df_flash_begin(0x9F, 0)) return 0;
    v = SPDR32(RSPI4) & 0xFFFFFFu;                          /* the 3 ID bytes come out behind the opcode byte */
    df_rspi4_end();
    return v;
}

/* read n bytes (multiple of 4) at addr; buf may be NULL; returns the running CRC-32 state */
static uint32_t df_flash_read(uint32_t addr, uint8_t *buf, uint32_t n, uint32_t crc, uint32_t *last_used)
{
    if (!df_flash_begin(0x03, addr)) return crc;
    (void)SPDR32(RSPI4);                                    /* word clocked in under the command */
    df_flash_stuck = 0;
    for (uint32_t i = 0; i < n && !df_flash_stuck; i += 4) {     /* bounded by n; a module that stops shifting ends the read */
        uint32_t w = df_flash_word();
        uint8_t b[4] = { (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w };
        if (buf) { buf[i] = b[0]; buf[i + 1] = b[1]; buf[i + 2] = b[2]; buf[i + 3] = b[3]; }
        if (last_used && w != 0xFFFFFFFFu) *last_used = i + 4;
        crc = df_crc(crc, b, 4);
        if ((i & 0xFFF) == 0) pr_wdt_feed();
        if ((i & 0xFFFF) == 0 && pr_poll() != PR_RUN) break;
    }
    df_rspi4_end();
    if (df_flash_stuck) pr_printf("flash: RSPI4 stopped shifting during the read");
    return crc;
}

static const struct { uint32_t start, len; const char *what; } df_region[4] = {
    { 0x000000, 0x040000, "C5517 boot tables (DV DSP)" },
    { 0x040000, 0x040000, "SHARC program (DSP Program)" },
    { 0x080000, 0x100000, "DSP data" },
    { 0x180000, 0x080000, "FPGA bitstream" },
};

/* JEDEC ID + the first 16 bytes of each region; with `full` also CRC-32 + used length of each region */
static int df_flash_check(int full)
{
    uint32_t id = df_flash_id(), ok;
    ok = id == 0x9D6015u;
    pr_sdlog("IC553 JEDEC ID %06x %s", id, ok ? "= IS25LP016D" : id == 0xFFFFFFu || !id ? "(no answer: rail off / bus not reachable?)" : "(UNEXPECTED part)");
    if (!ok) return 0;
    for (int r = 0; r < 4; r++) {
        uint8_t h[16]; char t[9]; uint32_t crc, used = 0;
        df_flash_read(df_region[r].start, h, 16, 0, 0);
        for (int i = 0; i < 8; i++) t[i] = (h[i] >= 0x20 && h[i] < 0x7F) ? (char)h[i] : '.';
        t[8] = 0;
        pr_printf("IC553 %06x %s: %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x  \"%s\"", df_region[r].start, df_region[r].what,
                  h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7], h[8], h[9], h[10], h[11], h[12], h[13], h[14], h[15], t);
        if (!full) continue;
        crc = ~df_flash_read(df_region[r].start, 0, df_region[r].len, 0xFFFFFFFFu, &used);
        if (pr_quit() || df_flash_stuck) return 0;
        pr_sdlog("IC553 region %d %06x+%06x crc32 %08x used %x", r, df_region[r].start, df_region[r].len, crc, used);
    }
    return 1;
}

/* ---------------------------------------------------------------- FPGA configuration, Passive Serial
 * Stock FUN_2011d1d4: nCONFIG high, wait nSTATUS high; nCONFIG low, wait nSTATUS low; RSPI4 8-bit,
 * READ command 03 18 00 08 to IC553 (FUN_2011cf84); nCONFIG high, wait nSTATUS high; clock (stock:
 * 8 bytes by hand, then DMA with SPDCR.TXDMY, 0x80000 bytes at most) until CONF_DONE; stop; 100 ms.
 * The flash output SO is wired to DATA0 and RSPI4's clock to DCLK, so the CPU only clocks. */
#define DF_BITSTREAM_ADDR 0x180008u
#define DF_BITSTREAM_MAX  0x80000u
/* Bytes of DCLK after CONF_DONE went high. The device needs clock edges to finish its initialisation
 * (Cyclone 10 LP: tCD2UM, a few hundred cycles at most with the internal oscillator as the
 * initialisation clock). Stock does not stop at CONF_DONE at once either: its DMA transfer runs on until
 * the main loop notices the pin and stops it (FUN_2011d1d4), which is far more than 32 bytes at
 * 32 Mbit/s. 512 bytes = 4096 clocks = 128 us here. */
#define DF_POST_CLOCKS    512u
struct df_cfg { uint32_t clocked, crc, t_ms; int done, nstatus_fell; };

static void df_fpga_reset(void) { psr(2, P2_RBT_CFG, 0); }

static int df_fpga_arm(void)        /* the nCONFIG pulse; leaves nCONFIG LOW with nSTATUS low */
{
    psr(2, P2_RBT_CFG, P2_RBT_CFG);
    if (!df_wait_pin(2, P2_RBT_ST, 1, 3000)) { pr_printf("fpga: nSTATUS stays low with nCONFIG high (rails? FPGA?)"); df_fpga_reset(); return 0; }
    psr(2, P2_RBT_CFG, 0);
    if (!df_wait_pin(2, P2_RBT_ST, 0, 3000)) { pr_printf("fpga: nSTATUS does not follow nCONFIG low"); return 0; }
    return 1;
}

static int df_fpga_config_flash(struct df_cfg *c)
{
    uint32_t t0 = pr_ms(), n = 0, crc = 0xFFFFFFFFu, extra = 0;
    pr_memset(c, 0, sizeof *c);
    if (!df_fpga_arm()) return 0;
    df_rspi4_setup(0);
    SPDR8(RSPI4) = 0x03; SPDR8(RSPI4) = (uint8_t)(DF_BITSTREAM_ADDR >> 16); SPDR8(RSPI4) = (uint8_t)(DF_BITSTREAM_ADDR >> 8); SPDR8(RSPI4) = (uint8_t)DF_BITSTREAM_ADDR;
    SPCR(RSPI4) = 0x48;
    if (!df_wait_rx(RSPI4, 4)) { df_rspi4_end(); pr_printf("fpga: RSPI4 does not shift"); return 0; }
    for (int i = 0; i < 4; i++) (void)SPDR8(RSPI4);
    psr(2, P2_RBT_CFG, P2_RBT_CFG);
    if (!df_wait_pin(2, P2_RBT_ST, 1, 3000)) { df_rspi4_end(); df_fpga_reset(); pr_printf("fpga: nSTATUS does not rise after nCONFIG"); return 0; }
    while (n < DF_BITSTREAM_MAX) {
        uint8_t b[8];
        for (int i = 0; i < 8; i++) SPDR8(RSPI4) = 0xFF;    /* TX FIFO depth 8; MOSI goes to the flash SI: ignored in a read */
        if (!df_wait_rx(RSPI4, 8)) break;
        for (int i = 0; i < 8; i++) b[i] = SPDR8(RSPI4);
        n += 8;
        if (c->done) { if (++extra >= DF_POST_CLOCKS / 8u) break; continue; }   /* clock on after CONF_DONE, see DF_POST_CLOCKS */
        crc = df_crc(crc, b, 8);
        if (REG16(GPIO_PPR(2)) & P2_RBT_BT) { c->done = 1; c->clocked = n; c->crc = ~crc; continue; }
        if ((n & 0xFF) == 0) {
            if (!(REG16(GPIO_PPR(2)) & P2_RBT_ST)) { c->nstatus_fell = 1; break; }      /* FPGA reports a bitstream error */
            pr_wdt_feed();
            if ((n & 0x7FFF) == 0 && pr_poll() != PR_RUN) break;
        }
    }
    df_rspi4_end();
    if (!c->done) { c->clocked = n; c->crc = ~crc; df_fpga_reset(); }
    df_rspi_off(RSPI4);                                     /* stock FUN_2011d128; nCONFIG stays high when configured */
    c->t_ms = pr_ms() - t0;
    if (c->done) pr_delay_ms(100);                          /* stock: 100 ms after CONF_DONE */
    return c->done;
}

/* The same from an image in RAM (uploaded by the host, e.g. a file from the SD card), bit-banged:
 * DCLK = P4_0 and DATA0 = P4_3 as port outputs, IC553 deselected (CE# = P4_1 high) so that its SO
 * is high-impedance. Image: "O7BS", length, CRC-32 of the data, flags (bit 0: bytes are stored as
 * in IC553 = send the MSB first; clear: plain .rbf = LSB first), data. */
struct df_img { uint32_t magic, len, crc, flags; uint8_t data[]; };
#define DF_IMG_MAGIC 0x5342374Fu
static int df_fpga_config_ram(const struct df_img *im, struct df_cfg *c)
{
    uint32_t t0 = pr_ms(), n;
    const uint32_t ck = P4_RBT_CK, d0 = P4_RBT_DI;
    pr_memset(c, 0, sizeof *c);
    if (im->magic != DF_IMG_MAGIC || im->len < 0x1000 || im->len > DF_BITSTREAM_MAX) { pr_printf("fpga: no bitstream image at %x", (uint32_t)im); return 0; }
    for (n = 0; n < im->len; n += 0x1000) { c->crc = ~df_crc(~c->crc, im->data + n, im->len - n < 0x1000 ? im->len - n : 0x1000); pr_wdt_feed(); }
    if (c->crc != im->crc) { pr_printf("fpga: image CRC %08x, header says %08x - not used", c->crc, im->crc); return 0; }
    if (!df_fpga_arm()) return 0;
    rmw16(GPIO_PMC(4), 0xF, 0);
    psr(4, P4_RBT_CS | P4_RBT_DO | ck | d0, P4_RBT_CS | P4_RBT_DO);
    rmw16(GPIO_PM(4), P4_RBT_CS | P4_RBT_DO | ck | d0, 0);  /* CE# high first: the flash stays off the DATA0 line */
    psr(2, P2_RBT_CFG, P2_RBT_CFG);
    if (!df_wait_pin(2, P2_RBT_ST, 1, 3000)) { pr_printf("fpga: nSTATUS does not rise after nCONFIG"); goto out; }
    for (n = 0; n < im->len + DF_POST_CLOCKS; n++) {
        uint32_t v = n < im->len ? im->data[n] : 0xFFu;
        for (int i = 0; i < 8; i++) {
            uint32_t bit = (im->flags & 1u) ? (v >> (7 - i)) & 1u : (v >> i) & 1u;
            REG32(GPIO_PSR(4)) = ((ck | d0) << 16) | (bit ? d0 : 0);    /* DCLK low + data */
            REG32(GPIO_PSR(4)) = (ck << 16) | ck;                       /* DCLK high: the FPGA samples */
        }
        if (!c->done && (REG16(GPIO_PPR(2)) & P2_RBT_BT)) { c->done = 1; c->clocked = n + 1; n = im->len; rmw16(GPIO_PM(4), 0, d0); }
        if ((n & 0x3F) == 0) {
            pr_wdt_feed();
            if (!c->done && !(REG16(GPIO_PPR(2)) & P2_RBT_ST)) { c->nstatus_fell = 1; break; }
            if ((n & 0x1FFF) == 0 && pr_poll() != PR_RUN) break;
        }
    }
out:
    psr(4, ck, 0);
    rmw16(GPIO_PM(4), 0, P4_RBT_CS | P4_RBT_DO | ck | d0);  /* the four RBT pins are inputs again (pull-ups R583-R586) */
    if (!c->done) { c->clocked = n; df_fpga_reset(); }
    c->t_ms = pr_ms() - t0;
    if (c->done) pr_delay_ms(100);
    return c->done;
}

/* ---------------------------------------------------------------- RSPI3: FPGA / IF-DSP command port
 * Stock FUN_20119304 (set-up) and the FUN_20118e68 / FUN_2011913c state machine: 32-bit words as
 * four 8-bit frames, MSB first; HSK0 high = a reply word is waiting, fetched by clocking FFFFFFFF. */
static void df_rspi3_setup(void)
{
    REG8(STBCR10) &= (uint8_t)~B(4); (void)REG8(STBCR10);
    rmw16(GPIO_PBDC(3), 0xF, 0); rmw16(GPIO_PFC(3), 0, 0xF);
    rmw16(GPIO_PFCE(3), 0, 0xF); rmw16(GPIO_PFCAE(3), 0, 0xF);  /* alternative 8 = RSPCK3 / SSL30 / MOSI3 / MISO3 */
    rmw16(GPIO_PIPC(3), 0, 0xF); rmw16(GPIO_PMC(3), 0, 0xF);
    SPCR(RSPI3) = 0; SPCR(RSPI3) = 0x08; SPPCR(RSPI3) = 0x20; SPBR(RSPI3) = 1; SPDCR(RSPI3) = 0x20;
    SPCKD(RSPI3) = 0; SSLND(RSPI3) = 0; SPND(RSPI3) = 0; SPSCR(RSPI3) = 0;
    SPCMD0(RSPI3) = 0xE70C; SPSCR(RSPI3) = 0;
    SPBFCR(RSPI3) = 0xF2; SPBFCR(RSPI3) = 0x32; SSLP(RSPI3) = 0;
    SPCR(RSPI3) = 0x08;
}
static int df_rspi3_word(uint32_t tx, uint32_t *rx)
{
    uint32_t v = 0;
    SPCR(RSPI3) = 0x48;                                     /* stock 0xE8 (with interrupt enables) */
    SPDR8(RSPI3) = (uint8_t)(tx >> 24); SPDR8(RSPI3) = (uint8_t)(tx >> 16); SPDR8(RSPI3) = (uint8_t)(tx >> 8); SPDR8(RSPI3) = (uint8_t)tx;
    if (!df_wait_rx(RSPI3, 4)) { SPCR(RSPI3) = 0x08; return 0; }
    for (int i = 0; i < 4; i++) v = (v << 8) | SPDR8(RSPI3);
    SPCR(RSPI3) = 0x08;
    if (rx) *rx = v;
    return 1;
}
/* stock FUN_20119520(sel, flag): word 02 00 00 (flag<<7 | sel<<4) = who is connected to IC553 behind
 * the FPGA: sel 3 = C5517 boots itself, 1 = SHARC listens while the CPU clocks the flash, 2 = run */
static int df_mux(uint32_t sel, uint32_t flag)
{
    uint32_t w = 0x02000000u | (flag & 1u) << 7 | (sel & 3u) << 4;
    int ok = df_rspi3_word(w, 0);
    pr_printf("rspi3: boot select word %08x %s", w, ok ? "sent" : "NOT sent (RSPI3 does not shift)");
    return ok;
}
#endif
