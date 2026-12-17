/* open705 - XIP-after-write experiment on the scratch block 0xFF0000 (`flash xipcheck`).
 *
 * Question (docs/REVIEW_RELEASE_FABLE.md B5, docs/STATUS.md "Bootloader 70f2a8882957 on the real
 * radio"): bootloader 0.2's blupdate failed 10 times in a row on block 0x010000 with "verify (XIP)
 * mismatch" although the manual-mode read-back passed. Hypothesis: enter_manual() reads XIP
 * 0x18010000 (dummy read, made with DRCR = 0) and that SPIBSC read-cache entry survives the RCF
 * flush of leave_manual(), so the XIP compare of the block that starts there sees old bytes.
 *
 * The experiment rewrites the scratch block only (XC_BLOCK = 0xFF0000; unused: docs/BOOTLOADER.md
 * flash map, all FF in the factory dump inputs/dump1.bin, no firmware-main reaches it) and asks:
 *   round 1  0.2 order, dummy read at the START OF THIS BLOCK (the situation of block 0x010000):
 *            look at the first 32 bytes only (no other XIP read before), again after one more RCF
 *            flush, then the whole block, then the first 32 bytes again (displaced by the reads?)
 *   round 2  the same with a new pattern (the radio failed 10 times in a row), then the 0.3 refresh
 *            (RCF + 64 KiB of another block + RCF), first 32 bytes, whole block
 *   round 3  0.2 order, dummy read at 0x18010000 (what 0.2's `flash selftest` did - it passed)
 *   round 4  0.3 order (refresh before any look), dummy read at the start of this block
 *   restore  the original 64 KiB, written and verified the 0.3 way
 * Every round: the pre-write XIP read of the block (as fl_write does), erase, program (page 0 last),
 * manual-mode read-back (03) - through the running bootloader's own ll_erase / ll_program and its
 * write window - then the XIP looks. A difference is described: bytes, first / last offset, how many
 * still hold the block's PREVIOUS content ("stale") or FF, 16 bytes at the first one.
 * Verdict: CONFIRMED when round 1 or 2 sees stale data and rounds 3 and 4 are clean; NOT REPRODUCED
 * when every look is clean; OTHER otherwise. The summary lines carry every count.
 *
 * The same file is the probe main/probes/xipcheck (bootloader 0.2) and part of bootloader 0.3; nothing in
 * it depends on svc.h. In 0.3 the refresh used is the bootloader's own fl_xip_refresh(). */
#include "xipchk.h"
#ifndef XC_PROBE                            /* main/probes/xipcheck/main.c defines XC_PROBE and includes this file */
#define XC_IN_BOOTLOADER
#endif

#define R32(a)     (*(volatile uint32_t *)(a))
#define SB          0x3FEFA000u
#define CMNCR       R32(SB + 0x00)
#define SPBCR       R32(SB + 0x08)
#define DRCR        R32(SB + 0x0C)
#define DRCMR       R32(SB + 0x10)
#define DREAR       R32(SB + 0x14)
#define DRENR       R32(SB + 0x1C)
#define SMCR        R32(SB + 0x20)
#define SMCMR       R32(SB + 0x24)
#define SMADR       R32(SB + 0x28)
#define SMENR       R32(SB + 0x30)
#define SMRDR0      R32(SB + 0x38)
#define CMNSR       R32(SB + 0x48)
#define DRDMCR      R32(SB + 0x58)
#define DRDRENR     R32(SB + 0x5C)
#define XIP         0x18000000u
#define BLK         0x10000u

#ifdef XC_IN_BOOTLOADER
void fl_xip_refresh(uint32_t off, uint32_t len);
#define xc_refresh fl_xip_refresh
#else
/* copy of bootloader 0.3's fl_xip_refresh() (main/bootloader/core/flash.c), for the probe on bootloader 0.2 */
static volatile uint32_t xc_sink;
static void xc_refresh(uint32_t off, uint32_t len)
{
    const volatile uint32_t *p = (const volatile uint32_t *)(XIP + (((off & 0xFF0000u) ^ 0x800000u)));
    uint32_t acc = 0, sctlr;
    DRCR = DRCR | 0x200u;
    (void)DRCR;
    for (uint32_t i = 0; i < BLK / 4u; i += 2u) acc ^= p[i];
    xc_sink = acc;
    DRCR = DRCR | 0x200u;
    (void)DRCR;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    if (sctlr & 4u) {
        for (uint32_t a = (XIP + off) & ~31u; a < XIP + off + len; a += 32u) __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(a) : "memory");
        __asm__ volatile("dsb" ::: "memory");
    }
}
#endif

