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
    int st1 = (h.flags & PKG_F_STAGE1) != 0;          /* step-1 bundle (two-step install): BOOTLDR (+ NOTICE) only */
    if (memcmp(h.magic, PKG_MAGIC, 8) || h.hdr_len != PKG_HDR_LEN || h.nparts < (st1 ? 2u : 3u) || h.nparts > PKG_MAXPART) return "package header damaged";
    want = h.hcrc; h.hcrc = 0;
    if (crc32_upd(0, &h, sizeof h) != want) return "package header CRC";
    if (!has_nul(h.version, sizeof h.version) || !has_nul(h.model, sizeof h.model)) return "package header texts";
    for (uint32_t i = 0; i < h.nparts; i++) {
        const struct pkg_part *q = &h.part[i];
        t = q->type & ~PKG_T_COMP;
        uint32_t lim = t == PKG_FWMAIN ? PKG_FWM_MAX : PKG_PART_MAX;   /* firmware-main: its flash region (streamed since 20261225) */
        if (q->off < PKG_HDR_LEN || (q->off & 15u) || q->len == 0 || q->len > lim || q->off > blen || q->len > blen - q->off)
            return "part table damaged";
        if (q->type & PKG_T_COMP) {                              /* compressed: firmware-main / sub-CPU / bootloader (since 20261217v01:
                                                                  * package B within ICOM's verified aux_len), header inside the part;
                                                                  * LZSS, or deflate since 20261218 */
            uint32_t osz;
            if (t != PKG_FWMAIN && t != PKG_SUBAPP && t != PKG_BOOTLOADER) return "part table: compressed part of a type that is never compressed";
            if ((q->type & PKG_T_COMP) == PKG_T_COMP) return "part table: part with two compression flags";
            if (q->len < 9 || memcmp(b + q->off, (q->type & PKG_T_DEFL) ? PKG_DF_MAGIC : PKG_LZ_MAGIC, 4)) return "part table: compressed part damaged";
            memcpy(&osz, b + q->off + 4, 4);
            if (!osz || osz > lim) return "part table: compressed part size";
        }
        if (t >= PKG_BOOTLOADER && t <= PKG_NOTICE && seen[t]++) return "part table: a part twice";
    }
    if (!seen[PKG_BOOTLOADER] || (!st1 && (!seen[PKG_FWMAIN] || !seen[PKG_SUBAPP]))) return "package incomplete";
    for (uint32_t i = 0; i < h.nparts; i++) {
        const struct pkg_part *q = &h.part[i];
        uint8_t d[32]; sha256_t c;
        if (crc32_upd(0, b + q->off, q->len) != q->crc) return "a part of the package is damaged";
        sha256_init(&c); sha256_update(&c, b + q->off, q->len); sha256_final(&c, d);
        if (memcmp(d, q->sha, 32)) return "a part of the package is damaged";
    }
    return 0;
}

