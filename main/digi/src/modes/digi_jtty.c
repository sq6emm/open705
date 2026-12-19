/* SPDX-License-Identifier: GPL-3.0-or-later
 * digi_jtty.c - JTTY (WSJT-X 3.2 keyboard mode) on the period engine (digi_pdec.c): the "period" is one search step, a quarter
 * frame = 472 ms.  The audio goes through cap_put into the receiver's own history (jttydec.c: mixed down, 1 kS/s), whatever slot
 * the engine gives it, so the stream has no seams; each decode runs the WSJT-X search step for the chunk (1.25 frames) that ends
 * with its period, in the decode task (a step takes tens of ms; digi_pdec_poll keeps the main loop alive).
 * Results: one per message (on its end-of-message frame, or when it stops without one: quality 0); longer than one line (39
 * characters) = several results broken at a blank, aux = 0 for the first, 1 for a continuation.  t_ms = UTC of the message's first
 * sync, dt_s = 0, freq_hz = tone 0, snr_db = in 2500 Hz, quality = 100 complete / 0 cut, flags = the frame count.
 * cfg.f_lo / f_hi: channel 0 (the operator's RX window, tone 0) = their mid +- half the span; 0 / 0 = 1500 +- 20 Hz (WSJT-X). */
#include "digi_priv.h"
#include "jttydec.h"

typedef struct {
    uint64_t base;                       /* engine sample index (period_count * period_n + pos) of the first sample fed */
    uint64_t fed;                        /* samples fed */
    uint8_t  started;
    uint32_t next_d;                     /* end (decimated sample) of the next search step not yet run; 0 = none yet */
    uint32_t lost;                       /* steps given up (no longer in the history ring) */
    digi_pdec_t *d;
    uint64_t rx[1];                      /* jtty_rx_t follows (jtty_rx_bytes) */
} jtty_priv_t;
static digi_pdec_t *jtty_owner;
#ifdef DIGI_CORE_IN_MODULES
static const struct jtty_core *JT;                      /* the firmware: module JTTY, set while it is loaded (main/firmware/dg/dg.c) */
#else
static const struct jtty_core jtty_linked = { jtty_rx_bytes, jtty_rx_init, jtty_rx_feed, jtty_rx_pos, jtty_rx_step };
static const struct jtty_core *JT = &jtty_linked;       /* host builds: the core linked in */
#endif
void digi_jtty_core(const struct jtty_core *c)
{
#ifdef DIGI_CORE_IN_MODULES
    JT = c;
#else
    JT = c ? c : &jtty_linked;
#endif
}
static jtty_rx_t *rx_of(digi_pdec_t *d) { return (jtty_rx_t *)((jtty_priv_t *)d->priv)->rx; }

static void on_line(void *user, const char *text, float f, float snr, float t_s, int nfr, int complete)
{
    digi_pdec_t *d = (digi_pdec_t *)user;
    jtty_priv_t *p = (jtty_priv_t *)d->priv;
    int64_t at = (int64_t)p->base + (int64_t)(t_s * (float)DIGI_FS);                    /* engine sample of the first sync */
    int64_t ps = (int64_t)d->slot[d->run < d->nslots ? d->run : 0].gen * (int64_t)d->period_n;
    int64_t off_ms = (at - ps) / (int64_t)(DIGI_FS / 1000u);
    int n = 0, part = 0;
    while (text[0] == ' ') text++;
    for (n = 0; text[n]; n++) { }
    while (n > 0) {
        digi_result_t *r = digi_pdec_new_result(d);
        int k = n;
        if (!r) return;
        if (k > (int)sizeof r->text - 5) {                                                  /* (39 characters: the firmware's line) */
            k = (int)sizeof r->text - 5;
            while (k > 10 && text[k] != ' ') k--;
            if (text[k] != ' ') k = (int)sizeof r->text - 5;
        }
        for (int i = 0; i < k; i++) r->text[i] = text[i];
        r->text[k] = 0;
        r->t_ms = (uint32_t)(((int64_t)d->cur_t_ms + off_ms + 86400000LL * 2) % 86400000LL);
        r->freq_hz = f; r->snr_db = snr; r->dt_s = 0.0f;
        r->quality = (int16_t)(complete ? 100 : 0); r->aux = part; r->flags = (uint8_t)(nfr > 255 ? 255 : nfr);
        text += k; n -= k; part = 1;
        while (n > 0 && text[0] == ' ') { text++; n--; }
    }
}

