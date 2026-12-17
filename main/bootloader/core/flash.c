/* open705 bootloader - SPIBSC0 / IS25LP128F programming.
 *
 * Register sequences are ports of code that is proven on this board:
 *   enter manual mode : stock boot loader 0x200041CC
 *   back to quad XIP  : stock app FUN_20068f50 (== loader 0x20004428) + DRCR.RCF flush
 *   RDSR / WREN / D8 / 02 frames : emu/bootsel705_asm.py (rdsr, cmd_only, mk_erase, mk_program)
 * Flash commands issued by this file, and no others: 9F 05 06 D8 02 03.
 * The status / function / read-parameter registers and OTP rows are never written.
 *
 * Flash map (binding):
 *   0x000000-0x0FFFFF  bootloader   (0x0F0000-0x0FFFFF inside it = state block: boot-attempt bits)
 *   0x100000-0xFFFFFF  firmware-main (its last 64 KiB block 0xFF0000 doubles as the self-test scratch block)
 *
 * HARD INTERLOCK: ll_erase() / ll_program() are the only functions that start a block erase or a
 * page program, and both refuse
 *   (a) every address below 0x100000 (the bootloader region) unless the bootloader key is set. The
 *       key is set by exactly two callers: `blupdate` and Restore ICOM, each after its own
 *       confirmation token, and cleared when they end (also by the fault path);
 *   (b) everything outside the window armed by the running operation.
 * ll_state_word() is the third primitive: it programs ONE 32-bit word inside the state block
 * 0x0F0000 and only if that clears bits (no erase, no other address) - the boot-attempt counter. */
#include "svc.h"

#define BL_KEY 0x4F424C4Bu                   /* "OBLK" */

const struct region regions[RG_COUNT] = {
    [RG_BL]      = {"bootloader", 0x000000, BL_REGION_LEN},
    [RG_MAIN]    = {"main",       FWM_OFF,  FWM_REGION_LEN},
    [RG_SCRATCH] = {"scratch",    SCRATCH_OFF, 0x010000},
    [RG_ALL]     = {"all",        0x000000, FLASH_SIZE},
};

uint8_t blkbuf[0x10000];
const char *fl_err = "";
static int in_manual;
uint32_t win_lo, win_hi;                     /* armed window; 0,0 = nothing may be written (global only for the emulator tests) */
uint32_t bl_key;                             /* == BL_KEY: the bootloader region may be written (global only for the emulator tests) */

int region_find(const char *name)
{
    for (int i = 0; i < RG_COUNT; i++) {
        const char *a = regions[i].name, *b = name;
        while (*a && to_upper(*a) == to_upper(*b)) { a++; b++; }
        if (!*a && !*b) return i;
    }
    return -1;
}

void fl_bl_unlock(void) { bl_key = BL_KEY; }
void fl_bl_lock(void) { bl_key = 0; }

/* ---------------- SPIBSC mode switching ---------------- */
static int wait_tend(void)
{
    uint32_t t0 = ccnt_read(), cap = 2000000;
    while (!(REG32(SB_CMNSR) & 1)) {
        if (ccnt_read() - t0 > CPU_HZ / 10 || !cap--) { fl_err = "TEND timeout"; return -1; }
    }
    return 0;
}

static void enter_manual(void)
{
    uint32_t v, cap = 2000000;
    v = REG32(SB_DRCR); REG32(SB_DRCR) = (v & ~0x01000000u) | 0x01000000u;   /* SSLN: end burst */
    v = REG32(SB_DRCR); REG32(SB_DRCR) = (v & ~0x200u) | 0x200u;             /* RCF */
    (void)REG32(SB_DRCR);
    REG32(SB_DRCR) = 0;
    do { (void)REG32(XIP_BASE + 0x10000u); } while ((REG32(SB_CMNSR) & 1) != 1 && cap--);
    REG32(SB_DREAR) = 1;
    REG32(SB_CMNCR) = 0x81FFF320u;                                           /* MD = manual */
    REG32(SB_SPBCR) = (REG32(SB_SPBCR) & ~0xFF03u) | 0x200u;
    in_manual = 1;
}

