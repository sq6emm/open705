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
    int st1 = (h->flags & PKG_F_STAGE1) != 0;                     /* step-1 bundle: 2..6 parts, BOOTLDR required */
    if (blen < PKG_HDR_LEN || h->nparts < (st1 ? 2u : 3u) || h->nparts > PKG_MAXPART) return 0;
    if (!memchr(h->version, 0, sizeof h->version) || !memchr(h->model, 0, sizeof h->model)) return 0;
    for (uint32_t i = 0; i < h->nparts; i++) {
        const struct pkg_part *q = &h->part[i];
        if (q->off < PKG_HDR_LEN || !q->len || (uint64_t)q->off + q->len > blen || (q->off & 15)) return 0;
        uint32_t t = q->type & ~PKG_T_COMP;
        if ((q->type & PKG_T_COMP) && t != PKG_FWMAIN && t != PKG_SUBAPP && t != PKG_BOOTLOADER) return 0;   /* (BOOTLDR compressed since 20261217v01: package B within ICOM_AUX_LEN) */
        if (t >= 1 && t <= 4 && seen[t]++) return 0;
    }
    return seen[1] && (st1 || (seen[2] && seen[3]));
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
    v = lz_bundle(&blen, s6, 4, PKG_FWM_MAX + 1); CHECK(pkg_check(v, blen) != 0, "FWMAIN osz > PKG_FWM_MAX (the firmware-main region) passed pkg_check"); free(v);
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
    uint32_t cap = PKG_FWM_MAX; uint8_t *buf = malloc(cap);              /* (one-shot decode as the reference; the installer streams FWMAIN) */
    int nlz = 0;
    for (uint32_t i = 0; i < h->nparts; i++) {
        const struct pkg_part *q = &h->part[i];
        const uint8_t *d; uint32_t len;
        const char *r = pkg_part_get(b, q, buf, cap, &d, &len);
        CHECK(!r, "real bundle part %u: %s", i, r ? r : "");
        if (r || !(q->type & PKG_T_COMP)) continue;
        nlz++;
        if ((q->type & ~PKG_T_COMP) == PKG_FWMAIN) {                          /* fw/svc fwm header: CRC of 252 bytes, len, payload CRC */
            CHECK(len >= 256 && !memcmp(d, "O705FWM1", 8) && crc32_upd(0, d, 252) == rd32(d + 252), "real FWMAIN: header after decoding");
            CHECK(rd32(d + 56) + 256u == len && crc32_upd(0, d + 256, len - 256) == rd32(d + 60), "real FWMAIN: payload length + CRC-32 after decoding");
            { uint8_t hdr[256], *sc = malloc(0x10000), *o = malloc(0x10000); const char *s = fwm_stream_check(b, q, hdr, sc, 0x10000); uint32_t osz, bad = 0;
              CHECK(!s && !memcmp(hdr, d, 256), "real FWMAIN: streamed check (installer step 1): %s", s ? s : "header differs");
              s = pstream_open(b, q, &osz);
              for (uint32_t k = 0; !s && k < osz; k += 0x10000) { uint32_t n = osz - k < 0x10000 ? osz - k : 0x10000; if (!(s = pstream_read(o, n)) && memcmp(o, d + k, n)) bad++; }
              if (!s) s = pstream_end();
              CHECK(!s && osz == len && !bad, "real FWMAIN: streamed in 64 KiB blocks (installer step 6) = one-shot decode: %s, %u blocks differ", s ? s : "ok", bad);
              free(sc); free(o); }
            printf("real bundle: FWMAIN %s %u -> %u bytes, header ok\n", q->type & PKG_T_DEFL ? "deflate" : "LZSS", q->len, len);
        } else if ((q->type & ~PKG_T_COMP) == PKG_BOOTLOADER) {             /* since 20261217v01: the region image without its trailing FF */
            CHECK(q->arg0 == 0x100000u && len > 0x500u && len <= 0x100000u && !memcmp(d + 0x400, "OPEN705B", 8) && !memcmp(d + 0x420, "bootloader ", 11),
                  "real BOOTLDR: length %u / version text after decoding", len);
            printf("real bundle: BOOTLDR %s %u -> %u bytes, '%.31s'\n", q->type & PKG_T_DEFL ? "deflate" : "LZSS", q->len, len, (const char *)(d + 0x420));
        } else {
            CHECK(len == 0xE000u && rd32(d + 0xDFF0) == q->arg1 && crc32_upd(0, d, 0xDFF0) == q->arg1, "real SUBAPP: CRC word after decoding");
            printf("real bundle: SUBAPP %s %u -> %u bytes, CRC word %08x ok\n", q->type & PKG_T_DEFL ? "deflate" : "LZSS", q->len, len, q->arg1);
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

/* ------------------------------------------------------------------ deflate parts (PKG_T_DEFL, since 20261218: package B within
 * ICOM's verified aux_len again after firmware growth). Reference encoder: the host zlib (raw deflate, wbits -15). */
#include <zlib.h>
static uint8_t *zdeflate(const uint8_t *d, uint32_t n, int level, int strategy, const uint8_t *dict, uint32_t dlen, uint32_t *clen)
{
    z_stream z; memset(&z, 0, sizeof z);
    uLong cap = deflateBound(&z, n) + 64; uint8_t *c;
    if (deflateInit2(&z, level, Z_DEFLATED, -15, 9, strategy) != Z_OK) return 0;
    cap = deflateBound(&z, n) + 64; c = malloc(cap);
    if (dict) deflateSetDictionary(&z, dict, dlen);
    z.next_in = (Bytef *)d; z.avail_in = n; z.next_out = c; z.avail_out = (uInt)cap;
    if (deflate(&z, Z_FINISH) != Z_STREAM_END) { deflateEnd(&z); free(c); return 0; }
    *clen = (uint32_t)z.total_out; deflateEnd(&z);
    return c;
}
/* decode into a buffer of exactly cap bytes (ASan sees any write beyond); 1 = exactly d[0..n) from exactly the whole stream */
static int inf_ok(const uint8_t *c, uint32_t clen, const uint8_t *d, uint32_t n, uint32_t cap)
{
    uint8_t *o = malloc(cap ? cap : 1); uint32_t used = 0;
    int32_t r = inflate_dec(o, cap, c, clen, &used);
    int ok = r == (int32_t)n && used == clen && !memcmp(o, d, n);
    free(o);
    return ok;
}
static uint8_t *df_bundle(uint32_t *blen, int part, uint16_t type, const uint8_t *stored, uint32_t slen)   /* part replaced by stored bytes */
{
    uint32_t vlen; uint8_t *v = make_bundle(&vlen);
    struct pkg_hdr *h = (struct pkg_hdr *)v;
    uint32_t extra = (slen + 15) & ~15u, off = vlen;
    v = realloc(v, vlen + extra); memset(v + vlen, 0, extra); h = (struct pkg_hdr *)v;
    memcpy(v + off, stored, slen);
    h->part[part].off = off; h->part[part].len = slen; h->part[part].type = type;
    seal_part(v, vlen + extra, part); seal_hdr(v);
    *blen = vlen + extra;
    return v;
}
static uint8_t *df_part(const uint8_t *d, uint32_t n, uint32_t osz, uint32_t *plen)          /* "DFL1", osz, raw deflate of d */
{
    uint32_t clen; uint8_t *c = zdeflate(d, n, 9, Z_DEFAULT_STRATEGY, 0, 0, &clen), *p = malloc(8 + clen);
    memcpy(p, PKG_DF_MAGIC, 4); memcpy(p + 4, &osz, 4); memcpy(p + 8, c, clen); free(c);
    *plen = 8 + clen;
    return p;
}
static void t_inflate(void)
{
    enum { N = 300000 };
    uint8_t *d = malloc(N), *c; uint32_t clen, used;
    static const int lv[] = { 0, 1, 6, 9 };
    static const int st[] = { Z_DEFAULT_STRATEGY, Z_FIXED, Z_HUFFMAN_ONLY, Z_RLE, Z_FILTERED };
    /* data: zeros, a text-like run, random bytes, a firmware-like mix */
    for (int kind = 0; kind < 4; kind++) {
        for (uint32_t i = 0; i < N; i++)
            d[i] = kind == 0 ? 0 : kind == 1 ? (uint8_t)"the quick brown fox jumps over the lazy dog "[i % 44]
                 : kind == 2 ? (uint8_t)rnd() : (uint8_t)((i & 0x400) ? rnd() & 0x0F : (i * 13) >> 3);
        for (unsigned a = 0; a < sizeof lv / sizeof lv[0]; a++)
            for (unsigned s = 0; s < sizeof st / sizeof st[0]; s++) {
                c = zdeflate(d, N, lv[a], st[s], 0, 0, &clen);
                CHECK(c && inf_ok(c, clen, d, N, N), "inflate round trip: data %d level %d strategy %d", kind, lv[a], st[s]);
                free(c);
            }
    }
    /* small sizes, every length 0..300 */
    for (uint32_t n = 0; n <= 300; n++) {
        for (uint32_t i = 0; i < n; i++) d[i] = (uint8_t)(i % 7 == 0 ? rnd() : i);
        c = zdeflate(d, n, 9, Z_DEFAULT_STRATEGY, 0, 0, &clen);
        CHECK(c && inf_ok(c, clen, d, n, n), "inflate round trip of %u bytes", n);
        free(c);
    }
    /* the stream must end exactly: every cut fails, a trailing byte is not consumed, osz too small fails without overflow */
    for (uint32_t i = 0; i < 4000; i++) d[i] = (uint8_t)((i * 31) ^ (i >> 5));
    c = zdeflate(d, 4000, 9, Z_DEFAULT_STRATEGY, 0, 0, &clen);
    { int bad = 0; for (uint32_t k = 0; k < clen; k++) { uint8_t *o = malloc(4000); if (inflate_dec(o, 4000, c, k, &used) == 4000) bad++; free(o); }
      CHECK(bad == 0, "inflate: %d truncated streams decoded fully", bad); }
    { uint8_t *c2 = malloc(clen + 1); memcpy(c2, c, clen); c2[clen] = 0x55; uint8_t *o = malloc(4000);
      int32_t r = inflate_dec(o, 4000, c2, clen + 1, &used);
      CHECK(r == 4000 && used == clen, "inflate: trailing byte must stay unconsumed (r %d used %u of %u)", r, used, clen);
      free(o); free(c2); }
    { uint8_t *o = malloc(3999); CHECK(inflate_dec(o, 3999, c, clen, &used) < 0, "inflate: output larger than osz accepted"); free(o); }
    free(c);
    /* a back reference before the start of the output (encoded against a preset dictionary) */
    { static const uint8_t dict[] = "0123456789abcdefghij0123456789abcdefghij";
      c = zdeflate(dict, 30, 9, Z_DEFAULT_STRATEGY, dict, sizeof dict - 1, &clen);
      uint8_t *o = malloc(64); CHECK(c && inflate_dec(o, 64, c, clen, &used) < 0, "inflate: distance beyond the output start accepted"); free(o); free(c); }
    /* hand-made: reserved block type 3; stored block with LEN != ~NLEN */
    { static const uint8_t t3[] = { 0x07 }, st1[] = { 0x01, 0x02, 0x00, 0xFD, 0xFF, 'a', 'b' }, st2[] = { 0x01, 0x02, 0x00, 0xFD, 0xFE, 'a', 'b' };
      uint8_t o[8];
      CHECK(inflate_dec(o, 8, t3, 1, &used) < 0, "inflate: block type 3 accepted");
      CHECK(inflate_dec(o, 2, st1, 7, &used) == 2 && used == 7 && o[0] == 'a' && o[1] == 'b', "inflate: hand-made stored block");
      CHECK(inflate_dec(o, 8, st2, 7, &used) < 0, "inflate: stored block with NLEN != ~LEN accepted"); }
    /* fuzz: mutated valid streams and random bytes - never a write beyond osz, never a read beyond csz (ASan) */
    { int full = 0;
      for (uint32_t i = 0; i < 20000; i++) d[i] = (uint8_t)((i & 0x100) ? rnd() & 3 : i >> 4);
      c = zdeflate(d, 20000, 9, Z_DEFAULT_STRATEGY, 0, 0, &clen);
      for (int it = 0; it < 30000; it++) {
          uint32_t n = it & 1 ? clen : 1 + rnd() % 600, osz = 1 + rnd() % 20000;
          uint8_t *m = malloc(n), *o = malloc(osz);
          if (it & 1) { memcpy(m, c, n); for (int k = 0, f = 1 + rnd() % 4; k < f; k++) m[rnd() % n] ^= (uint8_t)(1u << (rnd() % 8)); }
          else for (uint32_t k = 0; k < n; k++) m[k] = (uint8_t)rnd();
          int32_t r = inflate_dec(o, osz, m, n, &used);
          if (r > (int32_t)osz || used > n) full++;
          free(m); free(o);
      }
      CHECK(full == 0, "inflate fuzz: %d results out of bounds", full);
      free(c); }
    /* PKG_T_DEFL parts in a bundle */
    { uint32_t plen, blen, len; const uint8_t *dd; const char *r; uint8_t *p, *v, *buf;
      for (uint32_t i = 0; i < 5000; i++) d[i] = (uint8_t)(i * 3);
      p = df_part(d, 5000, 5000, &plen);
      for (int part = 0; part < 3; part++) {                                   /* BOOTLDR, FWMAIN, SUBAPP may be stored deflated */
          v = df_bundle(&blen, part, (uint16_t)((part + 1) | PKG_T_DEFL), p, plen);
          r = pkg_check(v, blen); CHECK(!r, "deflated part %d refused by pkg_check: %s", part, r ? r : "");
          buf = malloc(5000);
          r = pkg_part_get(v, &((struct pkg_hdr *)v)->part[part], buf, 5000, &dd, &len);
          CHECK(!r && len == 5000 && dd == buf && !memcmp(buf, d, 5000), "deflated part %d does not decode: %s", part, r ? r : "");
          r = pkg_part_get(v, &((struct pkg_hdr *)v)->part[part], buf, 4999, &dd, &len);
          CHECK(r != 0, "deflated part %d: osz larger than the RAM buffer accepted", part);
          free(buf); free(v);
      }
      v = df_bundle(&blen, 3, 4 | PKG_T_DEFL, p, plen); CHECK(pkg_check(v, blen) != 0, "NOTICE with the deflate flag accepted"); free(v);
      v = df_bundle(&blen, 1, 2 | PKG_T_DEFL | PKG_T_LZSS, p, plen); CHECK(pkg_check(v, blen) != 0, "both compression flags accepted"); free(v);
      v = df_bundle(&blen, 1, 2 | PKG_T_LZSS, p, plen); CHECK(pkg_check(v, blen) != 0, "DFL1 data under the LZSS flag accepted"); free(v);
      { uint8_t *q = malloc(plen); memcpy(q, p, plen); uint32_t o = 5001; memcpy(q + 4, &o, 4);
        v = df_bundle(&blen, 1, 2 | PKG_T_DEFL, q, plen); buf = malloc(5001);
        CHECK(pkg_check(v, blen) == 0 && pkg_part_get(v, &((struct pkg_hdr *)v)->part[1], buf, 5001, &dd, &len) != 0, "deflated part with osz + 1 decoded");
        free(buf); free(v);
        o = 0; memcpy(q + 4, &o, 4); v = df_bundle(&blen, 1, 2 | PKG_T_DEFL, q, plen); CHECK(pkg_check(v, blen) != 0, "deflated part with osz 0 accepted"); free(v);
        free(q); }
      { uint8_t *q = malloc(plen + 1); memcpy(q, p, plen); q[plen] = 0;
        v = df_bundle(&blen, 1, 2 | PKG_T_DEFL, q, plen + 1); buf = malloc(5000);
        CHECK(pkg_check(v, blen) == 0 && pkg_part_get(v, &((struct pkg_hdr *)v)->part[1], buf, 5000, &dd, &len) != 0, "deflated part with a trailing byte decoded");
        free(buf); free(v); free(q); }
      v = df_bundle(&blen, 1, 2 | PKG_T_DEFL, p, plen); t_pkg_fuzz(v, blen, 50000); free(v);   /* fuzz seeded with a deflated FWMAIN */
      free(p); }
    free(d);
}

/* ------------------------------------------------------------------ sub-CPU safety (docs/REGIONS.md): classes, backup file, decision */
static uint32_t put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); return v; }
/* a synthetic ICOM-style sub-CPU flash (64 KiB): boot block pattern, application with the boot block's markers and a version text */
static void make_subflash(uint8_t *f, const char *vtext)
{
    for (uint32_t i = 0; i < 0x10000; i++) f[i] = (uint8_t)(i * 7 + 3);
    memcpy(f + 0x4E5C, vtext, 8);
    put32(f + 0xFFFC, 0x08000F4Cu);          /* -> "Icom Inc" in the boot block */
    put32(f + 0xFFF4, 0x08000EF8u);          /* -> "0.00-000" in the boot block */
}
static void t_sub(void)
{
    static uint8_t f[0x10000];
    char nm[64], id[SUB_IDENT_LEN + 1];
    uint32_t crc, bcrc;
    /* classes */
    CHECK(sub_classify(0, "") == SUBC_NONE, "no answer = none");
    CHECK(sub_classify(1, "O705D1212D01") == SUBC_OPEN, "open705 identity");
    CHECK(sub_classify(1, "120E00101E00") == SUBC_ICOM_E, "ICOM E 1.20 identity");
    CHECK(sub_classify(1, "120J00101J00") == SUBC_OTHER, "J identity = other");
    CHECK(sub_classify(1, "121E00101E00") == SUBC_OTHER, "unknown E version = other (not known to be restored by ICOM)");
    CHECK(sub_classify(1, "????????????") == SUBC_OTHER, "garbage = other");
    CHECK(sub_classify(1, "O705") == SUBC_OTHER, "short identity = other");
    /* file names */
    CHECK(sub_backup_name("120J00101J00", 0x1A2B3C4Du, nm) > 0 && !strcmp(nm, "SUB_120J00101J00_1A2B3C4D.BIN"), "name %s", nm);
    CHECK(sub_backup_name("12?J00101J00", 1, nm) < 0, "identity with a character that is not a letter / digit");
    CHECK(sub_backup_parse_name("SUB_120J00101J00_1A2B3C4D.BIN", id, &crc) == 0 && !strcmp(id, "120J00101J00") && crc == 0x1A2B3C4Du, "parse");
    CHECK(sub_backup_parse_name("sub_120J00101J00_1a2b3c4d.bin", id, &crc) == 0 && crc == 0x1A2B3C4Du, "parse lower case (FAT)");
    CHECK(sub_backup_parse_name("SUB_120J00101J00_1A2B3C4.BIN", id, &crc) < 0, "short crc");
    CHECK(sub_backup_parse_name("SUB_120J0010J00_1A2B3C4D.BIN", id, &crc) < 0, "short identity");
    CHECK(sub_backup_parse_name("SUB_120J00101J00_1A2B3C4G.BIN", id, &crc) < 0, "not hex");
    CHECK(sub_backup_parse_name("SUB_120J00101J00_1A2B3C4D.BAK", id, &crc) < 0, "extension");
    CHECK(sub_backup_parse_name("XSUB_120J00101J00_1A2B3C4D.BIN", id, &crc) < 0, "prefix");
    /* the backup image: 64 KiB dump (boot block CRC reported) or the 0xE000 application */
    make_subflash(f, "1.20-J00");
    crc = crc32_upd(0, f, 0x10000);
    CHECK(sub_backup_check(f, 0x10000, "120J00101J00", crc, &bcrc) == 0 && bcrc == crc32_upd(0, f, 0x2000), "good 64 KiB dump");
    CHECK(sub_backup_check(f + 0x2000, 0xE000, "120J00101J00", crc32_upd(0, f + 0x2000, 0xE000), &bcrc) == 0 && bcrc == 0, "good application-only image");
    CHECK(sub_backup_check(f, 0x10000, "120J00101J00", crc ^ 1, &bcrc) != 0, "CRC differs from the name");
    CHECK(sub_backup_check(f, 0x8000, "120J00101J00", crc32_upd(0, f, 0x8000), &bcrc) != 0, "size");
    CHECK(sub_backup_check(f, 0x10000, "120E00101E00", crc, &bcrc) != 0, "version text of the identity not in the image");
    CHECK(sub_backup_check(f, 0x10000, "ABCDEFGHIJKL", crc, &bcrc) != 0, "identity format not understood");
    put32(f + 0xFFFC, 0); crc = crc32_upd(0, f, 0x10000);
    CHECK(sub_backup_check(f, 0x10000, "120J00101J00", crc, &bcrc) != 0, "no boot block hand-over marker (the boot block would not start it)");
    memset(f + 0x2000, 0, 0xE000); crc = crc32_upd(0, f, 0x10000);
    CHECK(sub_backup_check(f, 0x10000, "120J00101J00", crc, &bcrc) != 0, "erased application");
    make_subflash(f, "1.20-J00"); memcpy(f + 0x3000, "O705D", 5); crc = crc32_upd(0, f, 0x10000);
    CHECK(sub_backup_check(f, 0x10000, "120J00101J00", crc, &bcrc) != 0, "an open705 sub-CPU image is not a backup of ICOM's");
    CHECK(sub_backup_check(0, 0x10000, "120J00101J00", 0, &bcrc) != 0, "NULL");
    /* the decision before anything is sent to the sub-CPU beyond the identity request */
    { struct sub_facts s;
#define SD(c, k, same, b) (s.cls = (c), s.key_e = (k), s.same_crc = (same), s.backup = (b), s.consent = SUBK_NONE, sub_decide(&s))
      CHECK(SD(SUBC_OPEN, 1, 1, SUBB_NONE) == SUBD_SKIP && SD(SUBC_OPEN, 0, 1, SUBB_NONE) == SUBD_SKIP, "same open705 image: skip");
      CHECK(SD(SUBC_OPEN, 1, 0, SUBB_NONE) == SUBD_WRITE && SD(SUBC_OPEN, 0, 0, SUBB_NONE) == SUBD_WRITE, "other open705 image: write");
      CHECK(SD(SUBC_ICOM_E, 1, 0, SUBB_NONE) == SUBD_WRITE, "ICOM E on an E radio: write (ICOM's E firmware restores it)");
      CHECK(SD(SUBC_NONE, 1, 0, SUBB_NONE) == SUBD_WRITE, "no application on an E radio: write (as before)");
      CHECK(SD(SUBC_OTHER, 1, 0, SUBB_NONE) == SUBD_E_NOBACKUP, "unknown sub-CPU firmware on an E radio without backup: refused");
      CHECK(SD(SUBC_OTHER, 0, 0, SUBB_NONE) == SUBD_E_NOBACKUP, "J sub-CPU without backup: refused");
      CHECK(SD(SUBC_ICOM_E, 0, 0, SUBB_NONE) == SUBD_E_NOBACKUP, "E identity on a J radio without backup: refused");
      CHECK(SD(SUBC_NONE, 0, 0, SUBB_NONE) == SUBD_E_NOBACKUP, "no identity on a J radio without the recorded backup: refused");
      CHECK(SD(SUBC_OTHER, 0, 0, SUBB_OK) == SUBD_WRITE_BACKED && SD(SUBC_NONE, 0, 0, SUBB_OK) == SUBD_WRITE_BACKED, "with a verified backup: write");
      CHECK(SD(SUBC_OTHER, 0, 0, SUBB_BAD) == SUBD_E_BADBACKUP, "damaged backup: refused");
      CHECK(SD(SUBC_OTHER, 0, 0, SUBB_MANY) == SUBD_E_MANY, "several backups for this identity: refused");
      CHECK(SD(7, 1, 0, SUBB_OK) == SUBD_E_NOBACKUP, "unknown class: refused");
      for (int d = -3; d <= 2; d++) CHECK(sub_decide_text(d)[0] != '?', "text for %d", d);
#undef SD
    }
    /* boot blocks the installer accepts: the known E one, plus the one of the radio's own backup */
    { uint32_t l[4]; int n = sub_boot_list(0, l); CHECK(n == 1 && l[0] == SUB_BOOT_CRC_E, "E only");
      n = sub_boot_list(0x12345678u, l); CHECK(n == 2 && l[1] == 0x12345678u, "+ backup");
      n = sub_boot_list(SUB_BOOT_CRC_E, l); CHECK(n == 1, "backup boot block = E: listed once"); }
    /* the restore-mode token */
    CHECK(restore_token_ok("RESTORE-SUB-CPU", 15) && restore_token_ok("RESTORE-SUB-CPU\r\n", 17) && restore_token_ok(" RESTORE-SUB-CPU ", 17), "token");
    CHECK(!restore_token_ok("RESTORE-SUB", 11) && !restore_token_ok("restore-sub-cpu", 15) && !restore_token_ok("RESTORE-SUB-CPUX", 16) && !restore_token_ok("", 0)
          && !restore_token_ok(0, 5), "not the token");
}


