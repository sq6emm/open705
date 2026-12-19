/* digi.h - public API of the open705 digital-mode library.  Design: ../DESIGN.md.
 *
 * Licence: the glue in this header is MIT; the library as a whole is GPL-3.0-or-later (owner decision 2026-12-08:
 * GPL-3 accepted for WSPR, JT4, PI4 and Q65, whose decoders / encoders follow WSJT-X or the owner's GPL code), and so
 * is every firmware image that links it (see ../PROVENANCE.md "Licence").
 *
 * Conventions
 *   - decoders take 8 kS/s real s16 ("audio"); digi_fe_* converts from 12 k real, 48 k real or 12 k IQ
 *   - SNR is referred to 2500 Hz noise bandwidth (WSJT convention)
 *   - feed() and step() of all instances are called from one context (the main loop); nothing is thread-safe
 *   - no function allocates; arenas come from the caller and must stay valid for the life of the instance
 */
#ifndef DIGI_H
#define DIGI_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DIGI_FS            8000u    /* internal sample rate of all audio decoders */

/* return values of step() */
#define DIGI_IDLE          0        /* nothing to do until more samples arrive */
#define DIGI_BUSY          1        /* call again: work is pending */
/* errors (negative) */
#define DIGI_ERR_ARG       (-1)
#define DIGI_ERR_ARENA     (-2)     /* arena too small or misaligned (8-byte alignment required) */
#define DIGI_ERR_MSG       (-3)     /* message cannot be encoded in this mode */
#define DIGI_ERR_STACK     (-4)     /* period decoder: the private stack overflowed; decode abandoned, instance failed until re-init */
#define DIGI_ERR_CORRUPT   (-5)     /* period decoder: an arena guard word was overwritten (work area / mode state overrun); as above */

typedef enum {
    DIGI_FT8 = 0, DIGI_FT4, DIGI_WSPR, DIGI_JT4, DIGI_PI4, DIGI_CW, DIGI_DCF77, DIGI_ECZAS, DIGI_Q65, DIGI_JS8, DIGI_X, DIGI_JTTY, DIGI_NMODES
} digi_mode_t;

/* ---------------------------------------------------------------------------------------------- results */
typedef struct {
    uint8_t  mode;          /* digi_mode_t */
    uint8_t  flags;         /* mode specific (LF time: DST / leap bits) */
    int16_t  quality;       /* mode specific figure of merit (sync score, % agreeing bits, ...) */
    char     text[44];      /* decoded message / text, NUL terminated */
    float    snr_db;        /* in 2500 Hz */
    float    freq_hz;       /* audio frequency: tone 0 (FT8/FT4/JT4/PI4), tone centre (WSPR), carrier (CW) */
    float    dt_s;          /* signal start minus the nominal start of the mode */
    float    drift_hz;      /* WSPR: drift over the transmission */
    uint32_t t_ms;          /* UTC ms of day of the period start (0-based period count * period if time unknown) */
    int32_t  aux;           /* WSPR: dBm; CW: WPM; LF time: seconds since 2000-01-01 UTC */
} digi_result_t;
typedef void (*digi_result_fn)(void *user, const digi_result_t *r);

/* ready-made result ring: use digi_queue_put as on_result with user = &queue */
#define DIGI_QUEUE_LEN 32u
typedef struct {
    digi_result_t r[DIGI_QUEUE_LEN];
    uint32_t head, tail, dropped;
} digi_queue_t;
void digi_queue_init(digi_queue_t *q);
void digi_queue_put(void *queue, const digi_result_t *r);      /* drops the oldest when full (counted) */
int  digi_queue_get(digi_queue_t *q, digi_result_t *out);      /* 1 = one result copied, 0 = empty */

/* Clock for step() budgets: free-running microseconds (wraps).  Without one, budgets count poll points. */
void digi_set_clock(uint32_t (*now_us)(void));

