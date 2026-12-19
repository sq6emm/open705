/*
 * TMS320C5517 on-chip peripherals (I/O space) -- host-independent model.
 *
 * Register map and behaviour: TI SPRUH16B (C5517 TRM) and SPRS727C (data manual); see
 * docs/research/c55x_core.md section 5 and docs/research/c55x_status.md for the coverage.
 * Used by c55x.c (QEMU board glue) and tools/c55x/c55x_run.c. No QEMU headers.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef C55X_PERIPH_H
#define C55X_PERIPH_H

#include <stdint.h>
#include <stdbool.h>
#include "c55x_core.h"

/* host callbacks for the board */
typedef struct C55Host {
    void *opaque;
    /* legacy SPI master (SPI_CS0..3): chip select level change and one byte exchanged */
    void (*spi_cs)(void *opaque, int cs, bool active);
    uint8_t (*spi_xfer)(void *opaque, int cs, uint8_t mosi);
    /* GPIO output levels changed (bit n = GPn, only pins configured as outputs) */
    void (*gpio_out)(void *opaque, uint32_t level, uint32_t dir);
    void (*log)(void *opaque, const char *msg);
    /* I2S module n (0 = I2S0, 1 = I2S2, 2 = I2S3): one frame-sync period on the pins. tx = the
     * words shifted out on I2Sn_DX during it (L, R; 32-bit, left-justified: a W-bit sample is
     * the top W bits), rx = the words to shift in from I2Sn_RX (same format). NULL: DX
     * discarded, RX reads 0. */
    void (*i2s_frame)(void *opaque, int n, const uint32_t tx[2], uint32_t rx[2]);
    /* watchdog timeout: the whole chip resets except the RTC ([TRM] 14.3.1); the host resets
     * the core and peripherals and runs the boot ROM again. NULL: logged only. */
    void (*wd_reset)(void *opaque);
    /* UART TX pin: one character fully shifted out (NULL: discarded). Not wired on the IC-705
     * (test pad only, [SM] p.84). */
    void (*uart_tx)(void *opaque, uint8_t ch);
    /* I2C bus devices (master transfers): START + address phase (returns the slave's ACK), one
     * data byte written (returns ACK), one byte read, STOP. NULL: no device answers (NACK on the
     * address, reads 0xFF). */
    bool (*i2c_start)(void *opaque, uint16_t addr, bool read);
    bool (*i2c_write)(void *opaque, uint8_t byte);
    uint8_t (*i2c_read)(void *opaque);
    void (*i2c_stop)(void *opaque);
    /* McSPI master: one word of `bits` bits (MSB first) on channel ch's chip select; returns the
     * word read from SOMI. NULL: no slave, the line reads all ones [G]. cs: chip select ch
     * active / inactive (EPOL applied by the caller's view: true = asserted). */
    uint32_t (*mcspi_xfer)(void *opaque, int ch, int bits, uint32_t mosi);
    void (*mcspi_cs)(void *opaque, int ch, bool active);
    /* UART: RTS output level (true = asserted, low on the pin) and break on TX (LCR.BC) */
    void (*uart_rts)(void *opaque, bool active);
    void (*uart_break)(void *opaque, bool on);
} C55Host;

/* DMA channel state ([TRM] 3): controller n = 0..3, channel m = 0..3 */
typedef struct C55DmaCh {
    bool run;                   /* EN = 1 and the block not finished */
    bool pend;                  /* a burst is due at next_at (event or free-running) */
    uint32_t src, dst;          /* current byte addresses */
    uint32_t ssa0, dsa0;        /* start addresses for AUTORLD */
    uint32_t done;              /* bytes moved in this block */
    uint64_t next_at;           /* CPU cycle of the due burst */
    uint64_t busy_until;        /* end of the burst in progress (events before it are dropped) */
    uint64_t end_at;            /* completion of a ping half / the block (UINT64_MAX none) */
    int end_kind;               /* 1 = ping half done, 2 = block done */
    uint64_t bursts, dropped;
} C55DmaCh;

/* I2S modules ([TRM] 7): 0 = I2S0 (0x2800), 1 = I2S2 (0x2A00), 2 = I2S3 (0x2B00) */
#define C55_I2S_N 3
typedef struct C55I2S {
    double ext_fs;              /* slave mode: frame-sync rate the board supplies (0 = none) */
    double next_at;             /* CPU cycle of the next frame (< 0: not scheduled) */
    bool on;                    /* ENABLE seen: frames running */
    uint32_t txq[2][8];         /* serialiser pipeline per channel (bus words) */
    int txn;                    /* words in the pipeline */
    uint32_t rxacc[2][4];       /* received samples of the current pack group */
    uint32_t rxbuf[2][4];       /* receive buffer register (one group behind the pins) */
    bool rxbuf_full;
    int pk;                     /* frame within the pack group */
    uint32_t pin[2];            /* last words on DX (held while the module's clock is stopped) */
    bool tx_written, rx_read;   /* data registers serviced since the last event */
    uint64_t frames, tx_events, rx_events, ouerr;
} C55I2S;