/* XIP -> manual: the register sequence of main/bootloader/core/flash.c enter_manual() (stock loader 0x200041CC), with the
 * address of the dummy XIP read as a parameter (0.2 and 0.3 use XIP + 0x10000) */
static void manual_on(uint32_t dummy)
{
    uint32_t cap = 2000000u;
    DRCR = (DRCR & ~0x01000000u) | 0x01000000u;
    DRCR = (DRCR & ~0x200u) | 0x200u;
    (void)DRCR;
    DRCR = 0;
    do { (void)R32(dummy); } while ((CMNSR & 1u) != 1u && cap--);
    DREAR = 1;
    CMNCR = 0x81FFF320u;
    SPBCR = (SPBCR & ~0xFF03u) | 0x200u;
}

/* manual -> quad XIP: main/bootloader/core/flash.c leave_manual(), unchanged from 0.2 (ends with an RCF flush) */
static void manual_off(void)
{
    CMNCR = CMNCR & 0x7F7F7FFCu;
    (void)CMNCR;
    DRCR = (DRCR & ~0x200u) | 0x200u;
    SPBCR = (SPBCR & ~0xFF03u) | 0x100u;
    DRCR = (DRCR & 0xFFF0FEFEu) | 0x000F0101u;
    DRCMR = (DRCMR & ~0x00FF0000u) | 0x00EB0000u;
    DRENR = (DRENR & 0x0CCC200Fu) | 0x0202C700u;
    DREAR = DREAR & ~0x00FF0000u & ~7u;
    DRDMCR = (DRDMCR & ~0x00030007u) | 0x00020005u;
    DRDRENR = DRDRENR & ~0x111u;
    DRCR = DRCR | 0x200u;
}

static int tend(void)
{
    uint32_t cap = 4000000u;
    while (!(CMNSR & 1u)) if (!cap--) return -1;
    return 0;
}

/* manual-mode read (03) of the whole block, compared with want: 0 = equal */
static int manual_verify(const uint8_t *want)
{
    int bad = 0;
    SMCMR = 0x03u << 16; SMADR = XC_BLOCK; SMENR = 0x4700u; SMCR = 0x101u;
    if (tend()) return -2;
    for (uint32_t i = 0; i < BLK; i++) {
        SMENR = 8u; SMCR = (i == BLK - 1u) ? 5u : 0x105u;
        if (tend()) return -2;
        if ((uint8_t)SMRDR0 != want[i]) bad = 1;
    }
    return bad ? -1 : 0;
}

static int all_ff(const uint8_t *p) { for (int i = 0; i < 256; i++) if (p[i] != 0xFFu) return 0; return 1; }

static void pattern(uint8_t *b, uint32_t seed)
{
    uint32_t x = seed;
    for (uint32_t i = 0; i < BLK; i += 4) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        b[i] = (uint8_t)x; b[i + 1] = (uint8_t)(x >> 8); b[i + 2] = (uint8_t)(x >> 16); b[i + 3] = (uint8_t)(x >> 24);
    }
}

static void copy_xip(uint8_t *d) { const volatile uint8_t *s = (const volatile uint8_t *)(XIP + XC_BLOCK); for (uint32_t i = 0; i < BLK; i++) d[i] = s[i]; }