/* ------------------------------------------------------------------ the owner's consent to lose the original sub-CPU firmware
 * (owner decision 2026-12-21, docs/REGIONS.md section 7): \OPEN705\BACKUP\NO_BACKUP.TXT */
static int cons(const char *s, const char *id) { return sub_consent_check(s, (int)strlen(s), id); }
static void t_consent(void)
{
#define CT "I ACCEPT THAT THE ORIGINAL SUB-CPU FIRMWARE IS LOST FOREVER"
    static const char J[] = "120J00101J00";
    char b[256];
    CHECK(!strcmp(SUB_CONSENT_TEXT, CT), "the documented sentence");
    /* accepted: sentence + the identity the refusal screen shows, blanks / line ends around them */
    CHECK(cons(CT "\r\n120J00101J00\r\n", J) == SUBK_OK, "two lines, CR LF");
    CHECK(cons(CT "\n120J00101J00", J) == SUBK_OK, "two lines, LF, no line end at the end");
    CHECK(cons("\n " CT " \n\n 120J00101J00 \n", J) == SUBK_OK, "blanks around");
    /* no file */
    CHECK(sub_consent_check(0, -1, J) == SUBK_NONE && sub_consent_check("", -1, J) == SUBK_NONE, "no file");
    /* refused */
    CHECK(cons("", J) == SUBK_BAD && cons("\r\n", J) == SUBK_BAD && sub_consent_check(0, 5, J) == SUBK_BAD, "empty file");
    CHECK(cons(CT, J) == SUBK_BAD && cons(CT "\r\n", J) == SUBK_BAD, "sentence without the identity");
    CHECK(cons("120J00101J00", J) == SUBK_BAD, "identity without the sentence");
    CHECK(cons(CT "120J00101J00", J) == SUBK_BAD, "no separation");
    CHECK(cons(CT "\n121J00101J00", J) == SUBK_BAD, "identity of another radio");
    CHECK(cons(CT "\n120J00101J0", J) == SUBK_BAD && cons(CT "\n120J00101J000", J) == SUBK_BAD, "identity cut / longer");
    CHECK(cons(CT "\n120J00101J00\nx", J) == SUBK_BAD && cons("x " CT "\n120J00101J00", J) == SUBK_BAD, "other text around");
    CHECK(cons("I accept that the original sub-CPU firmware is lost forever\n120J00101J00", J) == SUBK_BAD, "lower case");
    CHECK(cons("I ACCEPT THAT THE ORIGINAL SUB-CPU FIRMWARE IS LOST\n120J00101J00", J) == SUBK_BAD, "partial sentence");
    CHECK(cons(CT "\nNONE", J) == SUBK_BAD, "NONE while the sub-CPU reports an identity");
    CHECK(sub_consent_check(CT "\n120J00101J00\0", (int)sizeof CT + 13, J) == SUBK_BAD, "NUL behind the text");
    /* every single changed, missing or cut character refuses */
    { int n = snprintf(b, sizeof b, "%s\n%s", CT, J), bad = 0;
      CHECK(sub_consent_check(b, n, J) == SUBK_OK, "reference");
      for (int i = 0; i < n; i++) { char c = b[i]; b[i] = c == 'Z' ? 'Y' : 'Z'; if (sub_consent_check(b, n, J) != SUBK_BAD) bad++; b[i] = c;
                                    if (sub_consent_check(b, i, J) != SUBK_BAD) bad++; }
      CHECK(bad == 0, "%d changed / cut texts accepted", bad); }
    /* no identity on the screen: the word NONE; an identity that is not 12 letters / digits can not be consented to */
    CHECK(cons(CT "\nNONE", 0) == SUBK_OK && cons(CT "\n120J00101J00", 0) == SUBK_BAD, "no identity: NONE");
    CHECK(cons(CT "\n????????????", "????????????") == SUBK_BAD && cons(CT "\n120J", "120J") == SUBK_BAD && cons(CT "\n", "") == SUBK_BAD, "unusable identity");
    /* the decision: consent stands in for the missing backup only, and only on a radio that is not of the E family */
    { struct sub_facts s;
#define SC(c, k, b, g) (s.cls = (c), s.key_e = (k), s.same_crc = 0, s.backup = (b), s.consent = (g), sub_decide(&s))
      CHECK(SC(SUBC_OTHER, 0, SUBB_NONE, SUBK_OK) == SUBD_WRITE_CONSENT, "J + consent: write");
      CHECK(SC(SUBC_NONE, 0, SUBB_NONE, SUBK_OK) == SUBD_WRITE_CONSENT, "J, application erased by an interrupted write + consent: write");
      CHECK(SC(SUBC_ICOM_E, 0, SUBB_NONE, SUBK_OK) == SUBD_WRITE_CONSENT, "E application on a J radio + consent: write");
      CHECK(SC(SUBC_OTHER, 0, SUBB_NONE, SUBK_NONE) == SUBD_E_NOBACKUP, "J without consent: refused as before");
      CHECK(SC(SUBC_OTHER, 0, SUBB_NONE, SUBK_BAD) == SUBD_E_CONSENT, "J, wrong consent text: refused");
      CHECK(SC(SUBC_OTHER, 0, SUBB_NONE, 77) == SUBD_E_CONSENT, "unknown consent value: refused");
      for (int g = SUBK_NONE; g <= SUBK_BAD; g++) {
          CHECK(SC(SUBC_OTHER, 0, SUBB_OK, g) == SUBD_WRITE_BACKED, "valid backup: used, consent %d ignored", g);
          CHECK(SC(SUBC_OTHER, 0, SUBB_BAD, g) == SUBD_E_BADBACKUP && SC(SUBC_OTHER, 0, SUBB_MANY, g) == SUBD_E_MANY, "damaged / several backups: refused, consent %d", g);
          CHECK(SC(SUBC_OTHER, 1, SUBB_NONE, g) == SUBD_E_NOBACKUP, "E radio, unknown firmware: refused, consent %d has no effect", g);
          CHECK(SC(SUBC_ICOM_E, 1, SUBB_NONE, g) == SUBD_WRITE && SC(SUBC_NONE, 1, SUBB_NONE, g) == SUBD_WRITE, "E radio: consent %d has no effect", g);
          CHECK(SC(SUBC_OPEN, 0, SUBB_NONE, g) == SUBD_WRITE && SC(7, 0, SUBB_NONE, g) == SUBD_E_NOBACKUP, "open705 / unknown class, consent %d", g);
      }
#undef SC
    }
    for (int d = -4; d <= 3; d++) CHECK(sub_decide_text(d)[0] != '?', "text for %d", d);
    /* the boot block out of the link trace (32 x [FB + 256 bytes], the last bytes received before SUBPROG_E_BOOTUNKNOWN) */
    { static uint8_t t[100 + 32 * 257], o[0x2000], w[0x2000]; uint32_t crc;
      for (uint32_t i = 0; i < 0x2000; i++) w[i] = (uint8_t)rnd();
      crc = crc32_upd(0, w, 0x2000);
      memset(t, 0xFB, 100);
      for (uint32_t k = 0; k < 32; k++) { t[100 + k * 257] = 0xFB; memcpy(t + 100 + k * 257 + 1, w + k * 256, 256); }
      CHECK(sub_boot_from_trace(t, sizeof t, crc, o) == 0 && !memcmp(o, w, sizeof w), "boot block from the trace");
      CHECK(sub_boot_from_trace(t + 100, 32 * 257, crc, o) == 0, "exact length");
      CHECK(sub_boot_from_trace(t + 101, 32 * 257 - 1, crc, o) < 0, "trace too short");
      CHECK(sub_boot_from_trace(t, sizeof t, crc ^ 1, o) < 0, "CRC differs");
      t[100 + 5 * 257] = 0xFA; CHECK(sub_boot_from_trace(t, sizeof t, crc, o) < 0, "answer byte"); }
#undef CT
}

