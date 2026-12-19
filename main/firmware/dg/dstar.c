/* open705 product firmware - D-STAR DV framing + GMSK modem for D-PRS (dstar.h, docs/APRS.md 6). GPL-3.
 * Written for open705 from public descriptions of the D-STAR air interface (no code copied); the constants (sync patterns, null
 * AMBE frame, slow-data scrambler, end pattern, the header FEC / interleave / scrambler rules) are the published ones, see dstar.h. */
#include <stdint.h>
#include <string.h>
#include "dstar.h"
#include "aprs.h"

static const uint8_t null_ambe[9] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8 };
static const uint8_t dsync[3] = { 0x55, 0x2D, 0x16 }, scr3[3] = { 0x70, 0x4F, 0x93 }, endp[6] = { 0x55, 0x55, 0x55, 0x55, 0xC8, 0x7A };
#define FSYNC 0x7650u                       /* 111011001010000, first bit sent = bit 14 */

/* ------------------------------------------------------------------ header */
static void pad(char *d, const char *s, int n) { int i = 0; for (; i < n && s && s[i]; i++) d[i] = s[i]; for (; i < n; i++) d[i] = ' '; }
void dstar_hdr_make(uint8_t h[DSTAR_HDR_BYTES], const char *rpt2, const char *rpt1, const char *ur, const char *my, const char *sfx)
{
    uint16_t c;
    memset(h, 0, DSTAR_HDR_BYTES);
    if ((rpt1 && rpt1[0] && strcmp(rpt1, "DIRECT")) || (rpt2 && rpt2[0] && strcmp(rpt2, "DIRECT"))) h[0] = 0x40;   /* repeater flag */
    pad((char *)h + 3, rpt2 && rpt2[0] ? rpt2 : "DIRECT", 8); pad((char *)h + 11, rpt1 && rpt1[0] ? rpt1 : "DIRECT", 8);
    pad((char *)h + 19, ur && ur[0] ? ur : "CQCQCQ", 8); pad((char *)h + 27, my, 8); pad((char *)h + 35, sfx, 4);
    c = ax25_crc(h, 39);
    h[39] = (uint8_t)c; h[40] = (uint8_t)(c >> 8);
}
static void unpad(char *d, const uint8_t *s, int n) { int k = n; memcpy(d, s, (size_t)n); while (k > 0 && (d[k - 1] == ' ' || !d[k - 1])) k--; d[k] = 0; for (int i = 0; i < k; i++) if (d[i] < 0x20 || d[i] > 0x7E) d[i] = '.'; }
void dstar_hdr_parse(const uint8_t h[DSTAR_HDR_BYTES], struct dstar_hdr *o)
{
    memcpy(o->flag, h, 3);
    unpad(o->rpt2, h + 3, 8); unpad(o->rpt1, h + 11, 8); unpad(o->ur, h + 19, 8); unpad(o->my, h + 27, 8); unpad(o->sfx, h + 35, 4);
    o->crc_ok = (uint8_t)(ax25_crc(h, 39) == (uint16_t)(h[39] | h[40] << 8));
}
static int il_pos(int i) { int c = i % 24, r = i / 24; return (c < 12 ? 28 * c : 336 + 27 * (c - 12)) + r; }   /* 24 columns, 12 x 28 + 12 x 27 */
static void scramble(uint8_t *b, int n) { uint32_t s = 0x7Fu; for (int i = 0; i < n; i++) { uint32_t f = ((s >> 6) ^ (s >> 3)) & 1u; s = ((s << 1) | f) & 0x7Fu; b[i] ^= (uint8_t)f; } }
int dstar_hdr_encode(const uint8_t h[DSTAR_HDR_BYTES], uint8_t bits[DSTAR_HDR_BITS])
{
    uint8_t c[DSTAR_HDR_BITS]; int d1 = 0, d2 = 0, k = 0;
    for (int i = 0; i < 330; i++) {
        int d = i < 328 ? (h[i >> 3] >> (i & 7)) & 1 : 0;
        c[k++] = (uint8_t)(d ^ d1 ^ d2); c[k++] = (uint8_t)(d ^ d2);
        d2 = d1; d1 = d;
    }
    for (int i = 0; i < DSTAR_HDR_BITS; i++) bits[il_pos(i)] = c[i];
    scramble(bits, DSTAR_HDR_BITS);
    return DSTAR_HDR_BITS;
}
int dstar_hdr_decode(const uint8_t in[DSTAR_HDR_BITS], uint8_t h[DSTAR_HDR_BYTES])
{
    static uint8_t b[DSTAR_HDR_BITS], c[DSTAR_HDR_BITS], surv[330][4];        /* (static: 2.6 KB off the stack; main loop only) */
    int pm[4] = { 0, 99, 99, 99 };
    memcpy(b, in, sizeof b); scramble(b, DSTAR_HDR_BITS);
    for (int i = 0; i < DSTAR_HDR_BITS; i++) c[i] = b[il_pos(i)];
    for (int i = 0; i < 330; i++) {                         /* Viterbi, state = d1 | d2 << 1 */
        int np[4] = { 9999, 9999, 9999, 9999 };
        for (int s = 0; s < 4; s++) {
            int d1 = s & 1, d2 = s >> 1;
            for (int d = 0; d < 2; d++) {
                int g1 = d ^ d1 ^ d2, g0 = d ^ d2, ns = d | d1 << 1, m = pm[s] + (g1 != c[2 * i]) + (g0 != c[2 * i + 1]);
                if (m < np[ns]) { np[ns] = m; surv[i][ns] = (uint8_t)s; }
            }
        }
        memcpy(pm, np, sizeof pm);
    }
    memset(h, 0, DSTAR_HDR_BYTES);
    {
        int s = 0;                                          /* the tail bits end in state 0 */
        for (int i = 329; i >= 0; i--) { int d = s & 1; if (i < 328 && d) h[i >> 3] |= (uint8_t)(1u << (i & 7)); s = surv[i][s]; }
    }
    return ax25_crc(h, 39) == (uint16_t)(h[39] | h[40] << 8) ? 0 : -1;
}