/* XIP compare against e->want; describes a mismatch. returns the number of differing bytes */
static uint32_t xip_compare(const struct xc_env *e, const char *what)
{
    const volatile uint8_t *x = (const volatile uint8_t *)(XIP + XC_BLOCK);
    uint32_t n = 0, first = 0, last = 0, stale = 0, ff = 0, o = 0;
    uint8_t row[16];                                /* the 16-byte row of the first difference, as it was read */
    for (uint32_t i = 0; i < BLK; i++) {
        uint8_t v = x[i];
        if (n && i < o + 16u) row[i - o] = v;
        if (v == e->want[i]) continue;
        if (!n) {
            first = i; o = i & ~15u;
            for (uint32_t k = o; k < i; k++) row[k - o] = e->want[k];       /* (equal, read just before) */
            row[i - o] = v;
        }
        last = i; n++;
        if (v == e->prev[i]) stale++;
        if (v == 0xFFu) ff++;
    }
    if (!n) { e->out("xipcheck:   %s: XIP = written data (64 KiB equal)", what); return 0; }
    e->out("xipcheck:   %s: XIP DIFFERS in %u bytes, first +0x%x, last +0x%x; %u of them = previous content (stale), %u = FF",
           what, n, first, last, stale, ff);
    char hx[3][16 * 3 + 1];
    for (int k = 0; k < 3; k++) {
        const uint8_t *src = k == 0 ? row : k == 1 ? e->want + o : e->prev + o;
        for (int i = 0; i < 16; i++) {
            const char *h = "0123456789abcdef";
            hx[k][3 * i] = h[src[i] >> 4]; hx[k][3 * i + 1] = h[src[i] & 15]; hx[k][3 * i + 2] = ' ';
        }
        hx[k][47] = 0;
    }
    e->out("xipcheck:     +0x%04x XIP  %s", o, hx[0]);
    e->out("xipcheck:     +0x%04x want %s", o, hx[1]);
    e->out("xipcheck:     +0x%04x prev %s", o, hx[2]);
    return n;
}

/* one round: e->want -> scratch block. dummy = address of enter_manual's dummy read, refresh = 0.3 order.
 * returns 0 written (manual read-back ok), <0 the write itself failed */
static int write_round(const struct xc_env *e, uint32_t dummy, int refresh)
{
    int r;
    copy_xip(e->prev);                              /* the pre-write read of fl_write() (and the "previous content") */
    *e->win_lo = XC_BLOCK; *e->win_hi = XC_BLOCK + BLK;
    manual_on(dummy);
    r = e->erase(XC_BLOCK);
    for (uint32_t pg = 0x100; !r && pg < BLK; pg += 0x100) if (!all_ff(e->want + pg)) r = e->program(XC_BLOCK + pg, e->want + pg);
    if (!r && !all_ff(e->want)) r = e->program(XC_BLOCK, e->want);
    if (!r) r = manual_verify(e->want) ? -2 : 0;
    manual_off();
    *e->win_lo = *e->win_hi = 0;
    if (r == -2) e->out("xipcheck:   manual-mode read-back (03) DIFFERS - the write itself failed");
    else if (r) e->out("xipcheck:   flash command failed: %s", (e->fl_err && *e->fl_err) ? *e->fl_err : "?");
    else e->out("xipcheck:   erase + program + manual-mode read-back (03): ok");
    if (!r && refresh) xc_refresh(XC_BLOCK, BLK);
    return r;
}

/* flash gate (as main/bootloader/core/cmd.c flash_gate): JEDEC id 9D 60 18 (IS25LP128), status register QE set and no
 * block protection. 9F and 05 are read-only commands. 0 = ok */
static int read_frame(uint32_t cmd, uint8_t *out, int n)
{
    SMCMR = cmd << 16; SMENR = 0x4000u; SMCR = 0x101u;
    if (tend()) return -1;
    for (int i = 0; i < n; i++) {
        SMENR = 8u; SMCR = (i == n - 1) ? 5u : 0x105u;
        if (tend()) return -1;
        out[i] = (uint8_t)SMRDR0;
    }
    return 0;
}
static int gate(const struct xc_env *e)
{
    uint8_t id[3] = {0, 0, 0}, sr = 0;
    int r;
    manual_on(XIP + 0x10000u);
    r = read_frame(0x9F, id, 3) || read_frame(0x05, &sr, 1);
    manual_off();
    e->out("xipcheck: flash id %02x%02x%02x, status register %02x", id[0], id[1], id[2], sr);
    if (r || id[0] != 0x9D || id[1] != 0x60 || id[2] != 0x18 || !(sr & 0x40u) || (sr & 0x3Cu)) {
        e->out("xipcheck: ERROR not an IS25LP128 with QE set and no block protection - nothing written");
        return -1;
    }
    return 0;
}

/* the first 32 bytes of the block through XIP - and NOTHING else read, so that no other XIP read can
 * displace a cache entry before the look. returns the number of bytes that differ from want */
static uint32_t head(const struct xc_env *e, const char *what)
{
    const volatile uint8_t *x = (const volatile uint8_t *)(XIP + XC_BLOCK);
    uint8_t v[32];
    uint32_t n = 0, st = 0;
    for (int i = 0; i < 32; i++) v[i] = x[i];
    for (int i = 0; i < 32; i++) if (v[i] != e->want[i]) { n++; if (v[i] == e->prev[i]) st++; }
    if (!n) e->out("xipcheck:   %s: = written data", what);
    else e->out("xipcheck:   %s: %u of 32 bytes differ, %u of them = previous content (stale)", what, n, st);
    return n;
}