/* -------------------------------------------------------------------------------------------- front end */
typedef enum { DIGI_IN_REAL_8K = 0, DIGI_IN_REAL_12K, DIGI_IN_REAL_48K, DIGI_IN_IQ_12K,
               DIGI_IN_IQ32_12K, DIGI_IN_IQ32_48K   /* int32 IQ of the IF-DSP (digi_fe_init32 / digi_fe_run32 below) */
} digi_in_t;
#define DIGI_FE_MAXTAPS 192u        /* taps per polyphase branch */
/* block-floating gain of the 32-bit paths: gain = 2^exp, changed in 6.02 dB steps (see digi_fe_init32) */
#define DIGI_AGC_AUTO    0          /* exp follows the level */
#define DIGI_AGC_HOLD    1          /* exp stays where it is */
#define DIGI_AGC_FIXED   2          /* exp set by the caller */
#define DIGI_AGC_EXP_MIN (-2)
#define DIGI_AGC_EXP_MAX 24
typedef struct {
    uint8_t  mode;                              /* DIGI_AGC_* */
    int8_t   exp;                               /* gain exponent in force (target of a ramp in progress) */
    uint8_t  acq, ramp;                         /* start-up blocks left; samples left of the gain ramp */
    uint16_t nsub, sub_len;                     /* attack block: position, length (samples) */
    uint32_t nblk, blk_len;                     /* level block: position, length */
    float    ug;                                /* the caller's linear gain */
    float    g, g_to, g_step;                   /* gain applied to the next sample, its target, increment per sample */
    float    acc, peak, ms;                     /* sum of squares / peak of the running blocks, mean square of the last level block
                                                 * (before the gain; unit: s16 LSB at exp 0) */
    uint32_t steps;                             /* changes of exp so far */
} digi_agc_t;
typedef struct {
    uint8_t  in, L, M, cplx;
    uint16_t ntap;                              /* taps per branch */
    int16_t  cnt;                               /* polyphase position */
    uint32_t hpos;                              /* write index into the doubled history */
    uint32_t ph, ph_inc;                        /* IQ: up-shift oscillator */
    float    gain;
    float    tap[2][DIGI_FE_MAXTAPS];           /* branches (L <= 2) */
    float    hi[2 * DIGI_FE_MAXTAPS], hq[2 * DIGI_FE_MAXTAPS];
    uint32_t clipped;                           /* output samples saturated */
    /* 32-bit IQ paths only */
    uint8_t  flags, on, s1n, s1cnt;             /* DIGI_FE_F_*; output count mod 4; first stage: taps (0 = none), decimation count */
    uint16_t mixn, mixi;                        /* mixer table: length (0 = oscillator ph / ph_inc), position */
    uint16_t s1pos, pad32;
    digi_agc_t agc;
    float    mix[2 * 96];                       /* cos, sin of the input mixer */
    float    s1tap[32], s1i[2 * 32], s1q[2 * 32];   /* 48 kS/s: decimator by 4 in front */
} digi_fe_t;                                    /* 6.5 KB */
/* center_hz: IQ only: audio frequency of the IQ centre (0 = 1500).  gain: linear, 0 = 1.0. */
int      digi_fe_init(digi_fe_t *fe, digi_in_t in, float center_hz, float gain);
/* in: nframes samples (IQ: nframes pairs I,Q).  out must hold digi_fe_max_out(fe, nframes) samples.
 * Returns the number of 8 kS/s samples written. */
uint32_t digi_fe_run(digi_fe_t *fe, const int16_t *in, uint32_t nframes, int16_t *out);
uint32_t digi_fe_max_out(const digi_fe_t *fe, uint32_t nframes);
/* group delay of the conversion, in output samples (subtract from time stamps) */
float    digi_fe_delay(const digi_fe_t *fe);

