/* SPDX-License-Identifier: GPL-3.0-or-later
 * jttytbcc.c - JTTY's outer CRC-12 and the tail-biting rate-1/2 K = 10 convolutional code (generators 1167 / 1545 octal):
 * encoder and the list-WAVA decoder of WSJT-X v3.2.0-rc1 (lib/jtty/tbcc.f90 tbcc_encode / encode_crc12,
 * jtty_tbcc_list_decoder.f90 jtty_tbcc_list_wava_optimized, jtty_tbcc_decoder.f90 decode_ladder; (C) Joe Taylor K1JT and the
 * WSJT-X development group, GPL-3.0-or-later).  The same survivor keys, tie-breaks, pruning and candidate order as WSJT-X; the
 * branch tables are formed on the fly from small per-state tone tables (no 0.8 MB plan).  Freestanding, no allocation. */
#include <stdint.h>
#include <string.h>
#include "jttydec.h"

#define NU        9
#define NS        512
#define K46       46
#define WIDTH     4                      /* paths kept a state */
#define WRAPS     2
#define HYP       4                      /* hypotheses handed to the CRC */
#define RESERVED  33                     /* 1-based payload bit that is always 0 */
#define G0        01167u
#define G1        01545u
#define POLY      0x80Fu
#define VALID_BIT 57
#define ORIG_SH   46
#define NEG       (-1.0e30f)

static int par(uint32_t v) { v ^= v >> 8; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1; return (int)(v & 1u); }
static int tone_of(uint32_t state, int bit, uint32_t *next)
{
    uint32_t reg = ((state << 1) | (uint32_t)bit) & 0x3FFu;
    int b0 = par(reg & G0), b1 = par(reg & G1);
    *next = reg & (NS - 1u);
    return 2 * b0 + (b0 ^ b1);
}

static void info_bits(uint64_t w34, uint8_t b[K46])
{
    uint32_t crc = 0;
    for (int i = 0; i < 34; i++) b[i] = (uint8_t)((w34 >> (33 - i)) & 1u);
    for (int i = 0; i < 34; i++) {
        crc ^= (uint32_t)b[i] << 11;
        crc = (crc & 0x800u) ? (crc << 1) ^ POLY : crc << 1;
        crc &= 0xFFFu;
    }
    for (int i = 0; i < 12; i++) b[34 + i] = (uint8_t)((crc >> (11 - i)) & 1u);
}

int jtty_crc12_ok(const uint8_t b[K46])
{
    uint32_t crc = 0;
    for (int i = 0; i < K46; i++) {
        crc ^= (uint32_t)(b[i] & 1u) << 11;
        crc = (crc & 0x800u) ? (crc << 1) ^ POLY : crc << 1;
        crc &= 0xFFFu;
    }
    return crc == 0;
}

void jtty_tbcc_encode(uint64_t w34, uint8_t tones[JTTY_NDATA])
{
    uint8_t b[K46];
    uint32_t st = 0;
    info_bits(w34, b);
    for (int t = 0; t < NU; t++) st = ((st << 1) | b[K46 - NU + t]) & (NS - 1u);
    for (int t = 0; t < K46; t++) tones[t] = (uint8_t)tone_of(st, b[t], &st);
}

/* ------------------------------------------------------------------------------------------------ list decoder */
typedef struct { uint64_t key; float metric; uint32_t pad; } surv_t;           /* key: input bits (bit 45 = info bit 1), origin << 46, valid bit 57 */
#define SV_VALID(s) (((s)->key >> VALID_BIT) & 1u)


struct jtty_tbcc_ws {
    surv_t   a[NS][WIDTH], b[NS][WIDTH];



    float    en[11 * 256 + 16];                                     /* sequence energies of the blocks */
    uint8_t  tw4[NS][16], tw2[NS][4], tw1[NS][2];                   /* tone words of 4 / 2 / 1 input bits from a state */
    uint8_t  inited;
};
uint32_t jtty_tbcc_ws_bytes(void) { return (uint32_t)sizeof(jtty_tbcc_ws_t); }

