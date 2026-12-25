/* open705 product firmware - the 1 kHz RT-core tick (PRODUCT_FW_PLAN 2.4, milestone M2): OSTM0 in interval mode, its TINT
 * (GIC ID 134, edge) the ONLY interrupt this image enables. Built with TX_BUILD=1 only (TX_BUILD=0 keeps the M1 model: every
 * interrupt masked, nothing here runs).
 *
 * What runs in the interrupt (start.S irq_entry -> irq_c): a millisecond counter and tx_irq() - the transmitter's interlocks and (v12)
 * the mic PTT line's debounce (one PPR5 read); v13: the panel encoders (one PPR8 read, panel.c input_irq)
 * (main/firmware/rtcore/tx.c). Nothing else: no ring, no log line, no ccnt_read()/ms_now() (they update shared state), no bus transfer -
 * except (20261216v07) the Bluetooth module's receive FIFO copied into its RAM ring (bt_inc.c bti_irq: a few register reads; the main
 * loop reads it with interrupts off) and (v21) the CW key word of a keyed CW transmission when its edge is due (tx.c cw_pump): one IF-DSP link word, only while
 * the main loop is not inside a link transfer (tx_link_main) and no reply waits (HSK0 low), so the element timing no longer
 * depends on the main loop's pass time.
 * The interlocks act by single PSR writes (SCTXS low, receive supplies on), which are atomic against any bit-banged
 * transfer of the main loop (PSR writes only the bits of their mask).
 * Code that must not be interrupted in the middle of a read-modify-write of a register the interrupt also uses (the A/D
 * converter: cw.c) brackets it with irq_save() / irq_restore(). */
#include "rt.h"
#include "tx.h"

#define OSTM0      0xFCFEC000u
#define OSTM_CMP   (OSTM0 + 0x00)
#define OSTM_TE    (OSTM0 + 0x10)
#define OSTM_TS    (OSTM0 + 0x14)
#define OSTM_TT    (OSTM0 + 0x18)
#define OSTM_CTL   (OSTM0 + 0x20)
#define STBCR5     0xFCFE0428u
#define GICD       0xE8201000u
#define GICC       0xE8202000u
#define ID_OSTM0   134u
#define P0_HZ      32000000u

volatile uint32_t tick_ms;                  /* +1 every interrupt (1 ms); the transmitter's clock */
volatile uint32_t tick_spurious, tick_other;
volatile uint32_t tick_skips;               /* 20261216v01: milliseconds counted without their own interrupt (it came >= 1 ms late) */
int tick_on;

uint32_t irq_save(void)
{
    uint32_t c;
    __asm__ volatile("mrs %0, cpsr\n cpsid i" : "=r"(c) :: "memory");
    return c;
}
void irq_restore(uint32_t c) { if (!(c & 0x80u)) __asm__ volatile("cpsie i" ::: "memory"); }

void gps_irq(void);                         /* gps_inc.c (20261218): SCIF2 = the GPS receiver, the same way */
void bti_irq(void);                         /* bt_inc.c (20261216v07): SCIF4's receive FIFO (16 bytes = 2.1 ms at the module's rate, no flow control) into a RAM ring */
static uint32_t last_cnt, frac;
static void tick_advance(void)              /* the millisecond clock from OSTM1 (free-running, 32 MHz): no interrupt lost counts */
{
    uint32_t c = REG32(0xFCFEC404u), d = c - last_cnt;
    last_cnt = c; frac += d;
    if (frac >= 32000u) { uint32_t k = frac / 32000u; tick_ms += k; frac %= 32000u; if (k > 1u) tick_skips += k - 1u; }   /* (20261216v01: ms the interrupt came late by) */
}
volatile uint32_t irq_pc;                   /* 20261218: start.S irq_entry stores the interrupted PC */
volatile uint32_t rt_passes;                /* rtcore_poll: +1 a pass */
static uint32_t hg_seen, hg_ms;
static uint8_t hg_n;
/* (v21) the last 8 PCs before a watchdog reset: 80 ms after the last wdt_feed (the watchdog fires at ~126 ms) the PC this tick
 * interrupted, each ms for 8 ms, then the record (kind EXC_LATE, pc = the first sample, lr = the gap in ms, step = rt_prof_cur);
 * strongly ordered no-init RAM: it survives the reset. A feed again (a long but finished step) takes the record back. Nothing
 * while a reset or power-off of our own is on its way (wdt_quiet) or the watchdog is held / not running */
