/* open705 product firmware - main/firmware/dg/ internal state (owner: agent M3-C, docs/M3_PLAN.md WP3).
 * Built softfp + NEON; only the main loop reaches anything here. */
#ifndef DG_PRIV_H
#define DG_PRIV_H
#include <stdint.h>
#include "dg.h"
#include "api.h"
#include "digi.h"
#include "digi_cw.h"
#include "digi_deframe.h"
#include "digi_mem.h"
#include "dgx.h"
#include "cwnn_mod.h"                       /* 20261219: the neural CW reader is the loadable module CWNN (docs/MODULES.md) */
#include "mod.h"

#define DG_LINES        64u                 /* line ring (BSS) */
#define DG_WF_ROWS      4u                  /* waterfall rows waiting for dg_wf_take */
#define DG_WF_HOP       800u                /* 8 kS/s samples per waterfall row: 10 rows / s */
#define DG_SETS_PASS    4u                  /* IQ sets pumped per dg_poll at most (4 x 50 ms) */
#define DG_PAIRS_MAX    (O705_IQ_SET_WORDS / 2u + 16u)     /* digi_dfr_feed max_frames >= nwords / 2 + 12: never fills */
#define DG_PCM_MAX      (DG_PAIRS_MAX * 2u / 3u + 64u)      /* digi_fe_max_out of DG_PAIRS_MAX pairs at 12 kS/s (2/3 + slack) */
#define DG_DSP_DELAY_US 833u                /* the IF-DSP's 40-tap FIR at 48 kS/s ahead of the stream (CONTRACT 6.3.2) */
#define DG_SERVO_MIN    3u                  /* decodes whose dt median sets the time */
#define DG_SERVO_DT_MS  150                 /* |median| below this: no correction */
#define DG_SERVO_HOLD   2u                  /* periods ignored after a correction (the realignment) */
#define DG_SERVO_N      24u

/* everything hot lives in the cached arena (0x20700000.., rtcore/mmu.c): this block at its start, then the digi_mem region */
struct dg_work {
    digi_dfr_t dfr;
    int32_t    iq[2u * DG_PAIRS_MAX];
    int16_t    pcm[DG_PCM_MAX];
    digi_mem_t mem;
};

struct dg_g {
    uint8_t  mode, sub, state, inited;      /* enum dg_mode / sub as started; enum dg_state; library set up */
    uint8_t  utc_src, servo_on, have_ref, wf_on;
    uint32_t faults, reinits;
    uint64_t dial_hz;                       /* (20261218v30: 64 bit) */
    /* stream */
    uint32_t epoch, sets, sets_lost_ring0, ring_lost_seen, lost_pairs, last_set_ms, open_ms, opens;
    uint32_t ref_ms, ref_n, pairs;          /* filtered arrival clock (1/12 ms units) of pair 0 since the reset, creep counter, pairs since */
    uint32_t set_base;                      /* ring set index of the epoch's first set */
    /* decoder */
    struct dg_work *w;
    digi_pdec_t *pd; digi_cw_t *cw;
    union dgx_any *x;                       /* 20261218: the own stream decoder (DG_IS_X modes) in the arena slot, else 0 */
    struct cwnn *nn;                        /* CW, the neural engine (cwnn.h; dg_start(DG_CW, sub): 0 / 2 = neural, 1 = classic) */
    digi_fe_t *fe; digi_wf_t *wf; digi_queue_t *q;
    uint32_t arena_bytes;
    uint32_t budget_us, dec_t0_ms; uint8_t decoding, rsv2[3];
    uint32_t step_us_max, step_us_max_all, pass_us_last;
    uint32_t fault_ms;
    /* lines */
    struct dg_line line[DG_LINES];
    uint32_t seq;
    /* waterfall */
    uint8_t  wf_row[DG_WF_ROWS][DIGI_WF_BINS];
    uint32_t wf_head, wf_tail, wf_drop;
    /* servo */
    int16_t  sv_dt[DG_SERVO_N]; uint32_t sv_t[DG_SERVO_N]; uint32_t sv_n;
    uint32_t sv_hold_until;                 /* period count (pd->period_count) before which nothing is taken */
    uint32_t sv_last_t;                     /* period time (t_ms) of the newest result taken */
    int16_t  time_off_ms; uint16_t sv_sets;  /* last correction applied (ms, + = clock moved forward), corrections sent */
    uint32_t time_sets_ms;                  /* api_time_ms of the last correction */
    uint32_t inject;                        /* test hook: `digi inject` */
};
extern struct dg_g dg_g;
extern uint32_t dg_nn_us, dg_nn_ms0;
extern const struct cwnn_exports *dg_nnx;      /* 20261219: module CWNN while the neural CW engine runs (dg.c lib_init), else 0 */
#define DG_PENDING 1                            /* lib_init: a module the decoder needs is being loaded (dg_poll tries again every pass) */
extern uint8_t dg_cw_nst;                               /* cwnn_rows.c: the neural reader's stations */
void dg_cw_rows_put(const struct dg_line *l, int wpm);   /* cwnn_rows.c: a CW line into the row of its signal */
/* cwnn_skim.c: the skimmer's cheap channels (one classic decoder per tone the neural reader does not read; resident, the reader is module CWNN) */
extern uint8_t dg_cw_skim;
int  dg_skim_init(void *mem, uint32_t bytes, cwnn_t *nn, digi_queue_t *q);
void dg_skim_off(void);
void dg_skim_tones(void *user, const float *hz, const float *snr, uint32_t n);
void dg_skim_feed(const int16_t *x, uint32_t n);
int  dg_skim_step(uint32_t budget);
int  dg_skim_info(uint32_t *open, uint32_t *opened, uint32_t *closed);