static void leave_manual(void)
{
    REG32(SB_CMNCR) = REG32(SB_CMNCR) & 0x7F7F7FFCu;                         /* MD = XIP */
    (void)REG32(SB_CMNCR);
    REG32(SB_DRCR) = (REG32(SB_DRCR) & ~0x200u) | 0x200u;
    REG32(SB_SPBCR) = (REG32(SB_SPBCR) & ~0xFF03u) | 0x100u;
    REG32(SB_DRCR) = (REG32(SB_DRCR) & 0xFFF0FEFEu) | 0x000F0101u;
    REG32(SB_DRCMR) = (REG32(SB_DRCMR) & ~0x00FF0000u) | 0x00EB0000u;        /* quad I/O read */
    REG32(SB_DRENR) = (REG32(SB_DRENR) & 0x0CCC200Fu) | 0x0202C700u;
    REG32(SB_DREAR) = REG32(SB_DREAR) & ~0x00FF0000u & ~7u;
    REG32(SB_DRDMCR) = (REG32(SB_DRDMCR) & ~0x00030007u) | 0x00020005u;
    REG32(SB_DRDRENR) = REG32(SB_DRDRENR) & ~0x111u;
    REG32(SB_DRCR) = REG32(SB_DRCR) | 0x200u;                                /* flush read cache */
    in_manual = 0;
}

/* fault recovery: back to XIP, nothing armed, bootloader region locked */
void fl_force_xip(void) { if (in_manual) leave_manual(); win_lo = win_hi = 0; bl_key = 0; }

/* ---------------- XIP view of freshly written flash (bootloader 0.3) ----------------
 * 0.2 compared a just-written block through XIP right after leave_manual(). On the radio that
 * compare failed 10 times in a row for block 0x010000 although the manual-mode read-back passed
 * (docs/STATUS.md "Bootloader 70f2a8882957 on the real radio"; docs/REVIEW_RELEASE_FABLE.md B5):
 * the XIP side still returned old bytes. Between the CPU and the flash there are two caches:
 *   - the SPIBSC read cache (RZ/A1H HW manual, SPIBSC chapter: DRCR.RBE enables it, DRCR.RCF = 1
 *     flushes it, RCF reads 0). Suspected cause: an entry filled by enter_manual()'s dummy read at
 *     XIP 0x10000 - made with DRCR = 0 - survives the RCF flush;
 *   - the CPU's L1 D-cache: off in the bootloader (main/bootloader/core/start.S: MMU + D-cache off, so XIP data
 *     reads are not cacheable), invalidated here anyway if someone ever runs this code with it on.
 *     The L2 controller is never enabled by the bootloader or its start code.
 * Fix: before every XIP look at a range that manual mode has just changed: RCF flush, then stream
 * 64 KiB of ANOTHER block through XIP (8 MiB away, so never the block being checked) - every entry
 * of a read cache of up to 64 KiB is replaced whatever its flush behaviour - then RCF again, then
 * the CPU lines of the range. Cost: about 8 k XIP word reads (a few ms) per block written.
 * `flash xipcheck` (main/bootloader/core/xipchk.c) measures on the scratch block what 0.2's order did and what this does. */
volatile uint32_t xip_sink;
static void dcache_inval_range(uint32_t a, uint32_t n)
{
    uint32_t sctlr;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    if (!(sctlr & 4u)) return;                                   /* C bit: D-cache off (the normal case) */
    for (uint32_t p = a & ~31u; p < a + n; p += 32u)
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(p) : "memory");      /* DCCIMVAC */
    __asm__ volatile("dsb" ::: "memory");
}
void fl_xip_refresh(uint32_t off, uint32_t len)
{
    const volatile uint32_t *p = (const volatile uint32_t *)(XIP_BASE + (((off & 0xFF0000u) ^ 0x800000u)));
    uint32_t acc = 0;
    REG32(SB_DRCR) = REG32(SB_DRCR) | 0x200u;                    /* RCF */
    (void)REG32(SB_DRCR);
    for (uint32_t i = 0; i < 0x10000u / 4u; i += 2u) acc ^= p[i];   /* one word per 8 bytes: every line of the other block */
    xip_sink = acc;
    REG32(SB_DRCR) = REG32(SB_DRCR) | 0x200u;                    /* RCF */
    (void)REG32(SB_DRCR);
    dcache_inval_range(XIP_BASE + off, len);
}

/* compare [off, off+n) through XIP after a manual-mode write: refreshed view; one more refresh + compare
 * if it differs (logged), so a stale XIP view is reported as such and never mistaken for a bad write */