extern volatile uint32_t wdt_fed_tick;
extern volatile uint8_t wdt_quiet;
int wdt_running(void);
static uint8_t lf_n;
static void late_tick(void)
{
    volatile struct fw_crumb *c = FW_CRUMB;
    uint32_t gap = tick_ms - wdt_fed_tick;
    if (!wdt_running() || wdt_quiet || !wdt_fed_tick) return;
    if (c->magic == FW_CRUMB_MAGIC && c->kind != EXC_LATE) return;   /* (another detector wrote its record and stopped feeding) */
    if (gap < 80u) {
        if (lf_n) { lf_n = 0; if (c->magic == FW_CRUMB_MAGIC && c->kind == EXC_LATE) c->magic = 0; }
        return;
    }
    if (lf_n < 8u) {
        FW_HANG_PCS[lf_n++] = irq_pc;
        if (lf_n == 8u) { c->kind = EXC_LATE; c->pc = FW_HANG_PCS[0]; c->lr = gap; c->addr = 0; c->step = rt_prof_cur; c->magic = FW_CRUMB_MAGIC; }
    }
}
static void hang_tick(void)                 /* (rt.h FW_HANG_PCS) */
{
    volatile struct fw_crumb *c = FW_CRUMB;
    if (rt_passes != hg_seen || !rt_passes) { hg_seen = rt_passes; hg_ms = 0; hg_n = 0; return; }
    if (hg_n > 8u) return;
    if (++hg_ms < HANG_MS + 12u * hg_n) return;
    if (hg_n < 8u) { FW_HANG_PCS[hg_n++] = irq_pc; return; }
    c->magic = FW_CRUMB_MAGIC; c->kind = EXC_HANG; c->pc = FW_HANG_PCS[0]; c->lr = FW_HANG_PCS[7]; c->addr = 0; c->step = rt_prof_cur;
    hg_n = 9u;
    wdt_hold_off();                         /* the watchdog resets the radio ~126 ms later */
}
/* 20261218 (v19): the owner's radio hung again in FT8 at a decode start (13:30:00) and the hang detector above never fired: the
 * 1 kHz interrupt itself had stopped (UI, keys, USB console, timers dead; the main loop alive and feeding the watchdog, so no
 * reset). irq_watch (every main-loop pass, the cycle-counter clock ms_now, no interrupt needed): tick_ms frozen for 3 s -> the
 * interrupt state into the no-init area (FW_HANG_PCS: CPSR, GICC PMR / RPR / HPPIR, GICD enable / pending / active word of
 * OSTM0's ID, OSTM0 TE; the crumb: kind EXC_IRQSTOP, pc = the last interrupted PC, lr = tick_ms, addr = GICD CTLR, step =
 * rt_prof_cur), then the watchdog no longer fed: reset; the next start logs it */
