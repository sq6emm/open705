/* open705 - RADE feasibility harness (docs/FREEDV_RADE.md): rade_c (V1 or V2, -DRADE_V2) + the Opus 1.6.1 vocoders (LPCNet feature
 * analysis, FARGAN synthesis) built for the Cortex-A9 with the firmware's float flags (softfp + NEON, -O2), run on the emulated A9 by
 * tools/rade/arm/run.py (Unicorn, svc705-tools:1). Freestanding: the codec2 port's heap / stdio stubs / libm (main/codec2/port).
 *
 *   dir 0 (RX): complex float IQ at 8 kHz (in) -> rade_rx -> features -> FARGAN as upstream's lpcnet_demo -fargan-synthesis does
 *               (5 frames to prime fargan_cont, then one fargan_synthesize per 10 ms frame) -> int16 16 kHz speech (out)
 *   dir 1 (TX): int16 16 kHz speech (in) -> lpcnet_compute_single_frame_features per 10 ms -> rade_tx per modem frame -> IQ (out),
 *               then the EOO frame and one frame of zeros as upstream's rade_tx_iq.
 * stage(id) marks the end of a stage (the runner counts the instructions since the previous mark and books them to id):
 *   1 = rade_rx / rade_tx call (OFDM + neural decoder / encoder), 2 = one FARGAN frame / one feature-analysis frame,
 *   3 = FARGAN priming. Features are written to FEAT_ADDR so the runner can compare them with the host build. */
#include "config.h"
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "c2_port.h"
#include "lpcnet.h"
#include "fargan.h"
#include "arch.h"
#ifdef RADE_V2
#include "rade_rx_v2.h"
#include "rade_tx_v2.h"
#else
#include "rade_rx.h"
#include "rade_tx.h"
#endif

#define IN_ADDR   0x22000000u
#define OUT_ADDR  0x23000000u
#define FEAT_ADDR 0x23800000u
#define HEAP_ADDR 0x21C00000u
#define HEAP_SIZE 0x00300000u
#define STK_LO    0x21F00000u
extern uint8_t __stack_top[], __bss_start[], __bss_end[];

struct job {
    uint32_t dir, n_in, runfast, nframes_max;                              /* in */
    uint32_t n_out, n_feat, rx_calls, rx_valid, sync_calls, heap_peak, stack_peak, rc, state_bytes;
    float snr;
    char fail[96];
};
volatile struct job job __attribute__((section(".data.job"))) = { .nframes_max = 0 };   /* (.data: c_main clears the BSS) */

__attribute__((noipa)) void stage(uint32_t id) { __asm__ volatile("" :: "r"(id) : "memory"); }
__attribute__((noipa)) void done(void) { for (;;) __asm__ volatile("nop"); }
static void fail(const char *e, const char *f, int l)
{
    (void)f; (void)l;
    for (uint32_t i = 0; e[i] && i < sizeof job.fail - 1; i++) job.fail[i] = e[i];
    job.rc = 99;
    done();
}

static int16_t s16(float x)
{
    float v = 32768.f * x;
    if (v > 32767.f) v = 32767.f;
    if (v < -32767.f) v = -32767.f;
    return (int16_t)floorf(.5f + v);
}

/* RX: the features -> FARGAN as lpcnet_demo (36 floats a frame in the file; NB_FEATURES of them used) */
static FARGANState *fg;
static uint32_t fg_frames, n_out;
static float prime[5 * NB_TOTAL_FEATURES];
static void synth(const float *f36)
{
    float fpcm[LPCNET_FRAME_SIZE], feat[NB_FEATURES];
    int16_t *o = (int16_t *)OUT_ADDR;
    memcpy((float *)FEAT_ADDR + job.n_feat * NB_TOTAL_FEATURES, f36, sizeof(float) * NB_TOTAL_FEATURES);
    job.n_feat++;
    if (fg_frames < 5) {                                     /* lpcnet_demo: frame i read to &in_features[i * NB_FEATURES] */
        memcpy(&prime[fg_frames * NB_FEATURES], f36, sizeof(float) * NB_TOTAL_FEATURES);
        if (++fg_frames == 5) { float z[320] = {0}; fargan_cont(fg, z, prime); stage(3); }
        return;
    }
    memcpy(feat, f36, sizeof feat);
    fargan_synthesize(fg, fpcm, feat);
    for (int i = 0; i < LPCNET_FRAME_SIZE; i++) o[n_out++] = s16(fpcm[i]);
    fg_frames++;
    stage(2);
}