static void jtty_priv_init(digi_pdec_t *d);
static void jtty_cap_put(digi_pdec_t *d, int slot, const int16_t *x, uint32_t n)
{
    static const int16_t zeros[256] = { 0 };
    jtty_priv_t *p = (jtty_priv_t *)d->priv;
    uint64_t at = (uint64_t)d->period_count * d->period_n + d->pos;
    (void)slot;
    if (!JT) return;
    if (!p->started) { p->started = 1; p->base = at; p->fed = 0; }
    if (at > p->base + p->fed) {                                     /* (a capture the engine gave up: keep the history seamless) */
        uint64_t gap = at - p->base - p->fed;
        if (gap > (uint64_t)JTTY_RINGD * JTTY_DEC) { p->base = at; p->fed = 0; p->next_d = 0; jtty_priv_init(d); }   /* (long: start over) */
        else while (gap) { uint32_t c = gap > 256u ? 256u : (uint32_t)gap; JT->rx_feed(rx_of(d), zeros, c); p->fed += c; gap -= c; }
    }
    if (at + n <= p->base + p->fed) return;                          /* (already fed) */
    JT->rx_feed(rx_of(d), x, n);
    p->fed += n;
}

static int jtty_run(digi_pdec_t *d)
{
    jtty_priv_t *p = (jtty_priv_t *)d->priv;
    uint64_t end = (uint64_t)(d->slot[d->run].gen + 1u) * d->period_n;
    uint32_t end_d;
    int rc;
    p->d = d;
    if (!JT) return 0;
    if (!p->started || end <= p->base) return 0;
    end_d = (uint32_t)((end - p->base) / JTTY_DEC);
    if (end_d > JT->rx_pos(rx_of(d))) end_d = JT->rx_pos(rx_of(d));
    if (end_d < JTTY_CHUNKD) return 0;
    /* every step up to this period's end: when the engine dropped a capture (a long decode held both slots) the steps it
     * missed are run now from the history ring - only a step whose chunk has left the ring is lost */
    if (!p->next_d || p->next_d > end_d) p->next_d = end_d;
    while (p->next_d <= end_d) {
        uint32_t e = p->next_d;
        p->next_d += JTTY_STEPD;
        rc = JT->rx_step(rx_of(d), e, digi_pdec_poll);
        if (rc == DIGI_ERR_ARG) p->lost++;
        if (d->abort_req) break;
    }
    return d->nres;
}

static void jtty_priv_init(digi_pdec_t *d)
{
    jtty_cfg_t c;
    float lo = d->cfg.f_lo, hi = d->cfg.f_hi;
    for (uint32_t i = 0; i < sizeof c; i++) ((uint8_t *)&c)[i] = 0;
    if (hi > lo && lo > 0.0f) { c.f0 = 0.5f * (lo + hi); c.ftol = 0.5f * (hi - lo); }
    c.on_line = on_line; c.user = d;
    if (JT) JT->rx_init(rx_of(d), &c);
}

static const struct digi_pmode jtty_mode = {
    .mode = DIGI_JTTY, .max_slots = 2, .period_ms = JTTY_STEP8 / 8u, .capture_ms = JTTY_STEP8 / 8u, .pre_ms = 0,
    .work_bytes = 8u, .priv_bytes = 0u /* set in init */, .slot_bytes = 8u,
    .f_lo = 0.0f, .f_hi = 0.0f, .run = jtty_run, .cap_put = jtty_cap_put, .priv_init = jtty_priv_init, .owner = &jtty_owner,
};

uint32_t digi_jtty_priv_bytes(void) { return (uint32_t)sizeof(jtty_priv_t) + (JT ? JT->rx_bytes() : 0u); }
uint32_t digi_jtty_lost(const digi_pdec_t *d) { return d && d->priv ? ((const jtty_priv_t *)d->priv)->lost : 0u; }

int digi_jtty_init(digi_pdec_t *d, const digi_pcfg_t *cfg, void *arena, uint32_t arena_bytes)
{
    static struct digi_pmode pm;
    float lo = cfg ? cfg->f_lo : 0.0f, hi = cfg ? cfg->f_hi : 0.0f;
    if (!JT) return DIGI_ERR_ARG;                       /* (20261219: no core = the module is not loaded) */
    if (hi > lo && lo > 0.0f && (0.5f * (lo + hi) < 300.0f || 0.5f * (lo + hi) > 3500.0f)) return DIGI_ERR_ARG;
    pm = jtty_mode;
    pm.priv_bytes = digi_jtty_priv_bytes();
    return digi_pdec_init_common(d, &pm, cfg, arena, arena_bytes);
}
