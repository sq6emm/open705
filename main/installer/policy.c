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