#ifdef RADE_V2
typedef rade_rx_v2_state rx_t; typedef rade_tx_v2_state tx_t;
#define RX_INIT(r)       rade_rx_v2_init(r, 1)
#define RX_NIN(r)        rade_rx_v2_nin(r)
#define RX_NFEAT(r)      rade_rx_v2_n_features_out()
#define RX_PROC(r, f, x) rade_rx_v2_process(r, f, x)
#define RX_SYNC(r)       ((r)->state == RADE_RX_V2_SYNC)
#define TX_INIT(t)       rade_tx_v2_init(t, 1)
#define TX_NFEAT(t)      rade_tx_v2_n_features_in()
#define TX_NOUT(t)       rade_tx_v2_n_samples_out()
#define TX_NEOO(t)       rade_tx_v2_n_eoo_out()
#define TX_PROC(t, o, f) rade_tx_v2_process(t, o, f)
#define TX_EOO(t, o)     rade_tx_v2_eoo(t, o)
#else
typedef rade_rx_state rx_t; typedef rade_tx_state tx_t;
static float eoo_bits[512];
#define RX_INIT(r)       rade_rx_init(r, NULL, 3, 1, 1)
#define RX_NIN(r)        rade_rx_nin(r)
#define RX_NFEAT(r)      rade_rx_n_features_out(r)
#define RX_PROC(r, f, x) rade_rx_process(r, f, eoo_bits, x)
#define RX_SYNC(r)       rade_rx_sync(r)
#define TX_INIT(t)       rade_tx_init(t, NULL, 3, 1, 0)
#define TX_NFEAT(t)      rade_tx_n_features_in(t)
#define TX_NOUT(t)       rade_tx_n_samples_out(t)
#define TX_NEOO(t)       rade_tx_n_eoo_out(t)
#define TX_PROC(t, o, f) rade_tx_process(t, o, f)
#define TX_EOO(t, o)     rade_tx_state_eoo(t, o)
#endif

static void rx_main(void)
{
    rx_t *rx = calloc(1, sizeof *rx);
    const RADE_COMP *in = (const RADE_COMP *)IN_ADDR;
    uint32_t off = 0;
    float *feat;
    if (!rx || RX_INIT(rx)) { job.rc = 2; return; }
#ifndef RADE_V2
    rx->verbose = 0;
#else
    rx->verbose = 0;
#endif
    fg = calloc(1, sizeof *fg);
    feat = calloc((size_t)RX_NFEAT(rx), sizeof(float));
    if (!fg || !feat) { job.rc = 3; return; }
    job.state_bytes = sizeof *rx + sizeof *fg;
    fargan_init(fg);
    stage(0);
    while (off + (uint32_t)RX_NIN(rx) <= job.n_in) {
        int nin = RX_NIN(rx), r = RX_PROC(rx, feat, in + off);
        off += (uint32_t)nin;
        job.rx_calls++;
        if (RX_SYNC(rx)) job.sync_calls++;
        stage(1);
        if (r & 1) {
            job.rx_valid++;
            for (int i = 0; i < RX_NFEAT(rx) / NB_TOTAL_FEATURES; i++) synth(&feat[i * NB_TOTAL_FEATURES]);
        }
        if (job.nframes_max && fg_frames >= job.nframes_max) break;
    }
}

