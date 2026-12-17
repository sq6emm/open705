/* SPDX-License-Identifier: GPL-3.0-or-later
 * q65dec.h - Q65 batch decoder (one captured period, 8 kS/s real s16): sub-modes A..E of the 15 / 30 / 60 s periods
 * that fit below 4 kHz.  Freestanding C99, no malloc, no libm, one caller-supplied work area re-carved per phase.
 * C port of the owner's Rust Q65-60D decoder (q65beacon v4), generalised to the other periods and sub-modes; QRA
 * code and fast-fading metric after WSJT-X lib/qra/q65 (Nico Palermo IV3NWV, Joe Taylor K1JT).  See q65dec.c and
 * PROVENANCE.md.
 */
#ifndef Q65DEC_H
#define Q65DEC_H
#include <stdint.h>
#include "q65msg.h"

#define Q65_FS          8000u
#define Q65_ERR_ARGS    (-1)        /* unsupported period / sub-mode, empty search range, work area too small */
#define Q65_ERR_ABORT   (-2)        /* aborted before anything was decoded */
#define Q65_ERR_NOCONV  (-3)        /* q65_bp_decode: belief propagation did not converge */
#define Q65_ERR_CRC     (-4)        /* q65_bp_decode: converged on a word whose CRC-12 is wrong */

#define Q65_MAXOUT      4           /* results per period (one per sync candidate) */
#define Q65_MAXCAND     8           /* most sync candidates tried per period */
#define Q65_BP_ITERS    50          /* belief-propagation iterations per attempt (as the source) */

/* knobs of the decoder; fixed in the library, a writable global `q65_tune` in host builds with -DQ65_TUNABLE */
typedef struct {
    int ncand;           /* strongest maxima of the sync comb that are tried (the source: 4) */
    int nsmooth;         /* B..E: additional maxima of the frequency-smoothed comb (Doppler-spread signals; source: 0) */
    int ext_cands;       /* B..E: candidates that also get the b90 steps below the source's sweep (source: 0) */
    int iters;           /* belief-propagation iterations per attempt */
    int frac_cands;      /* candidates retried frac8 / 8 bin off the FFT grid, towards the stronger neighbour bin, with
                          * the narrow steps ibw = 1..7 (a tone half a bin off the grid loses 3.9 dB; source: 0) */
    int frac8;
    float min_plog;      /* acceptance test: a CRC-valid word is delivered only when its plog (q65_result_t) is above
                          * this (the same for every message type and mode; out/digi/q65_gate.txt) */
} q65_tune_t;
#define Q65_TUNE_DEFAULTS 4, 2, 1, Q65_BP_ITERS, 1, 3, Q65_MIN_PLOG
#define Q65_MIN_PLOG    (-192.0f)
#ifdef Q65_TUNABLE
extern q65_tune_t q65_tune;
/* counters of the host experiments (test/sweep_q65.c built with -DQ65_TUNABLE): per attempt class Q65_PATH_* */
typedef struct {
    uint32_t attempts[4];    /* extractions started */
    uint32_t bp_runs[4];     /* belief-propagation runs */
    uint32_t bp_iters[4];    /* their iterations */
    uint32_t bp_conv[4];     /* runs that converged on a codeword = CRC-12 tests */
    uint32_t crc_ok[4];      /* codewords whose CRC passed */
    uint32_t rejected[4];    /* CRC passed, refused by unpack */
    uint32_t implaus[4];     /* CRC passed, valid message, refused by the acceptance test (plog <= min_plog) */
    uint32_t accepted[4];
} q65_trace_t;
extern q65_trace_t q65_trace;
#endif

