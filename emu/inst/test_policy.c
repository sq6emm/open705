/* Host tests of the installer's decision logic (main/installer/policy.c): bundle bounds (crafted + random fuzz under ASan/UBSan),
 * the bootloader-write decision (package flag + \OPEN705\ALLOW_BL.TXT token + full build ids + bl_min), and the
 * bootloader write retry loop that replaced stay(). Run by emu/inst/run_policy.sh (scripts/test_all.sh rel-policy).
 *
 *   test_policy [<bundle.bin>]      the optional real bundle (build/release/<ver>/bundle.bin) must pass pkg_check too */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "svc.h"
#include "pkg.h"
#include "policy.h"

static int n_ok, n_fail;
#define CHECK(c, ...) do { if (c) n_ok++; else { n_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

uint32_t crc32_upd(uint32_t crc, const void *p, uint32_t n)         /* = main/bootloader/core/util.c */
{
    static uint32_t tab[256];
    const uint8_t *b = p;
    if (!tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; }
    crc = ~crc;
    while (n--) crc = tab[(crc ^ *b++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* ------------------------------------------------------------------ a synthetic valid bundle */
static void seal_part(uint8_t *b, uint32_t blen, int i)
{
    struct pkg_hdr *h = (struct pkg_hdr *)b;
    struct pkg_part *q = &h->part[i];
    sha256_t c;
    if ((uint64_t)q->off + q->len > blen) return;                   /* (never read outside while sealing) */
    q->crc = crc32_upd(0, b + q->off, q->len);
    sha256_init(&c); sha256_update(&c, b + q->off, q->len); sha256_final(&c, q->sha);
}
static void seal_hdr(uint8_t *b)
{
    struct pkg_hdr *h = (struct pkg_hdr *)b;
    h->hcrc = 0; h->hcrc = crc32_upd(0, h, sizeof *h);
}
static uint8_t *make_bundle(uint32_t *blen)
{
    static const uint32_t len[4] = { 64, 48, 32, 16 };
    static const char *const nm[4] = { "BOOTLDR", "FWMAIN", "SUBAPP", "NOTICE" };
    uint32_t off = PKG_HDR_LEN, total = PKG_HDR_LEN;
    for (int i = 0; i < 4; i++) total += (len[i] + 15) & ~15u;
    uint8_t *b = calloc(1, total);
    struct pkg_hdr *h = (struct pkg_hdr *)b;
    memcpy(h->magic, PKG_MAGIC, 8); h->hdr_len = PKG_HDR_LEN; h->nparts = 4;
    strcpy(h->version, "20261213v15"); strcpy(h->model, "IC-705"); memcpy(h->model_key, "JEBA88IP1BQAY3AV", 16);
    h->bl_min = 0x200;
    for (int i = 0; i < 4; i++) {
        struct pkg_part *q = &h->part[i];
        strcpy(q->name, nm[i]); q->type = (uint16_t)(i + 1); q->off = off; q->len = len[i];
        for (uint32_t k = 0; k < len[i]; k++) b[off + k] = (uint8_t)(k * 7 + i);
        off += (len[i] + 15) & ~15u;
        seal_part(b, total, i);
    }
    seal_hdr(b);
    *blen = total;
    return b;
}
static uint8_t *dup_exact(const uint8_t *b, uint32_t n) { uint8_t *d = malloc(n ? n : 1); memcpy(d, b, n); return d; }   /* ASan red zone right after n */

/* invariants every accepted bundle must hold (computed without trusting the header) */
static int accepted_sane(const uint8_t *b, uint32_t blen)
{
    const struct pkg_hdr *h = (const struct pkg_hdr *)b;
    int seen[5] = { 0 };
    if (blen < PKG_HDR_LEN || h->nparts < 3 || h->nparts > PKG_MAXPART) return 0;
    if (!memchr(h->version, 0, sizeof h->version) || !memchr(h->model, 0, sizeof h->model)) return 0;
    for (uint32_t i = 0; i < h->nparts; i++) {
        const struct pkg_part *q = &h->part[i];
        if (q->off < PKG_HDR_LEN || !q->len || (uint64_t)q->off + q->len > blen || (q->off & 15)) return 0;
        uint32_t t = q->type & ~PKG_T_LZSS;
        if ((q->type & PKG_T_LZSS) && t != PKG_FWMAIN && t != PKG_SUBAPP && t != PKG_BOOTLOADER) return 0;   /* (BOOTLDR compressed since 20261217v01: package B within ICOM_AUX_LEN) */
        if (t >= 1 && t <= 4 && seen[t]++) return 0;
    }
    return seen[1] && seen[2] && seen[3];
}

static void t_pkg_crafted(void)
{
    uint32_t blen; uint8_t *v = make_bundle(&blen), *b;
    struct pkg_hdr *h;
    const char *r;
#define CASE(desc, n_len, edit) do { b = dup_exact(v, blen); h = (struct pkg_hdr *)b; (void)h; edit; seal_hdr(b); \
        r = pkg_check(b, (n_len)); CHECK(r != 0, "crafted '%s' accepted", desc); free(b); } while (0)
    b = dup_exact(v, blen); r = pkg_check(b, blen); CHECK(r == 0, "valid synthetic bundle refused: %s", r ? r : ""); free(b);
    CASE("bundle shorter than the header", 100, (void)0);
    CASE("bundle cut 1 byte before the last part ends", blen - 1, (void)0);
    for (int i = 0; i < 4; i++) {
        CASE("off = blen", blen, h->part[i].off = blen);
        CASE("off+len one past the end", blen, h->part[i].len = blen - h->part[i].off + 1);
        CASE("off+len wraps 32 bits", blen, (h->part[i].off = 0xFFFFFFF0u, h->part[i].len = 0x20));
        CASE("len 4 MiB beyond the end", blen, h->part[i].len = 0x400000u);
        CASE("off inside the header", blen, h->part[i].off = 256);
        CASE("off not 16-aligned", blen, h->part[i].off += 4);
        CASE("len 0", blen, h->part[i].len = 0);
        CASE("len 0xFFFFFFFF", blen, h->part[i].len = 0xFFFFFFFFu);
    }
    CASE("nparts 0", blen, h->nparts = 0);
    CASE("nparts 2", blen, h->nparts = 2);
    CASE("nparts 7", blen, h->nparts = 7);
    CASE("nparts 0xFFFFFFFF", blen, h->nparts = 0xFFFFFFFFu);
    CASE("hdr_len 0", blen, h->hdr_len = 0);
    CASE("magic", blen, h->magic[0] = 'X');
    CASE("version without NUL", blen, memset(h->version, 'A', sizeof h->version));
    CASE("model without NUL", blen, memset(h->model, 'B', sizeof h->model));
    CASE("duplicate FWMAIN", blen, h->part[3].type = PKG_FWMAIN);
    CASE("no SUBAPP", blen, h->part[2].type = 9);
    CASE("part CRC", blen, h->part[1].crc ^= 1);
    CASE("part SHA-256", blen, h->part[1].sha[5] ^= 1);
    CASE("part data byte", blen, b[h->part[0].off + 3] ^= 1);
    b = dup_exact(v, blen); ((struct pkg_hdr *)b)->hcrc ^= 1; r = pkg_check(b, blen); CHECK(r != 0, "header CRC not checked"); free(b);
#undef CASE
    free(v);
}

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)rs; }