/* ---- 32-bit IQ of the IF-DSP (dsp/CONTRACT.md 6.3; INTEGRATION.md 5).  Full scale 1.0 = 2^31; z = I + jQ, positive
 * frequency = above the IQ centre.  DIGI_IN_IQ32_12K: stream mode 2 (12 kS/s, the deframed sample pairs).
 * DIGI_IN_IQ32_48K: stream modes 1 / 3 (48 kS/s frames; bits 7..0 of every word are the stream's tag and are masked here).
 * Output: 8 kS/s real s16, audio = IQ offset + center_hz; flat (+-0.1 dB) 300 .. 3700 Hz, nothing folds into
 * 200 .. 3800 Hz (>= 78 dB).  Level: out_LSB = in / 2^31 * 32768 * gain * 2^exp; exp 0 maps full scale to full scale.
 * DIGI_AGC_AUTO (default): exp is chosen so that the output RMS is 1024 .. 2048 LSB and is changed only when the RMS of
 * a 0.5 s block leaves 256 .. 4096 LSB, or at once (8 ms blocks) when a peak passes -3 dBFS; a change is ramped over
 * 4 ms.  SNR figures are not affected; absolute levels are: input dBFS = output dBFS(s16) - digi_fe_gain_db(). */
#define DIGI_FE_F_QI    0x01u       /* the pairs are Q, I (the wire order of both stream formats) instead of I, Q */
#define DIGI_FE_F_CONJ  0x02u       /* negate Q: the other side band (if the FPGA's Q sign is the other way; LSB dial) */
typedef struct {
    float   center_hz;              /* audio frequency of the IQ centre, -500 .. 4500; 0 = USB with the dial on the IQ centre */
    float   gain;                   /* extra linear gain, 0 = 1.0 */
    uint8_t flags;                  /* DIGI_FE_F_* */
    uint8_t agc;                    /* DIGI_AGC_AUTO or DIGI_AGC_FIXED */
    int8_t  gain_exp;               /* DIGI_AGC_FIXED: DIGI_AGC_EXP_MIN .. DIGI_AGC_EXP_MAX */
} digi_fe32_cfg_t;
/* cfg NULL = centre 1500, automatic gain, pairs I, Q.  (digi_fe_init with a 32-bit type does the same, center 0 = 1500.) */
int      digi_fe_init32(digi_fe_t *fe, digi_in_t in, const digi_fe32_cfg_t *cfg);
/* iq: nframes pairs.  out must hold digi_fe_max_out(fe, nframes) samples.  Returns the samples written. */
uint32_t digi_fe_run32(digi_fe_t *fe, const int32_t *iq, uint32_t nframes, int16_t *out);
void     digi_fe_agc(digi_fe_t *fe, int mode, int gain_exp);    /* change the gain mode on the fly (gain_exp: FIXED only) */
float    digi_fe_gain_db(const digi_fe_t *fe);                  /* 20 log10(gain) + 6.0206 exp */
/* RMS of the last 0.5 s of audio referred to the input, dB of the 32-bit full scale (a complex tone of amplitude 1.0 in
 * the pass band reads -3.01); -200 before the first block and the floor for near-silent input */
float    digi_fe_level_dbfs(const digi_fe_t *fe);

/* int32 IQ -> s16 IQ at the same rate, for decoders that take s16 IQ (digi_dcf77 / digi_eczas): out = in * 2^(exp - 16),
 * rounded and saturated (counted).  Output pairs are always I, Q.  The same gain control as above, on the wide-band
 * level (attack blocks 128 values, level blocks 8192 values = 0.34 s at 12 kS/s). */
typedef struct { digi_agc_t agc; uint32_t clipped; uint32_t flags; } digi_iq16_t;
void     digi_iq16_init(digi_iq16_t *c, uint32_t flags, int agc_mode, int gain_exp);
void     digi_iq16_run(digi_iq16_t *c, const int32_t *in, uint32_t npairs, int16_t *out);
float    digi_iq16_gain_db(const digi_iq16_t *c);

/* ---------------------------------------------------------------------------------------------- FFT */
typedef struct { uint32_t n; const float *tab; } digi_fft_t;
/* n: power of two 8..8192; tab: n floats owned by the caller, filled here */
int  digi_fft_init(digi_fft_t *f, uint32_t n, float *tab);
void digi_fft(const digi_fft_t *f, float *z);                    /* in place, n complex (re, im interleaved), forward */
/* power spectrum of n real samples: x[n] (overwritten, used as scratch, needs n + 2 floats) -> p[0 .. n/2] */
void digi_rfft_power(const digi_fft_t *f, float *x, float *p);
/* additions (radix-4 core, NEON on the target; digi_fft_init also accepts n up to 65536):
 *   digi_ifft   inverse of digi_fft, not normalised (digi_ifft(digi_fft(z)) = n z)
 *   digi_rfft   n real samples in place -> packed spectrum: x[0] = X[0], x[1] = X[n/2] (both real),
 *               x[2k], x[2k+1] = Re, Im X[k] for 0 < k < n/2
 *   digi_irfft  inverse of digi_rfft, normalised (returns the samples)
 * The size-n table also serves the transforms of size n/2, n/4, ... : digi_fft_sub() makes such a plan from it. */