static char xip_err[64];
static int xip_equal(uint32_t off, const uint8_t *want, uint32_t n)
{
    const uint8_t *x = (const uint8_t *)(XIP_BASE + off);
    for (int t = 0; t < 2; t++) {
        uint32_t i, first = n, cnt = 0;
        fl_xip_refresh(off, n);
        for (i = 0; i < n; i++) if (x[i] != (want ? want[i] : 0xFFu)) { if (first == n) first = i; cnt++; }
        if (!cnt) { if (t) log_printf("flash: 0x%06x: XIP view correct after a second refresh", off); return 0; }
        log_printf("flash: 0x%06x: XIP view differs (%u bytes, first +0x%x)%s", off, cnt, first, t ? "" : " - refreshing again");
        snprintf_(xip_err, sizeof xip_err, "verify (XIP) mismatch: %u bytes, first +0x%x", cnt, first);
    }
    fl_err = xip_err;
    return -1;
}

/* ---------------- command frames (manual mode) ---------------- */
static int cmd_only(uint32_t cmd)
{
    REG32(SB_SMCMR) = cmd << 16; REG32(SB_SMENR) = 0x4000; REG32(SB_SMCR) = 1;
    return wait_tend();
}
static int rd_bytes(uint32_t cmd, uint8_t *out, int n)        /* cmd, then n data bytes */
{
    REG32(SB_SMCMR) = cmd << 16; REG32(SB_SMENR) = 0x4000; REG32(SB_SMCR) = 0x101;
    if (wait_tend()) return -1;
    for (int i = 0; i < n; i++) {
        REG32(SB_SMENR) = 8; REG32(SB_SMCR) = (i == n - 1) ? 5 : 0x105;
        if (wait_tend()) return -1;
        out[i] = (uint8_t)REG32(SB_SMRDR0);
    }
    return 0;
}
static int rdsr(void) { uint8_t s; return rd_bytes(0x05, &s, 1) ? -1 : s; }

static int wait_wip(uint32_t timeout_ms)
{
    uint32_t t0 = ms_now(), cap = 4000000;
    for (;;) {
        int s = rdsr();
        if (s < 0) return -1;
        if (!(s & 1)) return 0;
        key_tick();
        if (ms_now() - t0 > timeout_ms || !cap--) { fl_err = "WIP timeout"; return -1; }
    }
}
static int wren(void)
{
    if (cmd_only(0x06)) return -1;
    for (int i = 0; i < 1000; i++) { int s = rdsr(); if (s < 0) return -1; if (s & 2) return 0; }
    fl_err = "WEL not set"; return -1;
}

int ll_erase(uint32_t addr);
int ll_program(uint32_t addr, const uint8_t *p);
int ll_state_word(uint32_t addr, uint32_t val);

static int guard(uint32_t addr, uint32_t len)
{
    if (addr >= FLASH_SIZE || len > FLASH_SIZE - addr) { fl_err = "GUARD: out of range"; return -1; }
    if (addr < BL_REGION_LEN && bl_key != BL_KEY) { fl_err = "GUARD: bootloader region (only blupdate / Restore ICOM write it)"; return -1; }
    if (win_hi == 0 || addr < win_lo || addr + len > win_hi) { fl_err = "GUARD: outside the armed region"; return -1; }
    return 0;
}

int ll_erase(uint32_t addr)                          /* 64 KiB block erase (D8) */
{
    if ((addr & 0xFFFF) || guard(addr, 0x10000)) return -1;
    if (wren()) return -1;
    REG32(SB_SMCMR) = 0xD8u << 16; REG32(SB_SMADR) = addr; REG32(SB_SMENR) = 0x4700; REG32(SB_SMCR) = 1;
    if (wait_tend()) return -1;
    return wait_wip(8000);
}

int ll_program(uint32_t addr, const uint8_t *p)      /* one aligned 256-byte page (02) */
{
    if ((addr & 0xFF) || guard(addr, 0x100)) return -1;
    if (wren()) return -1;
    REG32(SB_SMCMR) = 0x02u << 16; REG32(SB_SMADR) = addr; REG32(SB_SMENR) = 0x4700; REG32(SB_SMCR) = 0x101;
    if (wait_tend()) return -1;
    for (int i = 0; i < 64; i++) {
        uint32_t w; memcpy(&w, p + 4 * i, 4);
        REG32(SB_SMENR) = 0xF; REG32(SB_SMWDR0) = w; REG32(SB_SMCR) = (i == 63) ? 3 : 0x103;
        if (wait_tend()) return -1;
    }
    return wait_wip(100);
}

