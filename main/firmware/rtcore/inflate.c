/* open705 product firmware - raw deflate decoder (RFC 1951) for the compressed DATV video module (main/h264/vdm.h, rtcore/vplay.c).
 * GPL-3.0-or-later, own code written from the RFC: canonical Huffman codes decoded bit by bit against the per-length counts,
 * stored / fixed / dynamic blocks, back references into the output itself (the whole output is in memory). No allocation; about
 * 2.5 kB of stack. Speed is not critical: the module (~560 kB) is unpacked once per DATV start (a few hundred ms on the radio);
 * inflate_raw calls the idle hook every 8 kB of output so the watchdog stays fed. */
#include <stdint.h>
#include <stddef.h>

typedef struct { uint16_t count[16], sym[320]; } huff_t;
typedef struct { const uint8_t *in, *iend; uint32_t bb; int bn; uint8_t *out; size_t on, ocap, next_idle; int err; void (*idle)(void); } inf_t;

static int bits(inf_t *s, int n)
{
    uint32_t v = s->bb;
    while (s->bn < n) {
        if (s->in >= s->iend) { s->err = 1; return 0; }
        v |= (uint32_t)*s->in++ << s->bn; s->bn += 8;
    }
    s->bb = v >> n; s->bn -= n;
    return (int)(v & ((1u << n) - 1u));
}
static int build(huff_t *h, const uint8_t *len, int n)
{
    uint16_t off[16]; int left = 1;
    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    if (h->count[0] == n) return 0;                       /* no codes (allowed for the distance table) */
    for (int i = 1; i < 16; i++) { left <<= 1; left -= h->count[i]; if (left < 0) return -1; }
    off[1] = 0;
    for (int i = 1; i < 15; i++) off[i + 1] = (uint16_t)(off[i] + h->count[i]);
    for (int i = 0; i < n; i++) if (len[i]) h->sym[off[len[i]]++] = (uint16_t)i;
    return left;                                          /* > 0: incomplete (only valid for a single code) */
}
static int decode(inf_t *s, const huff_t *h)
{
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= bits(s, 1);
        if (s->err) return -1;
        { int c = h->count[l]; if (code - c < first) return h->sym[index + (code - first)]; index += c; first += c; first <<= 1; code <<= 1; }
    }
    s->err = 2;
    return -1;
}
static void put(inf_t *s, uint8_t b)
{
    if (s->on >= s->ocap) { s->err = 3; return; }
    s->out[s->on++] = b;
    if (s->on >= s->next_idle) { s->next_idle += 8192u; if (s->idle) s->idle(); }
}
static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int codes(inf_t *s, const huff_t *lh, const huff_t *dh)
{
    for (;;) {
        int sym = decode(s, lh);
        if (sym < 0) return -1;
        if (sym < 256) { put(s, (uint8_t)sym); if (s->err) return -1; continue; }
        if (sym == 256) return 0;
        sym -= 257;
        if (sym >= 29) return -1;
        {
            int len = lbase[sym] + bits(s, lext[sym]), ds = decode(s, dh); size_t dist;
            if (ds < 0 || ds >= 30) return -1;
            dist = (size_t)(dbase[ds] + bits(s, dext[ds]));
            if (s->err || dist > s->on) return -1;
            while (len--) { put(s, s->out[s->on - dist]); if (s->err) return -1; }
        }
    }
}
static int fixed_block(inf_t *s)
{
    static huff_t lh, dh; static int done;
    if (!done) {
        uint8_t l[288]; int i;
        for (i = 0; i < 144; i++) l[i] = 8;
        for (; i < 256; i++) l[i] = 9;
        for (; i < 280; i++) l[i] = 7;
        for (; i < 288; i++) l[i] = 8;
        build(&lh, l, 288);
        for (i = 0; i < 30; i++) l[i] = 5;
        build(&dh, l, 30);
        done = 1;
    }
    return codes(s, &lh, &dh);
}
static int dynamic_block(inf_t *s)
{
    static const uint8_t ord[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t len[320]; huff_t lh, dh;
    int nl = bits(s, 5) + 257, nd = bits(s, 5) + 1, nc = bits(s, 4) + 4, i;
    if (s->err || nl > 286 || nd > 30) return -1;
    for (i = 0; i < 19; i++) len[ord[i]] = 0;
    for (i = 0; i < nc; i++) len[ord[i]] = (uint8_t)bits(s, 3);
    if (build(&lh, len, 19) != 0) return -1;
    for (i = 0; i < nl + nd;) {
        int sym = decode(s, &lh), rep, v = 0;
        if (sym < 0) return -1;
        if (sym < 16) { len[i++] = (uint8_t)sym; continue; }
        if (sym == 16) { if (!i) return -1; v = len[i - 1]; rep = 3 + bits(s, 2); }
        else if (sym == 17) rep = 3 + bits(s, 3);
        else rep = 11 + bits(s, 7);
        if (s->err || i + rep > nl + nd) return -1;
        while (rep--) len[i++] = (uint8_t)v;
    }
    if (!len[256]) return -1;
    { int e = build(&lh, len, nl); if (e < 0 || (e > 0 && nl - lh.count[0] != 1)) return -1; }
    { int e = build(&dh, len + nl, nd); if (e < 0 || (e > 0 && nd - dh.count[0] != 1)) return -1; }
    return codes(s, &lh, &dh);
}
/* returns the number of bytes written, or -1 (corrupt input / output too small) */
long inflate_raw(const uint8_t *in, size_t n, uint8_t *out, size_t cap, void (*idle)(void))
{
    inf_t s = { in, in + n, 0, 0, out, 0, cap, 8192u, 0, idle };
    int last;
    do {
        int type;
        last = bits(&s, 1); type = bits(&s, 2);
        if (s.err) return -1;
        if (type == 0) {
            unsigned l, nl;
            s.bb = 0; s.bn = 0;                                   /* to the byte boundary */
            if (s.iend - s.in < 4) return -1;
            l = (unsigned)(s.in[0] | s.in[1] << 8); nl = (unsigned)(s.in[2] | s.in[3] << 8); s.in += 4;
            if ((l ^ 0xFFFFu) != nl || (size_t)(s.iend - s.in) < l) return -1;
            while (l--) { put(&s, *s.in++); if (s.err) return -1; }
        } else if (type == 1) { if (fixed_block(&s)) return -1; }
        else if (type == 2) { if (dynamic_block(&s)) return -1; }
        else return -1;
    } while (!last);
    return (long)s.on;
}
