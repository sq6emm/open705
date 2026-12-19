/* arm_hfdl.c - open705: freestanding A9 image of the staged HFDL receiver (main/digi/src/xstage/hf/dec_hfdl.c) for the
 * instruction counter main/digi/tools/icount.py (job "link": this image ignores the job number).  The harness writes s16 audio
 * at CAPTURE; the decoder is fed in 50 ms blocks, step(5000 us) until idle after each, as the firmware glue does.  Same
 * icount_job layout as main/digi/test/arm/arm_main.c.  Built by tools/ref/hfdl/icount.sh. */
#include "digi.h"
#include "digi_x.h"

extern const digi_xmode_t digi_xmode_hfdl;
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

static void on_result(void *user, const digi_result_t *r)
{
    (void)user;
    uint32_t i = icount_job.nresults++;
    if (i < 4) { for (int k = 0; k < 44; k++) icount_job.text[i][k] = r->text[k]; icount_job.snr[i] = r->snr_db; }
}
void icount_mark(void);
__attribute__((noinline)) void icount_mark(void) { __asm__ volatile(""); }
void digi_pdec_poll(void);                                /* (a marker for icount.py: its per-function profile) */
__attribute__((noinline)) void digi_pdec_poll(void) { __asm__ volatile(""); }
void done(void);
__attribute__((noinline)) void done(void) { for (;;) { } }

int main(void)
{
    digi_x_cfg_t c;
    for (unsigned i = 0; i < sizeof c; i++) ((uint8_t *)&c)[i] = 0;
    c.on_result = on_result;
    icount_job.rc = digi_xmode_hfdl.state_bytes <= sizeof state ? digi_xmode_hfdl.init(state, &c) : -99;
    if (icount_job.rc) return 0;
    icount_mark();
    for (uint32_t i = 0; i + 400u <= icount_job.nsamples; i += 400u) {
        digi_xmode_hfdl.feed_audio(state, CAPTURE + i, 400u);
        do icount_job.steps++; while (digi_xmode_hfdl.step(state, 5000u) == DIGI_BUSY && (digi_pdec_poll(), 1));
        digi_pdec_poll();
    }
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