/* ------------------------------------------------------------------ two-step install (docs/RELEASE_PACKAGES.md "Two-step install"):
 * the step-1 bundle (PKG_F_STAGE1: bootloader + notice only) and stage2_check(), the step-1 installer's test of the full package B
 * it finds on the card before it gives firmware-main up */
static uint8_t *make_stage1_bundle(uint32_t *blen, int with_bl)
{
    uint32_t blen0; uint8_t *full = make_bundle(&blen0);          /* the BOOTLDR part of the full bundle, byte for byte */
    const struct pkg_part *fb = &((const struct pkg_hdr *)full)->part[0];
    uint32_t nlen = 16, total = PKG_HDR_LEN + ((fb->len + 15) & ~15u) + nlen;
    uint8_t *b = calloc(1, total);
    struct pkg_hdr *h = (struct pkg_hdr *)b;
    memcpy(h->magic, PKG_MAGIC, 8); h->hdr_len = PKG_HDR_LEN; h->nparts = 2; h->flags = PKG_F_STAGE1;
    strcpy(h->version, "20261221v85"); strcpy(h->model, "IC-705"); memcpy(h->model_key, "JEBA88IP1BQAY3AV", 16); h->bl_min = 0x200;
    h->part[0] = *fb; h->part[0].off = PKG_HDR_LEN;
    if (!with_bl) h->part[0].type = 9;
    memcpy(b + PKG_HDR_LEN, full + fb->off, fb->len);
    strcpy(h->part[1].name, "NOTICE"); h->part[1].type = PKG_NOTICE; h->part[1].off = PKG_HDR_LEN + ((fb->len + 15) & ~15u); h->part[1].len = nlen;
    memset(b + h->part[1].off, 'n', nlen);
    seal_part(b, total, 0); seal_part(b, total, 1); seal_hdr(b);
    free(full);
    *blen = total;
    return b;
}
static void seal_fwm(uint8_t *f, uint32_t flen)               /* payload length, CRC-32, SHA-256 and header CRC of a .fwm (tools/fwmpack.py) */
{
    sha256_t c; uint32_t len = flen - 256;
    put32(f + 56, len); put32(f + 60, crc32_upd(0, f + 256, len));
    sha256_init(&c); sha256_update(&c, f + 256, len); sha256_final(&c, f + 64);
    put32(f + 252, crc32_upd(0, f, 252));
}
/* a full package B: .fwm header, installer "code" (with a stray magic text, as the real installer has), the full bundle 16-aligned */
static uint8_t *make_stage2(uint32_t *flen, const uint8_t *bundle, uint32_t bun_len, uint32_t *bundle_off)
{
    uint32_t code = 0x130, len = code + bun_len, total = 256 + len;
    uint8_t *f = calloc(1, total);
    memcpy(f, "O705FWM1", 8); put32(f + 8, 1); strcpy((char *)f + 16, "OPEN705 20261221v85 installer");
    put32(f + 48, 0x20100000u); put32(f + 52, 0x20100000u);
    for (uint32_t i = 0; i < code; i++) f[256 + i] = (uint8_t)(i * 13 + 1);
    memcpy(f + 256 + 0x21, PKG_MAGIC, 8);                          /* not 16-aligned, no header: must be skipped */
    memcpy(f + 256 + code, bundle, bun_len);
    seal_fwm(f, total);
    *flen = total; *bundle_off = code;
    return f;
}
static void t_stage1(void)
{
    uint32_t blen, slen, flen, boff, n;
    uint8_t *full = make_bundle(&blen), *s1 = make_stage1_bundle(&slen, 1), *b, *f, *v;
    const struct pkg_part *mybl = &((const struct pkg_hdr *)s1)->part[0];
    struct stage2_info si;
    const char *r;
    static const uint8_t key_e[16] = "JEBA88IP1BQAY3AV", key_j[16] = "Q70RBTXTFUZ0LTF2";
    /* the step-1 bundle */
    r = pkg_check(s1, slen); CHECK(r == 0, "valid step-1 bundle refused: %s", r ? r : "");
    b = dup_exact(s1, slen); ((struct pkg_hdr *)b)->flags = 0; seal_hdr(b);
    CHECK(pkg_check(b, slen) != 0, "a bundle without FWMAIN / SUBAPP accepted without the step-1 flag"); free(b);
    v = make_stage1_bundle(&n, 0); CHECK(pkg_check(v, n) != 0, "step-1 bundle without BOOTLDR accepted"); free(v);
    b = dup_exact(s1, slen); ((struct pkg_hdr *)b)->nparts = 1; seal_hdr(b);
    CHECK(pkg_check(b, slen) != 0, "step-1 bundle with 1 part accepted"); free(b);
    r = pkg_check(full, blen); CHECK(r == 0, "the full bundle refused: %s", r ? r : "");
    b = dup_exact(full, blen); ((struct pkg_hdr *)b)->flags = PKG_F_STAGE1; seal_hdr(b);
    CHECK(pkg_check(b, blen) == 0, "a step-1 flagged bundle with all parts refused (only BOOTLDR is required)"); free(b);
    /* stage2_check: the full package B found on the card */
    f = make_stage2(&flen, full, blen, &boff);
    memset(&si, 0, sizeof si);
    r = stage2_check(f, flen, key_e, mybl, &si);
    CHECK(r == 0, "valid step-2 file refused: %s", r ? r : "");
    CHECK(si.bundle_off == boff && si.payload_len == flen - 256 && !strcmp(si.version, "20261213v15") && !strcmp(si.fwm_version, "OPEN705 20261221v85 installer"),
          "stage2 info: bundle at %x (want %x), payload %u, version '%s', fwm '%s'", si.bundle_off, boff, si.payload_len, si.version, si.fwm_version);
    CHECK(stage2_check(f, flen, key_j, mybl, &si) != 0, "step-2 file of the other family (model key) accepted");
#define S2(desc, edit, reseal) do { uint8_t *g = dup_exact(f, flen); uint32_t gl = flen; edit; if (reseal) seal_fwm(g, gl); \
        r = stage2_check(g, gl, key_e, mybl, &si); CHECK(r != 0, "step-2 '%s' accepted", desc); free(g); } while (0)
    S2("payload byte (not re-sealed)", g[256 + 5] ^= 1, 0);
    S2("payload SHA-256", (g[64] ^= 1, put32(g + 252, crc32_upd(0, g, 252))), 0);
    S2("header CRC", g[252] ^= 1, 0);
    S2("magic", g[0] = 'X', 1);
    S2("header version 2", put32(g + 8, 2), 1);
    S2("flags", put32(g + 12, 1), 1);
    S2("load address", put32(g + 48, 0x20200000u), 1);
    S2("entry address", put32(g + 52, 0x20100004u), 1);
    S2("file cut (length word)", gl = flen - 16, 0);
    S2("file cut and re-sealed inside the bundle", gl = 256 + boff + 100, 1);
    S2("no bundle (magic)", g[256 + boff] = 'X', 1);
    S2("bundle damaged (part byte)", g[256 + boff + ((struct pkg_hdr *)full)->part[1].off] ^= 1, 1);
    S2("bundle is a step-1 bundle", (((struct pkg_hdr *)(g + 256 + boff))->flags = PKG_F_STAGE1, seal_hdr(g + 256 + boff)), 1);
    S2("another bootloader part", (g[256 + boff + ((struct pkg_hdr *)full)->part[0].off] ^= 1, seal_part(g + 256 + boff, blen, 0), seal_hdr(g + 256 + boff)), 1);
    S2("another model key in the bundle", (((struct pkg_hdr *)(g + 256 + boff))->model_key[0] = 'Q', seal_hdr(g + 256 + boff)), 1);
