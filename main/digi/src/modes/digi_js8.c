/* SPDX-License-Identifier: GPL-3.0-or-later
 * digi_js8.c - JS8 (JS8Call) period decoder: glue between the engine (digi_pdec.c) and js8dec.c.  cfg.submode 0 Normal (15 s),
 * 1 Fast (10 s), 2 Turbo (6 s), 3 Slow (30 s); receive only.  Normal / Fast / Turbo capture the whole period into two slots
 * (a decode may take a period); Slow has one slot of 27 s (the signal ends at 25.8 s + dt: dt up to +1.2 s), a decode is stopped 0.3 s before
 * the next capture.  Results: text = the frame as JS8Call shows it (trailing blanks removed), quality = sync score (0.5 dB),
 * aux = the frame-type bits (1 first, 2 last, 4 data), flags = the submode. */
#include "digi_priv.h"
#include "js8dec.h"

typedef struct { js8_result_t out[DIGI_PRES_MAX]; } js8_priv_t;
#ifdef DIGI_CORE_IN_MODULES
static const struct js8_core *JC;                       /* the firmware: module JS8, set while it is loaded (main/firmware/dg/dg.c) */
#else
static const struct js8_core js8_linked = { js8_work_bytes, js8_decode };
static const struct js8_core *JC = &js8_linked;         /* host builds: the core linked in */
#endif
void digi_js8_core(const struct js8_core *c)
{
#ifdef DIGI_CORE_IN_MODULES
    JC = c;
#else
    JC = c ? c : &js8_linked;
#endif
}
static digi_pdec_t *js8_owner;

static int js8_run(digi_pdec_t *d)
{
    js8_priv_t *p = (js8_priv_t *)d->priv;
    int n;
    if (d->run >= d->nslots) return -1;
    if (!JC) return -1;                                 /* (the module went away) */
    n = JC->decode(d->cfg.submode, d->slot[d->run].buf, d->slot[d->run].n, d->cfg.f_lo, d->cfg.f_hi, p->out, DIGI_PRES_MAX,
                   d->work, d->work_bytes, digi_pdec_poll);
    for (int i = 0; i < n; i++) {
        digi_result_t *r = digi_pdec_new_result(d);
        int k;
        if (!r) break;
        digi_strlcpy(r->text, p->out[i].text, sizeof r->text);
        for (k = 0; r->text[k]; k++) ;
        while (k > 0 && r->text[k - 1] == ' ') r->text[--k] = 0;
        r->freq_hz = p->out[i].freq_hz; r->dt_s = p->out[i].dt_s; r->snr_db = p->out[i].snr_db;
        r->quality = (int16_t)p->out[i].score; r->aux = p->out[i].bits3; r->flags = (uint8_t)d->cfg.submode;
    }
    return n;
}

#define JS8_MODE(per_ms, cap_ms, slots, work, lead_ms) { \
    .mode = DIGI_JS8, .max_slots = (slots), .period_ms = (per_ms), .capture_ms = (cap_ms), .pre_ms = 0, \
    .work_bytes = (work), .priv_bytes = sizeof(js8_priv_t), .slot_bytes = (cap_ms) * 8u * 2u, \
    .f_lo = 200.0f, .f_hi = 3000.0f, .run = js8_run, .owner = &js8_owner, .abort_lead_ms = (lead_ms) }
static const struct digi_pmode js8_modes[JS8_NSUB] = {
    JS8_MODE(15000u, 15000u, 2, DIGI_JS8_WORK_NORMAL, 0u), JS8_MODE(10000u, 10000u, 2, DIGI_JS8_WORK_FAST, 0u),
    JS8_MODE(6000u, 6000u, 2, DIGI_JS8_WORK_TURBO, 0u), JS8_MODE(30000u, 27000u, 1, DIGI_JS8_WORK_SLOW, 300u) };

int digi_js8_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    int sub = cfg ? cfg->submode : 0;
    const struct digi_pmode *pm;
    float lo, hi;
    if (sub < 0 || sub >= JS8_NSUB || !JC) return DIGI_ERR_ARG;   /* (20261219: no core = the module is not loaded) */
    pm = &js8_modes[sub];
    lo = cfg ? cfg->f_lo : 0.0f; hi = cfg ? cfg->f_hi : 0.0f;
    if (!(lo >= 0.0f)) lo = 0.0f;
    if (!(hi <= 4000.0f)) hi = 4000.0f;
    if (!(hi > lo)) { lo = pm->f_lo; hi = pm->f_hi; }
    if (JC->work_bytes(sub, pm->capture_ms * (DIGI_FS / 1000u), lo, hi) > pm->work_bytes) return DIGI_ERR_ARG;   /* band too wide */
    return digi_pdec_init_common(d, pm, cfg, arena, arena_bytes);
}
