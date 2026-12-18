/* open705 product firmware - PSK31 / PSK63 / PSK125 receiver (dgx.h). GPL-3.0-or-later, own implementation.
 *
 * Signal (G3PLX): BPSK at 31.25 / 62.5 / 125 Bd, a 0 bit = a phase reversal (with a raised-cosine amplitude dip), a 1 bit = none;
 * characters in varicode (no two 0s inside a code), separated by "00".
 * Receiver (8 kS/s audio of the front end):
 *   search   the averaged 256-point spectrum (dgx_spectrum): the strongest peak 300 .. 3000 Hz at least 9 dB over the noise in 2
 *            consecutive spectra -> locked there (parabolic peak); unlocked after 3 s without it;
 *   demod    mixer, a sum over D samples (D = 16 / 8 / 4: 16 samples a symbol after it), a 32-tap Hann filter (2 symbols: about
 *            the matched filter of the raised-cosine pulse);
 *   timing   the mean |y|^2 per sample phase (of 16): the symbol instants at its largest, moved +-1 sample at a time;
 *   bits     differential: Re(y[k] y*[k - 1]) > 0 = 1; AFC from the angle of (y[k] y*[k - 1])^2 (the BPSK sign removed);
 *   squelch  the mean of cos(2 dphi) over ~5 symbols (1 = clean BPSK, 0 = noise): characters only above 0.5 (0.35 let a character of the noise after a signal through).
 * Output: dgx_text lines; freq = the carrier (audio Hz), snr in 2500 Hz from the spectrum, aux = the baud rate x 100. */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

#define FS_IN   8000.0f
#define NB      (DGX_NFFT / 2u)
#define BIN_HZ  (FS_IN / (float)DGX_NFFT)
#define MODE_ID 0x43

/* PSK31 varicode, ASCII 0..127 (the bits as sent, first bit = most significant of the value; the leading 1 is the first bit) */
static const uint16_t vari[128] = {
    0x2AB, 0x2DB, 0x2ED, 0x377, 0x2EB, 0x35F, 0x2EF, 0x2FD, 0x2FF, 0x0EF, 0x01D, 0x36F, 0x2DD, 0x01F, 0x375, 0x3AB,
    0x2F7, 0x2F5, 0x3AD, 0x3AF, 0x35B, 0x36B, 0x36D, 0x357, 0x37B, 0x37D, 0x3B7, 0x355, 0x35D, 0x3BB, 0x2FB, 0x37F,
    0x001, 0x1FF, 0x15F, 0x1F5, 0x1DB, 0x2D5, 0x2BB, 0x17F, 0x0FB, 0x0F7, 0x16F, 0x1DF, 0x075, 0x035, 0x057, 0x1AF,
    0x0B7, 0x0BD, 0x0ED, 0x0FF, 0x177, 0x15B, 0x16B, 0x1AD, 0x1AB, 0x1B7, 0x0F5, 0x1BD, 0x1ED, 0x055, 0x1D7, 0x2AF,
    0x2BD, 0x07D, 0x0EB, 0x0AD, 0x0B5, 0x077, 0x0DB, 0x0FD, 0x155, 0x07F, 0x1FD, 0x17D, 0x0D7, 0x0BB, 0x0DD, 0x0AB,
    0x0D5, 0x1DD, 0x0AF, 0x06F, 0x06D, 0x157, 0x1B5, 0x15D, 0x175, 0x17B, 0x2AD, 0x1F7, 0x1EF, 0x1FB, 0x2BF, 0x16D,
    0x2DF, 0x00B, 0x05F, 0x02F, 0x02D, 0x003, 0x03D, 0x05B, 0x02B, 0x00D, 0x1EB, 0x0BF, 0x01B, 0x03B, 0x00F, 0x007,
    0x03F, 0x1BF, 0x015, 0x017, 0x005, 0x037, 0x07B, 0x06B, 0x0DF, 0x05D, 0x1D5, 0x2B7, 0x1BB, 0x2B5, 0x2D7, 0x3B5,
};
static const float bauds[3] = { 31.25f, 62.5f, 125.0f };