typedef struct {
    char  msg[40];       /* decoded text (WSJT-X style), NUL terminated */
    float freq_hz;       /* audio frequency of the sync tone (tone 0), resolution = one FFT bin (the baud rate) */
    float dt_s;          /* start of the first symbol minus nominal_start_s, resolution = 1/8 symbol */
    float snr_db;        /* SNR in 2500 Hz as WSJT-X q65_snr computes it (no floor) */
    int   iters;         /* belief-propagation iterations of the decode */
    int   ibw;           /* b90 step of the fast-fading sweep that decoded (b90 = 1.72^ibw Hz) */
    float sync;          /* sync power / (sync power + 22 * mean noise bin), 0..1 */
    uint8_t path;        /* attempt that decoded: Q65_PATH_* */
    uint8_t cand;        /* index of the sync candidate (0 = strongest) */
    uint8_t user[13];    /* the 13 decoded user symbols (78 bits: the 77-bit message + 0) */
    uint8_t nhard;       /* data symbols (of 63) whose strongest tone is the decoded one, at the decoding b90 step */
    float plog;          /* sum over the 63 data symbols of ln(intrinsic probability of the decoded symbol)
                          * (WSJT-X's plog; no information at all = 63 ln(1/64) = -262) */
} q65_result_t;
#define Q65_PATH_SRC    0           /* the source's attempt: grid extraction, b90 steps ibwa .. ibwa + 6 */
#define Q65_PATH_EXT    1           /* B..E: the narrow b90 steps below ibwa */
#define Q65_PATH_FRAC   2           /* extraction off the bin grid, b90 steps 1 .. 7 */
#define Q65_PATH_SMOOTH 3           /* the source's attempt on a candidate of the frequency-smoothed comb */
#ifdef Q65_TUNABLE
extern q65_result_t q65_trace_last[Q65_MAXOUT];     /* results of the last q65_decode call */
extern int q65_trace_nlast;
/* every codeword belief propagation converged on (CRC-12 right or wrong), with the figures the acceptance test uses */
typedef struct {
    uint8_t user[13];        /* its information symbols */
    int path, ibw, iters;
    int crc_ok, valid;       /* CRC-12 passed; the payload is a valid 77-bit message (q65_unpack77) */
    int nhard;               /* data symbols whose strongest tone is the word's */
    float plog;              /* sum of ln p(word symbol) over the 63 data symbols */
    float gap;               /* plog - sum of ln (largest p) (<= 0) */
} q65_word_t;
extern void (*q65_trace_word_fn)(const q65_word_t *w);
#endif

typedef struct {
    int   period_s;          /* 15, 30 or 60 */
    int   submode;           /* 0..4 = A..E (tone spacing = 2^submode * baud) */
    float f_lo, f_hi;        /* search range of the sync-tone frequency, Hz */
    float nominal_start_s;   /* position in the buffer where a dt = 0 transmission starts */
    float dt_early_s, dt_late_s;   /* start times searched: nominal - early .. nominal + late (both >= 0) */
    uint32_t max_polls;      /* work budget: after this many poll points (about 1.5 ms of A9 time each, see
                              * out/digi/q65_icount.txt) the decode stops and returns what it has found; 0 = no limit.
                              * The attempts are ordered by expected value (strongest candidate first, its source
                              * attempt before the extensions), so the budget cuts the least likely ones. */
    q65_calls_t *calls;      /* recently heard callsigns (may be 0): resolves hashed calls "<...>" in the texts, and
                              * learns the complete calls of every message this decode delivers */
} q65_params_t;

/* 1 if the period / sub-mode pair is decodable at 8 kS/s (all 65 tones and the metric's guard bins below 4 kHz):
 * 15 s: A B C, 30 s: A B C D, 60 s: A B C D E. */
int q65_supported(int period_s, int submode);
/* symbol length in samples at 8 kS/s (1200 / 2400 / 4800), 0 for an unsupported period */
uint32_t q65_nsps(int period_s);
/* lowest / highest sync-tone frequency that can be decoded in this sub-mode (the fast-fading metric needs 64 bins
 * below tone 1 and above tone 64); 0 for an unsupported pair */
float q65_f_min(int period_s, int submode);
float q65_f_max(int period_s, int submode);

/* bytes of `work` (8-byte aligned) needed for a capture of nsamples with these parameters, 0 if they are invalid.
 * Grows with the search area: (dt range in 1/8 symbols) x (frequency range in bins) floats for the sync search. */
uint32_t q65_work_need(const q65_params_t *p, uint32_t nsamples);
/* enough for every supported mode with a search area of up to 36000 cells, e.g. dt -1 .. +3 s and +-500 Hz
 * (60 s: 54 start times x 601 bins) */