/* ------------------------------------------------------------------ D-PRS sentence */
int dprs_make(const char *tnc2, char *o, int cap)
{
    static const char hx[] = "0123456789ABCDEF";
    int L = (int)strlen(tnc2); uint16_t c;
    if (cap < L + 12) return 0;
    c = ax25_crc((const uint8_t *)tnc2, L);
    memcpy(o, "$$CRC", 5); o[5] = hx[c >> 12]; o[6] = hx[(c >> 8) & 15]; o[7] = hx[(c >> 4) & 15]; o[8] = hx[c & 15]; o[9] = ',';
    memcpy(o + 10, tnc2, (size_t)L); o[10 + L] = '\r'; o[11 + L] = 0;
    return L + 11;
}
int dprs_check(const char *s)
{
    int L = 0; uint16_t c = 0, v = 0;
    if (memcmp(s, "$$CRC", 5) || s[9] != ',') return 0;
    for (int i = 5; i < 9; i++) { char x = s[i]; v = (uint16_t)(v << 4 | (x >= 'a' ? x - 'a' + 10 : x >= 'A' ? x - 'A' + 10 : x - '0')); }
    while (s[10 + L] && s[10 + L] != '\r' && s[10 + L] != '\n') L++;
    c = ax25_crc((const uint8_t *)s + 10, L);
    return c == v;
}

/* ------------------------------------------------------------------ transmit bits */
static int put_bytes(uint8_t *bits, int k, int cap, const uint8_t *b, int n)
{
    for (int j = 0; j < n; j++) for (int i = 0; i < 8; i++) { if (k >= cap) return -1; bits[k++] = (uint8_t)((b[j] >> i) & 1); }
    return k;
}
int dstar_tx_bits(const uint8_t h[DSTAR_HDR_BYTES], const char *gps, const char *msg20, int nframes, uint8_t *bits, int cap)
{
    uint8_t sd[600]; int nsd = 0, k = 0, gl = gps ? (int)strlen(gps) : 0;
    if (cap < 128 + 15 + DSTAR_HDR_BITS + 96 * nframes + 48) return 0;
    for (int i = 0; i < 128; i++) bits[k++] = (uint8_t)(!(i & 1));          /* bit sync 1010 .. */
    for (int i = 14; i >= 0; i--) bits[k++] = (uint8_t)((FSYNC >> i) & 1);
    dstar_hdr_encode(h, bits + k); k += DSTAR_HDR_BITS;
    /* the slow-data stream: the message (4 blocks), the GPS text (5 bytes a block), then filler */
    if (msg20 && msg20[0]) {
        char m[20]; pad(m, msg20, 20);
        for (int b = 0; b < 4; b++) { sd[nsd++] = (uint8_t)(0x40 | b); memcpy(sd + nsd, m + 5 * b, 5); nsd += 5; }
    }
    for (int p = 0; p < gl && nsd + 6 <= (int)sizeof sd; p += 5) {
        int n = gl - p > 5 ? 5 : gl - p;
        sd[nsd++] = (uint8_t)(0x30 | n); memcpy(sd + nsd, gps + p, (size_t)n); memset(sd + nsd + n, 0x66, (size_t)(5 - n)); nsd += 5;
    }
    for (int f = 0, q = 0; f < nframes; f++) {
        uint8_t s3[3];
        k = put_bytes(bits, k, cap, null_ambe, 9);
        if (f % 21 == 0) memcpy(s3, dsync, 3);
        else {
            for (int i = 0; i < 3; i++) { s3[i] = (uint8_t)((q < nsd ? sd[q] : 0x66) ^ scr3[i]); q++; }
        }
        k = put_bytes(bits, k, cap, s3, 3);
        if (k < 0) return 0;
    }
    k = put_bytes(bits, k, cap, endp, 6);
    return k < 0 ? 0 : k;
}