#undef S2
    CHECK(stage2_check(f, 200, key_e, mybl, &si) != 0, "step-2 file shorter than a header accepted");
    CHECK(stage2_check(f, STAGE2_MAX + 1, key_e, mybl, &si) != 0, "step-2 file over STAGE2_MAX accepted");
    /* fuzz: mutated (and mostly re-sealed) step-2 files are refused, or accepted with the bundle inside the file */
    {
        int acc = 0, bad = 0;
        for (int it = 0; it < 20000; it++) {
            uint32_t gl = flen; uint8_t *g;
            if ((rnd() & 7) == 0) gl = rnd() % (flen + 1);
            g = malloc(gl ? gl : 1); memcpy(g, f, gl);
            for (int k = 0, nm = 1 + (int)(rnd() % 6); k < nm && gl; k++) {
                uint32_t pos = (rnd() & 1) ? rnd() % (gl < 256 ? gl : 256) : rnd() % gl;
                g[pos] ^= (uint8_t)(1u << (rnd() % 8));
            }
            if (gl >= 256 && (rnd() % 3)) seal_fwm(g, gl);
            if (!stage2_check(g, gl, key_e, mybl, &si)) {
                acc++;
                if (si.bundle_off % 16 || (uint64_t)256 + si.bundle_off + PKG_HDR_LEN > gl || si.payload_len != gl - 256) bad++;
            }
            free(g);
        }
        CHECK(bad == 0, "stage2 fuzz: %d accepted files with the bundle outside", bad);
        printf("stage2 fuzz: 20000 iterations, %d accepted (all within bounds)\n", acc);
    }
    free(f); free(full); free(s1);
}

