/* dvbs_tx.c - DVB-S (EN 300 421) transmit coding: TS packets -> QPSK symbols; and a floating-point RRC shaper /
 * resampler for test signals.  Copyright (C) 2026 SQ6EMM and the open705 contributors.  GPL-3.0-or-later.  Own code.
 * dvbs_tx_init / dvbs_tx_symbols are freestanding (no libc / libm).  The shaper needs libm and is compiled only in
 * hosted builds (or with DVBS_WITH_SHAPER). */
#include "dvbs.h"

void dvbs_tx_init(dvbs_tx_t *t, dvbs_rate_t rate)
{
    dvbs_ilv_init(&t->ilv, 0);
    t->rate = (uint8_t)((unsigned)rate < 5 ? rate : 0); t->group = 0; t->pstep = 0; t->have = 0; t->pend = 0; t->cstate = 0;
}

int dvbs_tx_symbols(dvbs_tx_t *t, const uint8_t ts[DVBS_TS_LEN], uint8_t *sym)
{
    const uint8_t *prbs = dvbs_prbs() + t->group * 188u;
    const dvbs_punct_t *pp = dvbs_punct((dvbs_rate_t)t->rate);
    uint8_t scr[DVBS_TS_LEN], cw[DVBS_RS_LEN];
    int n = 0;
    scr[0] = t->group ? 0x47 : 0xB8;                     /* MPEG sync, inverted in the first packet of eight */
    for (int i = 1; i < DVBS_TS_LEN; i++) scr[i] = ts[i] ^ prbs[i - 1];
    t->group = (t->group + 1) & 7;
    dvbs_rs_encode(scr, cw);
    for (int i = 0; i < DVBS_RS_LEN; i++) {
        unsigned b = dvbs_ilv_byte(&t->ilv, cw[i]);
        for (int k = 7; k >= 0; k--) {
            unsigned xy = dvbs_conv_step(&t->cstate, (b >> k) & 1), s = t->pstep;
            unsigned out[2], no = 0;
            if (pp->px[s]) out[no++] = xy >> 1;
            if (pp->py[s]) out[no++] = xy & 1;
            t->pstep = (uint8_t)(s + 1 == pp->n ? 0 : s + 1);
            for (unsigned q = 0; q < no; q++) {          /* the surviving bits in order, in pairs: first = I, second = Q */
                if (!t->have) { t->pend = (uint8_t)out[q]; t->have = 1; }
                else { sym[n++] = (uint8_t)(t->pend << 1 | out[q]); t->have = 0; }
            }
        }
    }
    return n;
}

#if __STDC_HOSTED__ || defined(DVBS_WITH_SHAPER)
#include <math.h>
#define SH_PH 1024
static float sh_tab[SH_PH + 1][2 * DVBS_SH_SPAN];
static double sh_alpha = -1;

static double rrc(double t, double a)                    /* unit energy, symbol period 1 */
{
    double pi = 3.14159265358979323846;
    if (fabs(t) < 1e-9) return 1 - a + 4 * a / pi;
    if (fabs(fabs(4 * a * t) - 1) < 1e-9) return a / sqrt(2.0) * ((1 + 2 / pi) * sin(pi / (4 * a)) + (1 - 2 / pi) * cos(pi / (4 * a)));
    return (sin(pi * t * (1 - a)) + 4 * a * t * cos(pi * t * (1 + a))) / (pi * t * (1 - 16 * a * a * t * t));
}

void dvbs_shaper_init(dvbs_shaper_t *s, double fs, double symrate, double rolloff, double t0)
{
    s->sps = fs / symrate; s->alpha = rolloff; s->t = t0 + 1; s->w = 0;
    for (int i = 0; i < 2 * DVBS_SH_SPAN; i++) s->hi[i] = s->hq[i] = 0;
    if (sh_alpha != rolloff) {
        for (int p = 0; p <= SH_PH; p++)
            for (int j = 0; j < 2 * DVBS_SH_SPAN; j++) sh_tab[p][j] = (float)rrc((double)p / SH_PH + j - DVBS_SH_SPAN, rolloff);
        sh_alpha = rolloff;
    }
}

/* Output time runs in symbols; t = position between the centre symbol (DVBS_SH_SPAN back from the newest) and the next */
int dvbs_shaper_run(dvbs_shaper_t *s, const uint8_t *sym, int nsym, float *iq, int cap)
{
    const float A = 0.70710678f; const int N = 2 * DVBS_SH_SPAN;
    double step = 1.0 / s->sps; int n = 0;
    for (int k = 0; k < nsym; k++) {
        s->hi[s->w] = (sym[k] & 2) ? -A : A; s->hq[s->w] = (sym[k] & 1) ? -A : A;
        s->w = (s->w + 1) % N;
        s->t -= 1;
        while (s->t < 1 && n < cap) {
            double fp = s->t * SH_PH; int p = (int)fp; float fr = (float)(fp - p), ai = 0, aq = 0;
            if (p < 0) { p = 0; fr = 0; }
            for (int j = 0; j < N; j++) {                /* newest symbol (j = 0) is SPAN ahead of the centre: h(t + j - SPAN) */
                int idx = (s->w - 1 - j + 2 * N) % N;
                float h = sh_tab[p][j] + fr * (sh_tab[p + 1][j] - sh_tab[p][j]);
                ai += h * s->hi[idx]; aq += h * s->hq[idx];
            }
            iq[2 * n] = ai; iq[2 * n + 1] = aq; n++;
            s->t += step;
        }
    }
    return n;
}
#endif
