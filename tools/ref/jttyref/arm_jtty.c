/* arm_jtty.c - open705: freestanding A9 image of the JTTY receiver (main/digi/src/modes/jttydec.c, jttytbcc.c, jttymsg.c) for the
 * instruction counter main/digi/tools/icount.py (job "link": this image ignores the job number).  The harness writes s16 audio
 * at CAPTURE; the receiver is fed in 50 ms blocks and runs a search step every 472 ms (as digi_jtty.c on the period engine).
 * Same icount_job layout as main/digi/test/arm/arm_main.c.  Built by tools/ref/jttyref/icount.sh. */
#include "digi.h"
#include "jttydec.h"

static uint8_t state[448 * 1024] __attribute__((section(".arena"), aligned(8)));

volatile struct icount_job {
    uint32_t job, nsamples, submode, budget, steps, nresults, polls, stack_peak;
    int32_t  rc;
    char     text[4][44];
    float    snr[4];
    float    energy;
    uint32_t text_fnv;
} icount_job __attribute__((section(".data")));
#define CAPTURE ((const int16_t *)0x20700000u)

static void on_line(void *user, const char *text, float f, float snr, float t, int nfr, int complete)
{
    uint32_t i = icount_job.nresults++;
    (void)user; (void)f; (void)t; (void)nfr; (void)complete;
    if (i < 4) { int k = 0; for (; k < 43 && text[k]; k++) icount_job.text[i][k] = text[k]; icount_job.text[i][k] = 0; icount_job.snr[i] = snr; }
}
void icount_mark(void);
__attribute__((noinline)) void icount_mark(void) { __asm__ volatile(""); }
int digi_pdec_poll(void);                                 /* (a marker for icount.py: the longest stretch between two polls) */
__attribute__((noinline)) int digi_pdec_poll(void) { __asm__ volatile(""); return 0; }
void done(void);
__attribute__((noinline)) void done(void) { for (;;) { } }

int main(void)
{
    jtty_cfg_t c;
    jtty_rx_t *rx = (jtty_rx_t *)state;
    uint32_t next = JTTY_CHUNKD;
    for (unsigned i = 0; i < sizeof c; i++) ((uint8_t *)&c)[i] = 0;
    c.on_line = on_line;
    icount_job.rc = jtty_rx_bytes() <= sizeof state ? jtty_rx_init(rx, &c) : -99;
    if (icount_job.rc) return 0;
    if (icount_job.submode == 1) {                       /* TBCC alone: 4 decodes of random correlations (every rung runs) */
        static float zc[JTTY_NDATA][4][2], zh[JTTY_NDATA][4][2];
        uint8_t *ws = state;                             /* (the receiver is not used in this job) */
        uint32_t r = 12345u; uint64_t w; int rg;
        if (jtty_tbcc_ws_bytes() > sizeof state) { icount_job.rc = -98; return 0; }
        icount_mark();
        for (int k = 0; k < 4; k++) {
            for (int s = 0; s < JTTY_NDATA; s++) for (int q = 0; q < 4; q++) for (int c2 = 0; c2 < 2; c2++) {
                r = r * 1664525u + 1013904223u; zc[s][q][c2] = (float)(int32_t)r * (1.0f / 2147483648.0f); zh[s][q][c2] = zc[s][q][c2] < 0 ? -zc[s][q][c2] : zc[s][q][c2];
            }
            icount_job.steps += (uint32_t)(jtty_tbcc_decode((jtty_tbcc_ws_t *)ws, (const float (*)[4][2])zc, (const float (*)[4][2])zh, &w, &rg, digi_pdec_poll) == 1);
        }
        icount_mark();
        return 0;
    }
    icount_mark();
    for (uint32_t i = 0; i + 400u <= icount_job.nsamples; i += 400u) {
        jtty_rx_feed(rx, CAPTURE + i, 400u);
        while (jtty_rx_pos(rx) >= next) { icount_job.steps++; jtty_rx_step(rx, next, digi_pdec_poll); next += JTTY_STEPD; }
    }
    jtty_rx_flush(rx);
    icount_mark();
    return 0;
}
__attribute__((naked, section(".head"))) void _start(void)
{
    __asm__ volatile(
        "ldr sp, =__stack_top\n"
#ifdef __ARM_FP
        "mrc p15, 0, r0, c1, c0, 2\n orr r0, r0, #0x00f00000\n mcr p15, 0, r0, c1, c0, 2\n"
        "mov r0, #0x40000000\n vmsr fpexc, r0\n"
#endif
        "bl main\n bl done\n");
}