static void ws_tables(jtty_tbcc_ws_t *w)
{
    for (uint32_t s = 0; s < NS; s++) {
        for (int len = 1; len <= 4; len <<= 1) {
            for (int word = 0; word < (1 << len); word++) {
                uint32_t st = s; int tw = 0;
                for (int o = 0; o < len; o++) tw = 4 * tw + tone_of(st, (word >> (len - 1 - o)) & 1, &st);
                if (len == 4) w->tw4[s][word] = (uint8_t)tw; else if (len == 2) w->tw2[s][word] = (uint8_t)tw; else w->tw1[s][word] = (uint8_t)tw;
            }
        }
    }
    w->inited = 1;
}
static int tword(const jtty_tbcc_ws_t *w, int len, uint32_t s, int word)
{
    return len == 4 ? w->tw4[s][word] : len == 2 ? w->tw2[s][word] : w->tw1[s][word];
}

typedef struct { int L, nblk; int start[K46], len[K46], eoff[K46]; uint64_t bid[K46][16]; } plan_t;   /* bid: the input bits of a block word in key order */
static void plan_make(plan_t *p, int L)
{
    int e = 0;
    p->L = L; p->nblk = (K46 + L - 1) / L;
    for (int k = 0; k < p->nblk; k++) {
        p->start[k] = 1 + k * L;                                    /* 1-based first information bit */
        p->len[k] = K46 - p->start[k] + 1 < L ? K46 - p->start[k] + 1 : L;
        p->eoff[k] = e; e += 1 << (2 * p->len[k]);
        for (int word = 0; word < (1 << p->len[k]); word++) {
            uint64_t id = 0;
            for (int o = 1; o <= p->len[k]; o++) if ((word >> (p->len[k] - o)) & 1) id |= 1ull << (K46 - p->start[k] - o + 1);
            p->bid[k][word] = id;
        }
    }
}
static void energies(jtty_tbcc_ws_t *w, const plan_t *p, const float zc[JTTY_NDATA][4][2])
{
    for (int k = 0; k < p->nblk; k++) {
        int len = p->len[k], n = 1 << (2 * len);
        for (int sw = 0; sw < n; sw++) {
            float re = 0.0f, im = 0.0f;
            for (int o = 0; o < len; o++) {
                int t = (sw >> (2 * (len - 1 - o))) & 3, sym = p->start[k] - 1 + o;
                re += zc[sym][t][0]; im += zc[sym][t][1];
            }
            w->en[p->eoff[k] + sw] = (re * re + im * im) / (float)len;
        }
    }
}
static int has_reserved(const plan_t *p, int k) { return p->start[k] <= RESERVED && p->start[k] + p->len[k] > RESERVED; }
/* survivors are kept in order (metric descending, then key ascending); an empty slot has metric NEG and key 0, so it sorts
 * last and every real path precedes it (WSJT-X insert_packed_survivor with its validity tests folded in) */
