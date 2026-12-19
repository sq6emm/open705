/* open705 product firmware - Olivia and Contestia receiver (dg_dec.h), compatible with fldigi 4.2.13. GPL-3.
 *
 * Signal (fldigi src/include/jalocha/pj_mfsk.h, Pawel Jalocha SP9VRC's MFSK, GPL-3 - the encoder / decoder rules below are
 * ported from it): 2^bps tones (bps 3..5 here) spaced B / 2^bps Hz, one tone per symbol, symbol period T = 2^bps * 8000 / B
 * samples, each symbol a (1 - cos) shaped tone of 2T overlapping the next; tone = Gray(symbol). A block of SPB symbols
 * (Olivia: 64, 7-bit characters; Contestia: 32, 6-bit characters) carries bps characters: character c of the block is a
 * Walsh-Hadamard codeword (IFHT of a +-1 at position c mod SPB), scrambled by a fixed code (Olivia 0xE257E6D0291574EC from bit
 * 13 * c, Contestia 0xEDB88320 from bit 5 * c) and spread over bit (c + t) mod bps of symbol t (the rotation). The centre
 * frequency is the middle of the band (fldigi: first tone = centre - B / 2 + spacing / 2).
 *
 * Receiver (own structure): a Hann-windowed FFT of 2T every T / 4 (4 timing phases), bins = half a tone spacing (frequency
 * hypotheses every spacing / 2 over centre +- DEC_OLIVIA_SEARCH Hz); per phase and frequency the soft bits of each symbol
 * (fldigi's SoftDecode: energy^2 weighted, Gray decoded) into a ring of SPB symbols; at every new symbol the block ending there
 * is decoded (FHT per character, fldigi's DecodeCharacter) and scored (sum |peak| / sqrt(noise), fldigi's S/N). Acquisition:
 * the best score over half a block above ACQ = a block boundary; locked, the next block is taken one block later (+-1 phase,
 * +-2 frequency steps) above TRK; two misses = searching again. Submode sub & 7: 0 8/250, 1 16/500, 2 32/1000, 3 8/500,
 * 4 16/1000; sub & 0x10 = Contestia. */
#include <stdint.h>
#include <string.h>
#include "dg_dec.h"

#define NPH      4
#define CENTRE   1500.0f
#define ACQ      5.5f
#define TRK      3.8f

static const struct { uint8_t bps; uint16_t bw; } SUBS[5] = { { 3, 250 }, { 4, 500 }, { 5, 1000 }, { 3, 500 }, { 4, 1000 } };
static const uint64_t SCR_OLIVIA = 0xE257E6D0291574ECull, SCR_CONTESTIA = 0xEDB88320ull;

struct oliv {
    struct dec_io io;
    struct dd_text tx;
    int contestia, bps, ntones, spb, sl, t, hop, nh, b0, nb;    /* nb: bins used from b0 */
    float binhz, bw;
    uint64_t scr; int shift;
    uint32_t since, wp, hops;
    float *win, *tw, *fft, *in, *e;                 /* in: ring of sl samples; e: energies of the nb bins */
    float *soft;                                    /* [NPH][nh][spb][bps] */
    float *es, *en;                                 /* [NPH][nh][spb]: peak energy, mean of the others */
    uint32_t nsym[NPH];
    /* acquisition / lock */
    int locked, lock_h, misses;
    uint32_t next;                                  /* hop of the next block (locked) */
    struct cand { float q, snr; uint32_t hop; int h, valid; uint8_t ch[8]; } best, win_best;
    uint32_t blocks, chars;
};