int dgx_psk_init(dgx_psk_t *d, int sub, digi_result_fn fn, void *user)
{
    uint32_t i;
    if (sub < 0 || sub > 2) return DIGI_ERR_ARG;
    memset(d, 0, sizeof *d);
    d->baud = bauds[sub]; d->D = sub == 0 ? 16u : sub == 1 ? 8u : 4u;
    d->on_result = fn; d->user = user;
    d->wr = 1.0f;
    for (i = 0; i < 32u; i++) d->win[i] = 0.5f - 0.5f * dm_cosf(6.28318530718f * ((float)i + 0.5f) / 32.0f);
    d->tx.aux = (int32_t)(d->baud * 100.0f + 0.5f);
    d->f = 1500.0f; d->cr = dm_cosf(-6.28318530718f * 1500.0f / FS_IN); d->ci = dm_sinf(-6.28318530718f * 1500.0f / FS_IN); d->cnt = 16u;
    return 0;
}

static void set_f(dgx_psk_t *d, float f)
{
    float a = -6.28318530718f * f / FS_IN;
    d->f = f; d->cr = dm_cosf(a); d->ci = dm_sinf(a);
}

static void search(dgx_psk_t *d)
{
    float nf, pk = 0.0f, f;
    uint32_t k, kb = 0, lo = (uint32_t)(300.0f / BIN_HZ), hi = (uint32_t)(3000.0f / BIN_HZ);
    dgx_spectrum(d->fbuf, d->fpos, d->avg, d->frames);
    d->frames++;
    if (d->frames < 4u) return;
    nf = dgx_noise_floor(d->avg, 300.0f, 3000.0f);
    for (k = lo; k < hi; k++) if (d->avg[k] > pk && (!d->locked || ((float)k * BIN_HZ > d->f - 50.0f && (float)k * BIN_HZ < d->f + 50.0f))) { pk = d->avg[k]; kb = k; }
    if (pk > 8.0f * nf) {
        float s = (d->avg[kb - 1u] + d->avg[kb] + d->avg[kb + 1u] - 3.0f * nf) * 4.8f / ((float)DGX_NFFT * nf);
        d->snr_db = s > 1e-6f ? 4.3429448f * dm_logf(s) : -60.0f;
        {                                                /* the centroid of the power over +-1.5 baud around the peak (the idle reversals
                                                          * are two lines at +-baud / 2: a peak alone would lock on one of them) */
            float w = 0.0f, sx = 0.0f; int k0 = (int)kb, r = (int)(1.5f * d->baud / BIN_HZ + 1.0f), i;
            for (i = k0 - r; i <= k0 + r; i++) if (i > 0 && i < (int)NB) { float p = d->avg[i] - nf; if (p > 0.0f) { w += p; sx += p * (float)i; } }
            f = w > 0.0f ? sx / w * BIN_HZ : (float)kb * BIN_HZ;
        }
        d->lost_n = 0;
        if (!d->locked) {
            if (d->lock_age && f > d->f - 20.0f && f < d->f + 20.0f) {
                if (++d->lock_age >= 2u) { d->locked = 1; set_f(d, f); d->q = 0.0f; d->vc = 0; d->cnt = 16u; }
            } else { d->lock_age = 1; d->f = f; }
        }
    } else if (d->locked && ++d->lost_n > (uint32_t)(3.0f * FS_IN / DGX_NFFT)) {
        d->locked = 0; d->lock_age = 0;
        dgx_text_flush(&d->tx, d->on_result, d->user, MODE_ID);
    } else if (!d->locked) d->lock_age = 0;
}