void digi_ifft(const digi_fft_t *f, float *z);
void digi_rfft(const digi_fft_t *f, float *x);
void digi_irfft(const digi_fft_t *f, float *x);
int  digi_fft_sub(const digi_fft_t *f, uint32_t n, digi_fft_t *sub);   /* n: power of two, 8 <= n <= f->n */
void digi_fft_br(const digi_fft_t *f, float *z);                 /* digi_fft for input already stored in bit-reversed order */

/* -------------------------------------------------------------------------------------------- waterfall */
#define DIGI_WF_NFFT   512u         /* 15.6 Hz bins, 0 .. 4 kHz in 256 bins */
#define DIGI_WF_BINS   256u
typedef void (*digi_wf_fn)(void *user, const uint8_t *row, uint32_t nbins, uint32_t row_index);
typedef struct {
    digi_fft_t fft;
    float    tab[DIGI_WF_NFFT], win[DIGI_WF_NFFT];
    int16_t  ring[2 * DIGI_WF_NFFT];
    uint32_t wr, pending, hop, rows;
    float    ref_db;
    digi_wf_fn fn; void *user;
} digi_wf_t;                                    /* 6.2 KB (+ 3.3 KB of stack in step) */
/* hop: samples between rows (e.g. 400 = 20 rows/s).  Row values: 0.5 dB per step, 0 = ref_db (dBFS, e.g. -110). */
int  digi_wf_init(digi_wf_t *w, uint32_t hop, float ref_db, digi_wf_fn fn, void *user);
void digi_wf_feed(digi_wf_t *w, const int16_t *x, uint32_t n);
int  digi_wf_step(digi_wf_t *w);                                 /* at most one row per call */

/* ------------------------------------------------------------------------------------- period decoders */
typedef struct {
    float    f_lo, f_hi;        /* search range of the result frequency, Hz (0, 0 = default of the mode) */
    int      submode;           /* JT4: 0..6 = A..G */
    digi_result_fn on_result;   /* called from step() */
    void    *user;
    int      period_s;          /* Q65: T/R period 15 / 30 / 60 s (0 = 60); submode 0..4 = A..E */
} digi_pcfg_t;

typedef struct {
    uint32_t periods;           /* capture windows completed */
    uint32_t decoded;           /* results delivered */
    uint32_t skipped;           /* periods not captured or dropped because a decode was still running */
    uint32_t aborted;           /* decodes cut short because their slot was needed */
    uint32_t last_polls;        /* poll points of the last decode */
    uint32_t last_us;           /* its CPU time (clock installed) */
    uint32_t max_slice_us;      /* longest single step() (clock installed) */
    uint32_t stack_peak;        /* bytes of the private stack used so far */
    int      last_rc;           /* return code of the last decode (count or the decoder's error) */
    /* robustness (DESIGN.md "Robustness") */
    uint32_t stack_faults;      /* decodes abandoned because the stack canary was damaged (DIGI_ERR_STACK) */
    uint32_t guard_faults;      /* decodes whose arena guard words were damaged (DIGI_ERR_CORRUPT) */
    uint32_t dropped_samples;   /* samples reported missing with digi_pdec_drop() */
    uint32_t damaged_periods;   /* captures given up: more than DIGI_PDEC_GAP_FILL_MS missing, or a clock step */
    uint32_t time_jumps;        /* set_time() calls that disagreed with the sample count by DIGI_PDEC_TIME_TOL_MS or more */
    uint32_t bad_results;       /* results whose text / numbers had to be repaired before delivery (a decoder bug) */
    uint32_t arena_used;        /* bytes of the arena in use (set by init) */
} digi_pstats_t;

