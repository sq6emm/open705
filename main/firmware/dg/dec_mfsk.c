/* open705 product firmware - MFSK16 / MFSK32 receiver (dg_dec.h), compatible with fldigi 4.2.13 src/mfsk/mfsk.cxx. GPL-3.
 *
 * Signal (fldigi mfsk.cxx, mfskvaricode.cxx, interleave.cxx; GPL-3, the rules and the varicode table ported from there; the
 * IZ8BLY MFSK definition): 16 tones spaced 8000 / L Hz (L = 512 MFSK16 = 15.625 Bd, 256 MFSK32 = 31.25 Bd), rectangular
 * phase-continuous symbols, tone = fldigi grayencode(symbol) (which is the INVERSE Gray map: x ^ x>>1 ^ x>>2 ^ x>>3), lowest tone = centre - 7.5 spacings. Bits: IZ8BLY varicode (codes separated
 * by "00" - a "001" ends a character), convolutional code K = 7 r = 1/2 (polynomials 0x6D, 0x4F; the first output bit from
 * 0x6D), 4 coded bits a symbol (MSB first) through the IZ8BLY diagonal interleaver (4 x 4, depth 10).
 *
 * Receiver (own): an FFT of L every L / 4 (4 timing phases) on the input mixed by 0, 1/4, 1/2, 3/4 of a bin (frequency steps of a
 * quarter spacing over centre +- DEC_MFSK_SEARCH Hz). Per timing phase and frequency: the tone concentration (strongest tone /
 * all 16) averaged over ~12 symbols; the best hypothesis (hysteresis) feeds the one decoding chain: soft bits (fldigi
 * softdecode: +-|bin| summed by Gray decoded bit, / sum), the de-interleaver, a soft Viterbi decoder (64 states, 48-bit path
 * registers), the varicode. A timing change of one phase keeps the chain (the next symbol comes a quarter symbol earlier / later),
 * a change of two restarts it. Squelch: the concentration above SQL. sub 0 = MFSK16, 1 = MFSK32. */
#include <stdint.h>
#include <string.h>
#include "dg_dec.h"

#define NPH     8                       /* timing phases a symbol (1/16 symbol worst error) */
#define NSUB    2                       /* frequency steps a tone spacing */
#define CENTRE  1500.0f
#define SQL     1.3f                    /* squelch: the best band energy per bin / the noise floor (noise alone about 1.1) */
#define DEPTH   10
#define TB      48
#define HOLD    44u                     /* symbols the squelch must be open before characters come: the de-interleaver (30) + the path (12) hold older symbols */