static inline int precedes(float m, uint64_t key, const surv_t *r) { return m > r->metric || (m == r->metric && key < r->key); }
static inline void insert(surv_t sel[WIDTH], float m, uint64_t key, int dedup)
{
    int i;
    if (dedup) {
        for (int s = 0; s < WIDTH; s++) {
            if (sel[s].key == key) {
                if (m <= sel[s].metric) return;
                for (int q = s; q < WIDTH - 1; q++) sel[q] = sel[q + 1];
                sel[WIDTH - 1].key = 0; sel[WIDTH - 1].metric = NEG;
                break;
            }
        }
    }
    if (!precedes(m, key, &sel[WIDTH - 1])) return;
    for (i = WIDTH - 1; i > 0 && precedes(m, key, &sel[i - 1]); i--) sel[i] = sel[i - 1];
    sel[i].metric = m; sel[i].key = key;
}
static void advance(const jtty_tbcc_ws_t *w, const plan_t *p, int k, const surv_t prev[NS][WIDTH], surv_t cur[NS][WIDTH])
{
    const int len = p->len[k], nbr = 1 << len, stride = NS >> len, prune = has_reserved(p, k), dedup = k == 0;   /* (shifts: the A9 has no divider) */
    const uint8_t *tw = len == 4 ? &w->tw4[0][0] : len == 2 ? &w->tw2[0][0] : &w->tw1[0][0];
    const float *en = w->en + p->eoff[k];
    for (uint32_t es = 0; es < NS; es++) {
        surv_t *sel = cur[es];
        const int word = (int)(es & (uint32_t)(nbr - 1));
        const uint64_t bid = p->bid[k][word];
        for (int r = 0; r < WIDTH; r++) { sel[r].key = 0; sel[r].metric = NEG; }
        if (prune && ((bid >> (K46 - RESERVED)) & 1u)) continue;
        if (nbr == 2 && !dedup) {
            /* one input bit (L = 1 and the half-symbol rung, outside a wrap's first block): the WIDTH first of two ordered lists
             * by a merge - the list insert_packed_survivor would build, with a quarter of the comparisons */
            const surv_t *a = prev[es >> 1], *b = prev[(es >> 1) + (NS >> 1)];
            const float ba = en[tw[((es >> 1) << 1) + (uint32_t)word]], bb = en[tw[(((es >> 1) + (NS >> 1)) << 1) + (uint32_t)word]];
            int i = 0, j = 0;
            for (int o = 0; o < WIDTH; o++) {
                const int va = i < WIDTH && a[i].metric != NEG, vb = j < WIDTH && b[j].metric != NEG;
                float ma, mb;
                if (!va && !vb) break;
                ma = va ? a[i].metric + ba : NEG; mb = vb ? b[j].metric + bb : NEG;
                if (va && (!vb || precedes(ma, a[i].key | bid, &(surv_t){ b[j].key | bid, mb, 0 }))) { sel[o].metric = ma; sel[o].key = a[i].key | bid; i++; }
                else { sel[o].metric = mb; sel[o].key = b[j].key | bid; j++; }
            }
            continue;
        }
        if (!dedup) {                                              /* (L = 2 / 4: the same merge over 4 / 16 lists) */
            float hm[16], bmq[16]; uint64_t hk[16]; const surv_t *pq[16]; int pos[16];
            for (int q = 0; q < nbr; q++) {
                uint32_t s = (es >> len) + (uint32_t)q * (uint32_t)stride;
                pq[q] = prev[s]; pos[q] = 0;
                bmq[q] = en[tw[(s << len) + (uint32_t)word]];
                hm[q] = pq[q][0].metric == NEG ? NEG : pq[q][0].metric + bmq[q]; hk[q] = pq[q][0].key | bid;
            }
            for (int o = 0; o < WIDTH; o++) {
                int b = 0;
                for (int q = 1; q < nbr; q++) if (hm[q] > hm[b] || (hm[q] == hm[b] && hk[q] < hk[b])) b = q;
                if (hm[b] == NEG) break;
                sel[o].metric = hm[b]; sel[o].key = hk[b];
                if (++pos[b] < WIDTH && pq[b][pos[b]].metric != NEG) { hm[b] = pq[b][pos[b]].metric + bmq[b]; hk[b] = pq[b][pos[b]].key | bid; }
                else hm[b] = NEG;
            }
            continue;
        }
        for (uint32_t s = es >> len; s < NS; s += (uint32_t)stride) {
            const float bm = en[tw[(s << len) + (uint32_t)word]];
            const surv_t *ps = prev[s];
            for (int r = 0; r < WIDTH; r++) {
                float m;
                if (ps[r].metric == NEG) break;                    /* (the empty slots are last) */
                m = ps[r].metric + bm;
                if (m < sel[WIDTH - 1].metric) break;              /* (finite metrics: the ranks are ordered) */
                insert(sel, m, ps[r].key | bid, dedup);
            }
        }
    }
}
#define MASK46 ((1ull << K46) - 1u)
/* WSJT-X's identity of a word (bit k-1 = information bit k) from the key's input bits (information bit 1 = bit 45) */
static uint64_t rev46(uint64_t k46)
{
    uint64_t id = 0;
    for (int i = 0; i < K46; i++) if ((k46 >> i) & 1u) id |= 1ull << (K46 - i - 1);
    return id;
}
/* the clean single-frame score of a closed word (score_planned_identity): start state = its last 9 bits */
static float score_key(const jtty_tbcc_ws_t *w, const plan_t *p, uint64_t k46)
{
    uint32_t st = (uint32_t)(k46 & (NS - 1u));
    float m = 0.0f;
    for (int k = 0; k < p->nblk; k++) {
        const int len = p->len[k];
        const uint32_t word = (uint32_t)(k46 >> (K46 - p->start[k] - len + 1)) & ((1u << len) - 1u);
        m += w->en[p->eoff[k] + tword(w, len, st, (int)word)];
        st = ((st << len) | word) & (NS - 1u);
    }
    return m;
}
/* candidate_precedes for two distinct words: the clean score, then the identity */
static int key_precedes(float m1, uint64_t k1, float m2, uint64_t k2)
{
    if (m1 > m2) return 1;
    if (m1 < m2) return 0;
    return rev46(k1) < rev46(k2);
}
/* jtty_tbcc_crc_valid on the 46 bits in key order (information bit 1 first) */
static int crc_ok46(uint64_t k46)
{
    uint32_t crc = 0;
    for (int i = K46 - 1; i >= 0; i--) {
        crc ^= (uint32_t)((k46 >> i) & 1u) << 11;
        crc = (crc & 0x800u) ? (crc << 1) ^ POLY : crc << 1;
        crc &= 0xFFFu;
    }
    return crc == 0;
}