#define DIGI_PSLOTS_MAX 2
#define DIGI_PRES_MAX   64
struct digi_pmode;
typedef struct digi_pdec {
    const struct digi_pmode *pm;
    digi_pcfg_t cfg;
    digi_pstats_t stats;
    /* capture */
    uint32_t period_n, capture_n;       /* samples at 8 kS/s */
    uint32_t pos;                       /* position of the next sample in the period */
    uint32_t period_count;
    uint32_t period_t_ms;               /* UTC ms of day of the current period start */
    uint8_t  have_time, nslots, fill, run;   /* fill / run: slot being filled / decoded (0xff none) */
    struct { int16_t *buf; uint32_t n, t_ms, gen; uint8_t state; } slot[DIGI_PSLOTS_MAX];
    /* decode task */
    void    *stack; uint32_t stack_bytes;
    void    *work;  uint32_t work_bytes;
    void    *priv;                      /* mode specific state inside the arena */
    void    *co_sp, *main_sp;           /* saved stack pointers */
    uint8_t  co_state, abort_req;       /* co_state: 0 idle, 1 decode running, 2 finished */
    uint32_t budget, t0, used;
    uint32_t cur_t_ms;                  /* period time of the running decode */
    int      nres;
    digi_result_t *res;                 /* DIGI_PRES_MAX entries inside the arena */
    /* robustness */
    void    *arena_end;                 /* end of the carved arena */
    uint32_t gap_n;                     /* missing samples zero-filled in the capture in progress */
    uint8_t  failed;                    /* 0 ok, 1 stack overflow, 2 guard word damaged: dead until re-init */
    uint32_t gap_max;                   /* fill budget of one capture, samples (see DIGI_PDEC_GAP_FILL_*) */
} digi_pdec_t;

#define DIGI_PDEC_TIME_TOL_MS  50u   /* set_time(): a smaller disagreement with the sample count is clock jitter */
/* Missing samples of one capture window that are replaced by zeros: capture length / DIGI_PDEC_GAP_FILL_DIV, at least
 * DIGI_PDEC_GAP_FILL_MS (FT8 456 ms, FT4 206 ms, WSPR 3.6 s, JT4 1.66 s, PI4 875 ms: about 3 % of the signal).
 * Measured cost at the 50 % point (out/digi/robustness.txt): FT8 0.05 dB for 100 ms, 0.2 dB for 500 ms; FT4 0.1 dB
 * for 100 ms, 0.15 dB for 200 ms.  A capture that lost more is given up (stats.damaged_periods), not decoded. */
#define DIGI_PDEC_GAP_FILL_MS  100u
#define DIGI_PDEC_GAP_FILL_DIV 32u

/* UTC (ms of day, taken modulo 24 h) of the next sample fed.  Call it once and then as often as wanted:
 *   - within DIGI_PDEC_TIME_TOL_MS of the running sample count (also across a period boundary or midnight): ignored
 *   - a step forward of up to the fill budget: handled like digi_pdec_drop() of that many samples
 *   - anything else (backward, larger): the periods are re-aligned and the capture in progress is given up
 *     (stats.damaged_periods); when the new time is at most the fill budget after a period start, that period
 *     is still captured (zeros for the missed start)
 * A decode that is running, and captures already complete, keep the time stamp of their period. */
void digi_pdec_set_time(digi_pdec_t *d, uint32_t utc_ms_of_day);
void digi_pdec_feed(digi_pdec_t *d, const int16_t *x, uint32_t n);
/* nsamples (8 kS/s) were lost before the next feed().  The period alignment is kept.  Up to the fill budget per
 * capture window is replaced by zeros; beyond that the capture is given up and counted in stats.damaged_periods;
 * the next period is captured normally.  Samples lost outside a capture window cost nothing. */