static void varicode_bit(dgx_psk_t *d, int b)
{
    d->vc = (d->vc << 1) | (uint32_t)b;
    if ((d->vc & 3u) == 0) {                             /* "00": the end of a character */
        uint32_t code = d->vc >> 2, c;
        d->vc = 0;
        if (!code || code > 0x3FFu) return;
        if (d->after_run) { d->after_run = 0; return; }   /* (the carrier tail of a transmission running into the noise made an "o" or "m") */
        for (c = 0; c < 128u; c++) if (vari[c] == code) break;
        if (c >= 128u || d->q < 0.5f) return;
        if (c == '\r' || c == '\n' || (c >= 0x20u && c < 0x7Fu)) {
            d->chars++;
            d->tx.freq = d->f; d->tx.snr = d->snr_db;
            dgx_text_put(&d->tx, (char)c, d->on_result, d->user, MODE_ID);
        }
    } else if (d->vc > 0x7FFu) { d->vc = 0; d->after_run = 1; }   /* (a 10-bit code + its first 0 is 0x7FE) too long for a code: a carrier (or noise); the code that ends it is not trusted */
}

static void symbol(dgx_psk_t *d, dgx_c y)
{
    dgx_c p = d->prev, dd;
    float m2, c2, s2, a;
    dd.re = y.re * p.re + y.im * p.im; dd.im = y.im * p.re - y.re * p.im;     /* y p* */
    d->prev = y;
    m2 = dd.re * dd.re + dd.im * dd.im;
    if (m2 <= 0.0f) return;
    c2 = (dd.re * dd.re - dd.im * dd.im) / m2; s2 = 2.0f * dd.re * dd.im / m2;  /* cos / sin of 2 dphi */
    d->q += (c2 - d->q) * 0.2f;
    a = dm_atan2f(s2, c2) * 0.5f;                        /* the residual rotation a symbol, rad */
    if (d->locked) {                                     /* AFC */
        float df = a / 6.28318530718f * d->baud;
        set_f(d, d->f + df * 0.1f);
    }
    if (d->locked) varicode_bit(d, dd.re > 0.0f);
}

void dgx_psk_feed(dgx_psk_t *d, const int16_t *x, uint32_t n)
{
    uint32_t i, j;
    for (i = 0; i < n; i++) {
        float s = (float)x[i], t;
        d->fbuf[d->fpos] = s;
        d->fpos = (d->fpos + 1u) % DGX_NFFT;
        if (d->fpos == 0) search(d);
        d->acc.re += s * d->wr; d->acc.im += s * d->wi;
        t = d->wr * d->cr - d->wi * d->ci; d->wi = d->wr * d->ci + d->wi * d->cr; d->wr = t;
        if (++d->dec < d->D) continue;
        d->dec = 0;
        t = 1.5f - 0.5f * (d->wr * d->wr + d->wi * d->wi); d->wr *= t; d->wi *= t;
        d->fb[d->fbp & 31u] = d->acc; d->fbp++;
        d->acc.re = d->acc.im = 0.0f;
        {
            dgx_c y = { 0.0f, 0.0f };
            uint32_t ph = d->fbp & 15u;
            float e;
            for (j = 0; j < 32u; j++) { dgx_c v = d->fb[(d->fbp + j) & 31u]; y.re += d->win[j] * v.re; y.im += d->win[j] * v.im; }
            e = y.re * y.re + y.im * y.im;
            d->ebuf[ph] += (e - d->ebuf[ph]) * (1.0f / 16.0f);
            if (--d->cnt == 0) {                         /* a symbol instant; the next one 16 (+-1 towards the energy peak) later */
                float el = 0.0f, tot = 0.0f; uint32_t k;     /* early-late: the energy after the instant minus before it */
                for (k = 1; k <= 4u; k++) el += d->ebuf[(ph + k) & 15u] - d->ebuf[(ph - k) & 15u];
                for (k = 0; k < 16u; k++) tot += d->ebuf[k];
                d->tacc += tot > 0.0f ? el / tot : 0.0f;
                d->cnt = 16u;
                if (d->tacc > 0.1f) { d->cnt = 17u; d->tacc = 0.0f; } else if (d->tacc < -0.1f) { d->cnt = 15u; d->tacc = 0.0f; }
                symbol(d, y);
            }
        }
    }
    dgx_text_tick(&d->tx, n, 16000u, d->on_result, d->user, MODE_ID);   /* (2 s) */
}
