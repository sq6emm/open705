/* SPDX-License-Identifier: GPL-3.0-or-later
 * digi_q65.c - Q65 period decoder: glue between the engine (digi_pdec.c) and q65dec.c.
 *
 * period  transmission            capture window (from the period start)   start times searched (dt)
 *  15 s   0.5 s + 12.75 s         14.9 s                                    -0.5 .. +1.6 s
 *  30 s   0.5 s + 25.5 s          29.2 s                                    -0.5 .. +3.0 s
 *  60 s   1.0 s + 51.0 s          55.2 s                                    -1.0 .. +3.0 s   (EME delay: up to 2.6 s)
 * The capture is plain 8 kS/s s16: the widest sub-modes (15C, 30D, 60E: 1733 Hz + guard bins above a sync tone at
 * 1 kHz) need the whole 4 kHz band.
 */
#include "digi_priv.h"
#include "q65dec.h"

#ifndef Q65_POLLS_60
#define Q65_POLLS_60 2400u          /* poll budget of a 60 s decode (-D overridable for measurements) */
#endif
/* calls: the callsigns heard by this instance (zeroed by the engine = empty); they resolve "<...>" hashes of later
 * periods, kept until the next init */
typedef struct { q65_result_t out[Q65_MAXOUT]; q65_calls_t calls; } q65_priv_t;
static digi_pdec_t *q65_owner;

static void q65_params(q65_params_t *p, uint32_t period_ms, int submode, float f_lo, float f_hi)
{
    p->period_s = (int)(period_ms / 1000u);
    p->submode = submode;
    p->calls = 0;
    p->f_lo = f_lo; p->f_hi = f_hi;
    p->nominal_start_s = period_ms == 60000u ? 1.0f : 0.5f;
    p->dt_early_s = p->nominal_start_s;
    p->dt_late_s = period_ms == 15000u ? 1.6f : 3.0f;
    /* 60 s: one capture slot, 4.8 s from the end of a capture to the start of the next.  A period with nothing in it
     * runs the whole search: 4893 polls = 7.3 s (60D / 60E, est. at 192 MIPS, out/digi/q65_icount.txt).  The budget
     * stops it after about 3.6 s; the engine's deadline (abort_lead_ms below) is the backstop in wall time.  15 / 30 s
     * at the recommended arena have two slots: a decode may take a whole period, no budget. */
    p->max_polls = period_ms == 60000u ? Q65_POLLS_60 : 0u;
}

static int q65_run(digi_pdec_t *d)
{
    q65_priv_t *pv = (q65_priv_t *)d->priv;
    q65_params_t p;
    if (d->run >= d->nslots) return Q65_ERR_ARGS;
    q65_params(&p, d->pm->period_ms, d->cfg.submode, d->cfg.f_lo, d->cfg.f_hi);
    p.calls = &pv->calls;
    int n = q65_decode(d->slot[d->run].buf, d->slot[d->run].n, &p, pv->out, Q65_MAXOUT, d->work, d->work_bytes, digi_pdec_poll);
    for (int i = 0; i < n; i++) {
        digi_result_t *r = digi_pdec_new_result(d);
        if (!r) break;
        digi_strlcpy(r->text, pv->out[i].msg, sizeof r->text);
        r->freq_hz = pv->out[i].freq_hz; r->dt_s = pv->out[i].dt_s; r->snr_db = pv->out[i].snr_db;
        r->quality = (int16_t)(100.0f * pv->out[i].sync + 0.5f);
        r->aux = pv->out[i].ibw;
    }
    return n;
}

#define Q65_MODE(per_ms, cap_ms, lead_ms) { \
    .mode = DIGI_Q65, .max_slots = 2, .period_ms = (per_ms), .capture_ms = (cap_ms), .pre_ms = 0, \
    .work_bytes = Q65_WORK_BYTES, .priv_bytes = sizeof(q65_priv_t), .slot_bytes = (cap_ms) * 8u * 2u, \
    .f_lo = 900.0f, .f_hi = 1100.0f, .run = q65_run, .owner = &q65_owner, .abort_lead_ms = (lead_ms) }
static const struct digi_pmode q65_mode15 = Q65_MODE(15000u, 14900u, 0u);
static const struct digi_pmode q65_mode30 = Q65_MODE(30000u, 29200u, 0u);
static const struct digi_pmode q65_mode60 = Q65_MODE(60000u, 55200u, 300u);   /* stop a decode 0.3 s before the next capture */

int digi_q65_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    int period = cfg && cfg->period_s ? cfg->period_s : 60, sub = cfg ? cfg->submode : 0;
    const struct digi_pmode *pm = period == 15 ? &q65_mode15 : period == 30 ? &q65_mode30 : &q65_mode60;
    q65_params_t p;
    if (!q65_supported(period, sub)) return DIGI_ERR_ARG;
    float lo = cfg ? cfg->f_lo : 0.0f, hi = cfg ? cfg->f_hi : 0.0f;
    if (!(lo >= 0.0f)) lo = 0.0f;                        /* as the engine: NaN / negative / beyond 4 kHz are clamped, */
    if (!(hi <= 4000.0f)) hi = 4000.0f;
    if (!(hi > lo)) { lo = pm->f_lo; hi = pm->f_hi; }    /* an empty range selects the default */
    q65_params(&p, pm->period_ms, sub, lo, hi);
    uint32_t need = q65_work_need(&p, pm->capture_ms * (DIGI_FS / 1000u));
    if (!need || need > Q65_WORK_BYTES) return DIGI_ERR_ARG;     /* outside the usable band, or search area too large */
    return digi_pdec_init_common(d, pm, cfg, arena, arena_bytes);
}