static void t_pkg_fuzz(const uint8_t *seed, uint32_t slen, int iters)
{
    int acc = 0, rej = 0, bad = 0;
    int lzrej = 0;
    uint8_t *lzbuf = malloc(PKG_PART_MAX);
    for (int it = 0; it < iters; it++) {
        uint32_t blen = slen;
        if ((rnd() & 7) == 0) blen = rnd() % (slen + 1);                     /* truncated bundle */
        uint8_t *b = malloc(blen ? blen : 1);
        memcpy(b, seed, blen);
        int nm = 1 + rnd() % 8;
        for (int k = 0; k < nm && blen; k++) {
            uint32_t pos;
            switch (rnd() % 4) {
            case 0: pos = rnd() % (blen < PKG_HDR_LEN ? blen : PKG_HDR_LEN); b[pos] = (uint8_t)rnd(); break;     /* any header byte */
            case 1: if (blen >= PKG_HDR_LEN) { pos = 128 + 64 * (rnd() % PKG_MAXPART) + 12 + 4 * (rnd() % 2);        /* off / len word */
                        uint32_t w = (rnd() & 1) ? rnd() : (uint32_t)(blen - (rnd() % 64)); memcpy(b + pos, &w, 4); } break;
            case 2: if (blen >= 16) { uint32_t w = rnd() % 16; memcpy(b + 12, &w, 4); } break;                   /* nparts */
            default: pos = rnd() % blen; b[pos] ^= (uint8_t)(1u << (rnd() % 8)); break;
            }
        }
        if (blen >= PKG_HDR_LEN) {
            if (rnd() & 1) { uint32_t n = ((struct pkg_hdr *)b)->nparts; for (uint32_t i = 0; i < n && i < PKG_MAXPART; i++) seal_part(b, blen, (int)i); }
            if (rnd() % 4) seal_hdr(b);                                       /* mostly re-sealed: reach the part checks */
        }
        const char *r = pkg_check(b, blen);
        if (!r) {
            acc++; if (!accepted_sane(b, blen)) bad++;
            for (uint32_t i = 0; i < ((struct pkg_hdr *)b)->nparts; i++) {     /* decoding an accepted part never leaves its buffers */
                const uint8_t *d; uint32_t len;
                if (!pkg_part_get(b, &((struct pkg_hdr *)b)->part[i], lzbuf, PKG_PART_MAX, &d, &len)) { if (d != lzbuf && (d < b || d + len > b + blen)) bad++; } else lzrej++;
            }
        } else rej++;
        free(b);
    }
    free(lzbuf);
    CHECK(bad == 0, "fuzz: %d accepted bundles break the bounds invariants", bad);
    printf("fuzz: %d iterations, %d accepted (all within bounds), %d refused, %d compressed parts refused by pkg_part_get\n", iters, acc, rej, lzrej);
}