/* ------------------------------------------------------------------ GMSK modulator (48 kS/s, 10 samples a bit) */
static float gp[31];                                        /* the frequency pulse of one bit (BT 0.5), offsets -15 .. 15 samples */
static float expf_(float x) { float r = 1, t = 1; x /= 64.0f; for (int i = 1; i < 10; i++) { t *= x / (float)i; r += t; } for (int i = 0; i < 6; i++) r *= r; return r; }
static float erf_(float x)                                  /* Abramowitz-Stegun 7.1.26, |error| < 1.5e-7 */
{
    float s = x < 0 ? -1.0f : 1.0f, t, y;
    if (x < 0) x = -x;
    t = 1.0f / (1.0f + 0.3275911f * x);
    y = 1.0f - (((((1.061405429f * t - 1.453152027f) * t) + 1.421413741f) * t - 0.284496736f) * t + 0.254829592f) * t * expf_(-x * x);
    return s * y;
}
static void gp_init(void)
{
    const float c = 3.14159265f * 0.5f * 1.69864665f;       /* pi BT sqrt(2 / ln 2) */
    if (gp[15] != 0.0f) return;
    for (int i = 0; i <= 30; i++) { float tau = (float)(i - 15) / 10.0f; gp[i] = 0.5f * (erf_(c * (tau + 0.5f)) - erf_(c * (tau - 0.5f))); }
}
void gmsk_tx_init(struct gmsk_tx *t, const uint8_t *bits, int nbits) { gp_init(); t->bits = bits; t->nbits = nbits; t->k = 0; }
int gmsk_tx_run(struct gmsk_tx *t, int16_t *out, int n)
{
    int w = 0, total = t->nbits * 10;
    while (w < n && t->k < total) {
        int s = t->k, b = s / 10; float f = 0;
        for (int j = b - 2; j <= b + 2; j++) {
            int off = s - (10 * j + 5);
            if (j < 0 || j >= t->nbits || off < -15 || off > 15) continue;
            f += (t->bits[j] ? -1.0f : 1.0f) * gp[off + 15];
        }
        out[w++] = (int16_t)(f * 1200.0f);
        t->k++;
    }
    return w;
}