/* one rung: 1 and the accepted payload, or 0 */
static int rung(jtty_tbcc_ws_t *w, const float zc[JTTY_NDATA][4][2], int L, uint64_t *w34, int (*poll)(void))
{
    plan_t p;
    surv_t (*prev)[WIDTH] = w->a, (*cur)[WIDTH] = w->b, (*t)[WIDTH];
    int ncand;
    plan_make(&p, L);
    energies(w, &p, zc);
    for (int s = 0; s < NS; s++) for (int r = 0; r < WIDTH; r++) { prev[s][r].key = 0; prev[s][r].metric = NEG; }
    for (uint32_t s = 0; s < NS; s++) { prev[s][0].key = (1ull << VALID_BIT) | ((uint64_t)s << ORIG_SH); prev[s][0].metric = 0.0f; }
    for (int wrap = 0; wrap < WRAPS; wrap++) {
        for (uint32_t s = 0; s < NS; s++)
            for (int r = 0; r < WIDTH; r++) if (SV_VALID(&prev[s][r])) prev[s][r].key = (1ull << VALID_BIT) | ((uint64_t)s << ORIG_SH);
        for (int k = 0; k < p.nblk; k++) {
            advance(w, &p, k, (const surv_t (*)[WIDTH])prev, cur); t = prev; prev = cur; cur = t;
            if (poll && (L == 4 || (k & 1)) && poll()) return -1;   /* (the caller asks to stop: nothing accepted) */
        }
    }
    /* the closed paths (final state = origin) -> unique words -> the HYP best by clean single-frame score.  WSJT-X pools them all
     * (a hash by identity), sorts the pool and takes the first HYP; its order is total (clean, then identity, ...), so keeping the
     * HYP best while scanning gives the same list.  A word reached through several paths has one identity and one clean score. */
    {
        uint64_t topk[HYP]; float topm[HYP];
        int ntop = 0;

        for (uint32_t s = 0; s < NS; s++) {
            for (int r = 0; r < WIDTH; r++) {
                const surv_t *sv = &prev[s][r];
                uint64_t k46;
                float m;
                int dup = 0, i;
                if (!SV_VALID(sv) || ((sv->key >> ORIG_SH) & 0x7FFu) != s) continue;
                k46 = sv->key & MASK46;
                for (i = 0; i < ntop; i++) if (topk[i] == k46) dup = 1;
                if (dup) continue;
                m = score_key(w, &p, k46);
                if (ntop == HYP && !key_precedes(m, k46, topm[HYP - 1], topk[HYP - 1])) continue;
                i = ntop < HYP ? ntop++ : HYP - 1;
                for (; i > 0 && key_precedes(m, k46, topm[i - 1], topk[i - 1]); i--) { topm[i] = topm[i - 1]; topk[i] = topk[i - 1]; }
                topm[i] = m; topk[i] = k46;
            }
        }
        ncand = ntop;
        for (int r = 0; r < ncand; r++) {
            uint64_t pay = topk[r] >> 12;                               /* (info bit 1 = the key's bit 45) */
            if (!crc_ok46(topk[r])) continue;
            if (!pay) return 0;                                         /* the all-zero sentinel ends the rung */
            *w34 = pay;
            return 1;
        }
    }
    return 0;
}

int jtty_tbcc_decode(jtty_tbcc_ws_t *w, const float zc[JTTY_NDATA][4][2], const float zh[JTTY_NDATA][4][2], uint64_t *w34, int *rung_out,
                     int (*poll)(void))
{
    static const int Ls[3] = { 1, 2, 4 };
    int rc;
    if (!w->inited) ws_tables(w);
    if (rung_out) *rung_out = 0;
    for (int i = 0; i < 3; i++) {
        if ((rc = rung(w, zc, Ls[i], w34, poll)) < 0) return -1;
        if (rc) { if (rung_out) *rung_out = i + 1; return 1; }
    }
    if (zh) {
        if ((rc = rung(w, zh, 1, w34, poll)) < 0) return -1;
        if (rc) { if (rung_out) *rung_out = 4; return 1; }
    }
    if (rung_out) *rung_out = 0;
    return 0;
}