/* ------------------------------------------------------------------ version texts, build ids */
static void vfield(char out[32], const char *s) { memset(out, 0, 32); memcpy(out, s, strlen(s) > 32 ? 32 : strlen(s)); }

static void t_build_id(void)
{
    char f[32], id[BL_ID_MAX + 1];
    vfield(f, "bootloader 0.2 70f2a8882957");
    CHECK(bl_build_id(f, 32, id) == 12 && !strcmp(id, "70f2a8882957"), "build id of 70f2a: '%s'", id);
    CHECK(blver_parse(f, 32) == 0x200, "X.Y of 0.2");
    vfield(f, "bootloader 1.10 abc");
    CHECK(blver_parse(f, 32) == 0x10A00, "X.Y of 1.10");
    vfield(f, "bootloader 0.2");
    CHECK(bl_build_id(f, 32, id) < 0, "no build id must be an error");
    vfield(f, "bootloader x.2 70f2a8882957");
    CHECK(blver_parse(f, 32) < 0, "bad X.Y accepted");
    memset(f, 'b', 32);                                                       /* no NUL anywhere in the field */
    CHECK(bl_build_id(f, 32, id) < 0 && blver_parse(f, 32) < 0, "a field without NUL must be refused");
    memcpy(f, "bootloader 0.2 ", 15); memset(f + 15, 'a', 17);               /* id runs to the end of the field, no NUL */
    CHECK(bl_build_id(f, 32, id) < 0, "id without NUL inside the 32 bytes must be refused");
}

