/* open705 product firmware - shared building blocks of the binary FSK decoders (dg_dec.h): an FM discriminator for the complex
 * baseband (FM voice channels: the receiver's own FM demodulator output is not in the IQ stream) and a non-coherent FSK bit
 * demodulator. GPL-3, own code.
 * Demodulator: the input mixed so that the two tones sit at +-dev around 0 Hz; with fskdem_dev (tone mode) the two tones'
 * energies over one bit (two rotators + bit-long boxcars), f = (E+ - E-) / (E+ + E-), sampled half a bit after the clock's
 * zero (the window then covers the bit); without it (discriminator mode) the instantaneous frequency of the boxcar-filtered
 * baseband, integrated over the bit. A DPLL puts the clock's zero on the zero crossings of f (a crossing counts once f reaches
 * th on the new side: short false crossings of the beat around a transition and of noise do not pull it). */
#include <stdint.h>
#include <string.h>
#include "dg_dec.h"

void fskdem_init(struct fskdem *d, float fs, float fc, float baud, float box_bits, dec_bit_fn bit, void *user)
{
    memset(d, 0, sizeof *d);
    d->fs = fs; d->spb = fs / baud; d->inc = baud / fs;
    d->mix = 2.0f * DEC_PI * fc / fs;
    d->box = (int)(d->spb * box_bits + 0.5f);
    if (d->box < 1) d->box = 1;
    if (d->box > FSK_BOX_MAX) d->box = FSK_BOX_MAX;
    d->bit = bit; d->user = user;
    d->gain = 0.25f;
}
void fskdem_dev(struct fskdem *d, float dev_hz)
{
    d->tone = 1; d->tw = 2.0f * DEC_PI * dev_hz / d->fs; d->th = 0.4f;
    d->box = (int)(d->spb + 0.5f);
    if (d->box > FSK_BOX_MAX) d->box = FSK_BOX_MAX;
}

/* one complex sample (already at baseband: the tones' centre at 0 Hz) */
void fskdem_cplx(struct fskdem *d, float re, float im)
{
    float f;
    if (d->tone) {
        float c = dd_cosf(d->tph), s = dd_sinf(d->tph), ur, ui, vr, vi, ep, em;
        d->tph += d->tw; if (d->tph > DEC_PI) d->tph -= 2.0f * DEC_PI;
        ur = re * c + im * s; ui = im * c - re * s;          /* x e^{-j w n}: the upper tone at 0 Hz */
        vr = re * c - im * s; vi = im * c + re * s;          /* x e^{+j w n}: the lower tone */
        d->sre += ur - d->bre[d->bi]; d->sim += ui - d->bim[d->bi]; d->bre[d->bi] = ur; d->bim[d->bi] = ui;
        d->s2r += vr - d->b2r[d->bi]; d->s2i += vi - d->b2i[d->bi]; d->b2r[d->bi] = vr; d->b2i[d->bi] = vi;
        if (++d->bi >= d->box) d->bi = 0;
        if (++d->nsum >= 4096) {                             /* (rounding: the running sums recomputed now and then) */
            d->nsum = 0; d->sre = d->sim = d->s2r = d->s2i = 0;
            for (int i = 0; i < d->box; i++) { d->sre += d->bre[i]; d->sim += d->bim[i]; d->s2r += d->b2r[i]; d->s2i += d->b2i[i]; }
        }
        ep = d->sre * d->sre + d->sim * d->sim; em = d->s2r * d->s2r + d->s2i * d->s2i;
        f = ep + em > 0 ? (ep - em) / (ep + em) : 0.0f;
        d->level += ((ep + em) - d->level) * 0.001f;
    } else {
        float fr, fi;
        d->sre += re - d->bre[d->bi]; d->sim += im - d->bim[d->bi];
        d->bre[d->bi] = re; d->bim[d->bi] = im;
        if (++d->bi >= d->box) d->bi = 0;
        if (++d->nsum >= 4096) {
            d->nsum = 0; d->sre = d->sim = 0;
            for (int i = 0; i < d->box; i++) { d->sre += d->bre[i]; d->sim += d->bim[i]; }
        }
        fr = d->sre * d->pre + d->sim * d->pim;              /* z[n] conj(z[n - 1]) */
        fi = d->sim * d->pre - d->sre * d->pim;
        d->pre = d->sre; d->pim = d->sim;
        f = (fr == 0 && fi == 0) ? 0.0f : dd_atan2f(fi, fr); /* rad / sample */
        d->level += ((d->sre * d->sre + d->sim * d->sim) - d->level) * 0.001f;
    }
    if ((f > 0) != (d->lastf > 0)) { d->zc_clk = d->clk; d->armed = f > 0 ? 1 : -1; }
    if (d->armed && (d->armed > 0 ? f >= d->th : f <= -d->th)) {
        float e = d->zc_clk < 0.5f ? d->zc_clk : d->zc_clk - 1.0f, ae = e < 0 ? -e : e;
        /* locked (16 crossings in a row within 0.15 bit): gain / 5, crossings further than 0.3 bit ignored; 24 of those in a row:
         * acquiring again */
        if (d->lock >= 16) {
            if (ae > 0.3f) { if (++d->far >= 24) { d->lock = 0; d->far = 0; } e = 0; }
            else { d->far = 0; e *= 0.2f; }
        } else d->lock = ae < 0.15f ? d->lock + 1 : 0;
        d->clk -= e * d->gain;
        if (d->clk < 0) d->clk = 0;                      /* (never across the bit end: a lost or doubled bit) */
        if (d->clk >= 1.0f) d->clk = 0.99999f;
        d->armed = 0;
    }
    d->lastf = f;
    {   float c0 = d->clk;
        d->acc += f;
        d->clk += d->inc;
        if (c0 < 0.5f && d->clk >= 0.5f) d->mid = f;         /* (tone mode: the window covers the bit now) */
        if (d->clk >= 1.0f) {
            float v = d->tone ? d->mid : d->acc;
            d->clk -= 1.0f;
            d->bits++;
            if (d->bit) d->bit(d->user, v > 0 ? 1 : 0, v);
            d->acc = 0;
        }
    }
}
/* real audio: mixed by -fc first */
void fskdem_real(struct fskdem *d, float x)
{
    float c = dd_cosf(d->mph), s = dd_sinf(d->mph);
    d->mph += d->mix;
    if (d->mph > DEC_PI) d->mph -= 2.0f * DEC_PI;
    fskdem_cplx(d, x * c, -x * s);
}

/* FM discriminator: the instantaneous frequency of the complex baseband in Hz (12 kS/s) */
float fmdisc(struct fmdisc *m, float re, float im)
{
    float fr = re * m->pre + im * m->pim, fi = im * m->pre - re * m->pim, f;
    m->pre = re; m->pim = im;
    f = (fr == 0 && fi == 0) ? 0.0f : dd_atan2f(fi, fr) * ((float)DEC_IQ_FS / (2.0f * DEC_PI));
    return f;
}