/* two-step install: the full package B the step-1 installer found on the card (policy.h) */
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
const char *stage2_check(const uint8_t *f, uint32_t flen, const uint8_t model_key[16], const struct pkg_part *bl, struct stage2_info *out)
{
    uint32_t len, k;
    const uint8_t *pay;
    uint8_t d[32]; sha256_t c;
    if (!f || flen < 256u + PKG_HDR_LEN) return "file too short for a package B";
    if (flen > STAGE2_MAX) return "file larger than the step-1 installer reads";
    if (memcmp(f, "O705FWM1", 8)) return "not an open705 firmware-main package (O705FWM1)";
    if (crc32_upd(0, f, 252) != rd32(f + 252) || rd32(f + 8) != 1u || rd32(f + 12) != 0u) return "package header CRC / version / flags";
    if (!has_nul((const char *)f + 16, 32)) return "package header version text";
    len = rd32(f + 56);
    if (len != flen - 256u) return "payload length differs from the file length";
    if (rd32(f + 48) != STAGE2_LOAD || rd32(f + 52) != STAGE2_LOAD) return "not an installer (load / entry address)";
    pay = f + 256;
    if (crc32_upd(0, pay, len) != rd32(f + 60)) return "payload CRC-32";
    sha256_init(&c); sha256_update(&c, pay, len); sha256_final(&c, d);
    if (memcmp(d, f + 64, 32)) return "payload SHA-256";
    for (k = 0; len - k >= PKG_HDR_LEN; k += 16) {             /* the bundle: the first 16-aligned header that passes pkg_check */
        struct pkg_hdr h;
        if (memcmp(pay + k, PKG_MAGIC, 8) || pkg_check(pay + k, len - k)) continue;
        memcpy(&h, pay + k, sizeof h);
        if (h.flags & PKG_F_STAGE1) return "the file is a step-1 installer, not the full package B";
        if (memcmp(h.model_key, model_key, 16)) return "package B is for another radio model (model key)";
        for (uint32_t i = 0; i < h.nparts; i++) {
            const struct pkg_part *q = &h.part[i];
            if ((q->type & ~PKG_T_COMP) != PKG_BOOTLOADER) continue;
            if (q->type != bl->type || q->len != bl->len || q->crc != bl->crc || memcmp(q->sha, bl->sha, 32) || q->arg0 != bl->arg0)
                return "package B carries another bootloader than the one in flash";
            if (out) {
                out->payload_len = len; out->bundle_off = k;
                memcpy(out->version, h.version, 32);
                memcpy(out->fwm_version, f + 16, 32); out->fwm_version[32] = 0;
            }
            return 0;
        }
        return "package B has no bootloader part";                 /* (pkg_check requires one: not reached) */
    }
    return "no package bundle in the file";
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

#define INFLATE_IN_POLICY
#include "inflate.c"                            /* raw deflate (inflate_dec): the shared module */

const char *pkg_part_get(const uint8_t *b, const struct pkg_part *q, uint8_t *buf, uint32_t cap, const uint8_t **data, uint32_t *len)
{
    uint32_t osz, used = 0;
    int defl = (q->type & PKG_T_DEFL) != 0;
    *data = 0; *len = 0;
    if (!(q->type & PKG_T_COMP)) { *data = b + q->off; *len = q->len; return 0; }
    if ((q->type & PKG_T_COMP) == PKG_T_COMP) return "part with two compression flags";
    if (q->len < 9 || memcmp(b + q->off, defl ? PKG_DF_MAGIC : PKG_LZ_MAGIC, 4)) return "compressed part damaged";
    memcpy(&osz, b + q->off + 4, 4);
    if (!osz || osz > ((q->type & ~PKG_T_COMP) == PKG_FWMAIN ? PKG_FWM_MAX : PKG_PART_MAX)) return "compressed part size";
    if (!buf || osz > cap) return "compressed part larger than the RAM buffer";
    if (defl) { if (inflate_dec(buf, osz, b + q->off + 8, q->len - 8, &used) != (int32_t)osz) return "compressed part does not decompress to its length"; }
    else if (lzss_dec(buf, osz, b + q->off + 8, q->len - 8, &used) != osz) return "compressed part does not decompress to its length";
    if (used != q->len - 8) return "compressed part: stream length differs";
    *data = buf; *len = osz;
    return 0;
}

/* ------------------------------------------------------------------ streamed parts (policy.h pstream_*, since 20261225)
 * The decoders of inflate_dec / lzss_dec, resumable: their state lives in ps between calls, the output goes through a window
 * (deflate 32 KiB, LZSS 4 KiB) instead of the whole part in RAM. Same streams accepted, same errors. */
#define PS_WIN 0x8000u
enum { PS_HDR, PS_STORED, PS_CODES, PS_END, PS_BAD };
static struct {
    const uint8_t *src; uint32_t csz, osz, out;           /* the stored stream; decoded length; bytes produced */
    int comp, mode, last;                                  /* comp: 0 stored as is, 1 deflate, 2 LZSS */
    uint32_t stored_left, copy_len, copy_dist;             /* deflate: stored block left; back reference left */
    struct inf_bits b;
    struct inf_huff lc, dc;
    uint32_t lz_pos, lz_flags, lz_r, lz_ref, lz_left;      /* LZSS: stream position, flag bits, window index, reference */
    uint8_t win[PS_WIN], lzwin[4096];
} ps;
static const char *ps_fail(const char *why) { ps.mode = PS_BAD; return why; }

const char *pstream_open(const uint8_t *b, const struct pkg_part *q, uint32_t *osz)
{
    uint32_t t = q->type & ~PKG_T_COMP;
    memset(&ps, 0, sizeof ps - sizeof ps.win - sizeof ps.lzwin);
    ps.mode = PS_BAD; *osz = 0;
    if (!(q->type & PKG_T_COMP)) { ps.src = b + q->off; ps.csz = ps.osz = q->len; ps.comp = 0; ps.mode = PS_HDR; *osz = ps.osz; return 0; }
    if ((q->type & PKG_T_COMP) == PKG_T_COMP) return "part with two compression flags";
    ps.comp = (q->type & PKG_T_DEFL) ? 1 : 2;
    if (q->len < 9 || memcmp(b + q->off, ps.comp == 1 ? PKG_DF_MAGIC : PKG_LZ_MAGIC, 4)) return "compressed part damaged";
    memcpy(&ps.osz, b + q->off + 4, 4);
    if (!ps.osz || ps.osz > (t == PKG_FWMAIN ? PKG_FWM_MAX : PKG_PART_MAX)) return "compressed part size";
    ps.src = b + q->off + 8; ps.csz = q->len - 8;
    ps.b.s = ps.src; ps.b.n = ps.csz;
    ps.lz_r = 0xFEE;
    memset(ps.lzwin, 0, sizeof ps.lzwin);
    if (!inf_lbase[0]) inf_tables();
    ps.mode = PS_HDR;
    *osz = ps.osz;
    return 0;
}
uint32_t pstream_pos(void) { return ps.out; }

/* deflate: produce exactly n bytes into dst (n = 0 with fin: run to the end of the final block, producing nothing more) */
static const char *ps_inflate(uint8_t *dst, uint32_t n, int fin)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    struct inf_bits *b = &ps.b;
    uint32_t k = 0;
    for (;;) {
        if (!fin && k == n) return 0;
        if (ps.copy_len || ps.mode == PS_STORED) {                    /* (a byte to emit) */
            uint8_t c;
            if (k == n) return ps_fail("compressed part: more data than its length");
            if (ps.copy_len) { c = ps.win[(ps.out - ps.copy_dist) & (PS_WIN - 1u)]; ps.copy_len--; }
            else {
                if (b->pos >= b->n) return ps_fail("compressed part: stream ends inside a stored block");
                c = b->s[b->pos++];
                if (!--ps.stored_left) ps.mode = PS_HDR;
            }
            ps.win[ps.out & (PS_WIN - 1u)] = c; ps.out++; dst[k++] = c;
            continue;
        }
        if (ps.mode == PS_END) { if (fin) return 0; return ps_fail("compressed part: stream ends before its length"); }
        if (ps.mode == PS_HDR) {
            if (ps.last) { ps.mode = PS_END; continue; }
            ps.last = (int)inf_get(b, 1);
            uint32_t type = inf_get(b, 2);
            if (b->err) return ps_fail("compressed part: stream cut");
            if (type == 0) {
                b->pos -= b->cnt >> 3; b->buf = 0; b->cnt = 0;
                if (b->n - b->pos < 4) return ps_fail("compressed part: stream cut");
                uint32_t len = b->s[b->pos] | (uint32_t)b->s[b->pos + 1] << 8, nlen = b->s[b->pos + 2] | (uint32_t)b->s[b->pos + 3] << 8;
                b->pos += 4;
                if (len != (~nlen & 0xFFFFu)) return ps_fail("compressed part: stored block length");
                ps.stored_left = len; if (len) ps.mode = PS_STORED;
            } else if (type == 1) {
                uint8_t lens[288]; uint32_t i;
                for (i = 0; i < 144; i++) lens[i] = 8;
                for (; i < 256; i++) lens[i] = 9;
                for (; i < 280; i++) lens[i] = 7;
                for (; i < 288; i++) lens[i] = 8;
                inf_build(&ps.lc, lens, 288);
                for (i = 0; i < 30; i++) lens[i] = 5;
                inf_build(&ps.dc, lens, 30);
                ps.mode = PS_CODES;
            } else if (type == 2) {
                uint8_t lens[320];
                uint32_t nlen = inf_get(b, 5) + 257, ndist = inf_get(b, 5) + 1, ncode = inf_get(b, 4) + 4, i;
                if (b->err || nlen > 286 || ndist > 30) return ps_fail("compressed part: block header");
                for (i = 0; i < 19; i++) lens[order[i]] = i < ncode ? (uint8_t)inf_get(b, 3) : 0;
                if (b->err || inf_build(&ps.lc, lens, 19)) return ps_fail("compressed part: block header");
                for (i = 0; i < nlen + ndist; ) {
                    int s = inf_decode(b, &ps.lc);
                    uint32_t rep, v = 0;
                    if (s < 0) return ps_fail("compressed part: block header");
                    if (s < 16) { lens[i++] = (uint8_t)s; continue; }
                    if (s == 16) { if (!i) return ps_fail("compressed part: block header"); v = lens[i - 1]; rep = 3 + inf_get(b, 2); }
                    else if (s == 17) rep = 3 + inf_get(b, 3);
                    else rep = 11 + inf_get(b, 7);
                    if (b->err || i + rep > nlen + ndist) return ps_fail("compressed part: block header");
                    while (rep--) lens[i++] = (uint8_t)v;
                }
                if (!lens[256] || inf_build(&ps.lc, lens, nlen) || inf_build(&ps.dc, lens + nlen, ndist)) return ps_fail("compressed part: block header");
                ps.mode = PS_CODES;
            } else return ps_fail("compressed part: block type 3");
            continue;
        }
        /* PS_CODES */
        {
            int s = inf_decode(b, &ps.lc);
            if (s < 0) return ps_fail("compressed part: damaged code");
            if (s < 256) {
                if (k == n) return ps_fail("compressed part: more data than its length");
                ps.win[ps.out & (PS_WIN - 1u)] = (uint8_t)s; ps.out++; dst[k++] = (uint8_t)s;
                continue;
            }
            if (s == 256) { ps.mode = PS_HDR; continue; }
            s -= 257;
            if (s >= 29) return ps_fail("compressed part: damaged code");
            uint32_t len = inf_lbase[s] + inf_get(b, inf_lext[s]);
            int ds = inf_decode(b, &ps.dc);
            if (ds < 0 || ds >= 30) return ps_fail("compressed part: damaged code");
            uint32_t dist = inf_dbase[ds] + inf_get(b, inf_dext[ds]);
            if (b->err || dist > ps.out || dist > PS_WIN || len > ps.osz - ps.out) return ps_fail("compressed part: damaged reference");
            ps.copy_len = len; ps.copy_dist = dist;
        }
    }
}
/* LZSS (lzss_dec): exactly n bytes; output bounded by osz, a reference may end beyond it (as lzss_dec) */
static const char *ps_lzss(uint8_t *dst, uint32_t n)
{
    const uint8_t *s = ps.src;
    uint32_t k = 0;
    while (k < n) {
        uint8_t c;
        if (ps.lz_left) { c = ps.lzwin[ps.lz_ref & 0xFFFu]; ps.lz_ref++; ps.lz_left--; }
        else {
            ps.lz_flags >>= 1;
            if (!(ps.lz_flags & 0x100u)) { if (ps.lz_pos >= ps.csz) return ps_fail("compressed part: stream ends before its length"); ps.lz_flags = s[ps.lz_pos++] | 0xFF00u; }
            if (ps.lz_flags & 1u) { if (ps.lz_pos >= ps.csz) return ps_fail("compressed part: stream ends before its length"); c = s[ps.lz_pos++]; }
            else {
                if (ps.csz - ps.lz_pos < 2) return ps_fail("compressed part: stream ends before its length");
                ps.lz_ref = s[ps.lz_pos] | ((uint32_t)(s[ps.lz_pos + 1] & 0xF0u) << 4); ps.lz_left = (s[ps.lz_pos + 1] & 0x0Fu) + 3u;
                ps.lz_pos += 2;
                continue;
            }
        }
        dst[k++] = c; ps.lzwin[ps.lz_r] = c; ps.lz_r = (ps.lz_r + 1u) & 0xFFFu; ps.out++;
    }
    return 0;
}
const char *pstream_read(uint8_t *dst, uint32_t n)
{
    if (ps.mode == PS_BAD) return "part stream: not open, or failed earlier";
    if (n > ps.osz - ps.out) return ps_fail("part stream: read beyond the part");
    if (!n) return 0;
    if (ps.comp == 0) { memcpy(dst, ps.src + ps.out, n); ps.out += n; return 0; }
    return ps.comp == 1 ? ps_inflate(dst, n, 0) : ps_lzss(dst, n);
}
const char *pstream_end(void)
{
    const char *r;
    if (ps.mode == PS_BAD) return "part stream: not open, or failed earlier";
    if (ps.out != ps.osz) return ps_fail("part stream: not read to its end");
    if (ps.comp == 1) {
        if ((r = ps_inflate(0, 0, 1))) return r;
        if (ps.b.err || ps.b.pos - (ps.b.cnt >> 3) != ps.csz) return ps_fail("compressed part: stream length differs");
    } else if (ps.comp == 2 && ps.lz_pos != ps.csz) return ps_fail("compressed part: stream length differs");
    ps.mode = PS_BAD;                                      /* (used up: the next read needs pstream_open) */
    return 0;
}

