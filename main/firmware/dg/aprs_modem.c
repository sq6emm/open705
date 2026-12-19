/* open705 product firmware - APRS modem: AX.25 UI frame codec, HDLC, Bell 202 AFSK 1200 (docs/APRS.md 3). GPL-3.
 *
 * Receive (afsk_rx_*): IQ pairs of the IF-DSP stream (12 kS/s complex, centre = the dial = the FM carrier) -> FM discriminator
 * (angle of z[n] z*[n-1], Hz) -> DC blocker -> two quadrature correlators over one bit (10 samples) at 1200 Hz (mark) and 2200 Hz
 * (space) -> decision (|mark|^2 - |space|^2) / (|mark|^2 + |space|^2) -> clock recovery (a 32-bit DPLL at 1200 bit/s, nudged towards
 * every decision transition) -> NRZI -> HDLC (flags, bit unstuffing, abort) -> FCS (CRC-16 X.25) -> the frame callback.
 * The decision is normalised, so the receiver does not care about the deviation (1.5 .. 4.5 kHz work) nor about the tone twist of a
 * pre-emphasised transmitter within about +-6 dB.
 * Transmit (hdlc_bits, afsk_tx_*): frame + FCS -> HDLC with bit stuffing and flags -> NRZI tones -> the instantaneous frequency of the
 * FM signal (int16 Hz at 48 kS/s, phase-continuous AFSK, flat deviation `dev`) for the RT-core's transmit stream (O705_TXA_FMT_FMFREQ).
 * Written for open705 from the public AX.25 2.2 / Bell 202 descriptions (no code copied). No libc beyond memcpy / memset. */
#include <stdint.h>
#include <string.h>
#include "aprs.h"

/* ------------------------------------------------------------------ small maths (no libm) */
static float fabsf_(float x) { return x < 0 ? -x : x; }
static float atan2f_(float y, float x)                     /* |error| < 0.0002 rad */
{
    float ax = fabsf_(x), ay = fabsf_(y), mn = ax < ay ? ax : ay, mx = ax < ay ? ay : ax, a, s, r;
    if (mx <= 0.0f) return 0.0f;
    a = mn / mx; s = a * a;
    r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0) r = 3.14159274f - r;
    return y < 0 ? -r : r;
}
static float sin_turn(float t)                              /* sin(2 pi t), any t (Taylor on the reduced argument, for tables) */
{
    float x, x2;
    t -= (float)(int)t; if (t < 0) t += 1.0f;
    if (t > 0.5f) return -sin_turn(t - 0.5f);
    if (t > 0.25f) t = 0.5f - t;
    x = t * 6.28318531f; x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}

