/* SPDX-License-Identifier: MIT
 * digi_ft8.c - FT8 period decoder: glue between the engine (digi_pdec.c) and the owner's ft8dec.c.
 * cfg.submode selects the decoder profile (FT8_PROF_*, ft8dec.h); the decoder gets the capture slot itself
 * (writable: decoded signals are subtracted in place, the slot is free again when the decode returns).
 */
#include "digi_priv.h"
#include "ft8dec.h"
#include "ft8/message.h"

typedef struct { ft8_state_t st; ft8_result_t out[DIGI_PRES_MAX]; char mycall[12], dxcall[12]; } ft8_priv_t;
static digi_pdec_t *ft8_owner;

static int ft8_run(digi_pdec_t *d)
{
    ft8_priv_t *p = (ft8_priv_t *)d->priv;
    dsrc_t src;
    ft8_ext_t ext;
    digi_pdec_src(d, &src);
    ext.pcm = d->run < d->nslots ? d->slot[d->run].buf : 0;
    ext.profile = d->cfg.submode;
    ext.mycall = p->mycall; ext.dxcall = p->dxcall;
    int n = ft8_decode_ex(&src, d->cfg.f_lo, d->cfg.f_hi, 0.5f, p->out, DIGI_PRES_MAX, d->work, d->work_bytes, digi_pdec_poll, &p->st, &ext);
    for (int i = 0; i < n; i++) {
        digi_result_t *r = digi_pdec_new_result(d);
        if (!r) break;
        digi_strlcpy(r->text, p->out[i].msg, sizeof r->text);
        r->freq_hz = p->out[i].freq_hz; r->dt_s = p->out[i].dt_s; r->snr_db = p->out[i].snr_db;
        r->quality = (int16_t)p->out[i].quality;
    }
    return n;
}

static const struct digi_pmode ft8_mode = {
    .mode = DIGI_FT8, .max_slots = 2, .period_ms = 15000, .capture_ms = 14600, .pre_ms = 0,
    .work_bytes = FT8_WORK_FINE, .priv_bytes = sizeof(ft8_priv_t), .slot_bytes = 14600u * 8u * 2u,
    .f_lo = 200.0f, .f_hi = 3000.0f, .run = ft8_run, .owner = &ft8_owner,
};

int digi_ft8_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    return digi_pdec_init_common(d, &ft8_mode, cfg, arena, arena_bytes);
}

/* a call that ft8_lib packs as a standard callsign (the a-priori patterns are standard messages) */
static int std_call(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    return n >= 3 && n <= 7 && pack_basecall(s, n) >= 0;
}

int digi_ft8_set_ap(digi_pdec_t *d, const char *mycall, const char *dxcall)
{
    if (!d || d->pm != &ft8_mode || !d->priv) return DIGI_ERR_ARG;
    ft8_priv_t *p = (ft8_priv_t *)d->priv;
    if (!mycall || !mycall[0]) { p->mycall[0] = p->dxcall[0] = 0; return 0; }
    if (!std_call(mycall) || (dxcall && dxcall[0] && !std_call(dxcall))) return DIGI_ERR_ARG;
    digi_strlcpy(p->mycall, mycall, sizeof p->mycall);
    digi_strlcpy(p->dxcall, dxcall ? dxcall : "", sizeof p->dxcall);
    return 0;
}