#define DG_SG(v) ((v) < 0 ? "-" : "+"), (int)((v) < 0 ? -(v) : (v))    /* "%s%d" with an explicit sign (snprintf_ has no %+d) */
int  dg_fmt(char *o, int cap, const char *fmt, ...);   /* main/bootloader/core/util.c snprintf_ (the only libc of the image) */
const char *dg_u64(uint64_t v, char b[24]);              /* 20261218v30: decimal text of a 64-bit value (snprintf_ has no %llu) */
int  dg_x_msgs(char *o, int cap);                       /* dg.c (20261218): `digi msgs`, the NAVTEX message list */
const char *dg_mode_name(int mode);
/* dg_time.c */
int  dg_time_ms_of_day(uint32_t *ms_of_day);           /* 1 = UTC known: ms of day now */
void dg_time_reset(void);                               /* stream (re)start: forget the arrival reference */
void dg_time_set_arrival(uint32_t set_index, uint32_t t_ms);   /* one set taken from the ring: filter its arrival time */
void dg_time_feed_done(void);                           /* after a set's audio went to the decoder: digi_pdec_set_time */
void dg_time_result(const digi_result_t *r);            /* a decode: collect its dt for the servo */
void dg_time_period_done(void);                         /* the decoder went idle: evaluate the servo */
uint32_t dg_utc_day_s(uint32_t t_ms_of_day);            /* unix seconds of a period start of today (or yesterday near midnight) */
/* dg_dec.c (20261218): the continuous decoders of dg/dec_*.c */
int  dg_dec_is(int mode);
int  dg_dec_sub_ok(int mode, int sub);
int  dg_dec_init(int mode, int sub, void *arena, uint32_t bytes, digi_queue_t *q);
void dg_dec_stop(void);
void dg_dec_audio(const int16_t *pcm, uint32_t n);
void dg_dec_iq(const int32_t *iq, uint32_t npairs);
uint32_t dg_dec_cpu_permille(void);
extern uint32_t dg_dec_us, dg_dec_samples, dg_dec_lines, dg_dec_call_us_max;
/* the RT-core's log (rtcore/log.c; declared here: main/firmware/dg includes no rtcore header) */
int  log_printf(const char *fmt, ...);
int  vplay_arena_busy(void);                /* (20261219, rtcore/vplay.c: the DATV picture player holds the arena: dg_start / dg_lf_start refuse) */
#endif
