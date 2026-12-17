/* SPDX-License-Identifier: MIT
 * ft4dec.h - FT4 batch decoder (one 7.5 s period at 8 kS/s), same style as the owner's ft8dec.h.
 * Freestanding C99, no malloc, no libm.  See ft4dec.c for the algorithm.
 */
#ifndef FT4DEC_H
#define FT4DEC_H
#include <stdint.h>
#include "digi_util.h"   /* dsrc_t */
#include "ft8dec.h"      /* ft8_state_t: callsign hash table shared with FT8 */

typedef struct {
    char  msg[36];       /* decoded text (WSJT-X style), NUL terminated */
    float freq_hz;       /* audio frequency of tone 0 */
    float dt_s;          /* start of ramp slot 0 minus nominal_start_s */
    float snr_db;        /* SNR in 2500 Hz, clipped at -24 */
    int   quality;       /* 0..100: sync strength / decode confidence (higher = better) */
} ft4_result_t;

#define FT4_FS          8000u
#define FT4_MAXN        56000u                      /* longest capture used (7 s); more samples are ignored */
#define FT4_ERR_ARGS    (-1)
#define FT4_ERR_ABORT   (-2)                        /* aborted before anything was decoded */
#define FT4_ERR_IO      (-3)

/* bytes of `work` needed for a capture of nsamples (8-byte aligned work area); the layout is fixed, so this is
 * also the number of bytes actually used */
uint32_t ft4_work_need(uint32_t nsamples);
#define FT4_WORK_BYTES  394320u                     /* >= ft4_work_need(52800) (6.6 s capture): equal on x86-64, 20 bytes less on ARM (pointers) */

/* Decode one FT4 period.
 *   src            : 8 kS/s audio (src->fs must be 8000), floats with full scale = 1.0
 *   f_lo, f_hi     : search range of the tone-0 frequency, Hz (<= 0 : 200 .. 3000)
 *   nominal_start_s: position in the buffer where a dt = 0 signal starts (period start + 0.5 s);
 *                    start times from -1 s to +1 s around it are searched
 *   out/maxout     : results (one per distinct message)
 *   work/work_len  : scratch, 8-byte aligned, >= ft4_work_need(src->len)
 *   should_abort   : polled about every 0.5 ms of x86 CPU (may be 0); non-zero: stop, return what was found
 *   st             : callsign hash table kept by the caller across periods (may be 0: hashed calls print "<...>")
 * Returns the number of results, or FT4_ERR_*.
 */
int ft4_decode(const dsrc_t *src, float f_lo, float f_hi, float nominal_start_s,
               ft4_result_t *out, int maxout, void *work, uint32_t work_len, int (*should_abort)(void),
               ft8_state_t *st);

/* host tuning (test tools): -DFT4_TUNABLE makes the decoder's knobs a writable global */
typedef struct {
    float smin;          /* waterfall Costas score threshold (candidates) */
    float rmin;          /* stage-1 sync-to-noise ratio threshold */
    float scale;         /* LLR scale before BP */
    int   bp_iters, osd, osd_nt, nhmax, sets;
    float skipf, skipt;  /* candidates this close (Hz, s) to a decoded signal are skipped */
    float snr_off;       /* dB added to the SNR estimate */
    float snr_min;       /* OSD results below this estimated SNR (dB) are dropped as false decodes */
    int   lse;           /* 1: exact noncoherent bit metrics (log-sum of Bessel terms), 0: max-log */
    float kscale;        /* scale of the Bessel argument (1 = nominal) */
    int   gate_nh;       /* OSD results with at least this many hard errors ... */
    float gate_r, gate_snr;  /* ... need a sync ratio and an SNR estimate (dB) at least this high */
    int   nlobe;         /* frequency (grating lobe) hypotheses tried per candidate, 1..5 */
    /* stage 2 (CPU): */
    int   osd_sets;      /* metric sets (bit 0: 4-symbol, 1: 2-symbol, 2: 1-symbol blocks) that go to OSD after BP failed */
    int   bp_lobes;      /* the 2- and 1-symbol sets are tried (BP) on this many of the best lobes */
    int   bail_it, bail_nc;  /* BP gives up when at least bail_nc checks still fail after bail_it iterations (0: off) */
    int   nsync_min;     /* candidates with fewer Costas symbols (of 16) whose tone is the strongest are dropped */
    int   fstep;         /* stage-1 frequency grid in units of 0.5 Hz (1 or 2) */
    int   norepeat;      /* 1: a candidate that failed in an earlier pass is not tried again unless a signal was
                            subtracted within its baseband filter since */
} ft4_tune_t;
#ifdef FT4_TUNABLE
extern ft4_tune_t ft4_tune;
/* counters of the host tuning builds (cleared by the caller) */
typedef struct { uint32_t cands, repeats, s1pass, gated, bp, bp_iters, osd, dec, dec_osd; uint32_t nsync_fail[17], nsync_ok[17], lobe_ok[5], set_ok[3]; } ft4_stat_t;
extern ft4_stat_t ft4_stat;
#endif

#endif
