/* open705 release installer - the decisions, without hardware (see policy.h). Host tests: emu/inst/test_policy.c.
 *
 * Copyright (C) 2026 open705 authors. GPL-3 (see main/installer/main.c). */
#include "svc.h"
#include "pkg.h"
#include "policy.h"

static int has_nul(const char *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) if (!s[i]) return 1; return 0; }

const char *pkg_check(const uint8_t *b, uint32_t blen)
{
    struct pkg_hdr h;
    uint32_t want;
    int seen[5] = { 0, 0, 0, 0, 0 };
    uint32_t t;
    if (!b || blen < PKG_HDR_LEN) return "bundle shorter than its header";
    memcpy(&h, b, sizeof h);
    if (memcmp(h.magic, PKG_MAGIC, 8) || h.hdr_len != PKG_HDR_LEN || h.nparts < 3 || h.nparts > PKG_MAXPART) return "package header damaged";
    want = h.hcrc; h.hcrc = 0;
    if (crc32_upd(0, &h, sizeof h) != want) return "package header CRC";
    if (!has_nul(h.version, sizeof h.version) || !has_nul(h.model, sizeof h.model)) return "package header texts";
    for (uint32_t i = 0; i < h.nparts; i++) {
        const struct pkg_part *q = &h.part[i];
        if (q->off < PKG_HDR_LEN || (q->off & 15u) || q->len == 0 || q->len > 0x400000u || q->off > blen || q->len > blen - q->off)
            return "part table damaged";
        t = q->type & ~PKG_T_COMP;
        if (q->type & PKG_T_COMP) {                              /* compressed: firmware-main / sub-CPU / bootloader (since 20261217v01:
                                                                  * package B within ICOM's verified aux_len), header inside the part;
                                                                  * LZSS, or deflate since 20261218 */
            uint32_t osz;
            if (t != PKG_FWMAIN && t != PKG_SUBAPP && t != PKG_BOOTLOADER) return "part table: compressed part of a type that is never compressed";
            if ((q->type & PKG_T_COMP) == PKG_T_COMP) return "part table: part with two compression flags";
            if (q->len < 9 || memcmp(b + q->off, (q->type & PKG_T_DEFL) ? PKG_DF_MAGIC : PKG_LZ_MAGIC, 4)) return "part table: compressed part damaged";
            memcpy(&osz, b + q->off + 4, 4);
            if (!osz || osz > PKG_PART_MAX) return "part table: compressed part size";
        }
        if (t >= PKG_BOOTLOADER && t <= PKG_NOTICE && seen[t]++) return "part table: a part twice";
    }
    if (!seen[PKG_BOOTLOADER] || !seen[PKG_FWMAIN] || !seen[PKG_SUBAPP]) return "package incomplete";
    for (uint32_t i = 0; i < h.nparts; i++) {
        const struct pkg_part *q = &h.part[i];
        uint8_t d[32]; sha256_t c;
        if (crc32_upd(0, b + q->off, q->len) != q->crc) return "a part of the package is damaged";
        sha256_init(&c); sha256_update(&c, b + q->off, q->len); sha256_final(&c, d);
        if (memcmp(d, q->sha, 32)) return "a part of the package is damaged";
    }
    return 0;
}

uint32_t lzss_dec(uint8_t *dst, uint32_t osz, const uint8_t *src, uint32_t csz, uint32_t *used)
{
    static uint8_t win[4096];
    const uint8_t *s = src, *end = src + csz;
    uint32_t n = 0, r = 0xFEE, flags = 0;
    memset(win, 0, sizeof win);
    while (n < osz) {
        flags >>= 1;
        if (!(flags & 0x100u)) { if (s >= end) break; flags = *s++ | 0xFF00u; }
        if (flags & 1u) { if (s >= end) break; uint8_t c = *s++; dst[n++] = c; win[r] = c; r = (r + 1u) & 0xFFFu; }
        else {
            if (end - s < 2) break;
            uint32_t pos = s[0] | ((uint32_t)(s[1] & 0xF0u) << 4), len = (s[1] & 0x0Fu) + 3u;
            s += 2;
            for (uint32_t k = 0; k < len && n < osz; k++) { uint8_t c = win[(pos + k) & 0xFFFu]; dst[n++] = c; win[r] = c; r = (r + 1u) & 0xFFFu; }
        }
    }
    if (used) *used = (uint32_t)(s - src);
    return n;
}

/* ------------------------------------------------------------------ raw deflate (RFC 1951), canonical Huffman decoding
 * bit by bit (the installer decodes ~1.4 MB once: size and obviousness over speed). Every table index is bounded. */
struct inf_bits { const uint8_t *s; uint32_t n, pos, buf, cnt; int err; };
struct inf_huff { uint16_t count[16]; uint16_t sym[288]; };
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
    return 0;
}
static int inf_decode(struct inf_bits *b, const struct inf_huff *h)
{
    int code = 0, first = 0, index = 0;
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
            b.buf = 0; b.cnt = 0;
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
    if (used) *used = b.pos;
    return (int32_t)out;
}