static void tx_main(void)
{
    tx_t *tx = calloc(1, sizeof *tx);
    LPCNetEncState *le = calloc(1, (size_t)lpcnet_encoder_get_size());
    const int16_t *in = (const int16_t *)IN_ADDR;
    RADE_COMP *o = (RADE_COMP *)OUT_ADDR;
    uint32_t off = 0, k = 0;
    float *feat;
    int nf;
    if (!tx || !le || TX_INIT(tx)) { job.rc = 2; return; }
    lpcnet_encoder_init(le);
    nf = TX_NFEAT(tx);
    feat = calloc((size_t)nf, sizeof(float));
    if (!feat) { job.rc = 3; return; }
    job.state_bytes = sizeof *tx + (uint32_t)lpcnet_encoder_get_size();
    stage(0);
    while (off + LPCNET_FRAME_SIZE <= job.n_in) {
        lpcnet_compute_single_frame_features(le, in + off, &feat[k * NB_TOTAL_FEATURES], 0);
        memcpy((float *)FEAT_ADDR + job.n_feat * NB_TOTAL_FEATURES, &feat[k * NB_TOTAL_FEATURES], sizeof(float) * NB_TOTAL_FEATURES);
        job.n_feat++;
        off += LPCNET_FRAME_SIZE; k++;
        stage(2);
        if ((int)(k * NB_TOTAL_FEATURES) == nf) {
            n_out += (uint32_t)TX_PROC(tx, o + n_out, feat);
            k = 0;
            stage(1);
        }
        if (job.nframes_max && job.n_feat >= job.nframes_max) break;
    }
    {
        int ne = TX_NEOO(tx);
        n_out += (uint32_t)TX_EOO(tx, o + n_out);
        memset(o + n_out, 0, sizeof(RADE_COMP) * (size_t)ne); n_out += (uint32_t)ne;
        stage(1);
    }
}

/* dir 2 (20261225, docs/FREEDV_RADE.md phase 2): the vocoder alone - features (36 floats a frame, as lpcnet_demo's files) in at
 * IN_ADDR (n_in = floats) -> FARGAN -> speech, exactly as the RX direction feeds it */
static void voc_main(void)
{
    const float *in = (const float *)IN_ADDR;
    fg = calloc(1, sizeof *fg);
    if (!fg) { job.rc = 2; return; }
    fargan_init(fg);
    stage(0);
    for (uint32_t k = 0; (k + 1) * NB_TOTAL_FEATURES <= job.n_in; k++) synth(in + k * NB_TOTAL_FEATURES);
}

void c_main(void)
{
    struct c2p_heap_stats hs;
    uint32_t *p;
    for (uint8_t *b = __bss_start; b < __bss_end; b++) *b = 0;
    for (p = (uint32_t *)STK_LO; p < (uint32_t *)(void *)&p - 64; p++) *p = 0xA5A5A5A5u;
    if (job.runfast) __asm__ volatile("vmrs r0, fpscr\n orr r0, r0, #0x03000000\n vmsr fpscr, r0\n" ::: "r0");   /* FZ + DN, as start.S */
    c2p_set_fail_hook(fail);
    c2p_heap_init((void *)HEAP_ADDR, HEAP_SIZE);
    if (job.dir == 2) voc_main(); else if (job.dir) tx_main(); else rx_main();
    job.n_out = n_out;
    c2p_heap_stats(&hs);
    job.heap_peak = hs.peak;
    for (p = (uint32_t *)STK_LO; p < (uint32_t *)(void *)__stack_top && *p == 0xA5A5A5A5u; p++) { }
    job.stack_peak = (uint32_t)((uintptr_t)__stack_top - (uintptr_t)p);
    done();
}

__attribute__((naked, section(".head"))) void _start(void)
{
    __asm__ volatile(
        "ldr sp, =__stack_top\n"
        "mrc p15, 0, r0, c1, c0, 2\n orr r0, r0, #0x00f00000\n mcr p15, 0, r0, c1, c0, 2\n isb\n"
        "mov r0, #0x40000000\n vmsr fpexc, r0\n"
        "bl c_main\n b done\n");
}
