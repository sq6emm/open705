/* dvbs_fec.c - DVB-S (EN 300 421) channel coding blocks: RS(204,188), energy-dispersal sequence, convolutional
 * (de)interleaver I = 12 M = 17, the (171,133) code with its puncturing patterns, soft-decision Viterbi decoder.
 * Copyright (C) 2026 SQ6EMM and the open705 contributors.  GPL-3.0-or-later.  Own code, written from the standard.
 * Freestanding: no libc, no libm.  The Viterbi kernel uses NEON on the target and GCC vector code elsewhere; both
 * give identical results. */
#include "dvbs.h"

/* ------------------------------------------------------------------ GF(256), x^8 + x^4 + x^3 + x^2 + 1 */
static uint8_t gf_exp[512], gf_log[256], rs_gen[17], prbs_tab[DVBS_PRBS_LEN], tabs_ready;
static uint8_t vit_xy[64][2];
static uint8_t rs_syn[16][256];                         /* rs_syn[j][x] = x * alpha^j: the syndrome Horner step */
static uint8_t vit_mx[32] __attribute__((aligned(16))), vit_my[32] __attribute__((aligned(16)));

static inline uint8_t gmul(uint8_t a, uint8_t b) { return (a && b) ? gf_exp[gf_log[a] + gf_log[b]] : 0; }

static void tabs_init(void)
{
    if (tabs_ready) return;
    unsigned x = 1;
    for (int i = 0; i < 255; i++) { gf_exp[i] = gf_exp[i + 255] = (uint8_t)x; gf_log[x] = (uint8_t)i; x <<= 1; if (x & 0x100) x ^= 0x11D; }
    gf_exp[510] = gf_exp[0]; gf_exp[511] = gf_exp[1];
    /* g(x) = (x - a^0)(x - a^1) .. (x - a^15); rs_gen[k] = coefficient of x^k */
    rs_gen[0] = 1; for (int i = 1; i <= 16; i++) rs_gen[i] = 0;
    for (int i = 0; i < 16; i++) {
        for (int k = i + 1; k > 0; k--) rs_gen[k] = rs_gen[k - 1] ^ gmul(rs_gen[k], gf_exp[i]);
        rs_gen[0] = gmul(rs_gen[0], gf_exp[i]);
    }
    /* 1 + x^14 + x^15, start 100101010000000 (register 1 first): bit k - 1 of reg = register k */
    unsigned reg = 0xA9;
    for (int i = 0; i < DVBS_PRBS_LEN; i++) {
        unsigned v = 0;
        for (int b = 0; b < 8; b++) { unsigned o = ((reg >> 13) ^ (reg >> 14)) & 1; reg = ((reg << 1) | o) & 0x7FFF; v = v << 1 | o; }
        prbs_tab[i] = (uint8_t)v;
    }
    for (unsigned s = 0; s < 64; s++)
        for (unsigned b = 0; b < 2; b++) { unsigned t = s; vit_xy[s][b] = (uint8_t)dvbs_conv_step(&t, b); }
    for (unsigned k = 0; k < 32; k++) { vit_mx[k] = (vit_xy[k][0] & 2) ? 0xFF : 0; vit_my[k] = (vit_xy[k][0] & 1) ? 0xFF : 0; }
    for (unsigned j = 0; j < 16; j++) for (unsigned v = 0; v < 256; v++) rs_syn[j][v] = (uint8_t)(v ? gf_exp[gf_log[v] + j] : 0);
    tabs_ready = 1;
}

const uint8_t *dvbs_prbs(void) { tabs_init(); return prbs_tab; }

/* ------------------------------------------------------------------ RS(204,188), shortened RS(255,239), roots a^0..a^15 */
void dvbs_rs_encode(const uint8_t msg[DVBS_TS_LEN], uint8_t cw[DVBS_RS_LEN])
{
    uint8_t p[16];
    tabs_init();
    for (int j = 0; j < 16; j++) p[j] = 0;
    for (int i = 0; i < 188; i++) {
        uint8_t fb = msg[i] ^ p[0];
        cw[i] = msg[i];
        if (fb) { unsigned l = gf_log[fb]; for (int j = 0; j < 15; j++) p[j] = p[j + 1] ^ (rs_gen[15 - j] ? gf_exp[l + gf_log[rs_gen[15 - j]]] : 0); p[15] = rs_gen[0] ? gf_exp[l + gf_log[rs_gen[0]]] : 0; }
        else { for (int j = 0; j < 15; j++) p[j] = p[j + 1]; p[15] = 0; }
    }
    for (int j = 0; j < 16; j++) cw[188 + j] = p[j];
}

