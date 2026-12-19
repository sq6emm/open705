/* open705 - raw deflate (RFC 1951) decoder: inflate_dec() (declared in main/installer/policy.h). Shared module (20261218): moved
 * unchanged out of main/installer/policy.c, which includes this file (the installer and its host tests are built as before), and
 * compiled on its own into the product firmware for the offline map tiles (main/firmware/app/map.c).
 *
 * Copyright (C) 2026 open705 authors. GPL-3 (see main/installer/main.c). */
#include <stdint.h>
#ifndef INFLATE_IN_POLICY
void *memcpy(void *d, const void *s, __SIZE_TYPE__ n);
void *memset(void *d, int c, __SIZE_TYPE__ n);
int32_t inflate_dec(uint8_t *dst, uint32_t osz, const uint8_t *src, uint32_t csz, uint32_t *used);
#endif
/* ------------------------------------------------------------------ raw deflate (RFC 1951), canonical Huffman decoding
 * bit by bit (the installer decodes ~1.4 MB once: size and obviousness over speed). Every table index is bounded.
 * 20261219 (the firmware's loadable modules, docs/MODULES.md, unpack them at every activation): codes of up to INF_FAST bits are
 * looked up in one step (fast[], filled by inf_build from the same canonical code); longer codes and the last bits of the stream
 * take the bit-by-bit path as before. Same output, same errors, same `used`. */
#define INF_FAST 9u
struct inf_bits { const uint8_t *s; uint32_t n, pos, buf, cnt; int err; };
struct inf_huff { uint16_t count[16]; uint16_t sym[288]; uint16_t fast[1u << INF_FAST]; };   /* fast: (length << 9) | symbol, 0 = longer code */
static uint32_t inf_get(struct inf_bits *b, uint32_t need)                 /* need <= 16 */
{
    uint32_t v = b->buf;
    while (b->cnt < need) {
        if (b->pos >= b->n) { b->err = 1; return 0; }
        v |= (uint32_t)b->s[b->pos++] << b->cnt; b->cnt += 8;
    }
    b->buf = need < 32 ? v >> need : 0; b->cnt -= need;
    return v & ((1u << need) - 1u);
}
/* canonical code from lengths[0 .. n): 0 = complete or incomplete (unused codes decode as an error), -1 = over-subscribed */
static int inf_build(struct inf_huff *h, const uint8_t *lengths, uint32_t n)
{
    uint16_t offs[16];
    int left = 1;
    memset(h->count, 0, sizeof h->count);
    for (uint32_t i = 0; i < n; i++) h->count[lengths[i] & 15u]++;
    for (uint32_t l = 1; l < 16; l++) { left <<= 1; left -= h->count[l]; if (left < 0) return -1; }
    offs[1] = 0;
    for (uint32_t l = 1; l < 15; l++) offs[l + 1] = (uint16_t)(offs[l] + h->count[l]);
    for (uint32_t i = 0; i < n; i++) if (lengths[i]) h->sym[offs[lengths[i]]++] = (uint16_t)i;
    memset(h->fast, 0, sizeof h->fast);                  /* the canonical codes in (length, symbol) order = sym[] order */
    {
        uint32_t code = 0, k = 0;
        for (uint32_t l = 1; l < 16; l++, code <<= 1)
            for (uint32_t j = 0; j < h->count[l]; j++, k++, code++) {
                uint32_t r = 0;
                if (l > INF_FAST) continue;
                for (uint32_t q = 0; q < l; q++) r |= ((code >> q) & 1u) << (l - 1u - q);     /* (the stream sends codes MSB first) */
                for (uint32_t x = r; x < (1u << INF_FAST); x += 1u << l) h->fast[x] = (uint16_t)(l << 9 | h->sym[k]);
            }
    }
    return 0;
}
static int inf_decode(struct inf_bits *b, const struct inf_huff *h)
{
    int code = 0, first = 0, index = 0;
    while (b->cnt <= 24u - 8u && b->pos < b->n) { b->buf |= (uint32_t)b->s[b->pos++] << b->cnt; b->cnt += 8; }   /* (look ahead: whole bytes) */
    if (b->cnt >= INF_FAST) {
        uint32_t e = h->fast[b->buf & ((1u << INF_FAST) - 1u)];
        if (e) { b->buf >>= e >> 9; b->cnt -= e >> 9; return (int)(e & 511u); }
    }
    for (uint32_t l = 1; l < 16; l++) {
        code |= (int)inf_get(b, 1);
        if (b->err) return -1;
        int count = h->count[l];
        if (code - first < count) return h->sym[index + code - first];
        index += count; first = (first + count) << 1; code <<= 1;
    }
    return -1;
}
/* length / distance base values and extra bits (RFC 1951 3.2.5), derived from the rule instead of stored as constant
 * tables: extra bits grow by one every 4 length codes (from code 265) / every 2 distance codes (from code 4), each base is
 * the previous base + 2^extra; length code 285 is 258 with no extra bits. Filled on the first inflate_dec call. */