/* fldigi mfskvaricode.cxx varidecode[]: the code of character c (MSB = the leading 1, the trailing "00" included) */
const uint16_t dd_mfsk_varicode[256] = {
    0x75C,0x760,0x768,0x76C,0x770,0x774,0x778,0x77C,0x0A8,0x780,0x7A0,0x7A8,0x7AC,0x0AC,0x7B0,0x7B4,0x7B8,0x7BC,0x7C0,0x7D0,
    0x7D4,0x7D8,0x7DC,0x7E0,0x7E8,0x7EC,0x7F0,0x7F4,0x7F8,0x7FC,0x800,0xA00,0x004,0x1C0,0x1FC,0x2D8,0x2A8,0x2A0,0x200,0x1BC,
    0x1F4,0x1F0,0x2B4,0x1E0,0x0A0,0x1D8,0x1D4,0x1E8,0x0E0,0x0F0,0x140,0x154,0x174,0x160,0x16C,0x1A0,0x180,0x1AC,0x1EC,0x1F8,
    0x2C0,0x1DC,0x2BC,0x1D0,0x280,0x0BC,0x100,0x0D4,0x0DC,0x0B8,0x0F8,0x150,0x158,0x0C0,0x1B4,0x17C,0x0F4,0x0E8,0x0FC,0x0D0,
    0x0EC,0x1B0,0x0D8,0x0B4,0x0B0,0x15C,0x1A8,0x168,0x170,0x178,0x1B8,0x2E8,0x2D0,0x2EC,0x2D4,0x2B0,0x2AC,0x014,0x060,0x038,
    0x034,0x008,0x050,0x058,0x030,0x018,0x080,0x070,0x02C,0x040,0x01C,0x010,0x054,0x078,0x020,0x028,0x00C,0x03C,0x06C,0x068,
    0x074,0x05C,0x07C,0x2DC,0x2B8,0x2E0,0x2F0,0xA80,0xAA0,0xAA8,0xAAC,0xAB0,0xAB4,0xAB8,0xABC,0xAC0,0xAD0,0xAD4,0xAD8,0xADC,
    0xAE0,0xAE8,0xAEC,0xAF0,0xAF4,0xAF8,0xAFC,0xB00,0xB40,0xB50,0xB54,0xB58,0xB5C,0xB60,0xB68,0xB6C,0xB70,0xB74,0xB78,0xB7C,
    0x2F4,0x2F8,0x2FC,0x300,0x340,0x350,0x354,0x358,0x35C,0x360,0x368,0x36C,0x370,0x374,0x378,0x37C,0x380,0x3A0,0x3A8,0x3AC,
    0x3B0,0x3B4,0x3B8,0x3BC,0x3C0,0x3D0,0x3D4,0x3D8,0x3DC,0x3E0,0x3E8,0x3EC,0x3F0,0x3F4,0x3F8,0x3FC,0x400,0x500,0x540,0x550,
    0x554,0x558,0x55C,0x560,0x568,0x56C,0x570,0x574,0x578,0x57C,0x580,0x5A0,0x5A8,0x5AC,0x5B0,0x5B4,0x5B8,0x5BC,0x5C0,0x5D0,
    0x5D4,0x5D8,0x5DC,0x5E0,0x5E8,0x5EC,0x5F0,0x5F4,0x5F8,0x5FC,0x600,0x680,0x6A0,0x6A8,0x6AC,0x6B0,0x6B4,0x6B8,0x6BC,0x6C0,
    0x6D0,0x6D4,0x6D8,0x6DC,0x6E0,0x6E8,0x6EC,0x6F0,0x6F4,0x6F8,0x6FC,0x700,0x740,0x750,0x754,0x758
};

#define MAXNB 96
#define MAXW  240
struct mfsk {
    struct dec_io io;
    struct dd_text tx;
    int l, hop, nk, k0;                 /* nk whole-bin frequency positions from bin k0; hypotheses nk * NSUB */
    float binhz;
    uint32_t since, wp, hops;
    float *in, *tw, *z, *mixr, *mixi;   /* in: ring of l samples; mix tables [NSUB][l] */
    float *met;                         /* [NPH][nk * NSUB] concentration average */
    float *mag;                         /* [NPH][nk * NSUB][16] the newest symbol's magnitudes */
    int cur_p, cur_f, have;             /* the hypothesis feeding the chain */
    uint32_t last_sym_hop;
    /* chain */
    float il[DEPTH][4][4];
    float pair[2]; int npair;
    float pm[64], pm2[64];
    uint64_t path[64], path2[64];
    uint32_t nbits, datashreg, open_syms;          /* open_syms: symbols since the squelch opened */
    float snr_acc, cmet, vq, contrast;
    float eavg[NSUB][MAXNB], band[NSUB * MAXNB], wavg[MAXW];
    int kw0, nw;
    uint32_t chars;
};

static int parity(uint32_t x) { x ^= x >> 16; x ^= x >> 8; x ^= x >> 4; x ^= x >> 2; x ^= x >> 1; return (int)(x & 1u); }
#define AL(x) (((x) + 7u) & ~7u)
static void layout(struct mfsk *m, int sub)
{
    m->l = sub ? 256 : 512; m->hop = m->l / NPH; m->binhz = (float)DEC_FS / (float)m->l;
    m->k0 = (int)((CENTRE - 7.5f * m->binhz - DEC_MFSK_SEARCH) / m->binhz);
    m->nk = (int)(2.0f * DEC_MFSK_SEARCH / m->binhz) + 2;
    if (m->nk + 15 > MAXNB) m->nk = MAXNB - 15;
    m->kw0 = (int)(250.0f / m->binhz); m->nw = (int)(3500.0f / m->binhz);
    if (m->nw > MAXW) m->nw = MAXW;
}
static uint32_t sizes(const struct mfsk *m, uint32_t *off)
{
    uint32_t n = AL(sizeof(struct mfsk)), k = 0, nh = (uint32_t)(m->nk * NSUB);
    off[k++] = n; n += AL(4u * m->l);
    off[k++] = n; n += AL(4u * m->l);
    off[k++] = n; n += AL(8u * m->l);
    off[k++] = n; n += AL(4u * NSUB * m->l);
    off[k++] = n; n += AL(4u * NSUB * m->l);
    off[k++] = n; n += AL(4u * NPH * nh);
    off[k++] = n; n += AL(4u * NPH * nh * 16u);
    return n;
}
uint32_t mfsk_bytes(int sub) { struct mfsk m; uint32_t off[8]; if (sub < 0 || sub > 1) return 0; memset(&m, 0, sizeof m); layout(&m, sub); return sizes(&m, off); }

