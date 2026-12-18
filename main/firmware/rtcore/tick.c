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
void irq_c(void)
{
    uint32_t ack = REG32(GICC + 0x0C), id = ack & 0x3FFu;
    if (id == 1023u) { tick_spurious++; return; }
    if (id == ID_OSTM0) { tick_advance(); hang_tick(); input_irq(); cw_irq(tick_ms); tx_irq(tick_ms); bti_irq(); gps_irq(); }     /* (20261218: SCIF2 = the GPS receiver, as SCIF4) (v12: the KEY jack, then the interlocks + mic PTT; 20261216v07: the Bluetooth module's receive FIFO into its ring) */
    else tick_other++;
    REG32(GICC + 0x10) = ack;
}

void tick_init(void)
{
#if TX_BUILD
    REG8(STBCR5) = REG8(STBCR5) & (uint8_t)~0x02u; (void)REG8(STBCR5);     /* OSTM0 clock on (bit 1) */
    REG16(GPIO_PIBC(5)) = REG16(GPIO_PIBC(5)) | 0x0020u;                  /* v12: MICPTT P5_5 readable (an input since reset; tx.c mic_irq) */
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
