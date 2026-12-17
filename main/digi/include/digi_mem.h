/* SPDX-License-Identifier: MIT
 * digi_mem.h - one memory region for the whole library: only the ACTIVE decoder occupies memory.
 * Plan, numbers and the proposed address range in the firmware: ../MEMORY_PLAN.md.
 *
 *   region = | fixed block | stream slot (optional) | arena slot ........................ |
 *              front end,    one small always-on      ONE period decoder (FT8, FT4, WSPR, JT4, PI4, Q65 ...)
 *              waterfall,    decoder (CW, DCF77 or    at a time: the largest arena of all modes;
 *              result queue, e-CzasPL) beside the     a stream decoder may use it instead when there is no
 *              pdec struct   period decoder           stream slot (or it is taken)
 *
 * All sizes are plain preprocessor arithmetic on the DIGI_*_ARENA_* / DIGI_*_BYTES macros of digi.h, digi_cw.h and
 * digi_lftime.h, so they follow those headers and can be used in #if and in a linker-script check.
 */
#ifndef DIGI_MEM_H
#define DIGI_MEM_H
#include "digi.h"
#include "digi_cw.h"
#include "digi_lftime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DIGI_MEM_MAX2(a, b)   ((a) > (b) ? (a) : (b))
#define DIGI_MEM_ALIGN8(x)    (((x) + 7u) & ~7u)

/* Q65: the arena depends on the T/R period (DIGI_Q65_ARENA_MIN_P / _REC_P (period_s) in digi.h; DIGI_Q65_ARENA_MIN / _REC
 * are the largest of them): the region is sized for the largest; DIGI_MEM_Q65_MIN is the least that runs it at all (15 s).
 * 0 where the header has no Q65 decoder. */
#if defined(DIGI_Q65_ARENA_REC_P)                           /* form A: plain maxima + per-period _P(period_s) macros */
#define DIGI_MEM_Q65_REC_P(p) DIGI_Q65_ARENA_REC_P(p)
#define DIGI_MEM_Q65_MIN_P(p) DIGI_Q65_ARENA_MIN_P(p)
#elif defined(DIGI_Q65_ARENA_REC)                           /* form B: DIGI_Q65_ARENA_MIN / _REC take the period */
#define DIGI_MEM_Q65_REC_P(p) DIGI_Q65_ARENA_REC(p)
#define DIGI_MEM_Q65_MIN_P(p) DIGI_Q65_ARENA_MIN(p)
#endif
#ifdef DIGI_MEM_Q65_REC_P
#define DIGI_MEM_Q65_REC      DIGI_MEM_MAX2(DIGI_MEM_Q65_REC_P(15), DIGI_MEM_MAX2(DIGI_MEM_Q65_REC_P(30), DIGI_MEM_Q65_REC_P(60)))
#define DIGI_MEM_Q65_MINMAX   DIGI_MEM_MAX2(DIGI_MEM_Q65_MIN_P(15), DIGI_MEM_MAX2(DIGI_MEM_Q65_MIN_P(30), DIGI_MEM_Q65_MIN_P(60)))
#define DIGI_MEM_Q65_MIN      DIGI_MEM_Q65_MIN_P(15)
#else
#define DIGI_MEM_Q65_REC      0u
#define DIGI_MEM_Q65_MIN      0u
#define DIGI_MEM_Q65_MINMAX   0u
#endif

/* largest arena of a period decoder: recommended sizes (and the largest of the minimum sizes) */
#define DIGI_ARENA_MAX_BYTES  DIGI_MEM_ALIGN8(DIGI_MEM_MAX2(DIGI_MEM_MAX2(DIGI_MEM_MAX2(DIGI_FT8_ARENA_REC, DIGI_FT4_ARENA_REC), \
                              DIGI_MEM_MAX2(DIGI_WSPR_ARENA_REC, DIGI_JT4_ARENA_REC)), DIGI_MEM_MAX2(DIGI_PI4_ARENA_REC, DIGI_MEM_Q65_REC)))
#define DIGI_ARENA_MAX_MIN_BYTES DIGI_MEM_ALIGN8(DIGI_MEM_MAX2(DIGI_MEM_MAX2(DIGI_MEM_MAX2(DIGI_FT8_ARENA_MIN, DIGI_FT4_ARENA_MIN), \
                              DIGI_MEM_MAX2(DIGI_WSPR_ARENA_MIN, DIGI_JT4_ARENA_MIN)), DIGI_MEM_MAX2(DIGI_PI4_ARENA_MIN, DIGI_MEM_Q65_MINMAX)))