static int sub_ok(int sub) { return sub >= 0 && (sub & ~0x17) == 0 && (sub & 7) < 5; }
static void layout(struct oliv *o, int sub)
{
    int s = sub & 7;
    o->contestia = (sub & 0x10) != 0;
    o->bps = SUBS[s].bps; o->ntones = 1 << o->bps; o->bw = SUBS[s].bw;
    o->spb = o->contestia ? 32 : 64;
    o->sl = 1 << (o->bps + 7 - (SUBS[s].bw == 250 ? 1 : SUBS[s].bw == 500 ? 2 : 3));
    o->t = o->sl / 2; o->hop = o->t / NPH;
    o->binhz = (float)DEC_FS / (float)o->sl;
    o->nh = (int)(2.0f * DEC_OLIVIA_SEARCH / o->binhz) + 1;
    {   float f0 = CENTRE - o->bw * 0.5f + o->binhz - DEC_OLIVIA_SEARCH;   /* spacing / 2 = one bin */
        o->b0 = (int)(f0 / o->binhz + 0.5f); }
    o->nb = o->nh + 2 * (o->ntones - 1);
    o->scr = o->contestia ? SCR_CONTESTIA : SCR_OLIVIA; o->shift = o->contestia ? 5 : 13;
}
#define AL(x) (((x) + 7u) & ~7u)
static uint32_t sizes(const struct oliv *o, uint32_t *off)
{
    uint32_t n = AL(sizeof(struct oliv)), k = 0;
    off[k++] = n; n += AL(4u * o->sl);                      /* win */
    off[k++] = n; n += AL(4u * o->sl);                      /* tw (sl / 2 complex) */
    off[k++] = n; n += AL(8u * o->sl);                      /* fft */
    off[k++] = n; n += AL(4u * o->sl);                      /* in */
    off[k++] = n; n += AL(4u * o->nb);                      /* e */
    off[k++] = n; n += AL(4u * NPH * o->nh * o->spb * o->bps);
    off[k++] = n; n += AL(4u * NPH * o->nh * o->spb);
    off[k++] = n; n += AL(4u * NPH * o->nh * o->spb);
    return n;
}
uint32_t olivia_bytes(int sub)
{
    struct oliv o; uint32_t off[8];
    if (!sub_ok(sub)) return 0;
    memset(&o, 0, sizeof o); layout(&o, sub);
    return sizes(&o, off);
}
int olivia_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io)
{
    struct oliv *o = (struct oliv *)mem; uint32_t off[8], need; uint8_t *b = (uint8_t *)mem;
    if (!sub_ok(sub)) return -1;
    memset(o, 0, sizeof *o); layout(o, sub);
    need = sizes(o, off);
    if (bytes < need) return -2;
    memset(b + off[0], 0, need - off[0]);
    o->win = (float *)(b + off[0]); o->tw = (float *)(b + off[1]); o->fft = (float *)(b + off[2]); o->in = (float *)(b + off[3]);
    o->e = (float *)(b + off[4]); o->soft = (float *)(b + off[5]); o->es = (float *)(b + off[6]); o->en = (float *)(b + off[7]);
    for (int i = 0; i < o->sl; i++) o->win[i] = (1.0f - dd_cosf(2.0f * DEC_PI * (float)i / (float)o->sl)) * (1.0f / 32768.0f);
    dd_fft_tw(o->tw, o->sl);
    o->io = *io;
    dd_text_init(&o->tx, (uint32_t)(o->spb * o->t) * 5u / 2u);
    return 0;
}

/* fldigi pj_fht.h FHT (the forward transform the decoder uses) */
static void fht(float *d, int n)
{
    for (int st = 1; st < n; st *= 2)
        for (int p = 0; p < n; p += 2 * st)
            for (int q = p; q - p < st; q++) { float a = d[q], c = d[q + st]; d[q] = c + a; d[q + st] = c - a; }
}

/* decode the block of phase ph, frequency h ending with the newest symbol: score, characters */
static float decode_block(struct oliv *o, int ph, int h, uint8_t *chs)
{
    float buf[64], sig = 0, noi = 0;
    int spb = o->spb, bps = o->bps, w = (int)(o->nsym[ph] % (uint32_t)spb);   /* oldest symbol */
    const float *s = o->soft + ((size_t)(ph * o->nh + h) * spb) * bps;
    for (int c = 0; c < bps; c++) {
        int cb = (c * o->shift) & (spb - 1), rot = c, peakpos = 0;
        float peak = 0, sq = 0;
        for (int t = 0; t < spb; t++) {
            float v = s[((w + t) % spb) * bps + rot];
            if ((o->scr >> cb) & 1u) v = -v;
            buf[t] = v;
            cb = (cb + 1) & (spb - 1);
            if (++rot >= bps) rot -= bps;
        }
        fht(buf, spb);
        for (int t = 0; t < spb; t++) { float v = buf[t]; sq += v * v; if (dd_absf(v) > dd_absf(peak)) { peak = v; peakpos = t; } }
        {   int ch = peakpos + (peak < 0 ? spb : 0);
            if (o->contestia && ch > 0) ch = ch == 59 ? ' ' : ch == 60 ? '\r' : ch == 61 ? 8 : ch + 32;
            chs[c] = (uint8_t)ch; }
        sq -= peak * peak;
        noi += sq / (float)(spb - 1); sig += dd_absf(peak);
    }
    sig /= (float)bps; noi /= (float)bps;
    return noi > 1e-9f ? sig / dd_sqrtf(noi) : 0.0f;              /* (silence: no score) */
}

static float block_snr(const struct oliv *o, int ph, int h)
{
    const float *a = o->es + (size_t)(ph * o->nh + h) * o->spb, *b = o->en + (size_t)(ph * o->nh + h) * o->spb;
    float sa = 0, sb = 0, r;
    for (int t = 0; t < o->spb; t++) { sa += a[t]; sb += b[t]; }
    if (sb <= 0) return 30.0f;
    r = (sa - sb) / sb;                                     /* per bin of the Hann window: noise bandwidth 1.5 bins */
    if (r < 1e-3f) r = 1e-3f;
    return 10.0f * dd_log10f(r * 1.5f * o->binhz / 2500.0f);
}