static uint16_t inf_lbase[29], inf_dbase[30];
static uint8_t  inf_lext[29], inf_dext[30];
static void inf_tables(void)
{
    uint32_t base = 3;
    for (uint32_t i = 0; i < 28; i++) { inf_lext[i] = (uint8_t)(i < 8 ? 0 : (i - 4) / 4); inf_lbase[i] = (uint16_t)base; base += 1u << inf_lext[i]; }
    inf_lext[28] = 0; inf_lbase[28] = 258;
    base = 1;
    for (uint32_t i = 0; i < 30; i++) { inf_dext[i] = (uint8_t)(i < 4 ? 0 : (i - 2) / 2); inf_dbase[i] = (uint16_t)base; base += 1u << inf_dext[i]; }
}
static int inf_codes(struct inf_bits *b, const struct inf_huff *lc, const struct inf_huff *dc, uint8_t *dst, uint32_t osz, uint32_t *out)
{
    for (;;) {
        int s = inf_decode(b, lc);
        if (s < 0) return -1;
        if (s < 256) { if (*out >= osz) return -1; dst[(*out)++] = (uint8_t)s; continue; }
        if (s == 256) return 0;
        s -= 257;
        if (s >= 29) return -1;
        uint32_t len = inf_lbase[s] + inf_get(b, inf_lext[s]);
        int ds = inf_decode(b, dc);
        if (ds < 0 || ds >= 30) return -1;
        uint32_t dist = inf_dbase[ds] + inf_get(b, inf_dext[ds]);
        if (b->err || dist > *out || len > osz - *out) return -1;
        for (uint32_t k = 0; k < len; k++, (*out)++) dst[*out] = dst[*out - dist];
    }
}
int32_t inflate_dec(uint8_t *dst, uint32_t osz, const uint8_t *src, uint32_t csz, uint32_t *used)
{
    static struct inf_huff lc, dc;                       /* static: the installer is single-threaded; the host tests too */
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    struct inf_bits b = { src, csz, 0, 0, 0, 0 };
    uint32_t out = 0, last;
    uint8_t lens[320];
    if (used) *used = 0;
    if (osz > 0x7FFFFFFFu) return -1;
    if (!inf_lbase[0]) inf_tables();
    do {
        last = inf_get(&b, 1);
        uint32_t type = inf_get(&b, 2);
        if (b.err) return -1;
        if (type == 0) {                                 /* stored: to the byte boundary, LEN, NLEN, LEN bytes */
            b.pos -= b.cnt >> 3; b.buf = 0; b.cnt = 0;          /* (whole bytes looked ahead go back) */
            if (b.n - b.pos < 4) return -1;
            uint32_t len = b.s[b.pos] | (uint32_t)b.s[b.pos + 1] << 8, nlen = b.s[b.pos + 2] | (uint32_t)b.s[b.pos + 3] << 8;
            b.pos += 4;
            if (len != (~nlen & 0xFFFFu) || len > b.n - b.pos || len > osz - out) return -1;
            memcpy(dst + out, b.s + b.pos, len); b.pos += len; out += len;
        } else if (type == 1) {                          /* fixed codes */
            uint32_t i;
            for (i = 0; i < 144; i++) lens[i] = 8;
            for (; i < 256; i++) lens[i] = 9;
            for (; i < 280; i++) lens[i] = 7;
            for (; i < 288; i++) lens[i] = 8;
            inf_build(&lc, lens, 288);
            for (i = 0; i < 30; i++) lens[i] = 5;
            inf_build(&dc, lens, 30);
            if (inf_codes(&b, &lc, &dc, dst, osz, &out)) return -1;
        } else if (type == 2) {                          /* dynamic codes */
            uint32_t nlen = inf_get(&b, 5) + 257, ndist = inf_get(&b, 5) + 1, ncode = inf_get(&b, 4) + 4, i;
            if (b.err || nlen > 286 || ndist > 30) return -1;
            for (i = 0; i < 19; i++) lens[order[i]] = i < ncode ? (uint8_t)inf_get(&b, 3) : 0;
            if (b.err || inf_build(&lc, lens, 19)) return -1;
            for (i = 0; i < nlen + ndist; ) {
                int s = inf_decode(&b, &lc);
                uint32_t rep, v = 0;
                if (s < 0) return -1;
                if (s < 16) { lens[i++] = (uint8_t)s; continue; }
                if (s == 16) { if (!i) return -1; v = lens[i - 1]; rep = 3 + inf_get(&b, 2); }
                else if (s == 17) rep = 3 + inf_get(&b, 3);
                else rep = 11 + inf_get(&b, 7);
                if (b.err || i + rep > nlen + ndist) return -1;
                while (rep--) lens[i++] = (uint8_t)v;
            }
            if (!lens[256]) return -1;                   /* no end-of-block code */
            if (inf_build(&lc, lens, nlen) || inf_build(&dc, lens + nlen, ndist)) return -1;
            if (inf_codes(&b, &lc, &dc, dst, osz, &out)) return -1;
        } else return -1;
        if (b.err) return -1;
    } while (!last);
    if (used) *used = b.pos - (b.cnt >> 3);             /* (bytes looked ahead are not used) */
    return (int32_t)out;
}