static void chain_reset(struct mfsk *m)
{
    memset(m->il, 0, sizeof m->il);
    for (int s = 0; s < 64; s++) { m->pm[s] = s ? -1e9f : 0; m->path[s] = 0; }
    m->npair = 0; m->nbits = 0; m->datashreg = 1;
}
int mfsk_init(void *mem, uint32_t bytes, int sub, const struct dec_io *io)
{
    struct mfsk *m = (struct mfsk *)mem; uint32_t off[8], need; uint8_t *b = (uint8_t *)mem;
    if (sub < 0 || sub > 1) return -1;
    memset(m, 0, sizeof *m); layout(m, sub);
    need = sizes(m, off);
    if (bytes < need) return -2;
    memset(b + off[0], 0, need - off[0]);
    m->in = (float *)(b + off[0]); m->tw = (float *)(b + off[1]); m->z = (float *)(b + off[2]);
    m->mixr = (float *)(b + off[3]); m->mixi = (float *)(b + off[4]); m->met = (float *)(b + off[5]); m->mag = (float *)(b + off[6]);
    dd_fft_tw(m->tw, m->l);
    for (int s = 0; s < NSUB; s++)
        for (int i = 0; i < m->l; i++) {                    /* e^{-j 2 pi (s / NSUB) i / l}: the spectrum moved down by s / NSUB bin */
            float a = -2.0f * DEC_PI * (float)s * (float)i / (float)(NSUB * m->l);
            m->mixr[s * m->l + i] = dd_cosf(a) / 32768.0f; m->mixi[s * m->l + i] = dd_sinf(a) / 32768.0f;
        }
    m->io = *io;
    dd_text_init(&m->tx, (uint32_t)DEC_FS * 3u);
    chain_reset(m);
    return 0;
}

static void recvbit(struct mfsk *m, int bit, float freq)
{
    m->datashreg = (m->datashreg << 1) | (uint32_t)(bit != 0);
    if ((m->datashreg & 7u) == 1u) {
        uint32_t code = m->datashreg >> 1;
        int c = -1;
        for (int i = 0; i < 256; i++) if (dd_mfsk_varicode[i] == code) { c = i; break; }
        if (c > 0 && m->open_syms >= HOLD) { m->chars++; dd_text_put(&m->tx, &m->io, c, freq, m->snr_acc, (int)(m->contrast * 100.0f)); }
        m->datashreg = 1;
    }
    if (m->datashreg > 0x10000u) m->datashreg = 0;          /* (a long run of zeros: keep shifting zeros, no false start) */
}

static void viterbi(struct mfsk *m, float s0, float s1, float freq)
{
    /* state = the last 6 input bits; input b: register r = (state << 1) | b, outputs parity(r & 0x6D), parity(r & 0x4F) */
    float best = -1e30f; int bs = 0;
    for (int ns = 0; ns < 64; ns++) m->pm2[ns] = -1e30f;
    for (int st = 0; st < 64; st++) {
        float p = m->pm[st];
        for (int b = 0; b < 2; b++) {
            uint32_t r = ((uint32_t)st << 1) | (uint32_t)b;
            int ns = (int)(r & 63u);
            float v = p + (parity(r & 0x6Du) ? s0 : -s0) + (parity(r & 0x4Fu) ? s1 : -s1);
            if (v > m->pm2[ns]) { m->pm2[ns] = v; m->path2[ns] = (m->path[st] << 1) | (uint64_t)b; }
        }
    }
    for (int s = 0; s < 64; s++) if (m->pm2[s] > best) { best = m->pm2[s]; bs = s; }
    for (int s = 0; s < 64; s++) { m->pm[s] = m->pm2[s] - best; m->path[s] = m->path2[s]; }
    {   float mg = dd_absf(s0) + dd_absf(s1);              /* (the previous best was 0: best = this step's gain) */
        if (mg > 1e-6f) m->vq += (best / mg - m->vq) * (1.0f / 32.0f); }
    m->nbits++;
    if (m->nbits > TB) recvbit(m, (int)((m->path[bs] >> TB) & 1u), freq);
}