static uint32_t iw_tick, iw_cnt;
static uint8_t iw_done, iw_armed;
void irq_watch(void)
{
    uint32_t now = REG32(0xFCFEC404u), cpsr;   /* OSTM1, the free-running 32 MHz counter tick_advance takes tick_ms from: the same time
                                                 * base (the cycle counter ran at another rate than the timers on the QEMU emulator) */
    volatile struct fw_crumb *c = FW_CRUMB;
    volatile uint32_t *h = FW_HANG_PCS;
    if (iw_done || !boot_confirmed()) return;  /* (armed once confirm() has returned) */
    if (tick_ms != iw_tick || !iw_armed) { iw_tick = tick_ms; iw_cnt = now; iw_armed = 1; return; }
    if (now - iw_cnt < 3000u * 32000u) return;
    __asm__ volatile("mrs %0, cpsr" : "=r"(cpsr));
    h[0] = cpsr; h[1] = REG32(GICC + 0x04); h[2] = REG32(GICC + 0x14); h[3] = REG32(GICC + 0x18);
    h[4] = REG32(GICD + 0x100u + 4u * (ID_OSTM0 / 32u)); h[5] = REG32(GICD + 0x200u + 4u * (ID_OSTM0 / 32u));
    h[6] = REG32(GICD + 0x300u + 4u * (ID_OSTM0 / 32u)); h[7] = REG8(OSTM_TE);
    c->magic = FW_CRUMB_MAGIC; c->kind = EXC_IRQSTOP; c->pc = irq_pc; c->lr = tick_ms; c->addr = REG32(GICD); c->step = rt_prof_cur;
    iw_done = 1;
    log_printf("IRQ STOPPED: tick_ms frozen at %u for 3 s, CPSR %08x - watchdog reset", tick_ms, cpsr);
    wdt_hold_off();
}
void irq_c(void)
{
    uint32_t ack = REG32(GICC + 0x0C), id = ack & 0x3FFu;
    if (id == 1023u) { tick_spurious++; return; }
    if (id == ID_OSTM0) { tick_advance(); late_tick(); hang_tick(); input_irq(); cw_irq(tick_ms); { extern void mickey_irq(uint32_t); mickey_irq(tick_ms); } tx_irq(tick_ms); bti_irq(); gps_irq(); }     /* (20261218: SCIF2 = the GPS receiver, as SCIF4) (v12: the KEY jack, then the interlocks + mic PTT; 20261216v07: the Bluetooth module's receive FIFO into its ring) */
    else tick_other++;
    REG32(GICC + 0x10) = ack;
}

void tick_init(void)
{
#if TX_BUILD
    REG8(STBCR5) = REG8(STBCR5) & (uint8_t)~0x02u; (void)REG8(STBCR5);     /* OSTM0 clock on (bit 1) */
    REG16(GPIO_PIBC(5)) = REG16(GPIO_PIBC(5)) | 0x0020u;                  /* v12: MICPTT P5_5 readable (an input since reset; tx.c mic_irq) */
    REG16(GPIO_PIBC(5)) = REG16(GPIO_PIBC(5)) | 0x0002u;                  /* 20261218v29: SENI P5_1 readable (the SEND jack input; tx.c send_irq) */
    REG8(OSTM_TT) = 1;
    REG8(OSTM_CTL) = 0;                                                   /* interval mode, no TINT at start */
    REG32(OSTM_CMP) = P0_HZ / 1000u - 1u;
    for (unsigned n = 0; n < 8; n++) REG32(GICD + 0x180 + 4 * n) = 0xFFFFFFFFu;     /* every interrupt disabled ... */
    for (unsigned n = 0; n < 8; n++) REG32(GICD + 0x280 + 4 * n) = 0xFFFFFFFFu;     /* ... and nothing pending */
    REG8(GICD + 0x400 + ID_OSTM0) = 0x80;                                 /* priority */
    REG8(GICD + 0x800 + ID_OSTM0) = 0x01;                                 /* target CPU 0 */
    REG32(GICD + 0xC00 + 4 * (ID_OSTM0 / 16)) |= 2u << (2 * (ID_OSTM0 % 16));   /* edge */
    REG32(GICD + 0x100 + 4 * (ID_OSTM0 / 32)) = 1u << (ID_OSTM0 % 32);    /* ... but this one */
    REG32(GICC + 0x04) = 0xF8;                                            /* priority mask */
    REG32(GICC + 0x00) = 1;
    REG32(GICD + 0x000) = 1;
    last_cnt = REG32(0xFCFEC404u);
    REG8(OSTM_TS) = 1;
    tick_on = 1;
    __asm__ volatile("cpsie i" ::: "memory");
    log_printf("tick: OSTM0 1 kHz interrupt on (GIC %u): transmit interlocks run from the timer", ID_OSTM0);
#endif
}