/* stream decoders: instance struct + arena in one block */
#define DIGI_MEM_CW_T_BYTES   (24u * 1024u)                 /* >= sizeof(digi_cw_t); checked in digi_mem.c */
#define DIGI_MEM_CW_BYTES     DIGI_MEM_ALIGN8(DIGI_MEM_CW_T_BYTES + DIGI_CW_ARENA_BYTES)   /* digi_cw_t at +0, its arena at +DIGI_MEM_CW_T_BYTES */
#define DIGI_STREAM_MAX_BYTES DIGI_MEM_ALIGN8(DIGI_MEM_MAX2(DIGI_MEM_CW_BYTES, DIGI_MEM_MAX2(DIGI_DCF77_BYTES, DIGI_ECZAS_BYTES)))

/* what every configuration needs */
typedef struct {
    digi_fe_t    fe;            /* audio front end (any input type) */
    digi_iq16_t  iq16;          /* int32 -> s16 IQ for the LF time decoders */
    digi_wf_t    wf;            /* waterfall */
    digi_queue_t queue;         /* results */
    digi_pdec_t  pdec;          /* the period decoder's instance */
} digi_mem_fixed_t;
#define DIGI_MEM_FIXED_BYTES  (24u * 1024u)                 /* >= sizeof(digi_mem_fixed_t); checked in digi_mem.c */

/* THE totals.  With the stream slot a small decoder (CW, DCF77 or e-CzasPL) runs beside the period decoder. */
#define DIGI_MEM_TOTAL_BYTES          (DIGI_MEM_FIXED_BYTES + DIGI_STREAM_MAX_BYTES + DIGI_ARENA_MAX_BYTES)
#define DIGI_MEM_TOTAL_NOSTREAM_BYTES (DIGI_MEM_FIXED_BYTES + DIGI_ARENA_MAX_BYTES)

#define DIGI_MEM_NONE 0xFFu
typedef struct {
    uint8_t *base;   uint32_t size;             /* the region */
    uint8_t *stream; uint32_t stream_bytes;     /* small slot (0 bytes = none) */
    uint8_t *arena;  uint32_t arena_bytes;      /* large slot: the rest of the region */
    uint8_t  arena_mode, stream_mode;           /* digi_mode_t using the slot, DIGI_MEM_NONE = free */
    uint32_t refused;                           /* acquire calls that were turned down */
} digi_mem_t;

/* region: 8-byte aligned, at least DIGI_MEM_FIXED_BYTES + stream_bytes + the smallest decoder arena.  stream_bytes: 0 (no
 * second decoder) or the size of the small slot, e.g. DIGI_STREAM_MAX_BYTES.  0, DIGI_ERR_ARG or DIGI_ERR_ARENA. */
int   digi_mem_init(digi_mem_t *m, void *region, uint32_t bytes, uint32_t stream_bytes);
static inline digi_mem_fixed_t *digi_mem_fixed(const digi_mem_t *m) { return (digi_mem_fixed_t *)(void *)m->base; }
/* bytes a mode's decoder needs (recommended != 0: the _REC size); 0 = no decoder for this mode */
uint32_t digi_mem_need(digi_mode_t mode, int recommended);
int   digi_mem_is_period(digi_mode_t mode);     /* 1 = FT8 / FT4 / WSPR / JT4 / PI4 / Q65: uses the large slot */
/* Hand a slot to the mode being activated.  A period mode gets the large slot (all of it: *bytes) when it is free and holds
 * the mode's minimum; a stream mode gets the small slot, or the large one when the small one is absent, taken or too small.
 * NULL = refused: deactivate the other decoder first (digi_mem_release).  The memory is not cleared. */
void *digi_mem_acquire(digi_mem_t *m, digi_mode_t mode, uint32_t *bytes);
int   digi_mem_release(digi_mem_t *m, digi_mode_t mode);     /* 0, or DIGI_ERR_ARG when the mode holds no slot */
int   digi_mem_active(const digi_mem_t *m, digi_mode_t mode);

#ifdef __cplusplus
}
#endif
#endif