int dvbs_rs_decode(uint8_t cw[DVBS_RS_LEN])
{
    uint8_t S[16], L[17], B[17], T[17], Om[16];
    unsigned any = 0;
    tabs_init();
    for (int j = 0; j < 16; j++) {                       /* S_j = r(a^j), Horner from the highest power */
        unsigned s = 0;
        const uint8_t *t = rs_syn[j];
        for (int i = 0; i < 204; i++) s = t[s] ^ (unsigned)cw[i];
        S[j] = (uint8_t)s; any |= s;
    }
    if (!any) return 0;
    /* Berlekamp-Massey */
    for (int i = 0; i < 17; i++) L[i] = B[i] = 0;
    L[0] = B[0] = 1;
    int len = 0, m = 1; uint8_t b = 1;
    for (int n = 0; n < 16; n++) {
        uint8_t d = S[n];
        for (int i = 1; i <= len; i++) d ^= gmul(L[i], S[n - i]);
        if (!d) { m++; continue; }
        uint8_t f = gf_exp[gf_log[d] + 255 - gf_log[b]];
        for (int i = 0; i < 17; i++) T[i] = L[i];
        for (int i = 0; i + m < 17; i++) L[i + m] ^= gmul(f, B[i]);
        if (2 * len <= n) { len = n + 1 - len; for (int i = 0; i < 17; i++) B[i] = T[i]; b = d; m = 1; }
        else m++;
    }
    if (len > 8) return -1;
    for (int i = 0; i < 16; i++) {                       /* Omega = S * Lambda mod x^16 */
        uint8_t o = 0;
        for (int k = 0; k <= i && k <= len; k++) o ^= gmul(L[k], S[i - k]);
        Om[i] = o;
    }
    /* Chien search over the 204 positions: position i <-> power p = 203 - i, locator X = a^p, root a^-p */
    int found = 0; uint8_t fix_pos[8], fix_val[8];
    for (int p = 0; p < 204; p++) {
        unsigned xi = (255 - p) % 255;                   /* log of X^-1 */
        uint8_t v = 0;
        for (int k = 0; k <= len; k++) if (L[k]) v ^= gf_exp[(gf_log[L[k]] + xi * (unsigned)k) % 255];
        if (v) continue;
        if (found >= len) return -1;
        uint8_t num = 0, den = 0;
        for (int k = 0; k < 16; k++) if (Om[k]) num ^= gf_exp[(gf_log[Om[k]] + xi * (unsigned)k) % 255];
        for (int k = 1; k <= len; k += 2) if (L[k]) den ^= gf_exp[(gf_log[L[k]] + xi * (unsigned)(k - 1)) % 255];
        if (!den) return -1;
        uint8_t e = num ? gf_exp[(gf_log[num] + 255 - gf_log[den] + (unsigned)p) % 255] : 0;     /* X * Omega(X^-1) / Lambda'(X^-1) */
        fix_pos[found] = (uint8_t)(203 - p); fix_val[found] = e; found++;
    }
    if (found != len) return -1;
    for (int k = 0; k < found; k++) cw[fix_pos[k]] ^= fix_val[k];
    return found;
}

/* ------------------------------------------------------------------ convolutional interleaver, I = 12, M = 17 */
void dvbs_ilv_init(dvbs_ilv_t *v, int deinterleave)
{
    for (unsigned i = 0; i < sizeof v->cell; i++) v->cell[i] = 0;
    for (int j = 0; j < 12; j++) v->pos[j] = 0;
    v->br = 0; v->deint = (uint8_t)(deinterleave != 0);
}

uint8_t dvbs_ilv_byte(dvbs_ilv_t *v, uint8_t in)
{
    unsigned j = v->br, len, base;
    if (v->deint) { len = 17u * (11u - j); base = 17u * (11u * j - j * (j - 1u) / 2u); }
    else          { len = 17u * j;         base = 17u * (j * (j - 1u) / 2u); }
    v->br = (uint8_t)(j == 11 ? 0 : j + 1);
    if (!len) return in;
    uint8_t *c = &v->cell[base + v->pos[j]], out = *c;
    *c = in;
    if (++v->pos[j] == len) v->pos[j] = 0;
    return out;
}

/* ------------------------------------------------------------------ (171,133) K = 7 and puncturing */
unsigned dvbs_conv_step(unsigned *state, unsigned bit)
{
    unsigned s = *state;                                 /* bit 0 = delay 1 .. bit 5 = delay 6 */
    unsigned x = bit ^ s ^ (s >> 1) ^ (s >> 2) ^ (s >> 5);           /* 171 octal: delays 0 1 2 3 6 */
    unsigned y = bit ^ (s >> 1) ^ (s >> 2) ^ (s >> 4) ^ (s >> 5);    /* 133 octal: delays 0 2 3 5 6 */
    *state = ((s << 1) | (bit & 1)) & 63;
    return (x & 1) << 1 | (y & 1);
}