#define C55_CG_N 25             /* clock domains: PCGCR1 bits 0-14, PCGCR2 bits 0-7 at 16-23, 24 =
                                   the analog registers (7000h-70FFh) */
typedef struct C55Periph {
    C55Core *cpu;
    C55Host host;
    uint16_t io[0x10000];       /* backing store of every I/O register (reset values applied) */
    /* system */
    uint16_t bmr;               /* boot-mode latch (EM_A[20:15] straps) */
    bool clksel;                /* CLK_SEL pin */
    double clkin_hz;            /* CLKIN (12.288 MHz on the IC-705) */
    /* SPI */
    bool spi_frame;             /* chip select asserted, frame in progress */
    int spi_cs;
    uint16_t spi_ccnt;
    uint64_t spi_busy_until;    /* CPU cycle when the current character ends */
    uint32_t spi_rx;
    uint64_t prcr_until;        /* PRCR reset release (CPU cycle) */
    /* McSPI ([TRM] 9): channels 0-2, one shift register, the shared 128-byte FIFO */
    struct {
        struct {
            bool txf, rxf;      /* transmitter register full, receiver register full */
            uint32_t tx, rx;    /* register contents (32 bits: L/U halves) */
            bool loaded;        /* TX written since the channel was enabled (underflow rule) */
            bool eot;           /* CHxSTAT.EOT */
            bool first;         /* no word since the channel was enabled (INITDLY) */
        } ch[3];
        uint32_t last_tx;       /* slave: last word shifted out (repeated on underflow) [G] */
        int fch;                /* channel owning the FIFO (-1: none) */
        uint32_t ftx[128], frx[128];
        int ftx_r, ftx_n, frx_r, frx_n;
        bool tx_armed, rx_armed;    /* TX_EMPTY / RX_FULL may rise again (9.4.4.1) */
        int tx_left, rx_left;       /* accesses before they re-arm */
        uint32_t wdone;         /* words through the FIFO (XFERLEVELU.WCNT) */
        bool eow;               /* WCNT reached: the FIFO channel is halted */
        bool busy, held;        /* master: word in the shift register / done but RX full (turbo) */
        int cur, rr;            /* channel of the word, last channel granted (round robin) */
        uint32_t sh;            /* shift register (word going out) */
        uint32_t held_rx;
        uint64_t end_at;        /* end of the word in progress (UINT64_MAX none) */
        bool line;              /* interrupt line level */
        bool cs[3];             /* master chip-select levels driven (true = active) */
    } mcspi;
    uint64_t mcspi_words;
    /* GPIO */
    uint32_t gpio_in;           /* pin levels driven from outside */
    bool gpio_irq_line;         /* GPIO interrupt line (IOINTFLG != 0) */
    /* general-purpose timers 0-2 ([TRM] 14.2) */
    struct {
        bool run;               /* counting (START read-back) */
        uint64_t t0;            /* CPU cycle of the last load of cnt0 */
        uint32_t cnt0;          /* counter value at t0 */
        double cpt;             /* CPU cycles per counter tick (prescaler, input clock) */
        uint64_t exp_at;        /* CPU cycle of the next expiry (UINT64_MAX = none) */
    } tim[3];
    /* SAR ADC ([TRM] 12) */
    bool sar_conv;              /* conversion sequence running (ADCSTRT) */
    uint64_t sar_busy_at, sar_done_at;
    uint16_t sar_mv[4];         /* GPAIN0..3 pin voltages in mV (0 V on the IC-705: pull-downs) */
    C55I2S i2s[C55_I2S_N];
    /* watchdog ([TRM] 14.3): lock state machines of WDKCKLK / WDSVLR / WDENLOK / WDPSLR */
    struct {
        int keys[4];            /* keys accepted so far per lock register */
        bool open[4];           /* control register unlocked for one write */
        uint64_t exp_at;        /* CPU cycle of the timeout (UINT64_MAX = not counting) */
        uint64_t timeouts;
    } wd;
    /* DMA controllers 0-3 x 4 channels ([TRM] 3, 1.7.4) */
    C55DmaCh dma[4][4];
    uint64_t dma_ctl_busy[4];   /* controller n busy with a burst until this cycle */
    int dma_rr[4];              /* channel serviced last (round-robin arbitration) */
    bool dma_any;               /* some channel running (fast path for the event hooks) */
    /* UART ([TRM] 15) */
    struct {
        uint8_t rxf[16], txf[16];
        int rxn, txn;
        uint8_t fcr;            /* FIFOEN, DMAMODE1, RXFIFTL as written */
        bool tsr_busy;
        uint8_t tsr;
        uint64_t tsr_end;       /* CPU cycle the character in TSR is out */
        uint64_t to_at;         /* receiver time-out deadline (UINT64_MAX none) */
        bool cti, thre_ack, line;
        uint8_t rxe[16];        /* error bits (LSR BI) per received character */
        bool rts, rts_off;      /* RTS output (true = active), autoflow deasserted it */
        uint64_t brk_at;        /* loopback: break character due (UINT64_MAX none) */
        uint64_t tx_chars, rx_chars;
    } uart;
    bool uart_cts_pin;          /* CTS input from the board (true = active / low); default active */
    /* I2C ([TRM] 6) */
    struct {
        int st;                 /* I2C_* state */
        uint64_t at;            /* CPU cycle of the next step (UINT64_MAX none) */
        uint32_t bit_cyc;       /* SCL period in CPU cycles (latched at IRS 0 -> 1) */
        uint32_t cnt;           /* internal data counter */
        bool dxr_full;          /* ICDXR written since the last ICDXR -> ICXSR copy */
        uint8_t xsr, rsr;
        bool rsr_full, rx, line;
        uint64_t bytes;
    } i2c;
    /* RTC ([TRM] 11): runs on its own 32.768 kHz clock, not reset with the chip */
    struct {
        uint16_t ms, sec, min, hour, day, mon, year;   /* binary */
        uint16_t tbuf[7], abuf[7];                     /* write buffers (BCD) */
        /* time keeping in exact integers, so that the count does not depend on when the
         * peripherals are advanced: SYSCLK = num / den Hz, each CPU cycle adds 1024 * den to
         * acc, a tick every num (acc < num, the progress to the next tick at cycle cyc) */
        uint64_t acc, num, den;
        uint64_t cyc;
        uint64_t next_at;       /* CPU cycle of the next tick that sets a flag (UINT64_MAX) */
        bool line, wakeup;
    } rtc;
    /* clock gating ([TRM] 1.5.3.2): bit n = clock domain CG_* (c55x_periph.c) stopped */
    uint32_t gmask;
    uint64_t gate_at[C55_CG_N]; /* CPU cycle the domain's clock stopped (its deadlines shift by
                                   the stopped time when it restarts) */
    uint16_t last_rd[C55_CG_N]; /* last value read from the domain while clocked ([TRM] 1.2.2) */
    uint32_t gated_acc;         /* accesses to stopped modules (the first few are logged) */
    bool sysclk_off;            /* PCGCR1.SYSCLKDIS: everything stopped until WAKEUP rises */
    bool in_adv;                /* c55p_advance running (DMA I/O accesses re-enter the bus) */
    uint64_t adv_t;             /* the deadline c55p_advance is processing */
    /* statistics */
    uint64_t io_reads, io_writes;
    uint32_t clk_gen;           /* clock generator register writes (host re-bases its time scale) */
    uint64_t clk_cyc;           /* CPU cycle of the last one */
    uint32_t unk_log;           /* accesses to unmodelled registers logged so far */
    bool iolog;                 /* log every I/O write (debug) */
} C55Periph;