/* ------------------------------------------------------------------ CRC, addresses */
uint16_t ax25_crc(const uint8_t *p, int n)
{
    uint16_t c = 0xFFFFu;
    for (int i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c & 1u) ? (uint16_t)((c >> 1) ^ 0x8408u) : (uint16_t)(c >> 1);
    }
    return (uint16_t)~c;
}
static int addr_dec(const uint8_t *a, char *o, uint8_t *hbit)      /* 7 bytes -> "CALL-SSID"; returns the extension bit */
{
    int n = 0, ssid = (a[6] >> 1) & 15;
    for (int i = 0; i < 6; i++) { char c = (char)(a[i] >> 1); if (c != ' ') o[n++] = c; }
    if (ssid) { o[n++] = '-'; if (ssid >= 10) o[n++] = '1'; o[n++] = (char)('0' + ssid % 10); }
    o[n] = 0;
    if (hbit) *hbit = (uint8_t)(a[6] >> 7);
    return a[6] & 1;
}
static int addr_ok(const char *c) { for (; *c; c++) if (!((*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-')) return 0; return 1; }
int ax25_decode(const uint8_t *f, int n, struct ax25_frame *o)
{
    int p = 14, last;
    memset(o, 0, sizeof *o);
    if (n < 16) return -1;
    addr_dec(f, o->dst, 0);
    last = addr_dec(f + 7, o->src, 0);
    if (!o->src[0] || !o->dst[0] || !addr_ok(o->src) || !addr_ok(o->dst)) return -2;
    while (!last) {
        if (p + 7 > n || o->ndigi >= APRS_MAXDIGI) return -3;
        last = addr_dec(f + p, o->digi[o->ndigi], &o->digi_h[o->ndigi]);
        o->ndigi++; p += 7;
    }
    if (p + 2 > n) return -4;
    o->ctrl = f[p]; o->pid = f[p + 1]; p += 2;
    if ((o->ctrl & 0xEFu) != 0x03u) return -5;              /* UI (P/F bit either way) */
    o->ninfo = (uint16_t)(n - p > 256 ? 256 : n - p);
    memcpy(o->info, f + p, o->ninfo); o->info[o->ninfo] = 0;
    return 0;
}
int ax25_tnc2(const struct ax25_frame *a, char *o, int cap)
{
    int n = 0;
#define PUT(s) for (const char *q_ = (s); *q_ && n < cap - 1; q_++) o[n++] = *q_
    if (cap <= 0) return 0;
    PUT(a->src); PUT(">"); PUT(a->dst);
    for (int i = 0; i < a->ndigi; i++) {
        int star = a->digi_h[i] && (i + 1 == a->ndigi || !a->digi_h[i + 1]);
        PUT(","); PUT(a->digi[i]); if (star) PUT("*");
    }
    PUT(":");
    for (int i = 0; i < a->ninfo && n < cap - 1; i++) { char c = a->info[i]; o[n++] = (c >= 0x20 && c < 0x7F) ? c : '.'; }
#undef PUT
    o[n] = 0;
    return n;
}
static int addr_enc(const char *c, uint8_t *o, int last, int cmd)
{
    int i = 0, ssid = 0;
    for (; i < 6 && c[i] && c[i] != '-'; i++) { char ch = c[i]; if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32); if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9'))) return -1; o[i] = (uint8_t)(ch << 1); }
    if (!i) return -1;
    if (c[i] && c[i] != '-') return -1;
    for (int k = i; k < 6; k++) o[k] = ' ' << 1;
    if (c[i] == '-') {
        const char *s = c + i + 1;
        if (!*s) return -1;
        for (; *s; s++) { if (*s < '0' || *s > '9') return -1; ssid = ssid * 10 + (*s - '0'); }
        if (ssid > 15) return -1;
    }
    o[6] = (uint8_t)(0x60u | (unsigned)ssid << 1 | (last ? 1u : 0u) | (cmd ? 0x80u : 0u));
    return 0;
}
int ax25_encode(const char *src, const char *dst, const char *path, const char *info, uint8_t *out, int cap)
{
    char d[APRS_MAXDIGI][10]; int nd = 0, n = 0, L = (int)strlen(info);
    if (path) {
        const char *p = path;
        while (*p && nd < APRS_MAXDIGI) {
            int k = 0;
            while (*p && *p != ',') { if (k < 9) d[nd][k++] = *p; p++; }
            d[nd][k] = 0;
            if (k) nd++;
            if (*p == ',') p++;
        }
    }
    if (cap < 14 + 7 * nd + 2 + L || L > 256) return -1;
    if (addr_enc(dst, out, 0, 1) || addr_enc(src, out + 7, nd == 0, 0)) return -1;
    n = 14;
    for (int i = 0; i < nd; i++, n += 7) if (addr_enc(d[i], out + n, i == nd - 1, 0)) return -1;
    out[n++] = 0x03; out[n++] = 0xF0;
    memcpy(out + n, info, (size_t)L);
    return n + L;
}

/* ------------------------------------------------------------------ HDLC transmit bits */
int hdlc_bits(const uint8_t *frame, int n, int flags_pre, int flags_post, uint8_t *bits, int cap)
{
    uint8_t tone = 1; int k = 0, ones = 0;
    uint16_t fcs = ax25_crc(frame, n);
#define RAW(b) do { if (k >= cap) return 0; if (!(b)) tone ^= 1u; bits[k++] = tone; } while (0)
    for (int f = 0; f < flags_pre; f++) for (int i = 0; i < 8; i++) RAW((0x7E >> i) & 1);
    for (int j = 0; j < n + 2; j++) {
        uint8_t v = j < n ? frame[j] : j == n ? (uint8_t)fcs : (uint8_t)(fcs >> 8);
        for (int i = 0; i < 8; i++) {
            int b = (v >> i) & 1;
            RAW(b);
            if (b) { if (++ones == 5) { RAW(0); ones = 0; } } else ones = 0;
        }
    }
    for (int f = 0; f < flags_post; f++) for (int i = 0; i < 8; i++) RAW((0x7E >> i) & 1);
#undef RAW
    return k;
}

/* ------------------------------------------------------------------ AFSK transmit (instantaneous frequency, 48 kS/s) */
static int16_t sintab[257];                                 /* a quarter-wave .. full wave: 256 steps a turn, Q15 */
static void sintab_init(void) { if (sintab[64]) return; for (int i = 0; i <= 256; i++) sintab[i] = (int16_t)(32767.0f * sin_turn((float)i / 256.0f) + (i < 128 ? 0.5f : -0.5f)); }
static int32_t sin_q15(uint32_t ph) { uint32_t i = ph >> 24, f = (ph >> 16) & 0xFFu; return sintab[i] + (((int32_t)sintab[i + 1] - sintab[i]) * (int32_t)f >> 8); }
int afsk_tx_samples(int nbits) { return nbits * 40; }
void afsk_tx_init(struct afsk_tx *t, const uint8_t *bits, int nbits, int dev_hz)
{
    sintab_init();
    t->bits = bits; t->nbits = nbits; t->bi = 0; t->si = 0; t->ph = 0; t->dev = (int16_t)dev_hz;
}
int afsk_tx_run(struct afsk_tx *t, int16_t *out, int n)
{
    static const uint32_t st_m = 107374182u, st_s = 196852834u;    /* 1200 / 2200 Hz x 2^32 / 48000 */
    int k = 0;
    while (k < n && t->bi < t->nbits) {
        t->ph += t->bits[t->bi] ? st_m : st_s;
        out[k++] = (int16_t)(sin_q15(t->ph) * t->dev / 32767);
        if (++t->si == 40) { t->si = 0; t->bi++; }
    }
    return k;
}

/* ------------------------------------------------------------------ AFSK receive */
#define NW 10                                               /* correlator window: one bit at 12 kS/s */
static float lo_m[2][60], lo_s[2][60];                      /* LO tables (cos, sin) over 60 samples (1200 Hz: 6 turns, 2200 Hz: 11) */
static void lo_init(void)
{
    if (lo_m[0][0] != 0.0f) return;
    for (int i = 0; i < 60; i++) {
        lo_m[0][i] = sin_turn((float)i * 0.1f + 0.25f);  lo_m[1][i] = sin_turn((float)i * 0.1f);
        lo_s[0][i] = sin_turn((float)i * 11.0f / 60.0f + 0.25f); lo_s[1][i] = sin_turn((float)i * 11.0f / 60.0f);
    }
}
void afsk_rx_init(struct afsk_rx *d, aprs_frame_cb cb, void *user)
{
    memset(d, 0, sizeof *d);
    lo_init();
    d->pi = 1.0f; d->cb = cb; d->user = user;
}
int afsk_rx_dcd(const struct afsk_rx *d) { return d->dcd_ms && d->samples / 12u - d->dcd_ms < 500u; }
static void hdlc_bit(struct afsk_rx *d, int b)
{
    d->pat = (uint8_t)((d->pat >> 1) | (b << 7));
    if (d->pat == 0x7E) {
        if (d->in_frame && d->nbits >= 7) {
            int nb = d->nbits - 7, n = nb / 8;
            if (!(nb & 7) && n >= 17) {
                uint16_t c = ax25_crc(d->buf, n - 2);
                if ((uint16_t)(d->buf[n - 2] | d->buf[n - 1] << 8) == c) { d->frames++; if (d->cb) d->cb(d->user, d->buf, n - 2); }
                else d->crc_bad++;
            }
        }
        d->in_frame = 1; d->nbits = 0; d->ones = 0; d->flags++; d->dcd_ms = d->samples / 12u | 1u;
        return;
    }
    if (b) {
        if (++d->ones >= 7) { if (d->in_frame) d->aborts++; d->in_frame = 0; return; }
    } else {
        if (d->ones == 5) { d->ones = 0; return; }          /* a stuffed zero */
        d->ones = 0;
    }
    if (!d->in_frame) return;
    if (d->nbits >= (APRS_MAXFRAME + 2) * 8 + 7) { d->in_frame = 0; return; }
    if (!(d->nbits & 7)) d->buf[d->nbits >> 3] = 0;
    d->buf[d->nbits >> 3] |= (uint8_t)(b << (d->nbits & 7));
    d->nbits++;
}
void afsk_rx_audio(struct afsk_rx *d, const float *hz, int n)
{
    const int32_t step = 429496730;                         /* 2^32 x 1200 / 12000 */
    for (int k = 0; k < n; k++) {
        float x = hz[k], y, dm, ds, dec;
        int r = d->ri, li = (int)(d->samples % 60u), s;
        /* DC blocker (the carrier offset): y = x - x' + 0.995 y' */
        y = x - d->hp_x + 0.995f * d->hp_y; d->hp_x = x; d->hp_y = y;
        {
            float p[4] = { y * lo_m[0][li], y * lo_m[1][li], y * lo_s[0][li], y * lo_s[1][li] };
            for (int c = 0; c < 4; c++) { d->sum[c] += p[c] - d->ring[c][r]; d->ring[c][r] = p[c]; }
        }
        d->ri = (r + 1) % NW;
        if (!d->ri) for (int c = 0; c < 4; c++) { float t = 0; for (int i = 0; i < NW; i++) t += d->ring[c][i]; d->sum[c] = t; }   /* (no drift) */
        dm = d->sum[0] * d->sum[0] + d->sum[1] * d->sum[1];
        ds = d->sum[2] * d->sum[2] + d->sum[3] * d->sum[3];
        dec = (dm - ds) / (dm + ds + 1e-3f);
        d->lp += 0.5f * (dec - d->lp);
        s = d->lp > 0 ? 1 : -1;
        {
            int32_t prev = d->pll;
            d->pll = (int32_t)((uint32_t)d->pll + (uint32_t)step);
            if (prev > 0 && d->pll < 0) {                   /* mid-bit: a sample */
                int bit = s > 0, raw = bit == d->last_bit;  /* NRZI: no change = 1 */
                d->last_bit = (uint8_t)bit;
                hdlc_bit(d, raw);
            }
            if (s != d->last_d) d->pll = (int32_t)((float)d->pll * (d->in_frame ? 0.75f : 0.5f));   /* a transition: towards the bit edge */
            d->last_d = s;
        }
        d->samples++;
    }
}
void afsk_rx_iq(struct afsk_rx *d, const int32_t *iq, int n)
{
    float out[64];
    while (n > 0) {
        int m = n > 64 ? 64 : n;
        for (int k = 0; k < m; k++) {
            float i = (float)iq[2 * k] * 4.656613e-10f, q = (float)iq[2 * k + 1] * 4.656613e-10f;
            float re = i * d->pi + q * d->pq, im = q * d->pi - i * d->pq;
            out[k] = atan2f_(im, re) * (float)APRS_FS / 6.28318531f;
            d->pi = i; d->pq = q;
        }
        afsk_rx_audio(d, out, m);
        iq += 2 * m; n -= m;
    }
}