/* ------------------------------------------------------------------ the bootloader decision */
static int decide(int equal, const char *run, const char *pkg, int blv_run, uint32_t bl_min, uint32_t flags, const char *token)
{
    char fr[32], fp[32];
    struct bl_facts f;
    vfield(fr, run); vfield(fp, pkg);
    f.region_equal = equal; f.run_ver = fr; f.pkg_ver = fp; f.blv_run = blv_run; f.bl_min = bl_min; f.flags = flags;
    f.token = token; f.token_len = token ? (int)strlen(token) : -1;
    return bl_decide(&f);
}
#define R70 "bootloader 0.2 70f2a8882957"
#define RF5 "bootloader 0.2 f5c44c9332cd"
static void t_decide(void)
{
    int v;
    CHECK(decide(1, R70, R70, 0x200, 0x200, 0, 0) == BL_SAME, "equal region -> nothing written");
    /* T3 of 20261213v14: another 0.2 build silently written. Now: refused unless flag AND token */
    v = decide(0, R70, RF5, 0x200, 0x200, 0, 0);
    CHECK(v == BL_E_FLAG, "other build, flag off, no token: %d (%s)", v, bl_decide_text(v));
    v = decide(0, R70, RF5, 0x200, 0x200, 0, "f5c44c9332cd");
    CHECK(v == BL_E_FLAG, "a token alone must not allow a write when the package flag is off: %d", v);
    v = decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, 0);
    CHECK(v == BL_E_NOTOKEN, "flag on, no token file: %d", v);
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "f5c44c9332cd") == BL_WRITE, "flag + exact token -> write");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "f5c44c9332cd\r\n") == BL_WRITE, "token with CR LF");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "  f5c44c9332cd \n") == BL_WRITE, "token with blanks");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "70f2a8882957") == BL_E_TOKEN, "token of the RUNNING build");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "f5c44c93") == BL_E_TOKEN, "prefix of the id");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "f5c44c9332cdX") == BL_E_TOKEN, "id + extra");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "F5C44C9332CD") == BL_E_TOKEN, "case differs");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "0.2") == BL_E_TOKEN, "X.Y as the token");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "") == BL_E_TOKEN, "empty token file");
    CHECK(decide(0, R70, RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "f5c44c9332cd\nf5c44c9332cd") == BL_E_TOKEN, "two lines");
    v = decide(0, R70, R70, 0x200, 0x200, PKG_F_BL_UPDATE, "70f2a8882957");
    CHECK(v == BL_E_SAMEID, "same build id, different bytes: never written (%d)", v);
    v = decide(0, "bootloader 0.3 aaaaaaaaaaaa", RF5, 0x300, 0x200, PKG_F_BL_UPDATE, "f5c44c9332cd");
    CHECK(v == BL_E_OLDER, "X.Y downgrade even with flag + token: %d", v);
    /* bl_min: the RUNNING bootloader against the package minimum (was a tautology: package vs its own minimum) */
    v = decide(1, R70, R70, 0x200, 0x300, 0, 0);
    CHECK(v == BL_E_MIN, "running 0.2 below the package minimum 0.3: %d", v);
    v = decide(0, R70, "bootloader 0.3 bbbbbbbbbbbb", 0x200, 0x300, PKG_F_BL_UPDATE, "bbbbbbbbbbbb");
    CHECK(v == BL_E_MIN, "old tautology case (package 0.3 >= its minimum 0.3, radio 0.2): %d", v);
    v = decide(0, R70, RF5, -1, 0x200, PKG_F_BL_UPDATE, "f5c44c9332cd");
    CHECK(v == BL_E_VERSION, "running version unknown: %d", v);
    v = decide(0, R70, "bootloader 0.2", 0x200, 0x200, PKG_F_BL_UPDATE, "f5c44c9332cd");
    CHECK(v == BL_E_VERSION, "package without a build id: %d", v);
    v = decide(0, "garbage", RF5, 0x200, 0x200, PKG_F_BL_UPDATE, "f5c44c9332cd");
    CHECK(v == BL_E_VERSION, "flash version text unreadable: %d", v);
    for (int k = BL_E_TOKEN; k <= BL_WRITE; k++) CHECK(bl_decide_text(k) && *bl_decide_text(k), "text for %d", k);
}

/* ------------------------------------------------------------------ the write loop (replaces stay()) */
struct fake { int new_ok_at, old_ok_at, hold_at, n_new, n_old, n_wait; };
static int f_new(void *c, uint32_t round) { struct fake *f = c; (void)round; f->n_new++; return f->n_new >= f->new_ok_at && f->new_ok_at ? 0 : -1; }
static int f_old(void *c) { struct fake *f = c; f->n_old++; return f->n_old >= f->old_ok_at && f->old_ok_at ? 0 : -1; }
static int f_wait(void *c, uint32_t round) { struct fake *f = c; (void)round; f->n_wait++; return f->hold_at && f->n_wait >= f->hold_at ? 1 : 0; }
static void t_loop(void)
{
    struct fake f; struct bl_loop l = { f_new, f_old, f_wait, &f };
    memset(&f, 0, sizeof f); f.new_ok_at = 1;
    CHECK(bl_write_loop(&l) == 0 && f.n_new == 1 && f.n_wait == 0, "first round ok");
    memset(&f, 0, sizeof f); f.new_ok_at = 500;                                /* stay() gave up after 3 rounds */
    CHECK(bl_write_loop(&l) == 0 && f.n_new == 500 && f.n_old == 0, "keeps retrying (500 rounds), never gives up by itself");
    memset(&f, 0, sizeof f); f.hold_at = 2; f.old_ok_at = 1;
    CHECK(bl_write_loop(&l) == 1 && f.n_old == 1 && f.n_new == 2, "POWER held -> the old bootloader back -> 1 (menu)");
    memset(&f, 0, sizeof f); f.hold_at = 1; f.old_ok_at = 3; f.new_ok_at = 0;
    CHECK(bl_write_loop(&l) == 1 && f.n_old == 3, "old write fails twice: keeps going until one image is complete");
    memset(&f, 0, sizeof f); f.hold_at = 1; f.old_ok_at = 0; f.new_ok_at = 4;
    CHECK(bl_write_loop(&l) == 0 && f.n_new == 4, "old never succeeds: the new one is retried and completes");
}