/* one aligned 32-bit word inside the state block, bits may only be cleared (manual mode must be entered by the caller) */
int ll_state_word(uint32_t addr, uint32_t val)
{
    if ((addr & 3) || addr < STATE_OFF || addr >= STATE_OFF + 0x10000u) { fl_err = "GUARD: not a state-block word"; return -1; }
    if (wren()) return -1;
    REG32(SB_SMCMR) = 0x02u << 16; REG32(SB_SMADR) = addr; REG32(SB_SMENR) = 0x4700; REG32(SB_SMCR) = 0x101;
    if (wait_tend()) return -1;
    REG32(SB_SMENR) = 0xF; REG32(SB_SMWDR0) = val; REG32(SB_SMCR) = 3;
    if (wait_tend()) return -1;
    return wait_wip(100);
}

static int ll_verify(uint32_t addr, const uint8_t *p, uint32_t n)   /* 03 read, byte by byte */
{
    REG32(SB_SMCMR) = 0x03u << 16; REG32(SB_SMADR) = addr; REG32(SB_SMENR) = 0x4700; REG32(SB_SMCR) = 0x101;
    if (wait_tend()) return -1;
    int bad = 0;
    for (uint32_t i = 0; i < n; i++) {
        REG32(SB_SMENR) = 8; REG32(SB_SMCR) = (i == n - 1) ? 5 : 0x105;
        if (wait_tend()) return -1;
        if ((uint8_t)REG32(SB_SMRDR0) != p[i]) bad = 1;
        if (!(i & 0x3FF)) key_tick();
    }
    if (bad) { fl_err = "verify (manual read) mismatch"; return -1; }
    return 0;
}

/* ---------------- public ---------------- */
int fl_probe(uint32_t *id, uint32_t *sr)
{
    uint8_t b[3] = {0, 0, 0};
    int s, r;
    enter_manual();
    r = rd_bytes(0x9F, b, 3);
    s = r ? -1 : rdsr();
    leave_manual();
    *id = (uint32_t)b[0] << 16 | (uint32_t)b[1] << 8 | b[2];
    *sr = (uint32_t)s;
    return (r || s < 0) ? -1 : 0;
}

/* state block: clear bits of one word (val has 0 where a bit is to be cleared). Verified through XIP. */
int fl_state_clear(uint32_t off, uint32_t val)
{
    const uint32_t *w = (const uint32_t *)(XIP_BASE + STATE_OFF + off);
    int r;
    if ((off & 3) || off >= 0x10000u) { fl_err = "state offset"; return -1; }
    if (in_manual) { fl_err = "flash busy"; return -1; }
    if ((*w & val) == *w) return 0;                 /* nothing to clear */
    enter_manual();
    r = ll_state_word(STATE_OFF + off, val);
    leave_manual();
    if (!r) fl_xip_refresh(STATE_OFF + off, 4);
    if (!r && (*w & ~val)) { fl_err = "state word verify"; r = -1; }
    return r;
}

static int all_ff(const uint8_t *p, uint32_t n) { while (n--) if (*p++ != 0xFF) return 0; return 1; }

/* write one 64 KiB block from blkbuf (erase, program non-FF pages, read back in manual mode, then
 * compare through a refreshed XIP view); flash must already differ */
static int write_block(uint32_t off)
{
    int r;
    enter_manual();
    r = ll_erase(off);                  /* ALWAYS: a block that merely reads FF may be weakly erased */
    /* page 0 is programmed LAST: it holds the magic / header of whatever starts in this block, so a
     * power cut inside the block can never leave a plausible header in front of a partly programmed block */
    for (uint32_t pg = 0x100; !r && pg < 0x10000; pg += 0x100)
        if (!all_ff(blkbuf + pg, 0x100)) r = ll_program(off + pg, blkbuf + pg);
    if (!r && !all_ff(blkbuf, 0x100)) r = ll_program(off, blkbuf);
    if (!r) r = ll_verify(off, blkbuf, 0x10000);
    leave_manual();
    if (!r) r = xip_equal(off, blkbuf, 0x10000);
    return r;
}

static int write_block_retry(uint32_t off)
{
    int r = write_block(off);
    if (r) { log_printf("flash: block 0x%06x failed (%s), retrying once", off, fl_err); r = write_block(off); }
    if (r) log_printf("flash: block 0x%06x FAILED: %s", off, fl_err);
    return r;
}

static uint8_t hdrbuf[0x10000];             /* image of the first block, programmed last (FL_HDR_LAST) */