/* ------------------------------------------------------------------ receiver */
static uint32_t pat24(const uint8_t *b) { uint32_t v = 0; for (int j = 0; j < 3; j++) for (int i = 0; i < 8; i++) v = v << 1 | ((b[j] >> i) & 1u); return v; }
void dstar_rx_init(struct dstar_rx *d, dstar_cb cb, void *user) { memset(d, 0, sizeof *d); d->pi = 1.0f; d->cb = cb; d->user = user; }
int dstar_rx_dcd(const struct dstar_rx *d) { return d->st != 0 || (d->dcd_s && d->samples - d->dcd_s < 6000u); }
static float fabsf_(float x) { return x < 0 ? -x : x; }
static float atan2f_(float y, float x)
{
    float ax = fabsf_(x), ay = fabsf_(y), mn = ax < ay ? ax : ay, mx = ax < ay ? ay : ax, a, s, r;
    if (mx <= 0.0f) return 0.0f;
    a = mn / mx; s = a * a;
    r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0) r = 3.14159274f - r;
    return y < 0 ? -r : r;
}
static void slow_byte3(struct dstar_rx *d, const uint8_t s[3])
{
    for (int i = 0; i < 3; i++) d->sd[d->half * 3 + i] = (uint8_t)(s[i] ^ scr3[i]);
    if (!d->half) { d->half = 1; return; }
    d->half = 0;
    {
        uint8_t t = d->sd[0] & 0xF0u, n = d->sd[0] & 0x0Fu;
        if (t == 0x30) {
            for (int i = 0; i < n && i < 5; i++) {
                char c = (char)d->sd[1 + i];
                if (c == '\r' || c == '\n') { if (d->ngps > 0) { d->gps[d->ngps] = 0; if (d->cb) d->cb(d->user, DSTAR_EV_GPS, (const uint8_t *)d->gps, d->ngps); } d->ngps = 0; }
                else if (d->ngps < (int)sizeof d->gps - 1) d->gps[d->ngps++] = c;
            }
        } else if (t == 0x40 && n < 4) {
            memcpy(d->txt + 5 * n, d->sd + 1, 5); d->txt_mask |= (uint8_t)(1u << n);
            if (d->txt_mask == 15) { d->txt[20] = 0; d->txt_mask = 0x10; if (d->cb) d->cb(d->user, DSTAR_EV_TEXT, (const uint8_t *)d->txt, 20); }
        }
    }
}
static void rx_bit(struct dstar_rx *d, int b)
{
    static uint32_t ds24, end32;
    if (!ds24) { ds24 = pat24(dsync); end32 = 0; for (int j = 2; j < 6; j++) for (int i = 0; i < 8; i++) end32 = end32 << 1 | ((endp[j] >> i) & 1u); }
    d->sr = d->sr << 1 | (uint32_t)b;
    if (d->st == 0) {
        if ((d->sr & 0x7FFFu) == FSYNC && (d->sr >> 15 & 0xFFu) == 0xAAu) { d->st = 1; d->nb = 0; d->dcd_s = d->samples | 1u; }   /* after bit sync 1010.. */
        return;
    }
    if (d->st == 1) {
        d->hb[d->nb++] = (uint8_t)b;
        if (d->nb == DSTAR_HDR_BITS) {
            uint8_t h[DSTAR_HDR_BYTES];
            if (dstar_hdr_decode(d->hb, h) == 0) { d->headers++; if (d->cb) d->cb(d->user, DSTAR_EV_HEADER, h, DSTAR_HDR_BYTES); }
            else d->hdr_bad++;
            d->st = 2; d->fbits = 0; d->frame = 0; d->half = 0; d->ngps = 0; d->txt_mask = 0; d->lost_sync = 0;
        }
        return;
    }
    /* frames */
    if ((d->sr & 0xFFFFFFFFu) == end32) { d->ends++; d->st = 0; if (d->cb) d->cb(d->user, DSTAR_EV_END, 0, 0); return; }
    d->fb[d->fbits++] = (uint8_t)b;
    if ((d->sr & 0xFFFFFFu) == ds24 && d->fbits >= 24) {    /* the data sync ends a frame: frame 0 of a superframe */
        d->syncs++; d->fbits = 0; d->frame = 1; d->half = 0; d->lost_sync = 0; d->dcd_s = d->samples | 1u;
        return;
    }
    if (d->fbits == 96) {
        uint8_t s3[3] = { 0, 0, 0 };
        for (int i = 0; i < 24; i++) s3[i >> 3] |= (uint8_t)(d->fb[72 + i] << (i & 7));
        d->fbits = 0; d->frames++;
        if (d->frame % 21 == 0) { if (++d->lost_sync > 3) d->st = 0; }
        else slow_byte3(d, s3);
        d->frame++;
    }
}
void dstar_rx_iq(struct dstar_rx *d, const int32_t *iq, int n)
{
    const uint32_t step = 1717986918u;                      /* 2^32 x 4800 / 12000 */
    for (int k = 0; k < n; k++) {
        float i = (float)iq[2 * k] * 4.656613e-10f, q = (float)iq[2 * k + 1] * 4.656613e-10f;
        float re = i * d->pi + q * d->pq, im = q * d->pi - i * d->pq, x, v;
        int32_t prev = d->pll;
        x = atan2f_(im, re) * 12000.0f / 6.28318531f;
        d->pi = i; d->pq = q;
        d->dc += 0.002f * (x - d->dc);                      /* the carrier offset */
        v = x - d->dc;
        d->pll = (int32_t)((uint32_t)d->pll + step);
        if ((v < 0) != (d->x1 < 0) && d->samples) {         /* a zero crossing: the bit edge, where the DPLL should read 0 */
            float tc = d->x1 / (d->x1 - v);                 /* 0..1 within the last sample interval */
            int32_t pc = (int32_t)((uint32_t)d->pll - (uint32_t)((1.0f - tc) * (float)step));
            d->pll -= (int32_t)((float)pc * 0.25f);
        }
        if (prev > 0 && d->pll < 0) {                       /* mid-bit (the wrap): value interpolated to the instant */
            float t = (float)(uint32_t)((uint32_t)d->pll - 0x80000000u) / (float)step, vm = v - (v - d->x1) * t;
            rx_bit(d, vm < 0);
        }
        d->x1 = v;
        d->samples++;
    }
}
