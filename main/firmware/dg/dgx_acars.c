/* open705 product firmware - ACARS receiver (dgx.h). GPL-3.0-or-later, own implementation.
 *
 * Signal (ARINC 618, VHF ACARS "plain old ACARS"): AM, the carrier keyed for each block; the audio is MSK at 2400 bit/s, tones 1200
 * and 2400 Hz (1800 +- 600 Hz). Characters 7-bit ASCII + odd parity, LSB first. Block: pre-key (all ones), '+' '*' (bit sync),
 * SYN SYN, SOH, mode, address (7, the registration with leading dots), technical ack (NAK = 0x15), label (2), block id, STX, [downlink:
 * message number 4 + flight id 6], text, ETX / ETB, BCS (CRC-16 CCITT reflected, init 0, over mode .. ETX, LSB first), DEL.
 * Receiver (from the IF-DSP's 12 kS/s IQ, the carrier anywhere within a few kHz of 0 Hz: the envelope does not care):
 *   AM          envelope |z|, its mean (the carrier) removed;
 *   MSK         mixed down by 1800 Hz, 21-tap low pass (1.5 kHz), one-bit differential detection: Im(z[n] z*[n - 5]) (12 kS/s = 5
 *               samples a bit) has the sign of the tone (+-pi/2 a bit) - no carrier recovery, no phase ambiguity;
 *   timing      the sample phase (of 5) with the largest mean |Im| (12000 / 2400 is exact: the only drift is the transmitter's clock);
 *   bits        the tone says whether the bit differs from the previous one (MSK as offset QPSK: the frequency of bit k is the
 *               product of the symbols k and k - 1); which tone means "same" is tried both ways (two byte assemblers), the absolute
 *               polarity from SYN SYN SOH or its inverse;
 *   check       odd parity per character, the BCS; a block with a bad BCS and one character with a parity error: its 8 single-bit
 *               corrections tried against the BCS (counted as fixed). Bad blocks are dropped (counted).
 * Output lines: "<registration> <flight> <label> <msg no>" (downlink) or "<registration> <label> <block id>" (uplink), then the text,
 * 38 characters a line, CR / LF honoured. freq = the carrier offset is not measured: 1800 (the MSK centre); aux = the label as
 * two characters (l1 << 8 | l2); snr = the decision SNR of the block. */
#include <stdint.h>
#include <string.h>
#include "dgx.h"

#define FS      12000.0f
#ifndef ACARS_FCUT
#define ACARS_FCUT 1800.0f           /* the low pass of the mixed audio (900 .. 1800 Hz tried: 1800 best, 15 of 18 blocks at 11 dB) */
#endif
#define MODE_ID 0x42
#define SOH 0x01u
#define STX 0x02u
#define ETX 0x83u                    /* (with the parity bit) */
#define ETB 0x97u

uint16_t dgx_crc16_kermit(const uint8_t *p, uint32_t n, uint16_t crc)
{
    uint32_t i, k;
    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (k = 0; k < 8u; k++) crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0x8408u) : (uint16_t)(crc >> 1);
    }
    return crc;
}
static int parity_ok(uint8_t c) { c ^= c >> 4; c ^= c >> 2; c ^= c >> 1; return c & 1u; }

int dgx_acars_init(dgx_acars_t *d, digi_result_fn fn, void *user)
{
    float sum = 0.0f;
    uint32_t i;
    memset(d, 0, sizeof *d);
    d->on_result = fn; d->user = user;
    d->wr = 1.0f;
    d->cr = dm_cosf(-6.28318530718f * 1800.0f / FS); d->ci = dm_sinf(-6.28318530718f * 1800.0f / FS);
    for (i = 0; i < DGX_ACARS_NTAP; i++) {               /* windowed sinc (Blackman), 1500 Hz, DC gain 1 */
        float m = (float)i - (float)(DGX_ACARS_NTAP - 1u) * 0.5f, x = 6.28318530718f * ACARS_FCUT / FS * m;
        float w = 0.42f - 0.5f * dm_cosf(6.28318530718f * (float)i / (float)(DGX_ACARS_NTAP - 1u))
                + 0.08f * dm_cosf(12.5663706144f * (float)i / (float)(DGX_ACARS_NTAP - 1u));
        d->h[i] = (m == 0.0f ? 1.0f : dm_sinf(x) / x) * w; sum += d->h[i];
    }
    for (i = 0; i < DGX_ACARS_NTAP; i++) d->h[i] /= sum;
    return 0;
}

static void emit(dgx_acars_t *d, const char *t, int lbl, float snr) { dgx_emit(d->on_result, d->user, MODE_ID, t, 1800.0f, snr, lbl, 0); }