void c55p_init(C55Periph *p, C55Core *cpu, const C55Host *host);
void c55p_reset(C55Periph *p);
uint16_t c55p_read(void *opaque, uint16_t addr);
void c55p_write(void *opaque, uint16_t addr, uint16_t val);
/* system clock in Hz from the clock generator registers */
double c55p_sysclk_hz(const C55Periph *p);
/* advance peripherals to the CPU cycle count (timers, SPI busy) */
void c55p_advance(C55Periph *p);
/* CPU cycle of the next peripheral deadline (UINT64_MAX = none); hosts skip idle time to it */
uint64_t c55p_next_event(const C55Periph *p);

/* boot-ROM model ([BL], [DS] 6.4.1): load the 09AA boot image read through the SPI flash
 * callbacks (24-bit addressing) into memory, apply its register configuration and return the
 * entry byte address (or -1). Leaves the documented ROM side effects. */
int32_t c55p_boot_rom(C55Periph *p, uint32_t *ncycles_out);
/* GPIO pins driven from outside (bit n = GPn): updates IOINDATA and, for inputs with IOINTEN,
 * latches IOINTFLG on the edge chosen by IOINTEDG and requests the GPIO interrupt (21) */
void c55p_gpio_set_in(C55Periph *p, uint32_t mask, uint32_t level);
/* I2S module n in slave mode: the board's frame-sync rate on I2Sn_FS (0 = no clock) */
void c55p_i2s_set_ext_fs(C55Periph *p, int n, double fs_hz);
/* McSPI slave: one word clocked by the external master (CPU RSPI0); returns MISO */
uint32_t c55p_mcspi_slave_xfer(C55Periph *p, uint32_t mosi);
/* UART RX pin: one character fully received now (dropped while URRST = 0) */
void c55p_uart_rx(C55Periph *p, uint8_t ch);
/* UART RX pin held low for more than a character: a break (00h with LSR.BI) */
void c55p_uart_rx_break(C55Periph *p);
/* UART CTS pin (true = active, low): gates the transmitter with MCR.AFE */
void c55p_uart_cts(C55Periph *p, bool active);
/* RTC WAKEUP pin level (input with RTCPMGT.WU_DIR = 0): a rising edge is the external event */
void c55p_rtc_wakeup(C55Periph *p, bool level);

#endif
