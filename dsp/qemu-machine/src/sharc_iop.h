/*
 * ADSP-2147x IOP peripherals for the SHARC core (host-independent).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SHARC_IOP_H
#define SHARC_IOP_H

#include "sharc_core.h"

#define SHARC_IOP_WORDS 0x40000u

/* IOP register addresses used here (ADSP-2147x, same as 2146x for these blocks) */
#define IOP_SPCTL0      0x0C00
#define IOP_SPICTL      0x1000
#define IOP_SPIFLG      0x1001
#define IOP_SPISTAT     0x1002
#define IOP_TXSPI       0x1003
#define IOP_RXSPI       0x1004
#define IOP_SPIBAUD     0x1005
#define IOP_RXSPI_SHADOW 0x1006
#define IOP_IISPI       0x1080
#define IOP_IMSPI       0x1081
#define IOP_CSPI        0x1082
#define IOP_CPSPI       0x1083
#define IOP_SPIDMAC     0x1084
#define IOP_SPICTLB     0x2800
#define IOP_SPIFLGB     0x2801
#define IOP_SPISTATB    0x2802
#define IOP_TXSPIB      0x2803
#define IOP_RXSPIB      0x2804
#define IOP_SPIBAUDB    0x2805
#define IOP_IISPIB      0x2880
#define IOP_IMSPIB      0x2881
#define IOP_CSPIB       0x2882
#define IOP_CPSPIB      0x2883
#define IOP_SPIDMACB    0x2884
#define IOP_PMCTL       0x2000
#define IOP_PMCTL1      0x2001
#define IOP_FIRCTL1     0x5000
#define IOP_CPFIR       0x501C
#define IOP_SYSCTL      0x30024
#define IOP_REVPID      0x30026

typedef struct SharcIop SharcIop;

/* host-side hooks (all optional) */
typedef struct {
    void *opaque;
    /* SPIB slave: the core queued a TX word for the next host frame */
    void (*flags_changed)(void *opaque, uint32_t flags);
    /* SPORT word on a board net (DAI pin). The net is named by the Icom slot that uses it
     * (sport 0..7, ch 0 = A / 1 = B: e.g. 2,0 = DFX_TXIF on DAI_P03), whichever SPORT the
     * program routes there through the SRU (sharc_iop.c sport_route) */
    void (*sport_tx)(void *opaque, int sport, int ch, uint32_t word);
    /* SPORT receive word from a board net (pull, same naming); false = the queue / zero */
    bool (*sport_rx)(void *opaque, int sport, int ch, uint32_t *word);
    /* primary SPI master: exchange one word with the device on the DPI pins
     * (default: built-in SPI NOR on spi_flash) */
    uint32_t (*spi_xfer)(void *opaque, uint32_t tx, int bits, bool cs);
    /* TWI master transfer (address, write data / read buffer) */
    int (*twi_xfer)(void *opaque, uint8_t addr, bool rd, uint8_t *buf, int len);
    void (*log)(void *opaque, const char *msg);
    /* UART0 transmit: one character left the TX shift register (8 bits, or 5..8 per WLS) */
    void (*uart_tx)(void *opaque, uint32_t ch);
    /* TWI: an I2C slave on a bus. bus 0 = SCL/SDAT (DPI_P13/P14, IC251), 1 = SCL2/SDAT2
     * (DPI_P10/P11, IC301). Return true = ACK (address phase: rd/wr byte 0 is the address;
     * write: one data byte; read: *val is the byte sent). Optional: without it the built-in
     * AK4951 models at 0x12 answer on both buses (the IC-705's codecs). */
    bool (*twi_byte)(void *opaque, int bus, int addr, int phase, bool rd, uint8_t *val);
    /* watchdog expiry (WDTCTL.WDTEN, count reached zero): the board may reset the DSP */
    void (*wdt_expired)(void *opaque);
} SharcIopHost;

/* SPORT channel buffer (core-driven transfers, HWR 11 "Buffers": data register + shifter) */
typedef struct {
    uint32_t q[2];      /* q[0] = oldest (shifter side for TX) */
    int n;
    uint32_t last;      /* last word read by the core (BHD = 1 re-read) */
    uint32_t pack;      /* PACK: first 16-bit half received / second half to send */
    bool pack_have;
    bool derr;          /* DERR_x (sticky until SPERRCTL RW1C / disable) */
    uint32_t last_slot; /* last slot driven on its pin (internal loopback source) */
} SharcSpBuf;