static void put_text(char *line, uint32_t *n, char c, dgx_acars_t *d, int lbl, float snr)
{
    if (c == '\r' || c == '\n') { if (*n) { line[*n] = 0; emit(d, line, lbl, snr); *n = 0; } return; }
    if (c < 0x20 || c > 0x7E) c = '.';
    if (*n >= 38u) { line[*n] = 0; emit(d, line, lbl, snr); *n = 0; }
    line[(*n)++] = c;
}

/* a complete block (mode .. ETX, BCS) in h->buf[0 .. len) */
static void block(dgx_acars_t *d, dgx_acars_hy_t *h)
{
    uint8_t *b = h->buf, t[DGX_ACARS_MAX + 4];
    uint32_t n = h->len, i, k, tl, p0;
    char line[44], reg[8], lab[3], fl[8], msn[6];
    float snr;
    int lbl;
    if (n < 15u) return;                                 /* (mode, address 7, ack, label 2, block id, ETX, BCS 2) */
    if (dgx_crc16_kermit(b, n, 0)) {                     /* one parity error: try its 8 bits */
        int fixed = 0;
        if (h->perr_n == 1u) {
            uint32_t at = h->perr_at[0];
            for (k = 0; k < 8u && !fixed; k++) { b[at] ^= (uint8_t)(1u << k); if (!dgx_crc16_kermit(b, n, 0) && parity_ok(b[at])) fixed = 1; else b[at] ^= (uint8_t)(1u << k); }
        }
        if (!fixed) { d->crc_bad++; return; }
        d->fixed++;
    } else if (h->perr_n) { d->crc_bad++; return; }      /* (a BCS that fits with parity errors: not to be trusted) */
    n -= 2u;                                             /* without the BCS */
    for (i = 0; i < n; i++) t[i] = b[i] & 0x7Fu;
    d->msgs++;
    {                                                    /* the decision SNR of the block */
        float n1 = d->ns ? (float)d->ns : 1.0f, a1 = d->m1 / n1, var = d->m2 / n1 - a1 * a1, s = var > 1e-12f ? a1 * a1 / var : 1e4f;
        snr = 4.3429448f * dm_logf(s * 2400.0f / 2500.0f * 0.5f);   /* (Es/N0 of a 2400 Bd decision -> signal / noise in 2500 Hz, roughly) */
    }
    for (i = 0; i < 7u; i++) reg[i] = (char)t[1 + i];
    reg[7] = 0;
    { char *r = reg; while (*r == '.') r++; memmove(reg, r, strlen(r) + 1u); }
    lab[0] = (char)t[9]; lab[1] = (char)t[10]; lab[2] = 0;
    if (lab[1] == 0x7F) lab[1] = 'd';                    /* "_" DEL (the general response) is shown as "_d", as is the custom */
    lbl = (lab[0] << 8) | lab[1];
    p0 = 12u;                                            /* after the block id: STX or ETX */
    if (n > 12u && t[12] == STX) {
        p0 = 13u;
        if (t[11] >= '0' && t[11] <= '9' && n >= 23u) {  /* downlink: message number, flight id */
            memcpy(msn, t + 13, 4); msn[4] = 0;
            memcpy(fl, t + 17, 6); fl[6] = 0;
            p0 = 23u;
            dgx_fmt(line, sizeof line, "%s %s %s %s", reg, fl, lab, msn);
        } else dgx_fmt(line, sizeof line, "%s %s %c up", reg, lab, (char)t[11]);
    } else dgx_fmt(line, sizeof line, "%s %s %c%s", reg, lab, (char)t[11], t[11] >= '0' && t[11] <= '9' ? "" : " up");
    emit(d, line, lbl, snr);
    memcpy(d->last, line, sizeof line < sizeof d->last ? sizeof line : sizeof d->last);
    d->last[sizeof d->last - 1u] = 0;
    tl = 0;
    for (i = p0; i + 1u < n + 1u && i < n; i++) {
        if (i == n - 1u && (b[i] == ETX || b[i] == ETB)) break;
        put_text(line, &tl, (char)t[i], d, lbl, snr);
    }
    if (tl) { line[tl] = 0; emit(d, line, lbl, snr); }
}

