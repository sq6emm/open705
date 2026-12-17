/*
 * IC-705 FPGA -> IF-DSP scope IF link (DFR_SCIF on SPORT3 A + the R slot of DFR_WFM on SPORT4 B),
 * as Icom's IF-DSP program 3.06 reads it (FUN_sw_0012c055, called from the SPORT4 ISR once per
 * 4 frames). Host independent (used by sharc.c and tools/sharc/sharc_run.c).
 * docs/research/sharc_core.md section 6 has the derivation; summary [C = from the code]:
 *
 *   - Every 48 kHz frame carries two complex 24-bit samples in three 32-bit words [C]:
 *       SP3A L = x0[23:0] << 8 | y1[23:16]
 *       SP3A R = y0[23:0] << 8 | y1[15:8]
 *       SP4B R = x1[23:0] << 8 | y1[7:0]
 *     i.e. sample 0 = (SP3A L, SP3A R), sample 1 = (SP4B R, the three low bytes). The DSP stores
 *     x at the even and y at the odd word of a 2400-sample complex ring at DM 0xC0000; x = Q,
 *     y = I (as on DFR_RXIF: L = Q, R = I) [C for the storage; the order from a run: with x = I
 *     a tone above the centre shows below it].
 *   - Pair (0x7FFFFF, 0x7FFFFF) = trigger: the DSP takes the last 2048 samples before it for one
 *     FFT (window start = write index + 352 mod 2400) [C]. Only the first of consecutive triggers
 *     counts. A sweep is made on every (skip+1)-th trigger, skip = 0 / 2 / 6 for SPEED FAST /
 *     MID / SLOW (0x30 bits 4..3) [C].
 *   - Pair (0x800000, 0x800000) = no data (filler); 3200 consecutive filler pairs (1/30 s at 2
 *     pairs per frame) also count as a trigger [C].
 *   - The DSP knows the IF sample rate only through the decimation D = trunc(1536 / span_kHz)
 *     (0x30 bits 17..8 = span in kHz, 0x31 bits 8..0 = D); it assumes fs = 3.072 MHz / D, i.e.
 *     about twice the span, 2048 bins over fs and the 475 points over the middle half [C for D
 *     (config FUN_sw_0012c74d: 1536.0 / span, 3072000 / (D * 2048) = bin width); the rate also
 *     from a run: tones land on their points with it, at 1.536 MHz / D they show at twice the
 *     offset].
 *
 * The model of the FPGA side [G, the real FPGA is not observable]: a 1/30 s period of 1600
 * frames (3200 pair slots): first the new samples (all samples due since the last period when
 * fs <= 61.44 kHz, i.e. a continuous stream; otherwise a fresh 2048-sample burst captured at the
 * period start), then one trigger pair, then filler. With `hidden` set (0x30 bit 1: the CPU shows
 * no scope, the DSP makes no sweep) nothing is rendered.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SHARC_SCIF_H
#define SHARC_SCIF_H

#include <stdint.h>
#include <stdbool.h>
#include <math.h>

#define SCIF_PERIOD_FRAMES  1600
#define SCIF_PERIOD_PAIRS   (2 * SCIF_PERIOD_FRAMES)
#define SCIF_NFFT           2048

typedef struct SharcScif {
    /* render n complex samples (interleaved I, Q; full scale 1.0) starting at time t0 (s) at fs */
    void (*render)(void *opaque, double t0, double fs, int n, double *xy);
    void *opaque;
    double fs;                  /* IF sample rate in use */
    uint64_t frame;             /* frames since start (48 kHz) */
    int slot;                   /* pair slot within the period */
    int n, pos;                 /* samples queued for this period, next to send */
    double xy[2 * SCIF_NFFT];
    double t_next;              /* continuous mode: time of the next sample to render */
    bool continuous;
    bool hidden;
    uint64_t periods, samples;
} SharcScif;

static inline double scif_fs_for_span(unsigned span_khz)
{
    unsigned d;
    if (!span_khz) span_khz = 5;
    d = 1536 / span_khz;
    if (!d) d = 1;
    return 3072000.0 / d;
}

static inline uint32_t scif_q24(double v)
{
    long q = lrint(v * 8388608.0);
    if (q > 0x7FFFFE) q = 0x7FFFFE;
    if (q < -0x7FFFFE) q = -0x7FFFFE;
    return (uint32_t)q & 0xFFFFFFu;
}

static inline void scif_period_start(SharcScif *s)
{
    double t = s->frame / 48000.0;
    double tend = t + SCIF_PERIOD_FRAMES / 48000.0;
    s->slot = 0;
    s->pos = 0;
    s->n = 0;
    s->periods++;
    if (s->hidden) {
        s->continuous = false;
        return;
    }
    if (s->fs * SCIF_PERIOD_FRAMES / 48000.0 <= SCIF_NFFT) {
        /* continuous: everything due up to the end of this period */
        if (!s->continuous || s->t_next < t - 0.5 || s->t_next > tend) {
            s->t_next = t;
            s->continuous = true;
        }
        int n = (int)floor((tend - s->t_next) * s->fs);
        if (n > SCIF_NFFT) n = SCIF_NFFT;
        if (n > 0) {
            s->render(s->opaque, s->t_next, s->fs, n, s->xy);
            s->t_next += n / s->fs;
            s->n = n;
        }
    } else {
        s->continuous = false;
        s->render(s->opaque, t, s->fs, SCIF_NFFT, s->xy);
        s->n = SCIF_NFFT;
    }
    s->samples += s->n;
}

/* next pair: returns the two 24-bit values */
static inline void scif_next_pair(SharcScif *s, uint32_t *x, uint32_t *y)
{
    if (s->slot >= SCIF_PERIOD_PAIRS) {
        scif_period_start(s);
    }
    if (s->pos < s->n) {
        *x = scif_q24(s->xy[2 * s->pos + 1]);      /* Q */
        *y = scif_q24(s->xy[2 * s->pos]);          /* I */
        s->pos++;
    } else if (s->pos == s->n) {
        *x = *y = 0x7FFFFF;         /* trigger */
        s->pos++;
    } else {
        *x = *y = 0x800000;         /* filler */
    }
    s->slot++;
}

/* one 48 kHz frame: w[0] = SP3A L, w[1] = SP3A R, w[2] = SP4B R */
static inline void scif_frame(SharcScif *s, uint32_t w[3])
{
    uint32_t x0, y0, x1, y1;
    scif_next_pair(s, &x0, &y0);
    scif_next_pair(s, &x1, &y1);
    w[0] = (x0 << 8) | ((y1 >> 16) & 0xFF);
    w[1] = (y0 << 8) | ((y1 >> 8) & 0xFF);
    w[2] = (x1 << 8) | (y1 & 0xFF);
    s->frame++;
}

static inline void scif_init(SharcScif *s, uint64_t frame)
{
    s->frame = frame;
    s->slot = SCIF_PERIOD_PAIRS;
    s->continuous = false;
    if (s->fs <= 0) s->fs = scif_fs_for_span(5);
}

#endif