static float centre_of(const struct oliv *o, int h) { return (float)(o->b0 + h) * o->binhz + (o->bw - 2.0f * o->binhz) * 0.5f; }

static void emit_block(struct oliv *o, const struct cand *c)
{
    o->blocks++;
    for (int i = 0; i < o->bps; i++) {
        int ch = c->ch[i];
        if (!ch) continue;
        o->chars++;
        dd_text_put(&o->tx, &o->io, ch, centre_of(o, c->h), c->snr, (int)(c->q * 10.0f));
    }
}

static void do_hop(struct oliv *o)
{
    int ph = (int)(o->hops % NPH), sl = o->sl;
    float *z = o->fft;
    for (int i = 0; i < sl; i++) { z[2 * i] = o->in[(o->wp + (uint32_t)i) % (uint32_t)sl] * o->win[i]; z[2 * i + 1] = 0; }
    dd_fft(z, sl, o->tw);
    for (int k = 0; k < o->nb; k++) { const float *p = z + 2 * (o->b0 + k); o->e[k] = p[0] * p[0] + p[1] * p[1]; }
    for (int h = 0; h < o->nh; h++) {
        int slot = (int)(o->nsym[ph] % (uint32_t)o->spb);
        float *sb = o->soft + ((size_t)(ph * o->nh + h) * o->spb + slot) * o->bps, tot = 0, emax = 0, esum = 0;
        for (int b = 0; b < o->bps; b++) sb[b] = 0;
        for (int k = 0; k < o->ntones; k++) {
            float e = o->e[h + 2 * k], e2 = e * e;
            uint32_t sym = dd_ungray((uint32_t)k);
            tot += e2; esum += e; if (e > emax) emax = e;
            for (int b = 0; b < o->bps; b++) sb[b] += (sym >> b) & 1u ? -e2 : e2;
        }
        if (tot > 0) for (int b = 0; b < o->bps; b++) sb[b] /= tot;
        o->es[(size_t)(ph * o->nh + h) * o->spb + slot] = emax;
        o->en[(size_t)(ph * o->nh + h) * o->spb + slot] = (esum - emax) / (float)(o->ntones - 1);
    }
    o->nsym[ph]++;
    if (o->nsym[ph] >= (uint32_t)o->spb) {
        int hl = 0, hh = o->nh - 1;
        int inwin = o->locked && o->hops + 1u >= o->next && o->hops <= o->next + 1u;
        if (o->locked) { hl = o->lock_h - 2 < 0 ? 0 : o->lock_h - 2; hh = o->lock_h + 2 > o->nh - 1 ? o->nh - 1 : o->lock_h + 2; }
        if (!o->locked || inwin)
            for (int h = hl; h <= hh; h++) {
                uint8_t ch[8];
                float q = decode_block(o, ph, h, ch);
                struct cand *c = o->locked ? &o->win_best : &o->best;
                if (!c->valid || q > c->q) {
                    c->valid = 1; c->q = q; c->hop = o->hops; c->h = h; memcpy(c->ch, ch, sizeof ch);
                    c->snr = block_snr(o, ph, h);
                }
            }
        if (o->locked && o->hops == o->next + 1u) {
            if (o->win_best.valid && o->win_best.q >= TRK) {
                emit_block(o, &o->win_best);
                o->next = o->win_best.hop + (uint32_t)(o->spb * NPH); o->lock_h = o->win_best.h; o->misses = 0;
            } else if (++o->misses >= 2) { o->locked = 0; dd_text_flush(&o->tx, &o->io); }
            else o->next += (uint32_t)(o->spb * NPH);
            o->win_best.valid = 0;
        } else if (!o->locked && o->best.valid && o->hops - o->best.hop >= (uint32_t)(o->spb * NPH / 2)) {
            if (o->best.q >= ACQ) {
                emit_block(o, &o->best);
                o->locked = 1; o->lock_h = o->best.h; o->misses = 0; o->next = o->best.hop + (uint32_t)(o->spb * NPH);
                o->win_best.valid = 0;
            }
            o->best.valid = 0;
        }
    }
    o->hops++;
}

void olivia_audio(void *st, const int16_t *x, uint32_t n)
{
    struct oliv *o = (struct oliv *)st;
    for (uint32_t i = 0; i < n; i++) {
        o->in[o->wp] = (float)x[i];
        o->wp = (o->wp + 1u) % (uint32_t)o->sl;
        if (++o->since >= (uint32_t)o->hop) { o->since = 0; do_hop(o); }
    }
    dd_text_tick(&o->tx, &o->io, n);
}