const char *fwm_stream_check(const uint8_t *b, const struct pkg_part *q, uint8_t hdr[256], uint8_t *scratch, uint32_t scap)
{
    struct fwm_hdr h;
    uint32_t osz, crc = 0;
    uint8_t d[32]; sha256_t c;
    const char *r;
    if (scap < 256) return "scratch buffer too small";
    if ((r = pstream_open(b, q, &osz))) return r;
    if (osz < 256) return "no O705FWM1 header";
    if ((r = pstream_read(hdr, 256))) return r;
    memcpy(&h, hdr, sizeof h);
    if (memcmp(h.magic, "O705FWM1", 8)) return "no O705FWM1 header";
    if (crc32_upd(0, hdr, 252) != h.hcrc || h.hver != 1 || h.flags) return "header CRC / version";
    if (h.len + 256u != osz || h.len > FWM_REGION_LEN - 256u) return "payload length";
    if ((h.load & 3) || h.load < FWM_LOAD_LO || h.load >= FWM_LOAD_HI || h.len > FWM_LOAD_HI - h.load) return "load address";
    if ((h.entry & 3) || h.entry < h.load || h.entry >= h.load + h.len) return "entry address";
    sha256_init(&c);
    for (uint32_t o = 0; o < h.len; ) {
        uint32_t k = h.len - o < scap ? h.len - o : scap;
        if ((r = pstream_read(scratch, k))) return r;
        crc = crc32_upd(crc, scratch, k); sha256_update(&c, scratch, k);
        o += k;
    }
    if ((r = pstream_end())) return r;
    sha256_final(&c, d);
    if (crc != h.crc) return "payload CRC-32";
    if (memcmp(d, h.sha, 32)) return "payload SHA-256";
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

/* ------------------------------------------------------------------ sub-CPU safety (policy.h, docs/REGIONS.md) */
#include "subprog.h"

static int is_alnum(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

int sub_classify(int answered, const char *ident)
{
    if (!answered || !ident) return SUBC_NONE;
    for (int i = 0; i < SUB_IDENT_LEN; i++) if (!ident[i]) return SUBC_OTHER;
    if (!memcmp(ident, "O705", 4)) return SUBC_OPEN;
    if (!memcmp(ident, SUB_IDENT_E120, SUB_IDENT_LEN)) return SUBC_ICOM_E;
    return SUBC_OTHER;
}

int sub_backup_name(const char *ident, uint32_t crc, char out[40])
{
    static const char hx[] = "0123456789ABCDEF";
    int k;
    for (int i = 0; i < SUB_IDENT_LEN; i++) if (!is_alnum(ident[i])) return -1;
    memcpy(out, "SUB_", 4); k = 4;
    memcpy(out + k, ident, SUB_IDENT_LEN); k += SUB_IDENT_LEN;
    out[k++] = '_';
    for (int s = 28; s >= 0; s -= 4) out[k++] = hx[(crc >> s) & 15u];
    memcpy(out + k, ".BIN", 5); k += 4;
    return k;
}

static int up(char c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
int sub_backup_parse_name(const char *name, char ident[SUB_IDENT_LEN + 1], uint32_t *crc)
{
    uint32_t v = 0;
    if (!name) return -1;
    for (int i = 0; i < 29; i++) if (!name[i]) return -1;        /* exactly 29 characters */
    if (name[29]) return -1;
    if (up(name[0]) != 'S' || up(name[1]) != 'U' || up(name[2]) != 'B' || name[3] != '_' || name[16] != '_' || name[25] != '.' ||
        up(name[26]) != 'B' || up(name[27]) != 'I' || up(name[28]) != 'N') return -1;
    for (int i = 0; i < SUB_IDENT_LEN; i++) { if (!is_alnum(name[4 + i])) return -1; ident[i] = name[4 + i]; }
    ident[SUB_IDENT_LEN] = 0;
    for (int i = 17; i < 25; i++) {
        int c = up(name[i]);
        if (c >= '0' && c <= '9') v = v << 4 | (uint32_t)(c - '0');
        else if (c >= 'A' && c <= 'F') v = v << 4 | (uint32_t)(c - 'A' + 10);
        else return -1;
    }
    *crc = v;
    return 0;
}

static int contains_bytes(const uint8_t *p, uint32_t n, const char *t, uint32_t tn)
{
    for (uint32_t i = 0; i + tn <= n; i++) if (!memcmp(p + i, t, tn)) return 1;
    return 0;
}

const char *sub_backup_check(const uint8_t *img, uint32_t len, const char *ident, uint32_t name_crc, uint32_t *boot_crc)
{
    const uint8_t *app;
    char vt[8];
    uint32_t nz = 0;
    *boot_crc = 0;
    if (!img || !ident) return "no image";
    if (len != 0x10000u && len != 0xE000u) return "size is neither 65536 (whole sub-CPU flash) nor 57344 (application) bytes";
    if (crc32_upd(0, img, len) != name_crc) return "CRC-32 of the file differs from the one in its name";
    app = len == 0x10000u ? img + 0x2000 : img;
    for (uint32_t i = 0; i < 0xE000u; i++) if (app[i] != 0 && app[i] != 0xFF) nz++;
    if (nz < 0x100u) return "application region erased";
    {   struct subprog_job j = { app, 0x2000u, 0xE000u, 0, 0, SUBPROG_STUB_OPEN, 0, 0, 0, 0, 0 };
        if (subprog_check_image(&j) != SUBPROG_OK) return "no boot block hand-over marker (the boot block would not start it)"; }
    /* identity "120J00..." <-> version text "1.20-J00" inside the application */
    if (!(ident[0] >= '0' && ident[0] <= '9' && ident[1] >= '0' && ident[1] <= '9' && ident[2] >= '0' && ident[2] <= '9' &&
          ident[3] >= 'A' && ident[3] <= 'Z' && ident[4] >= '0' && ident[4] <= '9' && ident[5] >= '0' && ident[5] <= '9'))
        return "identity not of the form <3 digits><letter><2 digits>...: cannot be tied to the image";
    vt[0] = ident[0]; vt[1] = '.'; vt[2] = ident[1]; vt[3] = ident[2]; vt[4] = '-'; vt[5] = ident[3]; vt[6] = ident[4]; vt[7] = ident[5];
    if (!contains_bytes(app, 0xE000u, vt, 8)) return "the identity's version text is not in the image (another firmware)";
    if (contains_bytes(app, 0xE000u, "O705D", 5)) return "an open705 sub-CPU image, not ICOM's";
    if (len == 0x10000u) *boot_crc = crc32_upd(0, img, 0x2000u);
    return 0;
}

int sub_consent_check(const char *s, int n, const char *ident)
{
    static const char t[] = SUB_CONSENT_TEXT;
    const int tn = (int)sizeof t - 1;
    int a = 0, b = n, in = ident ? SUB_IDENT_LEN : (int)sizeof SUB_CONSENT_NOID - 1;
    if (n < 0) return SUBK_NONE;
    if (!s) return SUBK_BAD;
    if (ident) { for (int i = 0; i < SUB_IDENT_LEN; i++) if (!is_alnum(ident[i])) return SUBK_BAD; }     /* (also a short one: its NUL) */
    else ident = SUB_CONSENT_NOID;
    while (a < b && blank(s[a])) a++;
    while (b > a && blank(s[b - 1])) b--;
    if (b - a < tn + 1 + in || memcmp(s + a, t, (uint32_t)tn) || !blank(s[a + tn])) return SUBK_BAD;
    for (a += tn; a < b && blank(s[a]); a++) { }
    return b - a == in && !memcmp(s + a, ident, (uint32_t)in) ? SUBK_OK : SUBK_BAD;
}

int sub_boot_from_trace(const uint8_t *t, uint32_t n, uint32_t crc, uint8_t out[SUB_BOOT_LEN])
{
    if (!t || n < SUB_BOOT_TRACE) return -1;
    t += n - SUB_BOOT_TRACE;
    for (uint32_t k = 0; k < SUB_BOOT_LEN / 256u; k++, t += 257) {
        if (t[0] != 0xFB) return -1;
        memcpy(out + k * 256u, t + 1, 256);
    }
    return crc32_upd(0, out, SUB_BOOT_LEN) == crc ? 0 : -1;
}

int sub_decide(const struct sub_facts *f)
{
    if (f->cls == SUBC_OPEN) return f->same_crc ? SUBD_SKIP : SUBD_WRITE;
    if (f->key_e && (f->cls == SUBC_ICOM_E || f->cls == SUBC_NONE)) return SUBD_WRITE;   /* ICOM's E firmware restores it */
    if (f->cls != SUBC_ICOM_E && f->cls != SUBC_NONE && f->cls != SUBC_OTHER) return SUBD_E_NOBACKUP;
    switch (f->backup) {
    case SUBB_OK:   return SUBD_WRITE_BACKED;
    case SUBB_BAD:  return SUBD_E_BADBACKUP;
    case SUBB_MANY: return SUBD_E_MANY;
    default:        break;
    }
    if (f->key_e || f->consent == SUBK_NONE) return SUBD_E_NOBACKUP;      /* E radio: the consent file has no effect */
    return f->consent == SUBK_OK ? SUBD_WRITE_CONSENT : SUBD_E_CONSENT;
}

const char *sub_decide_text(int d)
{
    switch (d) {
    case SUBD_SKIP:         return "open705 sub-CPU firmware of this package already installed: not written";
    case SUBD_WRITE:        return "sub-CPU firmware to be written (open705, or ICOM's E application: ICOM's E firmware restores its own)";
    case SUBD_WRITE_BACKED: return "sub-CPU firmware to be written; the radio's original application is on the card (verified backup)";
    case SUBD_WRITE_CONSENT: return "sub-CPU firmware to be written WITHOUT a backup: the owner accepts (NO_BACKUP.TXT) that the original is lost for good";
    case SUBD_E_CONSENT:    return "no sub-CPU backup, and NO_BACKUP.TXT is not exactly the consent sentence + this sub-CPU identity - sub-CPU not touched";
    case SUBD_E_NOBACKUP:   return "sub-CPU runs firmware that Restore ICOM cannot put back and the card holds no backup of it - sub-CPU not touched";
    case SUBD_E_BADBACKUP:  return "the sub-CPU backup on the card is not valid for this radio - sub-CPU not touched";
    case SUBD_E_MANY:       return "several sub-CPU backups for this identity on the card - leave exactly one; sub-CPU not touched";
    default:                return "?";
    }
}

int sub_boot_list(uint32_t backup_boot_crc, uint32_t out[4])
{
    int n = 0;
    out[n++] = SUB_BOOT_CRC_E;
    if (backup_boot_crc && backup_boot_crc != SUB_BOOT_CRC_E) out[n++] = backup_boot_crc;
    return n;
}

int restore_token_ok(const char *s, int n)
{
    static const char t[] = "RESTORE-SUB-CPU";
    int a = 0, b = n;
    if (!s || n <= 0) return 0;
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return b - a == (int)sizeof t - 1 && !memcmp(s + a, t, sizeof t - 1);
}