int xc_run(const struct xc_env *e)
{
    uint32_t h1 = 0, h1b = 0, h1c = 0, d1 = 0, h2 = 0, h2b = 0, d2 = 0, h3 = 0, d3 = 0, h4 = 0, d4 = 0, dr;
    int stale = 0, done = 0;
    e->out("xipcheck: scratch block 0x%06x only; 4 test writes + restore of the original content", XC_BLOCK);
    if (gate(e)) return -3;
    copy_xip(e->orig);

    e->out("xipcheck: round 1 - 0.2 order, dummy XIP read at 0x%08x (the block start, as 0x010000 in blupdate)", XIP + XC_BLOCK);
    pattern(e->want, 0x5A17C0DEu);
    if (write_round(e, XIP + XC_BLOCK, 0)) goto restore;
    h1 = head(e, "first 32 bytes right after leave_manual (0.2)");
    DRCR = DRCR | 0x200u; (void)DRCR;
    h1b = head(e, "first 32 bytes after one more RCF flush");
    d1 = xip_compare(e, "whole block through XIP");
    h1c = head(e, "first 32 bytes after the block was read");

    e->out("xipcheck: round 2 - the same with a new pattern, then the 0.3 refresh");
    pattern(e->want, 0xC0FFEE11u);
    if (write_round(e, XIP + XC_BLOCK, 0)) goto restore;
    h2 = head(e, "first 32 bytes right after leave_manual (0.2)");
    xc_refresh(XC_BLOCK, BLK);
    h2b = head(e, "first 32 bytes after the 0.3 refresh (RCF, 64 KiB elsewhere, RCF)");
    d2 = xip_compare(e, "whole block through XIP");
    stale = (h1 || h2 || d1 || d2);

    e->out("xipcheck: round 3 - 0.2 order, dummy XIP read at 0x%08x (0.2's own address; its selftest passed)", XIP + 0x10000u);
    pattern(e->want, 0x0705A5A5u);
    if (write_round(e, XIP + 0x10000u, 0)) goto restore;
    h3 = head(e, "first 32 bytes right after leave_manual (0.2)");
    d3 = xip_compare(e, "whole block through XIP");

    e->out("xipcheck: round 4 - 0.3 order (refresh before any look), dummy XIP read at the block start");
    pattern(e->want, 0x13579BDFu);
    if (write_round(e, XIP + XC_BLOCK, 1)) goto restore;
    h4 = head(e, "first 32 bytes after the 0.3 refresh");
    d4 = xip_compare(e, "whole block through XIP");
    done = 1;

    e->out("xipcheck: summary: r1 head %u / after RCF %u / after reading %u, block %u; r2 head %u / after refresh %u, block %u",
           h1, h1b, h1c, d1, h2, h2b, d2);
    e->out("xipcheck: summary: r3 (0.2 address) head %u, block %u; r4 (0.3 order) head %u, block %u", h3, d3, h4, d4);
    if (stale && !h3 && !d3 && !h4 && !d4)
        e->out("xipcheck: VERDICT hypothesis CONFIRMED: dummy read at the block start -> stale XIP after the write; 0.2 address + 0.3 order clean");
    else if (!stale && !h3 && !d3 && !h4 && !d4)
        e->out("xipcheck: VERDICT NOT REPRODUCED: every XIP look matched (the mismatch of 2026-12-07 has another cause)");
    else
        e->out("xipcheck: VERDICT OTHER: see the summary lines");

restore:
    e->out("xipcheck: restore - the original content, written the 0.3 way");
    for (uint32_t i = 0; i < BLK; i++) e->want[i] = e->orig[i];
    if (write_round(e, XIP + 0x10000u, 1)) { e->out("xipcheck: ERROR restore FAILED - run `flash xipcheck YES-SCRATCH` again"); return -2; }
    dr = xip_compare(e, "restored content");
    if (dr) { e->out("xipcheck: ERROR restored content does not read back through XIP"); return -2; }
    if (!done) { e->out("xipcheck: ERROR a test write failed (see above); original content restored"); return -1; }
    if (h4 || d4) { e->out("xipcheck: ERROR the 0.3 order still saw a stale XIP view; original content restored"); return -1; }
    e->out("xipcheck: OK (original content restored)");
    return 0;
}