/* SRU routing of one SPORT data channel to the board, recomputed when the SRU changes */
typedef struct {
    uint8_t ntx;        /* DAI pins this channel drives (board nets of those pins) */
    int8_t tx_net[4];   /* net index (Icom slot sp*2+ch) or -1 (no board net on the pin) */
    int8_t rx_kind;     /* 0 = zero/LOW, 1 = HIGH, 2 = board net, 3 = loopback of a channel */
    int8_t rx_net;      /* net index (rx_kind 2) or source channel sp*2+ch (rx_kind 3) */
} SharcSpRoute;

/* GP timer (HWR 17) */
typedef struct {
    bool en;
    uint64_t t0;        /* core cycle of the last (re)load */
    uint64_t due;       /* next event cycle, UINT64_MAX = none */
    int phase;          /* PWM_OUT: 0 = width (asserted), 1 = rest of the period */
    uint32_t prd, w;    /* latched period / width */
    bool out;           /* TIMERx_O level */
    uint32_t cnt;       /* EXT_CLK count */
    int cap_state;      /* WDTH_CAP: 0 wait leading edge, 1 in pulse, 2 after trailing edge */
    bool in_level;
} SharcGpTimer;

typedef struct {
    bool active;        /* DMA running */
    bool rx;
    bool pci;           /* interrupt when the current TCB completes */
} SharcDmaCh;

#define SHARC_SPQ 256
typedef struct {
    uint32_t buf[SHARC_SPQ];
    int rd, n;
} SharcSportQ;

struct SharcIop {
    SharcCore *core;
    SharcIopHost host;
    uint32_t *reg;              /* SHARC_IOP_WORDS backing store */
    bool verbose;
    uint32_t *nrd, *nwr;        /* access statistics */
    unsigned nirq[19];

    /* primary SPI: master to the configuration flash */
    const uint8_t *spi_flash;   /* whole dsp.image.bin */
    uint32_t spi_flash_len;
    int fl_state;
    uint8_t fl_cmd;
    uint32_t fl_addr, fl_bytes;
    bool spi_cs, spiflg_cs;
    SharcDmaCh spi_dma;
    /* primary SPI as slave (the SPI-slave boot): words clocked in by the host */
    unsigned spi_slave_words, spi_slave_dma, spi_slave_lost, spi_slave_ovf;
    uint32_t spi_rxfifo[4];     /* receive DMA FIFO (filled from RXSPI while the count is 0) */
    int spi_rxfifo_n;
    /* IC553 routing by the FPGA as the DSP sees it (0 = none, 2 = DSP SPI master <-> flash);
     * with flash_gate the built-in flash answers only in route 2 */
    int flash_route;
    bool flash_gate;
    unsigned fl_offroute;

    /* SPIB: slave on the CPU link */
    SharcDmaCh spib_dma;
    uint32_t spib_txbuf;
    unsigned spib_frames;
    int spib_pos;
    uint32_t spib_acc, spib_cur_tx;
    bool spib_in_frame, spib_skip;
    bool spib_cs_word;          /* open705 2026-12-08: 0 (default) = the CPU's RSPI3 negates SSL (DSPCS) after EVERY byte, as on
                                 * the radio; 1 = SSL held over the host's whole frame (the old model; runner --spib-cs-word) */
    uint32_t spib_txq[16];      /* TX DMA prefetch FIFO */
    unsigned sp_noclk;          /* (23I) SR_SPORT_NOCLK: SPORTs without SCLK / FS */
    unsigned sp_rxstuck;        /* (24C) SR_SPORT_RXSTUCK: SPORTs whose receive buffers never run empty */
    bool sp_fsbtx_off;          /* (25K) SR_SPORT_FSBTX=0: no FS_BOTH coupling of the two transmit channels (sport_frame_one) */
    uint32_t sp_fsbtx_skip;     /* (25K) transmit frames suppressed by FS_BOTH (a channel empty at the frame start: both send 0) */
    int sp_late_sp;             /* (23K) SR_SPORT_LATE=sp:n: channel A of SPORT sp shifts nothing in its first n enabled frames */
    unsigned sp_late_n, sp_late_left;
    bool sp_late_armed;
    int sp_slip_sp, sp_slip_ch;  /* (23Q) SR_SPORT_SLIP=sp:ch:k: receive channel ch of SPORT sp loses its k-th word (once) */
    unsigned sp_slip_at, sp_slip_cnt;
    int spib_txq_rd, spib_txq_n;

