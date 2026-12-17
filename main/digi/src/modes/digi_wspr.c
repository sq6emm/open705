/* SPDX-License-Identifier: GPL-3.0-or-later
 * digi_wspr.c - WSPR-2 period decoder: glue to the owner's wsprdec.c.
 * The 8 kS/s audio is down-converted while it arrives (wspr_dc: mix at 1500 Hz, 375 S/s complex s16), so a
 * period costs 180 KB instead of 1.9 MB.  At the decode start the I/Q is copied into the decoder's work area
 * and the capture slot is free again for the next period.
 */
#include "digi_priv.h"
#include "wsprdec.h"

#define WSPR_MAXOUT   32
#define WSPR_CAP_MS   116000u                       /* the signal ends 111.6 s after the even minute (+ dt) */
#define WSPR_CAP_PTS  ((WSPR_CAP_MS / 8u) * 3u)     /* 375 points per second */
typedef struct { wspr_dc_t dc; wspr_result_t out[WSPR_MAXOUT]; int16_t *i, *q; uint32_t n; } wspr_priv_t;
static digi_pdec_t *wspr_owner;

static void wspr_put(void *ctx, int16_t i, int16_t q)
{
    wspr_priv_t *p = (wspr_priv_t *)ctx;
    if (p->n < WSPR_NPOINTS) { p->i[p->n] = i; p->q[p->n] = q; p->n++; }
}
static void wspr_priv_init(digi_pdec_t *d) { wspr_dc_init(&((wspr_priv_t *)d->priv)->dc); }
static void wspr_cap_begin(digi_pdec_t *d, int slot)
{
    wspr_priv_t *p = (wspr_priv_t *)d->priv;
    p->i = d->slot[slot].buf; p->q = d->slot[slot].buf + WSPR_NPOINTS; p->n = 0;
    wspr_dc_reset(&p->dc, 2.0f, WSPR_NPOINTS);      /* a real tone of amplitude A gives A/2 on I and Q */
}
static void wspr_cap_put(digi_pdec_t *d, int slot, const int16_t *x, uint32_t n)
{
    wspr_priv_t *p = (wspr_priv_t *)d->priv;
    wspr_dc_push(&p->dc, x, n, wspr_put, p);
    d->slot[slot].n = p->n;
}
static int wspr_fill(void *ctx, int16_t *idst, int16_t *qdst, int npoints)
{
    digi_pdec_t *d = (digi_pdec_t *)ctx;
    const int16_t *b = d->slot[d->run].buf;
    for (int k = 0; k < npoints; k++) { idst[k] = b[k]; qdst[k] = b[WSPR_NPOINTS + k]; }
    digi_pdec_release_slot(d);
    return npoints;
}

static int wspr_run(digi_pdec_t *d)
{
    wspr_priv_t *p = (wspr_priv_t *)d->priv;
    int np = (int)d->slot[d->run].n;
    wspr_set_band(d->cfg.f_lo - 1500.0f, d->cfg.f_hi - 1500.0f);
    int n = wspr_decode_iq16_cb(wspr_fill, d, np, p->out, WSPR_MAXOUT, d->work, d->work_bytes, digi_pdec_poll);
    for (int i = 0; i < n; i++) {
        digi_result_t *r = digi_pdec_new_result(d);
        if (!r) break;
        digi_strlcpy(r->text, p->out[i].msg, sizeof r->text);
        r->freq_hz = 1500.0f + p->out[i].freq_hz; r->dt_s = p->out[i].dt_s; r->snr_db = p->out[i].snr_db;
        r->drift_hz = p->out[i].drift_hz; r->aux = p->out[i].dbm;
    }
    return n;
}

static const struct digi_pmode wspr_mode = {
    .mode = DIGI_WSPR, .max_slots = 1, .period_ms = 120000, .capture_ms = WSPR_CAP_MS, .pre_ms = 0,
    .work_bytes = WSPR_WORK_BYTES, .priv_bytes = sizeof(wspr_priv_t), .slot_bytes = WSPR_NPOINTS * 2u * 2u,
    .f_lo = 1350.0f, .f_hi = 1650.0f, .run = wspr_run,
    .cap_begin = wspr_cap_begin, .cap_put = wspr_cap_put, .priv_init = wspr_priv_init, .owner = &wspr_owner,
};

int digi_wspr_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    return digi_pdec_init_common(d, &wspr_mode, cfg, arena, arena_bytes);
}
