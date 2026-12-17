/* SPDX-License-Identifier: MIT
 * digi_pi4.c - PI4 beacon decoder: glue to the owner's pi4dec.c.  The capture window opens 1 s before the
 * UTC minute (the decoder searches the start -1 .. +2 s) and closes 27 s after it.
 */
#include "digi_priv.h"
#include "pi4dec.h"

#define PI4_MAXOUT 16
typedef struct { pi4_result_t out[PI4_MAXOUT]; } pi4_priv_t;
static digi_pdec_t *pi4_owner;

static int pi4_run(digi_pdec_t *d)
{
    pi4_priv_t *p = (pi4_priv_t *)d->priv;
    dsrc_t src;
    digi_pdec_src(d, &src);
    int n = pi4_decode(&src, d->cfg.f_lo, d->cfg.f_hi, 1.0f, p->out, PI4_MAXOUT, d->work, d->work_bytes, digi_pdec_poll);
    for (int i = 0; i < n; i++) {
        digi_result_t *r = digi_pdec_new_result(d);
        if (!r) break;
        digi_strlcpy(r->text, p->out[i].msg, sizeof r->text);
        r->freq_hz = p->out[i].freq_hz; r->dt_s = p->out[i].dt_s; r->snr_db = p->out[i].snr_db;
        r->quality = (int16_t)p->out[i].quality;
    }
    return n;
}

static const struct digi_pmode pi4_mode = {
    .mode = DIGI_PI4, .max_slots = 2, .period_ms = 60000, .capture_ms = 28000, .pre_ms = 1000,
    .work_bytes = 96u * 1024u, .priv_bytes = sizeof(pi4_priv_t), .slot_bytes = 28000u * 8u * 2u,
    .f_lo = 682.8125f - 300.0f, .f_hi = 682.8125f + 300.0f, .run = pi4_run, .owner = &pi4_owner,
};

int digi_pi4_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    return digi_pdec_init_common(d, &pi4_mode, cfg, arena, arena_bytes);
}