const dvbs_punct_t *dvbs_punct(dvbs_rate_t r)
{
    static const dvbs_punct_t P[5] = {                   /* EN 300 421 table 2 */
        { 1, { 1 }, { 1 } },
        { 2, { 1, 0 }, { 1, 1 } },
        { 3, { 1, 0, 1 }, { 1, 1, 0 } },
        { 5, { 1, 0, 1, 0, 1 }, { 1, 1, 0, 1, 0 } },
        { 7, { 1, 0, 0, 0, 1, 0, 1 }, { 1, 1, 1, 1, 0, 1, 0 } },
    };
    return &P[(unsigned)r < 5 ? r : 0];
}

/* ------------------------------------------------------------------ Viterbi
 * State = the last 6 decoded bits (bit 0 newest).  New state 2k + b comes from k and k + 32; both polynomials have
 * the delay-0 and delay-6 taps, so the branch from k + 32 and the branch for b = 1 carry the complemented pair:
 *   new[2k]     = min(old[k] + c[k],  old[k + 32] + cc[k])
 *   new[2k + 1] = min(old[k] + cc[k], old[k + 32] + c[k])
 * c = distance to the pair of (k, b = 0), cc to its complement; a punctured bit costs nothing either way.
 * Metrics are 8 bit: one step adds at most 30, any state is within 6 * 30 of the best, and the minimum is taken off
 * every second step, so they stay <= 240. */
typedef uint8_t v16 __attribute__((vector_size(16)));
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define VMIN(a, b)   ((v16)vminq_u8((uint8x16_t)(a), (uint8x16_t)(b)))
#define VLT(a, b)    ((v16)vcltq_u8((uint8x16_t)(a), (uint8x16_t)(b)))
#define VZIPLO(a, b) ((v16)vzipq_u8((uint8x16_t)(a), (uint8x16_t)(b)).val[0])
#define VZIPHI(a, b) ((v16)vzipq_u8((uint8x16_t)(a), (uint8x16_t)(b)).val[1])
static inline unsigned vhmin(v16 a)
{
    uint8x8_t m = vmin_u8(vget_low_u8((uint8x16_t)a), vget_high_u8((uint8x16_t)a));
    m = vpmin_u8(m, m); m = vpmin_u8(m, m); m = vpmin_u8(m, m);
    return vget_lane_u8(m, 0);
}
#else
#define VLT(a, b)    ((v16)((a) < (b)))
static inline v16 VMIN(v16 a, v16 b) { v16 m = VLT(a, b); return (a & m) | (b & ~m); }
static const v16 zip_lo = { 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23 };
static const v16 zip_hi = { 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31 };
#define VZIPLO(a, b) __builtin_shuffle(a, b, zip_lo)
#define VZIPHI(a, b) __builtin_shuffle(a, b, zip_hi)
static inline unsigned vhmin(v16 a) { unsigned m = 255; for (int i = 0; i < 16; i++) if (a[i] < m) m = a[i]; return m; }
#endif
static inline v16 vsplat(unsigned x) { uint8_t b = (uint8_t)x; return (v16){ b, b, b, b, b, b, b, b, b, b, b, b, b, b, b, b }; }

void dvbs_vit_init(dvbs_vit_t *v)
{
    tabs_init();
    for (int i = 0; i < 64; i++) v->metric[i] = 0;
    v->wi = v->fill = v->odd = v->tbn = 0; v->ber_bits = v->ber_errs = 0;
}

/* Walk back from the best state over all DVBS_VIT_N stored steps (newest first): the newest DVBS_VIT_TB only to reach
 * the surviving path, the oldest DVBS_VIT_BL give their bits.  Every fourth call also compares the channel bits of
 * those steps with the path (the BER estimate). */