    /* SPORTs: 8 x 2 channels */
    SharcDmaCh sp_dma[8][2];
    SharcSportQ sp_rxq[8][2];
    unsigned sp_txcount[8][2];

    /* TWI master: register writes to the codecs (target 0 = 0x12 AK4951, 1 = 0x18 the other
     * board variant's codec; second index = bus: 0 = IC251 SCL/SDAT, 1 = IC301 SCL2/SDAT2) */
    uint8_t twi_regs[2][2][128];
    bool twi_set[2][2];
    int twi_n, twi_ptr;
    unsigned twi_writes;

    uint64_t fir_runs;
    uint32_t last_flags;
    uint64_t now, frames;
    uint64_t frame_acc;
    uint32_t core_hz, frame_hz;

    /* ---- datasheet-level additions (2026-11-23, docs/research/sharc_chip_status.md) ---- */
    /* timed events: absolute core cycles (UINT64_MAX = none); next_due = their minimum */
#define SH_EV_SPORT0 0          /* 0..7: SPORTs on their own frame clock */
#define SH_EV_TMR0 8            /* 8, 9: GP timers */
#define SH_EV_TWI 10
#define SH_EV_UART_TX 11
#define SH_EV_MTM 12
#define SH_EV_WDT 13
#define SH_EV_IRQLVL 14         /* level-sensitive IRQ2-0 re-sampling */
#define SH_EV_SPI 15            /* primary SPI core transfer in progress */
#define SH_EV_SPIB 16           /* SPIB master core transfer */
#define SH_EV_FFT 17            /* FFT accelerator repeat mode: the next frame */
#define SH_EV_N 18
    uint64_t due[SH_EV_N];
    uint64_t next_due;

    /* SPORTs */
    SharcSpBuf spb[8][2];
    SharcSpRoute sproute[8][2];
    bool route_dirty;
    uint16_t pin_thru[16];      /* open705 (wide IQ): per receive net, the transmit nets whose DAI pin is routed straight
                                 * from this net's pin (SRU group D code DAI_PBxx_O, pin buffer enabled) */
    uint8_t sp_clk[8];          /* 0 = board BCLK/FRM (the FPGA's 48 kHz frame), 1 = own period,
                                 * 2 = no frame clock */
    uint64_t sp_period[8];      /* frame period in core cycles (sp_clk 1) */
    uint32_t sp_err_ovf, sp_err_unf;

    /* GP timers, IRQ pins, DPI */
    SharcGpTimer gpt[2];
    uint8_t irq_pin;            /* FLAG2-0 pin levels as last sampled for IRQ2-0 */
    uint8_t flag_pins;          /* the dedicated FLAG3-0 balls (F13 B13 E14 C12: not connected on
                                 * the 705, SM p.81; idle high) */
    bool psvs;                  /* DPI_P12 (PSVS) level from the board */
    uint16_t dpi_misc;          /* MISCB8-0 levels (DPI_INT13-5) */
    uint8_t dpi_evt;            /* UART TX/RX, TWI interrupt outputs (DPI_INT0/2/4) */
    unsigned tmrexp_pulses;

    /* TWI master */
    int twi_state;              /* 0 idle, 1 address, 2 data, 3 stop */
    uint8_t twi_txf[2], twi_rxf[2];
    int twi_txn, twi_rxn;
    int twi_bus;                /* bus of the transfer (-1 = no TWI pins routed) */
    int twi_byte_n;             /* bytes of the current transfer */
    uint8_t twi_reg_ptr[2];     /* AK4951 register pointer per bus */
    uint8_t ak_regs[2][0x50];   /* AK4951 register files (IC251, IC301) */
    bool twi_irq_out;
    unsigned twi_xfers, twi_naks;

    /* UART0 */
    uint8_t uart_rbr, uart_thr, uart_tsr;
    bool uart_thr_full, uart_tsr_busy, uart_dr, uart_irq_out;
    uint8_t uart_lsr_sticky;
    bool uart_thre_ack;         /* THRE interrupt cleared by an IIR read */
    unsigned uart_chars;