void digi_pdec_drop(digi_pdec_t *d, uint32_t nsamples);
/* DIGI_IDLE / DIGI_BUSY, or DIGI_ERR_STACK / DIGI_ERR_CORRUPT (then on every call until the instance is initialised again) */
int  digi_pdec_step(digi_pdec_t *d, uint32_t budget);
/* close the capture window now and queue what was captured (manual decode, tests); the period restarts */
void digi_pdec_flush(digi_pdec_t *d);
/* ask the running decode to stop at its next poll point (it still delivers what it found) */
void digi_pdec_abort(digi_pdec_t *d);
static inline const digi_pstats_t *digi_pdec_stats(const digi_pdec_t *d) { return &d->stats; }

/* Arena sizes, bytes (8-byte aligned memory).  _MIN: one capture slot; _REC: recommended.
 * Layout: work area | guard | capture slot(s) | canary | private stack | results | mode state | guard. */
#ifndef DIGI_STACK_BYTES            /* default stack of a decode task (a mode may ask for more: digi_priv.h); -D to change */
#define DIGI_STACK_BYTES      (32u * 1024u)
#endif
#define DIGI_FT8_ARENA_MIN    (608u * 1024u)    /* work 300 K (waterfall 232 K + fine stage 44 K), slot 14.6 s = 234 K */
#define DIGI_FT8_ARENA_REC    (848u * 1024u)    /* two slots: a decode may take a full period */
#define DIGI_FT4_ARENA_MIN    (533u * 1024u)    /* stack 32 K + results 4.5 K + state 8 K + work 385 K + slot 6.6 s = 103 K (needs 532.96 K) */
#define DIGI_FT4_ARENA_REC    (637u * 1024u)    /* two slots: a decode may take a whole period (needs 636.1 K) */
#define DIGI_WSPR_ARENA_MIN   (448u * 1024u)    /* work 216 K, 375 S/s IQ capture 180 K, down-converter 7 K */
#define DIGI_WSPR_ARENA_REC   DIGI_WSPR_ARENA_MIN
#define DIGI_JT4_ARENA_MIN    (992u * 1024u)    /* work 96 K, slot 53 s = 848 K */
#define DIGI_JT4_ARENA_REC    DIGI_JT4_ARENA_MIN
#define DIGI_PI4_ARENA_MIN    (592u * 1024u)    /* work 96 K, slot 28 s = 448 K */
#define DIGI_PI4_ARENA_REC    DIGI_PI4_ARENA_MIN
/* Q65, per T/R period: stack 32 K + results 4.5 K + state 0.84 K (results + 32 heard callsigns) + work 211 K +
 * capture slot(s) of 14.9 s = 233 K, 29.2 s = 456 K, 55.2 s = 863 K (needs: 481.1 / 704.6 / 1110.8 K one slot,
 * 713.9 / 1160.8 K two slots).
 * _REC: two slots for 15 / 30 s (a decode outlasts the gap between two captures); 60 s has one slot, a decode is
 * bounded by a work budget and stopped 0.3 s before the next capture (digi_q65.c) */
#define DIGI_Q65_ARENA_MIN_P(period_s) ((period_s) == 15 ? 482u * 1024u : (period_s) == 30 ? 705u * 1024u : 1111u * 1024u)
#define DIGI_Q65_ARENA_REC_P(period_s) ((period_s) == 15 ? 714u * 1024u : (period_s) == 30 ? 1161u * 1024u : 1111u * 1024u)
#define DIGI_Q65_ARENA_MIN    (1111u * 1024u)   /* any period (the largest _MIN_P: 60 s) */
#define DIGI_Q65_ARENA_REC    (1161u * 1024u)   /* any period at its recommended size (the largest _REC_P: 30 s, two slots) */

int digi_ft8_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
/* FT8: cfg.submode selects the decoder profile: 0 default, 1 legacy (waterfall metrics only), 2 fast (no OSD),
 * 3 deep; see out/digi/ft8_tradeoff.txt.  A-priori decoding (off by default): own call and, optionally, the call
 * of the QSO partner (standard calls); NULL / "" = off.  Returns 0 or DIGI_ERR_ARG.  May be called at any time. */