/* ------------------------------------------------------------------ compressed parts (PKG_T_LZSS, since 20261215v06) */
static uint8_t *lz_bundle(uint32_t *blen, const uint8_t *stream, uint32_t slen, uint32_t osz)   /* synthetic, FWMAIN compressed */
{
    uint32_t vlen; uint8_t *v = make_bundle(&vlen);
    struct pkg_hdr *h = (struct pkg_hdr *)v;
    uint32_t plen = 8 + slen;
    if (plen > 48) { free(v); return 0; }                                    /* (the synthetic FWMAIN slot is 48 bytes) */
    memcpy(v + h->part[1].off, PKG_LZ_MAGIC, 4); memcpy(v + h->part[1].off + 4, &osz, 4);
    memcpy(v + h->part[1].off + 8, stream, slen);
    h->part[1].len = plen; h->part[1].type = PKG_FWMAIN | PKG_T_LZSS;
    seal_part(v, vlen, 1); seal_hdr(v);
    *blen = vlen;
    return v;
}
static const char *lz_get(const uint8_t *v, uint32_t blen, uint32_t cap, uint8_t *out, uint32_t *n)
{
    const struct pkg_hdr *h = (const struct pkg_hdr *)v;
    const char *r = pkg_check(v, blen);
    const uint8_t *d; uint32_t len;
    uint8_t *buf = malloc(cap ? cap : 1);                                    /* exactly cap bytes: ASan sees any write beyond */
    if (!r) r = pkg_part_get(v, &h->part[1], buf, cap, &d, &len);
    if (!r) { memcpy(out, d, len); *n = len; }
    free(buf);
    return r;
}
static void t_lzss(void)
{
    static const uint8_t s6[] = { 0x01, 'A', 0xEE, 0xF2 };                  /* literal 'A', then a 5-byte copy from r = 0xFEE: "AAAAAA" */
    uint8_t out[64]; uint32_t n = 0, blen, used; const char *r; uint8_t *v;
    CHECK(lzss_dec(out, 6, s6, 4, &used) == 6 && used == 4 && !memcmp(out, "AAAAAA", 6), "lzss_dec: literal + back reference");
    CHECK(lzss_dec(out, 6, s6, 3, &used) == 1 && used == 2, "lzss_dec: stream cut inside a reference stops (%u)", used);
    v = lz_bundle(&blen, s6, 4, 6);
    r = lz_get(v, blen, 64, out, &n); CHECK(!r && n == 6 && !memcmp(out, "AAAAAA", 6), "valid compressed FWMAIN: %s", r ? r : "");
    r = lz_get(v, blen, 6, out, &n); CHECK(!r, "buffer of exactly osz bytes: %s", r ? r : "");
    r = lz_get(v, blen, 5, out, &n); CHECK(r != 0, "osz larger than the RAM buffer accepted");
    free(v);
    v = lz_bundle(&blen, s6, 4, 7); r = lz_get(v, blen, 64, out, &n); CHECK(r != 0, "stream shorter than osz accepted"); free(v);
    { static const uint8_t s2[] = { 0x03, 'A', 'B' };                    /* two literals, osz 1: an item left over */
      v = lz_bundle(&blen, s2, 3, 1); r = lz_get(v, blen, 64, out, &n); CHECK(r != 0, "stream longer than osz (an item left over) accepted"); free(v); }
    /* (osz ending inside the last back reference is accepted, as by main/bootloader/core/blupd.c: output bounded by osz, content checked by its own format) */
    { static const uint8_t s7[] = { 0x01, 'A', 0xEE, 0xF2, 0x00 };
      v = lz_bundle(&blen, s7, 5, 6); r = lz_get(v, blen, 64, out, &n); CHECK(r != 0, "trailing byte after the stream accepted"); free(v); }
    v = lz_bundle(&blen, s6, 3, 6); r = lz_get(v, blen, 64, out, &n); CHECK(r != 0, "truncated stream accepted"); free(v);
    v = lz_bundle(&blen, s6, 4, 0); CHECK(pkg_check(v, blen) != 0, "osz 0 passed pkg_check"); free(v);
    v = lz_bundle(&blen, s6, 4, PKG_PART_MAX + 1); CHECK(pkg_check(v, blen) != 0, "osz > 4 MiB passed pkg_check"); free(v);
    v = lz_bundle(&blen, s6, 0, 6); CHECK(pkg_check(v, blen) != 0, "compressed part without a stream passed pkg_check"); free(v);
    /* the flag on a part that is never compressed, a wrong magic, and a duplicate through the flag */
    for (int i = 0; i < 4; i++) {
        v = lz_bundle(&blen, s6, 4, 6);
        struct pkg_hdr *h = (struct pkg_hdr *)v;
        const char *what = "?";
        if (i == 0) { h->part[2].type |= PKG_T_LZSS; what = "SUBAPP with the LZSS flag but no LZS1 stream"; }
        if (i == 1) { h->part[3].type |= PKG_T_LZSS; what = "NOTICE with the LZSS flag"; }
        if (i == 2) { v[h->part[1].off] = 'X'; seal_part(v, blen, 1); what = "wrong LZS1 magic"; }
        if (i == 3) { h->part[3].type = PKG_FWMAIN; what = "FWMAIN twice (one compressed)"; }
        seal_hdr(v);
        CHECK(pkg_check(v, blen) != 0, "%s accepted", what);
        free(v);
    }
    /* since 20261217v01 BOOTLDR may be stored compressed too (package B within ICOM's verified aux_len): accepted and decoded */
    { uint32_t vl; uint8_t *w = make_bundle(&vl); struct pkg_hdr *h = (struct pkg_hdr *)w; uint32_t osz = 6, len; const uint8_t *d; uint8_t *buf = malloc(6);
      memcpy(w + h->part[0].off, PKG_LZ_MAGIC, 4); memcpy(w + h->part[0].off + 4, &osz, 4); memcpy(w + h->part[0].off + 8, s6, 4);
      h->part[0].len = 12; h->part[0].type = 1 | PKG_T_LZSS; seal_part(w, vl, 0); seal_hdr(w);
      r = pkg_check(w, vl); CHECK(!r, "compressed BOOTLDR refused by pkg_check: %s", r ? r : "");
      if (!r) { r = pkg_part_get(w, &h->part[0], buf, 6, &d, &len); CHECK(!r && len == 6 && !memcmp(d, "AAAAAA", 6), "compressed BOOTLDR does not decode: %s", r ? r : ""); }
      free(buf); free(w); }
    /* uncompressed parts: pkg_part_get returns the bytes in place */
    { uint32_t vl; uint8_t *w = make_bundle(&vl); const uint8_t *d; uint32_t len;
      r = pkg_part_get(w, &((struct pkg_hdr *)w)->part[1], 0, 0, &d, &len);
      CHECK(!r && d == w + ((struct pkg_hdr *)w)->part[1].off && len == 48, "uncompressed part in place"); free(w); }
}