    /* MTM, watchdog */
    bool wdt_unlocked, wdt_en;
    uint64_t wdt_t0;            /* cycle of the last WDTCURCNT (re)load */
    uint32_t wdt_cur0;
    unsigned wdt_expiries;
    /* primary SPI core transfer timing */
    uint32_t spi_rx_pending;
    int spi_busy;               /* 1 = core transfer, 2 = DMA completion pending */
    unsigned spi_dma_words;
    uint32_t spib_rx_pending;
    uint32_t spi_slave_miso;    /* the word the slave shifted out with the last host word */
    /* PLL: CCLK from PMCTL (core_hz = the time base: 245.76 MHz ticks) */
    uint32_t dai_frm_mask, dai_spfs_mask[8];   /* DAI_INT inputs routed from FRM / SPORT FS */
    uint32_t clkin_hz, cclk_hz;
    uint32_t pll_m, pll_d;
    bool pll_indiv, pll_bp;
    uint64_t stall_acc;
    uint64_t last_insns;
    double iir_coef[24][12][7]; /* IIR accelerator: coefficient + state memory per channel */
    bool iir_loaded[24];
    float fft_tw[4096];         /* FFT accelerator twiddle memory (Re, Im per CF[k]) */
    bool fft_have_coef;
    unsigned fft_runs;
    uint32_t fft_rpt_icp, fft_rpt_iskip, fft_rpt_ocp;   /* FFT_RPT: where the next frames start */
    bool spi_ds_low;            /* SPI_DS_I seen low while a master with ISSEN (MODF) */
    bool in_events;             /* inside iop_events (tick): no slice stop needed */
};

void sharc_iop_init(SharcIop *s, SharcCore *core);
void sharc_iop_reset(SharcIop *s);
void sharc_iop_tick(SharcIop *s, uint64_t cycles);
uint64_t sharc_iop_cycles_to_next_event(SharcIop *s);
void sharc_iop_report(SharcIop *s);
/* host -> SHARC SPIB: one 32-bit frame; returns the MISO word clocked out during it */
uint32_t sharc_iop_spib_frame(SharcIop *s, uint32_t mosi);
uint32_t sharc_iop_spib_peek(SharcIop *s);
/* host -> SHARC SPIB: one byte clocked (SPI word length from SPICTLB.WL); cs_start/cs_end
 * mark the first/last byte of the host's SPIDS frame */
uint8_t sharc_iop_spib_byte(SharcIop *s, uint8_t mosi, bool cs_start, bool cs_end);
/* host -> SHARC: SPORT receive word */
void sharc_iop_sport_rx(SharcIop *s, int sport, int ch, uint32_t word);
/* FLAGn input level (pins configured as inputs only) */
void sharc_iop_set_flag_in(SharcIop *s, int n, bool level);
/* DPI interrupt latch bit (DPI_IRPTL), raises DPII when enabled in DPI_IRPTL_RE */
void sharc_iop_dpi_irq(SharcIop *s, int bit);
/* PSVS on DPI_P12 (board): the level reaches whatever SRU2 routes from DPI_PB12_O (MISCBx ->
 * DPI_INTx edge interrupts per DPI_IMASK_RE/FE, timer inputs) */
void sharc_iop_psvs(SharcIop *s, bool level);
/* the dedicated FLAG3-0 balls (IRQ2-0 inputs when SYSCTL.IRQxEN): not connected on the 705 */
void sharc_iop_set_flag_pin(SharcIop *s, int n, bool level);
/* UART0 receive: one character arrives on UART0_RX_I */
void sharc_iop_uart_rx(SharcIop *s, uint32_t ch);
/* SPORT routing of a board net (index = Icom slot sp*2+ch): for the debug report */
void sharc_iop_route_report(SharcIop *s, char *buf, int len);

/* primary SPI in slave mode: one word clocked in by the host, `wire` = the 32 bits in wire order
 * (first bit in bit 31); SPICTL.MSBF decides how they fill the word */
void sharc_iop_spi_slave_word(SharcIop *s, uint32_t wire);
/* the boot ROM's set-up for SPI-slave boot (BOOT_CFG = 000): receive DMA of the 256-instruction
 * kernel into the IVT (HWR tables 24-6, 24-9, 24-10) */
void sharc_iop_boot_spi_slave(SharcIop *s);
uint32_t sharc_iop_read(void *opaque, uint32_t addr);
void sharc_iop_write(void *opaque, uint32_t addr, uint32_t v);

#endif