/* one symbol's 4 soft bits (MSB first, + = 1) through the de-interleaver (fldigi INTERLEAVE_REV) and the decoder */
static void chain_symbol(struct mfsk *m, const float *mag16, float freq)
{
    float b[4] = { 0, 0, 0, 0 }, sum = 0;
    for (int i = 0; i < 16; i++) sum += mag16[i];
    if (sum < 1e-12f) sum = 1e-12f;
    for (int i = 0; i < 16; i++) {
        uint32_t j = dd_gray((uint32_t)i);                  /* (fldigi: graydecode(x) = x ^ x >> 1; its grayencode is the inverse) */
        for (int k = 0; k < 4; k++) b[k] += (j & (1u << (3 - k))) ? mag16[i] : -mag16[i];
    }
    for (int k = 0; k < 4; k++) b[k] /= sum;
    for (int d = 0; d < DEPTH; d++) {
        for (int i = 0; i < 4; i++) { for (int j = 0; j < 3; j++) m->il[d][i][j] = m->il[d][i][j + 1]; m->il[d][i][3] = b[i]; }
        for (int i = 0; i < 4; i++) b[i] = m->il[d][i][i];
    }
    for (int k = 0; k < 4; k++) {
        m->pair[m->npair++] = b[k];
        if (m->npair == 2) { m->npair = 0; viterbi(m, m->pair[0], m->pair[1], freq); }
    }
}