static int erase_only(uint32_t off)
{
    int r;
    enter_manual();
    r = ll_erase(off);
    leave_manual();
    if (!r && xip_equal(off, 0, 0x10000)) { fl_err = "erase verify (XIP)"; r = -1; }
    return r;
}

/* Program flash [off, off+len) from a reader, 64 KiB at a time: compare, erase, program, read back in
 * manual mode, compare through XIP. A block that already holds the wanted bytes is not touched.
 * The reader is called with the offset relative to `off`; the last block is padded with FF.
 * FL_HDR_LAST: the FIRST block is erased before any other block is touched and programmed only after
 * all other blocks verified - an interrupted write never leaves a valid header in front of partial content.
 * Writes below 0x100000 need fl_bl_unlock() first (see the interlock at the top). */
int fl_write(uint32_t off, uint32_t len, blk_reader rd, void *ctx, uint32_t flags, uint32_t *n_written, uint32_t *n_skipped)
{
    int r = 0, hdr = (flags & FL_HDR_LAST) != 0, hdr_diff = 0, hdr_erased = 0;
    uint32_t nw = 0, ns = 0;
    if ((off & 0xFFFF) || !len || off >= FLASH_SIZE || len > FLASH_SIZE - off) { fl_err = "bad flash range"; return -1; }
    win_lo = off; win_hi = off + ((len + 0xFFFFu) & ~0xFFFFu);
    for (uint32_t o = 0; o < len && !r; o += 0x10000) {
        uint32_t n = len - o > 0x10000 ? 0x10000 : len - o;
        bg_poll();
        if (win_hi == 0) { fl_err = "aborted"; r = -1; break; }
        if (n < 0x10000) memset(blkbuf + n, 0xFF, 0x10000 - n);
        if (rd(ctx, o, blkbuf, n)) { fl_err = "image read error"; r = -1; break; }
        int diff = memcmp((const void *)(XIP_BASE + off + o), blkbuf, 0x10000) != 0;
        if (hdr && o == 0) { memcpy(hdrbuf, blkbuf, 0x10000); hdr_diff = diff; if (!diff) ns++; continue; }
        if (!diff) { ns++; continue; }
        if (hdr && !hdr_erased) {
            log_printf("flash: block 0x%06x (header) erased first - the image is invalid until the write completes", off);
            r = erase_only(off);
            if (r) { log_printf("flash: header erase FAILED: %s", fl_err); break; }
            hdr_erased = 1;
        }
        r = write_block_retry(off + o);
        if (!r) nw++;
    }
    if (!r && hdr && (hdr_diff || hdr_erased)) {
        bg_poll();
        if (win_hi == 0) { fl_err = "aborted"; r = -1; }
        else {
            memcpy(blkbuf, hdrbuf, 0x10000);
            r = write_block_retry(off);
            if (!r) nw++;
        }
    }
    win_lo = win_hi = 0;
    if (n_written) *n_written = nw;
    if (n_skipped) *n_skipped = ns;
    return r;
}

/* compare-only pass (dry run): how many 64 KiB blocks differ from the image? Never leaves XIP. */
int fl_compare(uint32_t off, uint32_t len, blk_reader rd, void *ctx, uint32_t *n_diff)
{
    *n_diff = 0;
    for (uint32_t o = 0; o < len; o += 0x10000) {
        uint32_t n = len - o > 0x10000 ? 0x10000 : len - o;
        bg_poll();
        if (n < 0x10000) memset(blkbuf + n, 0xFF, 0x10000 - n);
        if (rd(ctx, o, blkbuf, n)) { fl_err = "image read error"; return -1; }
        if (memcmp((const void *)(XIP_BASE + off + o), blkbuf, 0x10000)) (*n_diff)++;
    }
    return 0;
}

int fl_ff_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) { (void)ctx; (void)off; memset(buf, 0xFF, n); return 0; }
int fl_erase(uint32_t off, uint32_t len, uint32_t *n_written) { uint32_t s; return fl_write(off, len, fl_ff_reader, 0, 0, n_written, &s); }

void fl_sha256(uint32_t off, uint32_t len, uint8_t out[32])
{
    sha256_t c;
    sha256_init(&c);
    while (len) {
        uint32_t n = len > 0x10000 ? 0x10000 : len;
        sha256_update(&c, (const void *)(XIP_BASE + off), n);
        off += n; len -= n;
        bg_poll();
    }
    sha256_final(&c, out);
}