/* ------------------------------------------------------------------ streamed parts (since 20261225: firmware-main is 6.2 MB with the
 * RADE V2 weights, more than the installer's free RAM; it is checked and written to flash in 64 KiB pieces, policy.h pstream_*) */
static const char *ps_all(const uint8_t *v, int part, uint8_t *out, uint32_t cap, uint32_t *n, uint32_t step)
{
    uint32_t osz = 0; const char *r = pstream_open(v, &((const struct pkg_hdr *)v)->part[part], &osz);
    *n = 0;
    if (r) return r;
    if (osz > cap) return "test: osz larger than the test buffer";
    for (uint32_t o = 0; o < osz; ) {
        uint32_t k = osz - o < step ? osz - o : step;
        if ((r = pstream_read(out + o, k))) return r;
        o += k;
        if (pstream_pos() != o) return "test: pstream_pos";
    }
    *n = osz;
    return pstream_end();
}
static uint8_t *mk_fwm(uint32_t plen)                                    /* an O705FWM1 package: header + payload */
{
    uint8_t *f = malloc(256 + plen); struct fwm_hdr *h = (struct fwm_hdr *)f; sha256_t c;
    memset(f, 0, 256);
    for (uint32_t i = 0; i < plen; i++) f[256 + i] = (i & 0x10000) ? (uint8_t)rnd() : (uint8_t)(i >> 7);
    memcpy(h->magic, "O705FWM1", 8); h->hver = 1; strcpy(h->version, "fw 20261225v47 0123456789ab");
    h->load = h->entry = 0x20100000u; h->len = plen; h->crc = crc32_upd(0, f + 256, plen);
    sha256_init(&c); sha256_update(&c, f + 256, plen); sha256_final(&c, h->sha);
    h->hcrc = crc32_upd(0, f, 252);
    return f;
}
static const char *fwm_df_check(const uint8_t *f, uint32_t flen, uint8_t hdr[256])    /* f deflated as the FWMAIN part */
{
    uint32_t plen, blen; uint8_t *p = df_part(f, flen, flen, &plen), *v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, plen);
    uint8_t *scratch = malloc(0x10000);
    const char *r = pkg_check(v, blen);
    if (!r) r = fwm_stream_check(v, &((struct pkg_hdr *)v)->part[1], hdr, scratch, 0x10000);
    free(scratch); free(v); free(p);
    return r;
}
static void t_stream(void)
{
    enum { BIG = 6300000 };
    uint8_t *d = malloc(BIG), *o = malloc(BIG), *p, *v, *c;
    uint32_t plen, blen, n, clen;
    const char *r;
    /* a 6.3 MB deflated FWMAIN (over the old 4 MiB part limit): accepted, streamed in odd and in flash-block steps */
    for (uint32_t i = 0; i < BIG; i++) d[i] = (i & 0x2000) ? (uint8_t)rnd() : (uint8_t)((i * 13) >> 5);
    p = df_part(d, BIG, BIG, &plen); v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, plen);
    r = pkg_check(v, blen); CHECK(!r, "6.3 MB deflated FWMAIN refused by pkg_check: %s", r ? r : "");
    static const uint32_t steps[] = { 0x10000, 4093, 300000 };
    for (unsigned s = 0; s < 3; s++) {
        memset(o, 0, BIG);
        r = ps_all(v, 1, o, BIG, &n, steps[s]);
        CHECK(!r && n == BIG && !memcmp(o, d, BIG), "6.3 MB FWMAIN streamed in steps of %u: %s", steps[s], r ? r : "content differs");
    }
    { uint8_t *buf = malloc(16); const uint8_t *dd; uint32_t len;
      CHECK(pkg_part_get(v, &((struct pkg_hdr *)v)->part[1], buf, 16, &dd, &len) != 0, "pkg_part_get decoded 6.3 MB into a 16-byte buffer"); free(buf); }
    free(v); free(p);
    /* small parts, every length 1..300, byte by byte and in 3-byte steps, stored (level 0) and Huffman blocks */
    { int bad = 0;
      static const int lv[] = { 0, 1, 9 };
      for (uint32_t len = 1; len <= 300; len++)
          for (unsigned a = 0; a < 3; a++) {
              for (uint32_t i = 0; i < len; i++) d[i] = (uint8_t)(i % 5 == 0 ? rnd() : i);
              c = zdeflate(d, len, lv[a], Z_DEFAULT_STRATEGY, 0, 0, &clen);
              p = malloc(8 + clen); memcpy(p, PKG_DF_MAGIC, 4); memcpy(p + 4, &len, 4); memcpy(p + 8, c, clen); free(c);
              v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, 8 + clen);
              for (uint32_t step = 1; step <= 3; step += 2) if (ps_all(v, 1, o, BIG, &n, step) || n != len || memcmp(o, d, len)) bad++;
              free(v); free(p);
          }
      CHECK(bad == 0, "small streamed parts: %d of 1800 wrong", bad); }
    /* every strategy on 300 kB, streamed */
    { static const int st[] = { Z_DEFAULT_STRATEGY, Z_FIXED, Z_HUFFMAN_ONLY, Z_RLE, Z_FILTERED };
      for (uint32_t i = 0; i < 300000; i++) d[i] = (uint8_t)((i & 0x400) ? rnd() & 0x0F : (i * 13) >> 3);
      for (unsigned s = 0; s < 5; s++) {
          c = zdeflate(d, 300000, 6, st[s], 0, 0, &clen);
          uint32_t osz = 300000; p = malloc(8 + clen); memcpy(p, PKG_DF_MAGIC, 4); memcpy(p + 4, &osz, 4); memcpy(p + 8, c, clen); free(c);
          v = df_bundle(&blen, 2, PKG_SUBAPP | PKG_T_DEFL, p, 8 + clen);
          r = ps_all(v, 2, o, BIG, &n, 777);
          CHECK(!r && n == 300000 && !memcmp(o, d, 300000), "strategy %d streamed: %s", st[s], r ? r : "content differs");
          free(v); free(p);
      } }
    /* the stream must end exactly as for inflate_dec: every cut fails, a trailing byte fails, osz + 1 / osz - 1 fail */
    for (uint32_t i = 0; i < 4000; i++) d[i] = (uint8_t)((i * 31) ^ (i >> 5));
    c = zdeflate(d, 4000, 9, Z_DEFAULT_STRATEGY, 0, 0, &clen);
    { int bad = 0;
      for (uint32_t k = 1; k < clen; k++) {
          uint32_t osz = 4000; p = malloc(8 + k); memcpy(p, PKG_DF_MAGIC, 4); memcpy(p + 4, &osz, 4); memcpy(p + 8, c, k);
          v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, 8 + k);
          if (!ps_all(v, 1, o, BIG, &n, 0x10000)) bad++;
          free(v); free(p);
      }
      CHECK(bad == 0, "streamed: %d truncated streams accepted", bad); }
    { uint32_t osz = 4000; p = malloc(9 + clen); memcpy(p, PKG_DF_MAGIC, 4); memcpy(p + 4, &osz, 4); memcpy(p + 8, c, clen); p[8 + clen] = 0;
      v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, 9 + clen); CHECK(ps_all(v, 1, o, BIG, &n, 0x10000) != 0, "streamed: trailing byte accepted"); free(v);
      for (int dlt = -1; dlt <= 1; dlt += 2) {
          osz = 4000 + dlt; memcpy(p + 4, &osz, 4);
          v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, 8 + clen); CHECK(ps_all(v, 1, o, BIG, &n, 0x10000) != 0, "streamed: osz %u for 4000 bytes accepted", osz); free(v);
      }
      osz = 4000; memcpy(p + 4, &osz, 4);
      v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, 8 + clen);
      CHECK(!pstream_open(v, &((struct pkg_hdr *)v)->part[1], &n) && n == 4000 && pstream_read(o, 4001) != 0, "streamed: a read beyond osz accepted");
      CHECK(pstream_read(o, 1) != 0 && pstream_end() != 0, "streamed: reads after an error must keep failing");
      CHECK(!pstream_open(v, &((struct pkg_hdr *)v)->part[1], &n) && !pstream_read(o, 100) && pstream_end() != 0, "streamed: pstream_end before osz accepted");
      CHECK(!pstream_open(v, &((struct pkg_hdr *)v)->part[1], &n) && !pstream_read(o, 4000) && !pstream_end() && !memcmp(o, d, 4000), "streamed: re-open restarts the part");
      free(v); free(p); }
    free(c);
    /* a back reference before the start of the output */
    { static const uint8_t dict[] = "0123456789abcdefghij0123456789abcdefghij";
      c = zdeflate(dict, 30, 9, Z_DEFAULT_STRATEGY, dict, sizeof dict - 1, &clen);
      uint32_t osz = 30; p = malloc(8 + clen); memcpy(p, PKG_DF_MAGIC, 4); memcpy(p + 4, &osz, 4); memcpy(p + 8, c, clen); free(c);
      v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, 8 + clen);
      CHECK(ps_all(v, 1, o, BIG, &n, 1) != 0, "streamed: distance beyond the output start accepted"); free(v); free(p); }
    /* fuzz: mutated streams - never a write beyond the asked bytes, never a read beyond the part (ASan) */
    { for (uint32_t i = 0; i < 20000; i++) d[i] = (uint8_t)((i & 0x100) ? rnd() & 3 : i >> 4);
      c = zdeflate(d, 20000, 9, Z_DEFAULT_STRATEGY, 0, 0, &clen);
      for (int it = 0; it < 3000; it++) {
          uint32_t osz = 1 + rnd() % 22000; p = malloc(8 + clen); memcpy(p, PKG_DF_MAGIC, 4); memcpy(p + 4, &osz, 4); memcpy(p + 8, c, clen);
          for (int k = 0, f = 1 + rnd() % 4; k < f; k++) p[8 + rnd() % clen] ^= (uint8_t)(1u << (rnd() % 8));
          v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, p, 8 + clen);
          uint8_t *ob = malloc(osz); ps_all(v, 1, ob, osz, &n, 1 + rnd() % 5000); free(ob);
          free(v); free(p);
      }
      free(c); CHECK(1, "streamed fuzz ran"); }
    /* a stored (uncompressed) part and an LZSS part stream too */
    { uint32_t vl; uint8_t *w = make_bundle(&vl);
      r = ps_all(w, 1, o, BIG, &n, 5); CHECK(!r && n == 48 && !memcmp(o, w + ((struct pkg_hdr *)w)->part[1].off, 48), "stored part streamed: %s", r ? r : "content differs"); free(w); }
    { static const uint8_t s6[] = { 0x01, 'A', 0xEE, 0xF2 }, s2[] = { 0x03, 'A', 'B' }, s7[] = { 0x01, 'A', 0xEE, 0xF2, 0x00 };
      v = lz_bundle(&blen, s6, 4, 6); r = ps_all(v, 1, o, BIG, &n, 1); CHECK(!r && n == 6 && !memcmp(o, "AAAAAA", 6), "LZSS part streamed: %s", r ? r : "content differs"); free(v);
      v = lz_bundle(&blen, s6, 4, 4); r = ps_all(v, 1, o, BIG, &n, 3); CHECK(!r && n == 4, "LZSS: osz ending inside the last reference (as lzss_dec): %s", r ? r : ""); free(v);
      v = lz_bundle(&blen, s2, 3, 1); CHECK(ps_all(v, 1, o, BIG, &n, 1) != 0, "LZSS streamed: an item left over accepted"); free(v);
      v = lz_bundle(&blen, s7, 5, 6); CHECK(ps_all(v, 1, o, BIG, &n, 1) != 0, "LZSS streamed: trailing byte accepted"); free(v);
      v = lz_bundle(&blen, s6, 3, 6); CHECK(ps_all(v, 1, o, BIG, &n, 1) != 0, "LZSS streamed: truncated stream accepted"); free(v); }
    /* limits: FWMAIN up to the firmware-main flash region (PKG_FWM_MAX), every other part up to PKG_PART_MAX */
    { uint32_t osz; uint8_t q[16] = "DFL1"; q[8] = 0x03; q[9] = 0x00;
      osz = PKG_FWM_MAX; memcpy(q + 4, &osz, 4); v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, q, 10);
      r = pkg_check(v, blen); CHECK(!r, "FWMAIN osz = PKG_FWM_MAX refused: %s", r ? r : ""); free(v);
      osz = PKG_FWM_MAX + 1; memcpy(q + 4, &osz, 4); v = df_bundle(&blen, 1, PKG_FWMAIN | PKG_T_DEFL, q, 10); CHECK(pkg_check(v, blen) != 0, "FWMAIN osz > PKG_FWM_MAX accepted"); free(v);
      osz = PKG_PART_MAX + 1; memcpy(q + 4, &osz, 4);
      v = df_bundle(&blen, 2, PKG_SUBAPP | PKG_T_DEFL, q, 10); CHECK(pkg_check(v, blen) != 0, "SUBAPP osz > PKG_PART_MAX accepted"); free(v);
      v = df_bundle(&blen, 0, PKG_BOOTLOADER | PKG_T_DEFL, q, 10); CHECK(pkg_check(v, blen) != 0, "BOOTLDR osz > PKG_PART_MAX accepted"); free(v);
      osz = PKG_PART_MAX; memcpy(q + 4, &osz, 4);
      v = df_bundle(&blen, 2, PKG_SUBAPP | PKG_T_DEFL, q, 10); CHECK(!pkg_check(v, blen), "SUBAPP osz = PKG_PART_MAX refused"); free(v); }
    /* fwm_stream_check: the .fwm checks of the installer's step 1 without a RAM copy of the firmware */
    { uint8_t hdr[256]; uint8_t *f = mk_fwm(6000000);
      r = fwm_df_check(f, 6000256, hdr);
      CHECK(!r && !memcmp(hdr, f, 256), "6 MB firmware-main streamed check: %s", r ? r : "header not returned");
      f[256 + 5000000] ^= 1;  r = fwm_df_check(f, 6000256, hdr); CHECK(r != 0, "payload byte changed: accepted");
      f[256 + 5000000] ^= 1;  ((struct fwm_hdr *)f)->hcrc ^= 1; r = fwm_df_check(f, 6000256, hdr); CHECK(r != 0, "header CRC changed: accepted");
      ((struct fwm_hdr *)f)->hcrc ^= 1; r = fwm_df_check(f, 6000000, hdr); CHECK(r != 0, "payload shorter than the header length: accepted");
      ((struct fwm_hdr *)f)->entry = 0x20100000u + 6000000u; ((struct fwm_hdr *)f)->hcrc = crc32_upd(0, f, 252);
      r = fwm_df_check(f, 6000256, hdr); CHECK(r != 0, "entry outside the payload: accepted");
      free(f);
      f = mk_fwm(40); r = fwm_df_check(f, 296, hdr); CHECK(!r, "small firmware-main streamed check: %s", r ? r : "");
      { uint32_t blen2; uint8_t *w = df_bundle(&blen2, 1, PKG_FWMAIN, f, 296), *scratch = malloc(0x10000);  /* stored as is */
        r = pkg_check(w, blen2); if (!r) r = fwm_stream_check(w, &((struct pkg_hdr *)w)->part[1], hdr, scratch, 0x10000);
        CHECK(!r, "stored firmware-main streamed check: %s", r ? r : ""); free(scratch); free(w); }
      free(f); }
    free(d); free(o);
}
int main(int argc, char **argv)
{
    uint32_t slen; uint8_t *syn = make_bundle(&slen);
    t_sub();
    t_consent();
    t_build_id();
    t_decide();
    t_loop();
    t_pkg_crafted();
    t_stage1();
    t_lzss();
    t_inflate();
    t_stream();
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