/* a real bundle: every compressed part decodes, and decodes to what its own format check accepts */
static uint32_t rd32(const uint8_t *p) { uint32_t w; memcpy(&w, p, 4); return w; }
static void t_lzss_real(const uint8_t *b, uint32_t blen)
{
    (void)blen;
    const struct pkg_hdr *h = (const struct pkg_hdr *)b;
    uint32_t cap = PKG_PART_MAX; uint8_t *buf = malloc(cap);
    int nlz = 0;
    for (uint32_t i = 0; i < h->nparts; i++) {
        const struct pkg_part *q = &h->part[i];
        const uint8_t *d; uint32_t len;
        const char *r = pkg_part_get(b, q, buf, cap, &d, &len);
        CHECK(!r, "real bundle part %u: %s", i, r ? r : "");
        if (r || !(q->type & PKG_T_LZSS)) continue;
        nlz++;
        if ((q->type & ~PKG_T_LZSS) == PKG_FWMAIN) {                          /* fw/svc fwm header: CRC of 252 bytes, len, payload CRC */
            CHECK(len >= 256 && !memcmp(d, "O705FWM1", 8) && crc32_upd(0, d, 252) == rd32(d + 252), "real FWMAIN: header after decoding");
            CHECK(rd32(d + 56) + 256u == len && crc32_upd(0, d + 256, len - 256) == rd32(d + 60), "real FWMAIN: payload length + CRC-32 after decoding");
            printf("real bundle: FWMAIN LZSS %u -> %u bytes, header ok\n", q->len, len);
        } else if ((q->type & ~PKG_T_LZSS) == PKG_BOOTLOADER) {             /* since 20261217v01: the region image without its trailing FF */
            CHECK(q->arg0 == 0x100000u && len > 0x500u && len <= 0x100000u && !memcmp(d + 0x400, "OPEN705B", 8) && !memcmp(d + 0x420, "bootloader ", 11),
                  "real BOOTLDR: length %u / version text after decoding", len);
            printf("real bundle: BOOTLDR LZSS %u -> %u bytes, '%.31s'\n", q->len, len, (const char *)(d + 0x420));
        } else {
            CHECK(len == 0xE000u && rd32(d + 0xDFF0) == q->arg1 && crc32_upd(0, d, 0xDFF0) == q->arg1, "real SUBAPP: CRC word after decoding");
            printf("real bundle: SUBAPP LZSS %u -> %u bytes, CRC word %08x ok\n", q->len, len, q->arg1);
        }
        /* the same part with its stream cut by 1 byte / with a wrong osz must never decode (and never read outside) */
        { uint8_t *c = malloc(q->len); memcpy(c, b + q->off, q->len);
          struct pkg_part qq = *q; qq.off = 0; qq.len = q->len - 1;
          CHECK(pkg_part_get(c, &qq, buf, cap, &d, &len) != 0, "real part cut by one byte decoded");
          qq.len = q->len; { uint32_t o = rd32(c + 4) + 1; memcpy(c + 4, &o, 4); }
          CHECK(pkg_part_get(c, &qq, buf, cap, &d, &len) != 0, "real part with osz + 1 decoded");
          free(c); }
    }
    printf("real bundle: %d compressed parts\n", nlz);
    free(buf);
}