static void do_hop(struct mfsk *m)
{
    int ph = (int)(m->hops % NPH), l = m->l, nh = m->nk * NSUB, nb = m->nk + 15;
    float *met = m->met + ph * nh, *mag = m->mag + (size_t)ph * nh * 16;
    for (int s = 0; s < NSUB; s++) {
        float *z = m->z, a[MAXNB];
        const float *cr = m->mixr + s * l, *ci = m->mixi + s * l;
        for (int i = 0; i < l; i++) { float v = m->in[(m->wp + (uint32_t)i) % (uint32_t)l]; z[2 * i] = v * cr[i]; z[2 * i + 1] = v * ci[i]; }
        dd_fft(z, l, m->tw);
        for (int k = 0; k < nb; k++) {
            const float *p = z + 2 * (m->k0 + k);
            float e = p[0] * p[0] + p[1] * p[1];
            a[k] = dd_sqrtf(e);
            m->eavg[s][k] += (e - m->eavg[s][k]) * (1.0f / (64.0f * NPH));
        }
        for (int k = 0; k < m->nk; k++) {
            int h = k * NSUB + s;
            float mx = 0, sm = 0;
            for (int t = 0; t < 16; t++) { float v = a[k + t]; mag[h * 16 + t] = v; sm += v; if (v > mx) mx = v; }
            met[h] += ((sm > 0 ? mx / sm : 0) - met[h]) * (1.0f / 16.0f);
        }
        if (s == 0)                                         /* the wide noise floor: bins 250 .. 3750 Hz */
            for (int k = 0; k < m->nw; k++) {
                const float *p = z + 2 * (m->kw0 + k);
                m->wavg[k] += (p[0] * p[0] + p[1] * p[1] - m->wavg[k]) * (1.0f / (32.0f * NPH));
            }
    }
    /* the symbol of the hypothesis in use (before the hypothesis may change below: a change applies from the next hop on) */
    if (m->have && ph == m->cur_p && m->hops - m->last_sym_hop > (uint32_t)(NPH / 2)) {   /* (a phase step of one: NPH -+ 1 hops after the last) */
        float sa = 0, *mg = mag + m->cur_f * 16, mx = 0, freq;
        m->last_sym_hop = m->hops;
        for (int t = 0; t < 16; t++) { sa += mg[t] * mg[t]; if (mg[t] > mx) mx = mg[t]; }
        {   float noise = (sa - mx * mx) / 15.0f, r = noise > 0 ? (mx * mx - noise) / noise : 1000.0f;
            if (r < 1e-3f) r = 1e-3f;
            m->snr_acc += (10.0f * dd_log10f(r * m->binhz / 2500.0f) - m->snr_acc) * 0.1f; }
        freq = ((float)m->k0 + (float)(m->cur_f / NSUB) + (float)(m->cur_f % NSUB) / NSUB + 7.5f) * m->binhz;
        m->open_syms = m->contrast >= SQL ? m->open_syms + 1u : 0u;
        chain_symbol(m, mg, freq);
    }
    /* the hypothesis. Frequency: the 16-tone band holding the most of the long-term average energy, less 8 x its two edge bins (a
     * band shifted by whole tones holds fewer of the signal's tones and one at an edge; the tone concentration alone cannot tell
     * such shifts apart). contrast = that band's energy per bin / the noise floor (30th percentile of 250 .. 3750 Hz). Timing:
     * the phase with the best tone concentration at that frequency. Squelched (contrast below SQL): no hysteresis; open: another
     * frequency / phase must be 10 % better. */
    if (ph == NPH - 1) {
        int bf = 0, bp = 0; float bv = -1, cf, bm = -1, bs = -1e30f, nf;
        for (int h = 0; h < nh; h++) {
            const float *e = m->eavg[h % NSUB] + h / NSUB; float v = 0;
            int k = h / NSUB; float lo = k > 0 ? e[-1] : e[0], hi = k + 16 < nb ? e[16] : e[15], sc;
            for (int t = 0; t < 16; t++) v += e[t];
            sc = v - 8.0f * (lo + hi);
            m->band[h] = sc; if (v > bv) bv = v; if (sc > bs) { bs = sc; bf = h; }
        }
        {   float w[MAXW]; int n = m->nw, kk = n * 3 / 10, lo = 0, hi = n - 1;   /* quickselect */
            memcpy(w, m->wavg, sizeof(float) * (size_t)n);
            while (lo < hi) {
                float pv = w[(lo + hi) / 2]; int i = lo, j = hi;
                while (i <= j) { while (w[i] < pv) i++; while (w[j] > pv) j--; if (i <= j) { float t = w[i]; w[i] = w[j]; w[j] = t; i++; j--; } }
                if (kk <= j) hi = j; else if (kk >= i) lo = i; else break;
            }
            nf = w[kk]; }
        m->contrast = nf > 0 ? bv / 16.0f / nf : 0;
        if (!m->have || m->contrast < SQL || bs > m->band[m->cur_f] + 4.0f * nf) {   /* (open: 4 bins of noise better, ~3 sigma of the averages) */
            int d = bf / NSUB - m->cur_f / NSUB;
            if (dd_debug && bf != m->cur_f) dd_debug("mfsk hop %u freq %d -> %d contrast %.2f", (unsigned)m->hops, m->cur_f, bf, (double)m->contrast);
            if (d > 1 || d < -1) m->open_syms = 0;            /* (a new signal / frequency: its symbols first through the chain) */
            m->cur_f = bf;
        }
        cf = m->met[m->cur_p * nh + m->cur_f];
        for (int p = 0; p < NPH; p++) { float v = m->met[p * nh + m->cur_f]; if (v > bm) { bm = v; bp = p; } }
        if (!m->have || m->contrast < SQL || bm > cf * 1.1f) {
            int dp = (bp - m->cur_p + NPH) % NPH;
            if (m->have && m->contrast >= SQL && dp != 0) bp = (m->cur_p + (dp < NPH / 2 ? 1 : NPH - 1)) % NPH;   /* (open: one step at a time) */
            if (dd_debug && bp != m->cur_p) dd_debug("mfsk hop %u phase %d -> %d contrast %.2f", (unsigned)m->hops, m->cur_p, bp, (double)m->contrast);
            m->cur_p = bp;
        }
        m->have = 1;
        if (dd_debug && !((m->hops >> 2) % 64u)) dd_debug("mfsk hop %u band %.3g contrast %.2f vq %.2f p %d f %d", (unsigned)m->hops, (double)bv, (double)m->contrast, (double)m->vq, m->cur_p, m->cur_f);
    }
    m->hops++;
}

void mfsk_audio(void *st, const int16_t *x, uint32_t n)
{
    struct mfsk *m = (struct mfsk *)st;
    for (uint32_t i = 0; i < n; i++) {
        m->in[m->wp] = (float)x[i];
        m->wp = (m->wp + 1u) % (uint32_t)m->l;
        if (++m->since >= (uint32_t)m->hop) { m->since = 0; do_hop(m); }
    }
    dd_text_tick(&m->tx, &m->io, n);
}
