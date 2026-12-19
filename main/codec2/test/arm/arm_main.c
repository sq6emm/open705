/* open705 - the target-side harness of the FreeDV reference comparison and CPU measurement (docs/FREEDV.md): the codec2 port +
 * the engine (main/firmware/fdv/fdv_eng.c), built exactly as in the firmware (softfp + NEON, -O2), run on the emulated
 * Cortex-A9 by main/codec2/test/arm/arm_run.py (Unicorn, svc705-tools:1). Freestanding: no C library, our heap and libm.
 *
 * arm_run.py writes `job` and the input samples (at IN_ADDR), starts at _start and stops at done(). The engine gets the
 * input in chunks of job.chunk samples (400 = the firmware's 50 ms blocks); every freedv_rx / freedv_tx call is followed by
 * frame_mark() (the runner counts the instructions between two marks) and one record in FR_ADDR. */
#include <stdint.h>
#include <string.h>
#include "freedv_api.h"
#include "fdv_eng.h"
#include "c2_port.h"

#define IN_ADDR   0x20600000u
#define OUT_ADDR  0x20780000u
#define FR_ADDR   0x20900000u
#define HEAP_ADDR 0x20400000u
#define HEAP_SIZE 0x00200000u
#define STK_LO    0x20940000u               /* the stack's low end (fill pattern from here up to __stack_top - 256) */
extern uint8_t __stack_top[], __bss_start[], __bss_end[];

struct job {
    uint32_t dir, mode, testframes, clip, txbpf, chunk, n_in, runfast;     /* in (dir 0 = rx, 1 = tx) */
    uint32_t n_out, frames, heap_peak, stack_peak, txt_n, rc, heap_arena, allocs, fails;
    char txt[256];
    char fail[96];
};
struct frec { int32_t sync, nin, errs, bits, errs_c, bits_c, pk, pke, rx_status; float snr, clock_off, foff; };
volatile struct job job = { .chunk = 400 };      /* (in .data: c_main clears the BSS, arm_run.py writes this before the start) */
static struct fdv_eng E;

__attribute__((noinline)) void frame_mark(void) { __asm__ volatile("" ::: "memory"); }
__attribute__((noinline)) void done(void) { for (;;) __asm__ volatile("nop"); }

static uint32_t n_out;
static void pcm_out(void *u, const int16_t *p, int n)
{
    (void)u;
    memcpy((int16_t *)OUT_ADDR + n_out, p, sizeof(int16_t) * (size_t)n);
    n_out += (uint32_t)n;
    if (job.dir == 1) frame_mark();                 /* TX: one modem frame = one freedv_tx call */
}
static void chr_out(void *u, char c) { (void)u; if (job.txt_n < sizeof job.txt - 1) job.txt[job.txt_n++] = c; }
static void frame(void *u)                          /* RX: after every freedv_rx call */
{
    struct frec *r = (struct frec *)FR_ADDR + E.st.frames - 1;
    (void)u;
    r->sync = E.st.sync; r->nin = E.nin; r->errs = (int32_t)E.st.errs; r->bits = (int32_t)E.st.bits;
    r->errs_c = (int32_t)E.st.errs_coded; r->bits_c = (int32_t)E.st.bits_coded;
    r->pk = freedv_get_total_packets(E.f); r->pke = freedv_get_total_packet_errors(E.f); r->rx_status = E.st.rx_status;
    r->snr = E.st.snr_db; r->clock_off = E.st.clock_off; r->foff = E.st.foff_hz;
    frame_mark();
}
static void fail(const char *e, const char *f, int l)
{
    (void)f; (void)l;
    for (uint32_t i = 0; e[i] && i < sizeof job.fail - 1; i++) job.fail[i] = e[i];
    job.rc = 99;
    done();
}

void c_main(void)
{
    struct fdv_cfg c;
    struct c2p_heap_stats hs;
    const int16_t *in = (const int16_t *)IN_ADDR;
    uint32_t off = 0, *p;
    for (uint8_t *b = __bss_start; b < __bss_end; b++) *b = 0;
    for (p = (uint32_t *)STK_LO; p < (uint32_t *)(void *)&p - 64; p++) *p = 0xA5A5A5A5u;  /* the stack below us: fill pattern */
    if (job.runfast) __asm__ volatile("vmrs r0, fpscr\n orr r0, r0, #0x03000000\n vmsr fpscr, r0\n" ::: "r0");   /* FZ + DN, as start.S */
    c2p_set_fail_hook(fail);
    c2p_heap_init((void *)HEAP_ADDR, HEAP_SIZE);
    memset(&c, 0, sizeof c);
    c.testframes = (uint8_t)job.testframes; c.clip = (uint8_t)job.clip; c.txbpf = (uint8_t)job.txbpf;
    c.tx_text = job.dir == 1 ? "cq cq cq hello world\r" : 0;
    job.rc = (uint32_t)fdv_eng_open(&E, (int)job.mode, &c, job.dir ? 0 : pcm_out, job.dir ? pcm_out : 0, chr_out, 0);
    if (job.rc) done();
    E.frame_fn = frame;
    frame_mark();                                   /* the start of the first frame */
    while (off < job.n_in) {
        uint32_t k = job.n_in - off < job.chunk ? job.n_in - off : job.chunk;
        if (job.dir) fdv_eng_tx(&E, in + off, (int)k); else fdv_eng_rx(&E, in + off, (int)k);
        off += k;
    }
    job.n_out = n_out; job.frames = job.dir ? E.st.tx_frames : E.st.frames;
    c2p_heap_stats(&hs);
    job.heap_peak = hs.peak; job.heap_arena = hs.arena; job.allocs = hs.allocs; job.fails = hs.fails;
    fdv_eng_close(&E);
    for (p = (uint32_t *)STK_LO; p < (uint32_t *)(void *)__stack_top && *p == 0xA5A5A5A5u; p++) { }
    job.stack_peak = (uint32_t)((uintptr_t)__stack_top - (uintptr_t)p);
    done();
}

__attribute__((naked, section(".head"))) void _start(void)
{
    __asm__ volatile(
        "ldr sp, =__stack_top\n"
        "mrc p15, 0, r0, c1, c0, 2\n orr r0, r0, #0x00f00000\n mcr p15, 0, r0, c1, c0, 2\n isb\n"   /* CPACR cp10 / cp11 */
        "mov r0, #0x40000000\n vmsr fpexc, r0\n"                                                    /* FPEXC.EN */
        "bl c_main\n b done\n");
}