int digi_ft8_set_ap(digi_pdec_t *d, const char *mycall, const char *dxcall);
int digi_ft4_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
int digi_wspr_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
int digi_jt4_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
int digi_pi4_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
#define digi_ft8_set_time  digi_pdec_set_time
#define digi_ft8_feed      digi_pdec_feed
#define digi_ft8_step      digi_pdec_step
#define digi_ft4_set_time  digi_pdec_set_time
#define digi_ft4_feed      digi_pdec_feed
#define digi_ft4_step      digi_pdec_step
#define digi_wspr_set_time digi_pdec_set_time
#define digi_wspr_feed     digi_pdec_feed
#define digi_wspr_step     digi_pdec_step
#define digi_jt4_set_time  digi_pdec_set_time
#define digi_jt4_feed      digi_pdec_feed
#define digi_jt4_step      digi_pdec_step
#define digi_pi4_set_time  digi_pdec_set_time
#define digi_pi4_feed      digi_pdec_feed
#define digi_pi4_step      digi_pdec_step
/* Q65 (src/modes/q65dec.c): cfg.period_s 15 / 30 / 60 (0 = 60), cfg.submode 0..4 = A..E; decodable at 8 kS/s:
 * Q65-15A..C, Q65-30A..D, Q65-60A..E (else DIGI_ERR_ARG; 120 / 300 s are not supported).  cfg.f_lo / f_hi: search
 * range of the sync tone (tone 0), default 900 .. 1100 Hz, up to about 1 kHz wide (wider: DIGI_ERR_ARG).  Start
 * times searched: dt -1.0 .. +3.0 s (60 s), -0.5 .. +3.0 s (30 s), -0.5 .. +1.6 s (15 s).  Results: text, SNR,
 * freq_hz = sync tone, dt_s, quality = 100 * sync score, aux = b90 step of the fast-fading sweep that decoded. */
int digi_q65_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
#define digi_q65_set_time  digi_pdec_set_time
#define digi_q65_feed      digi_pdec_feed
#define digi_q65_step      digi_pdec_step
/* JS8 (JS8Call; src/modes/digi_js8.c, js8dec.c, js8msg.c; receive only): cfg.submode 0 Normal (15 s), 1 Fast (10 s), 2 Turbo
 * (6 s), 3 Slow (30 s); cfg.f_lo / f_hi: search range of tone 0, default 200 .. 3000 Hz.  Start times searched: the submode's
 * start delay -1.0 .. +2.0 s.  Results: text = the frame as JS8Call shows it ("SQ6EMM: @HB HEARTBEAT JO81", "N0CALL SNR?", a data
 * frame's text ...), freq_hz = tone 0, quality = sync score, aux = the frame-type bits (1 first, 2 last, 4 data), flags = the
 * submode.  One arena size for every submode: Normal / Fast / Turbo two whole-period slots, Slow one 27 s slot. */
#define DIGI_JS8_WORK_NORMAL  (240u * 1024u)
#define DIGI_JS8_WORK_FAST    (160u * 1024u)
#define DIGI_JS8_WORK_TURBO   (100u * 1024u)
#define DIGI_JS8_WORK_SLOW    (432u * 1024u)
#define DIGI_JS8_ARENA_MIN    (912u * 1024u)    /* Slow: stack 32 K + results 4.8 K + state 5 K + work 432 K + slot 27 s 422 K */
#define DIGI_JS8_ARENA_REC    DIGI_JS8_ARENA_MIN  /* (Normal, two slots: 741 K) */
int digi_js8_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
struct js8_core; void digi_js8_core(const struct js8_core *c);    /* 20261219: the decoder core (firmware: module JS8; 0 = none, init refuses) */
/* JTTY (WSJT-X 3.2 keyboard mode; src/modes/digi_jtty.c, jttydec.c, jttytbcc.c, jttymsg.c; receive only): no T/R period - the
 * engine's "period" is one search step of 472 ms (a quarter frame); every step searches the last 1.25 frames as WSJT-X does.
 * cfg.f_lo / f_hi: channel 0 = the operator's RX window for tone 0 (0 / 0 = 1500 +- 20 Hz, the WSJT-X defaults); channels 1 / 2
 * (1200 .. 1800 Hz) are always searched.  Results: one per message (several when longer than a line), see digi_jtty.c. */
