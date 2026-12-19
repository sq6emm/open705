/* arm_main.c - freestanding image of the DVB-S receiver for the target CPU: link check (no libc / libm symbol may be
 * left unresolved) and the instruction-count runs of tools/icount.py: the harness writes the job and an IQ capture into
 * RAM, _start runs the receiver over it and parks at `done`.  Pattern of main/digi/test/arm/arm_main.c.  GPL-3.0-or-later. */
#include "dvbs.h"
#include <stddef.h>

volatile struct icount_job {
    uint32_t fmt, npairs, fs, symrate, rate, warm;      /* in: 8 / 16 bit, pairs at CAPTURE, ..., pairs fed before the first mark */
    uint32_t packets, uncorr, lock, hash, symbols, relocks, warm_packets;   /* out */
    float mer_db, ber_in, carrier_hz;
} icount_job __attribute__((section(".data"))) = { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
#define CAPTURE 0x20700000u

void *memcpy(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }

static dvbs_rx_t rx __attribute__((section(".arena")));
static dvbs_tx_t tx __attribute__((section(".arena")));

static void on_ts(void *user, const uint8_t *ts, int corrected)
{
    (void)user;
    uint32_t h = icount_job.packets ? icount_job.hash : 2166136261u;
    for (int i = 0; i < DVBS_TS_LEN; i++) h = (h ^ ts[i]) * 16777619u;
    icount_job.hash = h; icount_job.packets++;
    if (corrected < 0) icount_job.uncorr++;
}

void icount_mark(void);
__attribute__((noinline)) void icount_mark(void) { __asm__ volatile(""); }

static void feed(uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; i += 4800) {         /* 12.5 ms blocks at 384 kS/s, as the firmware would hand them over */
        uint32_t n = to - i < 4800 ? to - i : 4800;
        if (icount_job.fmt == 8) dvbs_rx_s8(&rx, (const int8_t *)CAPTURE + 2 * i, n);
        else dvbs_rx_s16(&rx, (const int16_t *)CAPTURE + 2 * i, n);
    }
}

int main(void)
{
    if (icount_job.npairs) {
        dvbs_stats_t s;
        dvbs_rx_init(&rx, icount_job.fs, icount_job.symrate, (dvbs_rate_t)icount_job.rate, on_ts, 0);
        feed(0, icount_job.warm);
        icount_job.warm_packets = icount_job.packets;
        icount_mark();
        feed(icount_job.warm, icount_job.npairs);
        icount_mark();
        dvbs_rx_stats(&rx, &s);
        icount_job.lock = s.lock; icount_job.symbols = s.symbols; icount_job.relocks = s.relocks;
        icount_job.mer_db = s.mer_db; icount_job.ber_in = s.ber_in; icount_job.carrier_hz = s.carrier_hz;
    } else {                                             /* link check: the transmit coder too */
        static uint8_t ts[DVBS_TS_LEN], sym[DVBS_TX_MAXSYM];
        ts[0] = 0x47;
        dvbs_tx_init(&tx, DVBS_R12);
        icount_job.symbols = (uint32_t)dvbs_tx_symbols(&tx, ts, sym);
    }
    return 0;
}

void done(void);
__attribute__((noinline)) void done(void) { for (;;) { } }

__attribute__((naked, section(".head"))) void _start(void)
{
    __asm__ volatile(
        "ldr sp, =__stack_top\n"
        "mrc p15, 0, r0, c1, c0, 2\n orr r0, r0, #0x00f00000\n mcr p15, 0, r0, c1, c0, 2\n"     /* CPACR: cp10 / cp11 full access */
        "mov r0, #0x40000000\n vmsr fpexc, r0\n"                                                /* FPEXC.EN */
        "bl main\n bl done\n");
}