const char *pkg_part_get(const uint8_t *b, const struct pkg_part *q, uint8_t *buf, uint32_t cap, const uint8_t **data, uint32_t *len)
{
    uint32_t osz, used = 0;
    int defl = (q->type & PKG_T_DEFL) != 0;
    *data = 0; *len = 0;
    if (!(q->type & PKG_T_COMP)) { *data = b + q->off; *len = q->len; return 0; }
    if ((q->type & PKG_T_COMP) == PKG_T_COMP) return "part with two compression flags";
    if (q->len < 9 || memcmp(b + q->off, defl ? PKG_DF_MAGIC : PKG_LZ_MAGIC, 4)) return "compressed part damaged";
    memcpy(&osz, b + q->off + 4, 4);
    if (!osz || osz > PKG_PART_MAX) return "compressed part size";
    if (!buf || osz > cap) return "compressed part larger than the RAM buffer";
    if (defl) { if (inflate_dec(buf, osz, b + q->off + 8, q->len - 8, &used) != (int32_t)osz) return "compressed part does not decompress to its length"; }
    else if (lzss_dec(buf, osz, b + q->off + 8, q->len - 8, &used) != osz) return "compressed part does not decompress to its length";
    if (used != q->len - 8) return "compressed part: stream length differs";
    *data = buf; *len = osz;
    return 0;
}

/* "bootloader X.Y[ <id>]" inside n bytes with a NUL; *end = the index after Y */
static int blver_at(const char *t, uint32_t n, uint32_t *end)
{
    static const char pre[] = "bootloader ";
    uint32_t i = 0, x = 0, y = 0, d;
    if (!t || !has_nul(t, n)) return -1;
    for (; pre[i]; i++) if (t[i] != pre[i]) return -1;
    for (d = 0; t[i] >= '0' && t[i] <= '9' && d < 3; i++, d++) x = x * 10u + (uint32_t)(t[i] - '0');
    if (!d || t[i++] != '.') return -1;
    for (d = 0; t[i] >= '0' && t[i] <= '9' && d < 3; i++, d++) y = y * 10u + (uint32_t)(t[i] - '0');
    if (!d || x > 255u || y > 255u || (t[i] && t[i] != ' ')) return -1;
    *end = i;
    return (int)(x << 16 | y << 8);
}
int blver_parse(const char *field, uint32_t n) { uint32_t e; return blver_at(field, n, &e); }

int bl_build_id(const char *field, uint32_t n, char out[BL_ID_MAX + 1])
{
    uint32_t i, k = 0;
    if (blver_at(field, n, &i) < 0 || field[i] != ' ') return -1;
    for (i++; field[i]; i++) {
        char c = field[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_') || k >= BL_ID_MAX) return -1;
        out[k++] = c;
    }
    out[k] = 0;
    return k ? (int)k : -1;
}

static int blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

int bl_decide(const struct bl_facts *f)
{
    char rid[BL_ID_MAX + 1], pid[BL_ID_MAX + 1];
    int bp = blver_parse(f->pkg_ver, 32), br = blver_parse(f->run_ver, 32);
    int s, e, n;
    if (bp < 0 || br < 0 || f->blv_run < 0 || bl_build_id(f->run_ver, 32, rid) < 0 || (n = bl_build_id(f->pkg_ver, 32, pid)) < 0) return BL_E_VERSION;
    if ((uint32_t)f->blv_run < f->bl_min) return BL_E_MIN;
    if (f->region_equal) return BL_SAME;
    if (bp < f->blv_run) return BL_E_OLDER;
    if (!strcmp(rid, pid)) return BL_E_SAMEID;
    if (!(f->flags & PKG_F_BL_UPDATE)) return BL_E_FLAG;
    if (!f->token || f->token_len < 0) return BL_E_NOTOKEN;
    for (s = 0; s < f->token_len && blank(f->token[s]); s++) { }
    for (e = f->token_len; e > s && blank(f->token[e - 1]); e--) { }
    if (e - s != n || memcmp(f->token + s, pid, (uint32_t)n)) return BL_E_TOKEN;
    return BL_WRITE;
}

const char *bl_decide_text(int v)
{
    switch (v) {
    case BL_SAME:      return "bootloader in flash = the package's: not written";
    case BL_WRITE:     return "bootloader differs; package allows the update and ALLOW_BL.TXT names its build id: written";
    case BL_E_VERSION: return "bootloader version text / build id unreadable";
    case BL_E_MIN:     return "the radio's bootloader is below the package minimum";
    case BL_E_OLDER:   return "package bootloader is OLDER than the radio's";
    case BL_E_SAMEID:  return "bootloader in flash differs from the package's although both carry the same build id";
    case BL_E_FLAG:    return "bootloader differs from the package's and this package does not allow a bootloader update";
    case BL_E_NOTOKEN: return "bootloader update needs \\OPEN705\\ALLOW_BL.TXT with the package's bootloader build id";
    case BL_E_TOKEN:   return "\\OPEN705\\ALLOW_BL.TXT does not hold exactly the package's bootloader build id";
    default:           return "?";
    }
}

int bl_write_loop(const struct bl_loop *l)
{
    for (uint32_t round = 1; ; round++) {
        if (!l->write_new(l->ctx, round)) return 0;
        if (l->wait(l->ctx, round) == 1 && !l->write_old(l->ctx)) return 1;    /* a failed put-back: the new one again */
    }
}