static void vit_traceback(dvbs_vit_t *v, uint8_t *out)
{
    unsigned s = 0, i = v->wi, rem;
    for (unsigned k = 1; k < 64; k++) if (v->metric[k] < v->metric[s]) s = k;
    for (rem = DVBS_VIT_TB; rem; ) {
        if (!i) i = DVBS_VIT_N;
        unsigned c = i < rem ? i : rem;
        rem -= c;
        for (const uint8_t *d = v->dec[i - 1]; c; c--, d -= 64, i--) s = (s >> 1) | (d[s] & 32u);
    }
    int ber = (v->tbn++ & 3) == 0; unsigned bits = 0, errs = 0;
    for (rem = DVBS_VIT_BL; rem; ) {
        if (!i) i = DVBS_VIT_N;
        unsigned c = i < rem ? i : rem;
        const uint8_t *d = v->dec[i - 1], *hd = &v->hard[i - 1];
        uint8_t *o = out + rem - 1;
        rem -= c; i -= c;
        if (!ber) for (; c; c--, d -= 64) { *o-- = (uint8_t)(s & 1); s = (s >> 1) | (d[s] & 32u); }
        else for (; c; c--, d -= 64) {
            unsigned bit = s & 1, p = (s >> 1) | (d[s] & 32u), xy = vit_xy[p][bit], h = *hd--;
            *o-- = (uint8_t)bit;
            bits += ((h >> 2) & 1) + ((h >> 3) & 1);
            errs += ((h ^ (xy >> 1)) & (h >> 2) & 1) + (((h >> 1) ^ xy) & (h >> 3) & 1);
            s = p;
        }
    }
    v->ber_bits += bits; v->ber_errs += errs;
    if (v->ber_bits > 200000) { v->ber_bits >>= 1; v->ber_errs >>= 1; }
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#define VDUPB(p) ((v16)vld1q_dup_u8(p))
#else
#define VDUPB(p) vsplat(*(p))
#endif

int dvbs_vit_run(dvbs_vit_t *v, const uint8_t *rec, unsigned n, uint8_t *out)
{
    v16 *m = (v16 *)(void *)v->metric;
    const v16 *mx = (const v16 *)(const void *)vit_mx, *my = (const v16 *)(const void *)vit_my;
    const v16 mx0 = mx[0], mx1 = mx[1], my0 = my[0], my1 = my[1];
    v16 m0 = m[0], m1 = m[1], m2 = m[2], m3 = m[3];
    unsigned odd = v->odd; int nout = 0;
    while (n) {
        unsigned wi = v->wi, seg = n;
        if (seg > DVBS_VIT_N - wi) seg = DVBS_VIT_N - wi;
        if (seg > (unsigned)DVBS_VIT_N - v->fill) seg = (unsigned)DVBS_VIT_N - v->fill;
        v16 *d = (v16 *)(void *)v->dec[wi];
        uint8_t *hd = v->hard + wi;
        for (unsigned k = 0; k < seg; k++, rec += 4, d += 4) {
            v16 sx = VDUPB(rec), sex = VDUPB(rec + 1), sy = VDUPB(rec + 2), sey = VDUPB(rec + 3), n0, n1, n2, n3;
#define HALF(MX, MY, lo, hi, na, nb, D) { \
            v16 X = sx ^ (MX & sex), Y = sy ^ (MY & sey), c = X + Y, cc = (X ^ sex) + (Y ^ sey); \
            v16 a0 = lo + c, a1 = hi + cc, b0 = lo + cc, b1 = hi + c; \
            v16 e = VMIN(a0, a1), o = VMIN(b0, b1), de = VLT(a1, a0), dd = VLT(b1, b0); \
            na = VZIPLO(e, o); nb = VZIPHI(e, o); d[D] = VZIPLO(de, dd); d[D + 1] = VZIPHI(de, dd); }
            HALF(mx0, my0, m0, m2, n0, n1, 0)
            HALF(mx1, my1, m1, m3, n2, n3, 2)
#undef HALF
            if (odd) {
                v16 mn = vsplat(vhmin(VMIN(VMIN(n0, n1), VMIN(n2, n3))));
                n0 -= mn; n1 -= mn; n2 -= mn; n3 -= mn;
            }
            odd ^= 1;
            m0 = n0; m1 = n1; m2 = n2; m3 = n3;
            hd[k] = (uint8_t)((rec[0] >> 3) | (rec[2] >> 3) << 1 | (rec[1] & 4) | (rec[3] & 8));
        }
        n -= seg;
        v->wi = (uint16_t)(wi + seg == DVBS_VIT_N ? 0 : wi + seg);
        v->fill = (uint16_t)(v->fill + seg);
        if (v->fill == DVBS_VIT_N) {
            m[0] = m0; m[1] = m1; m[2] = m2; m[3] = m3;
            vit_traceback(v, out + nout);
            nout += DVBS_VIT_BL;
            v->fill = DVBS_VIT_TB;
        }
    }
    m[0] = m0; m[1] = m1; m[2] = m2; m[3] = m3;
    v->odd = (uint16_t)odd;
    return nout;
}

int dvbs_vit_step(dvbs_vit_t *v, unsigned ux, unsigned ex, unsigned uy, unsigned ey, uint8_t *out)
{
    uint8_t rec[4] = { (uint8_t)ux, (uint8_t)ex, (uint8_t)uy, (uint8_t)ey };
    return dvbs_vit_run(v, rec, 1, out);
}