int main(int argc, char **argv)
{
    uint32_t slen; uint8_t *syn = make_bundle(&slen);
    t_build_id();
    t_decide();
    t_loop();
    t_pkg_crafted();
    t_lzss();
    t_pkg_fuzz(syn, slen, 200000);
    { static const uint8_t s6[] = { 0x01, 'A', 0xEE, 0xF2 }; uint32_t ll; uint8_t *lz = lz_bundle(&ll, s6, 4, 6);
      t_pkg_fuzz(lz, ll, 50000); free(lz); }                              /* seed with a compressed FWMAIN part */
    if (argc > 1) {
        FILE *fp = fopen(argv[1], "rb");
        if (!fp) { CHECK(0, "cannot open %s", argv[1]); }
        else {
            fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
            uint8_t *b = malloc((size_t)n); size_t got = fread(b, 1, (size_t)n, fp); fclose(fp);
            const char *r = pkg_check(b, (uint32_t)got);
            CHECK(r == 0, "real bundle %s refused: %s", argv[1], r ? r : "");
            printf("real bundle %s: %ld bytes: %s\n", argv[1], n, r ? r : "accepted");
            if (!r) t_lzss_real(b, (uint32_t)got);
            t_pkg_fuzz(b, (uint32_t)got, 300);                              /* (slower: real SHA-256 over ~1 MB parts) */
            free(b);
        }
    }
    free(syn);
    printf("TOTAL inst-policy: %d checks, %d failed\n", n_ok + n_fail, n_fail);
    return n_fail != 0;
}