#define Q65_WORK_BYTES  216000u

/* Decode one captured Q65 period.
 *   pcm, n       : 8 kS/s audio, s16
 *   out/maxout   : results, strongest sync candidate first, one per distinct message
 *   work/work_len: scratch, 8-byte aligned, >= q65_work_need(p, n)
 *   should_abort : polled at least once per FFT / belief-propagation iteration (may be 0); non-zero: stop and
 *                  return what was found
 * Returns the number of results, or Q65_ERR_*.  When p->max_polls runs out the decode returns what it has (0 or
 * more results, never Q65_ERR_ABORT).  Every result has passed CRC-12, is a valid 77-bit message of any WSJT-X type
 * (q65_unpack77) and passed the acceptance test (plog > Q65_MIN_PLOG, the same for every type).
 */
int q65_decode(const int16_t *pcm, uint32_t n, const q65_params_t *p, q65_result_t *out, int maxout,
               void *work, uint32_t work_len, int (*should_abort)(void));

/* ------------------------------------------------------------------------------- building blocks (also unit-tested) */
/* CRC-12 of the 13 user symbols (6 bits each) -> 2 symbols, as WSJT-X _q65_crc12 */
void q65_crc12(const uint8_t x[13], uint8_t crc[2]);
/* QRA(15,65) systematic encoder over GF(64): x[0..12] user symbols, x[13..14] CRC -> 65 code symbols */
void q65_qra_encode(const uint8_t x[15], uint8_t y[65]);

#define Q65_INTR_FLOATS  (65u * 64u)            /* intrinsics block: one row of 64 probabilities per code symbol */
#define Q65_BP_FLOATS    ((216u + 151u) * 64u)  /* scratch of q65_bp_decode (94 KB) */
/* row of the intrinsics block that holds channel symbol k (0..62): code symbols 13 and 14 (the CRC) are not sent */
static inline int q65_intr_row(int k) { return k < 13 ? k : k + 2; }
/* Belief propagation + MAP decision + CRC check.  intr: Q65_INTR_FLOATS (rows 13 and 14 are set to uniform here),
 * mem: Q65_BP_FLOATS of scratch.  Returns the iteration count (>= 0) and fills msg (13 user symbols) and cw (the 63
 * channel symbols), or Q65_ERR_NOCONV / Q65_ERR_CRC / Q65_ERR_ABORT. */
int q65_bp_decode(float *intr, float *mem, int max_iters, uint8_t msg[13], uint8_t cw[63], int (*should_abort)(void));
/* 13 user symbols -> text, every 77-bit type, hashed calls "<...>" (q65_unpack77 without a call table).  Returns 0,
 * or -1 if the 77 bits are not a valid message. */
int q65_unpack(const uint8_t msg[13], char *text, uint32_t cap);

/* Real-input DFT of n samples (n even, n/2 = 2^a 3^b 5^c, n <= 65534) by a mixed-radix complex FFT of n/2 points. */
typedef struct {
    uint32_t n, m;                  /* samples, complex points (n / 2) */
    uint8_t  nfac, rad[16];         /* radices, outermost first */
    uint16_t sub[16];               /* sub-length of each stage */
    float   *tw;                    /* exp(-2 pi i k / m), k < m */
    float   *bt;                    /* exp(-2 pi i k / n), k < m */
    float   *z;                     /* m complex: the transform of the last window */
    uint16_t *perm;                 /* z[j] takes input point perm[j] */
} q65_rfft_t;
uint32_t q65_rfft_floats(uint32_t n);                               /* floats of memory the plan needs (0: unsupported n) */
int  q65_rfft_init(q65_rfft_t *f, uint32_t n, float *mem);          /* 0 or Q65_ERR_ARGS */
void q65_rfft(q65_rfft_t *f, const int16_t *x);                     /* transform x[0 .. n) (scaled by 1 / 32768) */
void q65_rfft_powers(const q65_rfft_t *f, uint32_t k0, float *out, uint32_t count);   /* |X[k0 + i]|^2, k0 + count <= n / 2 */

#endif
