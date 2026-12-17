/* SPDX-License-Identifier: MIT
 * digi_priv.h - internals shared by the period-decoder engine (digi_pdec.c) and the mode glue (src/modes).
 */
#ifndef DIGI_PRIV_H
#define DIGI_PRIV_H
#include "digi.h"
#include "digi_util.h"      /* dsrc_t (owner's sample-source type) */

enum { PS_EMPTY = 0, PS_FILL, PS_READY, PS_DECODING };
#define PD_NONE 0xffu
#define PD_DETACHED 0xfeu       /* decode running, its slot already released */

struct digi_pmode {
    uint8_t  mode, max_slots;
    uint32_t period_ms, capture_ms;
    uint32_t pre_ms;            /* the capture window opens this long before the UTC period boundary */
    uint32_t work_bytes, priv_bytes, slot_bytes;
    float    f_lo, f_hi;        /* default search range */
    /* runs inside the decode task: decode slot d->run, fill d->res; returns the result count (<= DIGI_PRES_MAX)
     * or a negative decoder error */
    int    (*run)(digi_pdec_t *d);
    /* capture hooks; NULL = store the s16 samples (slot.n counts samples) */
    void   (*cap_begin)(digi_pdec_t *d, int slot);
    void   (*cap_put)(digi_pdec_t *d, int slot, const int16_t *x, uint32_t n);
    void   (*priv_init)(digi_pdec_t *d);
    digi_pdec_t **owner;        /* instance of this mode that is decoding now (the owner's decoders keep file-scope state) */
    /* private stack of the decode task, bytes (0 = DIGI_STACK_BYTES).  A mode that needs more states it here and
     * adds the difference to its DIGI_xxx_ARENA_MIN / _REC; 80 bytes of it are the canary and the arena guards.
     * Measured peaks: out/digi/robustness.txt (rule of thumb: peak on x86-64 * 2 <= stack). */
    uint32_t stack_bytes;
    /* deadline (0 = none): a decode that still holds every capture slot this long before the next period starts is
     * asked to stop (digi_pdec_poll returns 1; the decoder delivers what it found, stats.aborted), so the next
     * capture is never skipped as long as step() runs within the lead.  Capped at half the gap between the end of
     * a capture and the next period. */
    uint32_t abort_lead_ms;
};

/* Arena carved by digi_pdec_init_common (low -> high), all sizes rounded up to 8 bytes:
 *   work | guard A (8) | max_slots x slot (as many as fit, >= 1) | canary (64) | stack | results | priv | guard B (8)
 * need(n slots) = stack_bytes + al8(DIGI_PRES_MAX * sizeof(digi_result_t)) + al8(priv) + al8(work) + n * al8(slot)
 * (stats.arena_used after init). */

int  digi_pdec_init_common(digi_pdec_t *d, const struct digi_pmode *pm, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes);
int  digi_pdec_poll(void);                          /* the decoders' should_abort hook: yields when the budget is used */
void digi_pdec_src(const digi_pdec_t *d, dsrc_t *src);   /* sample source over the slot being decoded */
void digi_pdec_release_slot(digi_pdec_t *d);        /* the decode no longer needs its capture slot */
/* next free result of the running decode (NULL when full), pre-filled with mode and period time */
digi_result_t *digi_pdec_new_result(digi_pdec_t *d);
void digi_strlcpy(char *d, const char *s, uint32_t cap);

#endif
