/* digi_lft_priv.h - private helpers shared by digi_dcf77.c and digi_eczas.c */
#ifndef DIGI_LFT_PRIV_H
#define DIGI_LFT_PRIV_H
#include <stdint.h>
#include <string.h>
#include "digi_lftime.h"
#include "digi_math.h"

/* front end: mix the IQ by -offset (recursive phasor, renormalised per output sample) and boxcar-decimate by R.
 * Output sample k = mean of input pairs kR .. kR+R-1 (time centre kR + (R-1)/2). */
typedef struct {
    float    pre, pim;            /* phasor exp(-j w n) */
    float    sre, sim;            /* per-pair step exp(-j w) */
    float    are, aim;            /* accumulator */
    uint32_t cnt, R;
    uint64_t in_n;                /* pairs fed */
    uint64_t wr, rd;              /* output samples written / consumed */
    uint32_t overruns;
} lft_fe_t;

void lft_fe_init(lft_fe_t *f, double offset_hz, uint32_t fs_in, uint32_t R);
/* ring: interleaved float re,im, `n` complex entries (power of two) */
void lft_fe_feed(lft_fe_t *f, float *ring, uint32_t n, const int16_t *iq, uint32_t npairs);
/* npairs input pairs are missing: the same as feeding that many zero pairs (ring entries, mixer phase, pair count
 * of the boxcar), in O(npairs / R) */
void lft_fe_drop(lft_fe_t *f, float *ring, uint32_t n, uint32_t npairs);
/* a loss longer than this restarts the decoder (its pair count goes on) instead of running zeros through it */
#define LFT_DROP_RESTART_S 120u
/* finite and inside [lo, hi] (NaN fails) */
static inline int lft_in_range(float v, float lo, float hi) { return v >= lo && v <= hi; }

/* dates */
void lft_zone_text(char *out, uint32_t utc_s, const char *zone);   /* "2026-12-07 03:14:00Z CET" (out >= 44 bytes) */
int  lft_db10(float num, float den);

#endif