/* a bit of the block being received (after SYN SYN SOH) */
static void blk_bit(dgx_acars_t *d, dgx_acars_hy_t *h, uint8_t bit)
{
    uint8_t c;
    h->cur = (uint8_t)((h->cur >> 1) | ((bit ^ h->inv) << 7));
    if (++h->nb < 8u) return;
    h->nb = 0; c = h->cur;
    if (h->len >= DGX_ACARS_MAX) { h->st = 0; return; }
    h->buf[h->len++] = c;
    if (h->st == 1) {
        if (!parity_ok(c)) { if (h->perr_n < 4u) h->perr_at[h->perr_n] = h->len - 1u; if (++h->perr_n > 4u) { h->st = 0; return; } }
        if (c == ETX || c == ETB) h->st = 2;
        return;
    }
    if (++h->st == 4) { block(d, h); h->st = 0; }       /* the two BCS bytes taken */
}

/* one decision v (-1 .. 1, > 0 = the upper tone) at sample phase ph */
static void decision(dgx_acars_t *d, uint32_t ph, float v)
{
    dgx_acars_hy_t *a = &d->hy[0];
    uint32_t m;
    if (a->st) {                                         /* in a block: the bit instants of its phase, tracked +-1 sample */
        if (--d->cnt) return;
        d->cnt = 5u;
        {
            float pc = d->pe[ph], pn = d->pe[(ph + 1u) % 5u], pp = d->pe[(ph + 4u) % 5u];
            if (pn > pc + 0.04f && pn >= pp) d->cnt = 6u; else if (pp > pc + 0.04f) d->cnt = 4u;
        }
        d->m1 += v < 0.0f ? -v : v; d->m2 += v * v; d->ns++;
        {
            uint8_t bit = (uint8_t)(a->prev ^ (uint8_t)((v > 0.0f) ^ d->map));
            a->prev = bit;
            blk_bit(d, a, bit);
        }
        return;
    }
    for (m = 0; m < 2u; m++) {                           /* hunting: every phase, both mappings (which tone is a change) */
        uint32_t *reg = &d->hunt[ph][m].reg, w;
        uint8_t bit = (uint8_t)(d->hunt[ph][m].prev ^ (uint8_t)((v > 0.0f) ^ m));
        d->hunt[ph][m].prev = bit;
        *reg = (*reg >> 1) | ((uint32_t)bit << 31);
        w = *reg >> 8;
        if (w == 0x011616u || w == (~0x011616u & 0xFFFFFFu)) {   /* SYN SYN SOH (or inverted): a block starts */
            memset(a, 0, sizeof *a);
            a->st = 1; a->inv = w != 0x011616u; a->prev = bit;
            d->map = (uint8_t)m; d->cnt = 5u;
            d->m1 = d->m2 = 0.0f; d->ns = 0;
            memset(d->hunt, 0, sizeof d->hunt);
            return;
        }
    }
}

void dgx_acars_feed(dgx_acars_t *d, const int32_t *iq, uint32_t npairs)
{
    uint32_t i, j;
    for (i = 0; i < npairs; i++) {
        float I = (float)iq[2u * i], Q = (float)iq[2u * i + 1u], e = __builtin_sqrtf(I * I + Q * Q), a, t;
        dgx_c z = { 0.0f, 0.0f }, zp;
        d->dc += (e - d->dc) * (1.0f / 64.0f);           /* the carrier (the envelope mean over ~5 ms) */
        a = e - d->dc;
        d->xr[d->xp] = a * d->wr; d->xi[d->xp] = a * d->wi;
        d->xp = (d->xp + 1u) % DGX_ACARS_NTAP;
        t = d->wr * d->cr - d->wi * d->ci; d->wi = d->wr * d->ci + d->wi * d->cr; d->wr = t;
        if ((d->n & 1023u) == 0) { t = 1.5f - 0.5f * (d->wr * d->wr + d->wi * d->wi); d->wr *= t; d->wi *= t; }
        for (j = 0; j < DGX_ACARS_NTAP; j++) { uint32_t q = (d->xp + j) % DGX_ACARS_NTAP; z.re += d->h[j] * d->xr[q]; z.im += d->h[j] * d->xi[q]; }
        zp = d->zb[(d->n + 3u) & 7u];                    /* z[n - 5] */
        d->zb[d->n & 7u] = z;
        {
            float im = z.im * zp.re - z.re * zp.im, mag = __builtin_sqrtf((z.re * z.re + z.im * z.im) * (zp.re * zp.re + zp.im * zp.im)) + 1e-20f;
            float v = im / mag;                           /* the normalised decision, -1 .. 1 (the tone's sign) */
            uint32_t ph = d->n % 5u;
            d->pe[ph] += ((v < 0.0f ? -v : v) - d->pe[ph]) * (1.0f / 16.0f);
            decision(d, ph, v);
        }
        d->n++;
    }
}
