/* SPDX-License-Identifier: MIT
 * digi_ft4.c - FT4 period decoder: glue between the engine (digi_pdec.c) and ft4dec.c.
 * Period 7.5 s, capture 6.6 s from the period start (a signal starts 0.5 s + dt into the period and lasts 5.04 s),
 * two capture slots so that a decode may take a whole period.
 */
#include "digi_priv.h"
#include "ft4dec.h"

typedef struct { ft8_state_t st; ft4_result_t out[DIGI_PRES_MAX]; } ft4_priv_t;
static digi_pdec_t *ft4_owner;

static int ft4_run(digi_pdec_t *d)
{
    ft4_priv_t *p = (ft4_priv_t *)d->priv;
    dsrc_t src;
    digi_pdec_src(d, &src);
    int n = ft4_decode(&src, d->cfg.f_lo, d->cfg.f_hi, 0.5f, p->out, DIGI_PRES_MAX, d->work, d->work_bytes, digi_pdec_poll, &p->st);
    for (int i = 0; i < n; i++) {
        digi_result_t *r = digi_pdec_new_result(d);
        if (!r) break;
        digi_strlcpy(r->text, p->out[i].msg, sizeof r->text);
        r->freq_hz = p->out[i].freq_hz; r->dt_s = p->out[i].dt_s; r->snr_db = p->out[i].snr_db;
        r->quality = (int16_t)p->out[i].quality;
    }
    return n;
}

static const struct digi_pmode ft4_mode = {
    .mode = DIGI_FT4, .max_slots = 2, .period_ms = 7500, .capture_ms = 6600, .pre_ms = 0,
    .work_bytes = FT4_WORK_BYTES, .priv_bytes = sizeof(ft4_priv_t), .slot_bytes = 6600u * 8u * 2u,
    .f_lo = 200.0f, .f_hi = 3000.0f, .run = ft4_run, .owner = &ft4_owner,
};

int digi_ft4_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    return digi_pdec_init_common(d, &ft4_mode, cfg, arena, arena_bytes);
}
