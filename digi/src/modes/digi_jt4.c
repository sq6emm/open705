/* SPDX-License-Identifier: GPL-3.0-or-later
 * digi_jt4.c - JT4 (A..G) period decoder: glue to the owner's jt4dec.c.
 */
#include "digi_priv.h"
#include "jt4dec.h"

#define JT4_MAXOUT 16
typedef struct { jt4_result_t out[JT4_MAXOUT]; } jt4_priv_t;
static digi_pdec_t *jt4_owner;

static int jt4_run(digi_pdec_t *d)
{
    jt4_priv_t *p = (jt4_priv_t *)d->priv;
    dsrc_t src;
    digi_pdec_src(d, &src);
    int sub = d->cfg.submode < 0 ? 0 : d->cfg.submode > 6 ? 6 : d->cfg.submode;
    int n = jt4_decode(&src, sub, d->cfg.f_lo, d->cfg.f_hi, 1.0f, p->out, JT4_MAXOUT, d->work, d->work_bytes, digi_pdec_poll);
    for (int i = 0; i < n; i++) {
        digi_result_t *r = digi_pdec_new_result(d);
        if (!r) break;
        digi_strlcpy(r->text, p->out[i].msg, sizeof r->text);
        r->freq_hz = p->out[i].freq_hz; r->dt_s = p->out[i].dt_s; r->snr_db = p->out[i].snr_db;
        r->quality = (int16_t)p->out[i].quality;
        r->aux = sub;
    }
    return n;
}

static const struct digi_pmode jt4_mode = {
    .mode = DIGI_JT4, .max_slots = 2, .period_ms = 60000, .capture_ms = 53000, .pre_ms = 0,
    .work_bytes = 96u * 1024u, .priv_bytes = sizeof(jt4_priv_t), .slot_bytes = 53000u * 8u * 2u,
    .f_lo = 600.0f, .f_hi = 1400.0f, .run = jt4_run, .owner = &jt4_owner,
};

int digi_jt4_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    return digi_pdec_init_common(d, &jt4_mode, cfg, arena, arena_bytes);
}