#define DIGI_JTTY_ARENA_MIN   (472u * 1024u)    /* stack 32 K + results 4.8 K + receiver 431 K (sync surface 148 K, TBCC workspace 90 K, history 64 K) */
#define DIGI_JTTY_ARENA_REC   DIGI_JTTY_ARENA_MIN
int digi_jtty_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
uint32_t digi_jtty_priv_bytes(void);
struct jtty_core; void digi_jtty_core(const struct jtty_core *c);  /* 20261219: the receiver core (firmware: module JTTY; 0 = none, init refuses) */
uint32_t digi_jtty_lost(const digi_pdec_t *d);   /* search steps given up (their chunk had left the history before a decode ran) */

/* -------------------------------------------------------------------------------- encoders / modulators */
#define DIGI_TX_MAXSYM 208u         /* JT4: 206 */
typedef struct {
    uint8_t  mode, ntones, gfsk_edge, pad;      /* gfsk_edge: 1 = no transition at the frame ends (FT8) */
    uint16_t nsym;
    uint8_t  tones[DIGI_TX_MAXSYM];
    double   sym_s;             /* symbol length, s */
    double   df_hz;             /* tone spacing */
    float    bt;                /* GFSK BT (0 = plain FSK) */
    float    ramp_s;            /* raised-cosine amplitude ramp at both ends, s */
    uint32_t period_ms, start_ms;   /* transmissions start at k * period_ms + start_ms UTC */
} digi_txmsg_t;

/* Message -> symbols.  Return 0 or DIGI_ERR_MSG / DIGI_ERR_ARG.
 *   FT8 / FT4: any message ft8_lib packs (standard, free text <= 13 chars, ...)
 *   WSPR: "CALL GRID4 dBm", "PFX/CALL dBm", "<CALL> GRID6 dBm"
 *   JT4: submode 0..6; standard "CALL CALL GRID|report|RRR|73" or free text <= 13 chars
 *   PI4: <= 8 chars of 0-9 A-Z space / */
int digi_tx_ft8(digi_txmsg_t *m, const char *msg);
int digi_tx_ft4(digi_txmsg_t *m, const char *msg);
int digi_tx_wspr(digi_txmsg_t *m, const char *msg);
int digi_tx_jt4(digi_txmsg_t *m, const char *msg, int submode);
int digi_tx_pi4(digi_txmsg_t *m, const char *msg);
/* Q65 encoder (decoder: digi_q65_init, 15 / 30 / 60 s only): period_s 15/30/60/120/300, submode 0..4 = A..E; 85 symbols, tone 0 = sync */
int digi_tx_q65(digi_txmsg_t *m, const char *msg, int period_s, int submode);

/* Rate-independent MFSK / GFSK modulator.  f0_hz = frequency of tone 0 (audio or offset from the IQ centre;
 * WSPR convention of a centre frequency: f0 = centre - 1.5 * df). */
typedef struct {
    const digi_txmsg_t *m;
    double   fs, sps;           /* sample rate, samples per symbol */
    double   f0;
    uint32_t n, nsamp;          /* next sample, total samples */
    uint32_t phase;
    float    level;             /* peak amplitude, s16 units (0 = 20000) */
} digi_mod_t;
int      digi_mod_init(digi_mod_t *o, const digi_txmsg_t *m, double fs_hz, double f0_hz, float level);
uint32_t digi_mod_total(const digi_mod_t *o);
/* each returns the number of samples written; 0 = the transmission is complete */
uint32_t digi_mod_audio(digi_mod_t *o, int16_t *out, uint32_t n);                 /* real */
uint32_t digi_mod_iq(digi_mod_t *o, int16_t *iq, uint32_t n);                     /* n pairs I, Q */
uint32_t digi_mod_freq(digi_mod_t *o, float *hz, float *env, uint32_t n);         /* frequency (Hz) and envelope 0..1 */
/* ms to wait until the next allowed start of this mode (0 = now; late_ok_ms: how late a start may be) */
uint32_t digi_tx_wait_ms(const digi_txmsg_t *m, uint32_t utc_ms_of_day, uint32_t late_ok_ms);

#ifdef __cplusplus
}
#endif

/* stream decoders have their own headers (they include this one): digi_cw.h, digi_lftime.h */

#endif
