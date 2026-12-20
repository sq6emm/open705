/* open705 bootloader - firmware-main: header check, boot-attempt counter, install, hand-over.
 *
 * firmware-main lives at flash 0x100000-0xFFFFFF. Format (fixed contract, docs/BOOTLOADER.md): a
 * 256-byte little-endian header (struct fwm_hdr) followed by the uncompressed payload. A `.fwm`
 * file is exactly header + payload (tools/mkfwm.py).
 *
 * Boot attempts (state block 0x0F0000, program-only, erased only when the bootloader is installed):
 *   0x0F0000-0x0F7FFF  bit i = 0: boot attempt i was started (the bootloader clears it before the hand-over)
 *   0x0F8000-0x0FFFFF  bit i = 0: attempt i was confirmed by firmware-main (main/bootloader/core/blsvc.c), or forgiven
 *                      by the bootloader after a new firmware-main was installed
 * "Unconfirmed in a row" = the number of newest attempts whose confirm bit is still 1. Three of
 * them -> the bootloader stays in its menu. 262144 attempts fit; after that starts are not counted. */
#include "svc.h"
#include "fatfs/ff.h"
#include "fsg.h"

#define ATT_BITS   0x40000u
#define ATT_A      0x0000u
#define ATT_C      0x8000u

int fwm_state = FWM_MISSING;
const char *fwm_why = "not checked";
char fwm_version[33];
volatile int handed_over;

static const uint32_t *state_w(uint32_t off) { return (const uint32_t *)(XIP_BASE + STATE_OFF + off); }
#define FWH ((const struct fwm_hdr *)(XIP_BASE + FWM_OFF))

/* static header checks; 0 = ok, else the reason */
const char *fwm_hdr_bad(const struct fwm_hdr *h)
{
    int i;
    if (memcmp(h->magic, "O705FWM1", 8)) return "no firmware-main header (magic)";
    if (crc32_upd(0, h, 252) != h->hcrc) return "header CRC";
    if (h->hver != 1) return "unknown header version";
    if (h->flags != 0) return "unknown flags";
    for (i = 0; i < 32 && h->version[i]; i++) if (h->version[i] < 0x20 || h->version[i] > 0x7E) return "version text";
    if (i == 0 || i == 32) return "version text";
    if (h->len < 8 || h->len > FWM_REGION_LEN - 256u) return "payload length";
    if ((h->load & 3) || h->load < FWM_LOAD_LO || h->load >= FWM_LOAD_HI || h->len > FWM_LOAD_HI - h->load) return "load address outside 0x20100000-0x209FFFFF";
    if ((h->entry & 3) || h->entry < h->load || h->entry >= h->load + h->len) return "entry address outside the payload";
    for (i = 0; i < (int)sizeof h->zero; i++) if (h->zero[i]) return "reserved header bytes not zero";
    return 0;
}

static uint32_t crc_range(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0;
    while (n) { uint32_t k = n > 0x10000 ? 0x10000 : n; c = crc32_upd(c, p, k); p += k; n -= k; bg_poll(); }
    return c;
}

/* the installed firmware-main: header + payload CRC-32 (deep: + SHA-256). Sets fwm_state / fwm_why / fwm_version. */
int fwm_check(int deep)
{
    const struct fwm_hdr *h = FWH;
    const char *bad = fwm_hdr_bad(h);
    fwm_version[0] = 0;
    if (bad) {
        fwm_state = memcmp(h->magic, "O705FWM1", 8) ? FWM_MISSING : FWM_INVALID;
        fwm_why = bad;
        return fwm_state;
    }
    memcpy(fwm_version, h->version, 32); fwm_version[32] = 0;
    if (crc_range((const uint8_t *)(h + 1), h->len) != h->crc) { fwm_state = FWM_INVALID; fwm_why = "payload CRC-32"; return fwm_state; }
    if (deep) {
        uint8_t dig[32];
        fl_sha256(FWM_OFF + 256u, h->len, dig);
        if (memcmp(dig, h->sha, 32)) { fwm_state = FWM_INVALID; fwm_why = "payload SHA-256"; return fwm_state; }
    }
    fwm_state = FWM_OK; fwm_why = "valid";
    return FWM_OK;
}

/* flash extent of the installed image (0 when there is none): used by the self-test to keep off it */
uint32_t fwm_end(void) { return fwm_state == FWM_OK ? FWM_OFF + 256u + FWH->len : 0; }

const char *fwm_state_text(void) { return fwm_state == FWM_OK ? fwm_version : fwm_state == FWM_MISSING ? "missing" : "invalid"; }

/* ---------------- boot attempts ---------------- */
void att_read(struct att *a)
{
    uint32_t i, n = 0, k;
    a->usable = 1; a->n = 0; a->streak = 0;
    for (i = 0; i < ATT_BITS / 32; i++) {
        uint32_t w = state_w(ATT_A)[i];
        if (w == 0) { n += 32; continue; }
        for (k = 0; k < 32 && !(w >> k & 1); k++) { }
        if (w != (k == 0 ? 0xFFFFFFFFu : 0xFFFFFFFFu << k)) a->usable = 0;
        n += k; i++;
        break;
    }
    for (; i < ATT_BITS / 32 && a->usable; i++) if (state_w(ATT_A)[i] != 0xFFFFFFFFu) a->usable = 0;
    if (!a->usable) return;
    a->n = n;
    for (i = n; i > 0 && a->streak < 1000; i--) {
        if (!(state_w(ATT_C)[(i - 1) >> 5] >> ((i - 1) & 31) & 1)) break;
        a->streak++;
    }
}

/* mark the start of an attempt; returns its index or 0xFFFFFFFF when it cannot be counted */
static uint32_t att_begin(const struct att *a)
{
    if (!a->usable || a->n >= ATT_BITS || !flash_writable()) return 0xFFFFFFFFu;
    if (fl_state_clear(ATT_A + (a->n >> 5) * 4u, ~(1u << (a->n & 31)))) { log_printf("boot: attempt bit not written (%s) - this start is not counted", fl_err); return 0xFFFFFFFFu; }
    return a->n;
}

/* a new firmware-main was installed: earlier unconfirmed attempts no longer count */
void att_forgive(void)
{
    struct att a;
    att_read(&a);
    if (!a.usable || !a.streak || !flash_writable()) return;
    for (uint32_t i = a.n - a.streak; i < a.n; i++)
        if (fl_state_clear(ATT_C + (i >> 5) * 4u, ~(1u << (i & 31)))) { log_printf("boot: attempt counter not cleared (%s)", fl_err); return; }
    log_printf("boot: %u unconfirmed start(s) of the previous firmware-main cleared", a.streak);
}

/* ---------------- hand-over ---------------- */
extern const uint8_t __blsvc_start[], __blsvc_end[];
void fwm_jump(uint32_t entry, uint32_t r1) __attribute__((noreturn));

static void svc_block(uint32_t attempt, uint32_t streak)
{
    struct blsvc *b = (struct blsvc *)BLSVC_ADDR;
    memset(b, 0, 0x1000);
    memcpy(b->magic, "O705BLSV", 8);
    b->version = 1; b->attempt = attempt; b->streak = streak;
    b->confirm = BLSVC_ADDR + 0x100u; b->bl_version = BL_VERSION;
    snprintf_(b->text, sizeof b->text, "%s", BL_VERSION_STR);
    b->crc = crc32_upd(0, b, offsetof(struct blsvc, crc));
    memcpy((void *)(BLSVC_ADDR + 0x100u), __blsvc_start, (size_t)(__blsvc_end - __blsvc_start));
}

/* Start firmware-main. Returns only when it is NOT started (reason logged + printed). */
int fwm_boot(int force)
{
    const struct fwm_hdr *h = FWH;
    struct att a;
    uint32_t attempt;
    if (fwm_check(0) != FWM_OK) { oprintf("ERR firmware-main %s (%s) - not started", fwm_state_text(), fwm_why); return -1; }
    att_read(&a);
    if (!a.usable) log_printf("boot: state block 0x%06x is not in the expected form - starts are not counted", STATE_OFF);
    if (a.usable && a.streak >= FWM_MAX_UNCONFIRMED && !force) {
        oprintf("ERR firmware-main %s was started %u times without confirming - not started (`boot force` tries again)", fwm_version, a.streak);
        return -1;
    }
    attempt = att_begin(&a);
    oprintf("OK starting firmware-main %s", fwm_version);
    log_printf("boot: firmware-main %s: load 0x%08x entry 0x%08x length %u, attempt %d, unconfirmed before %u", fwm_version, h->load, h->entry, h->len,
               (int)attempt, a.streak);
    disp_keep_for_main(h->load, h->len);            /* 0.7: the screen stays lit into firmware-main (else plat_quiesce switches it off) */
    plat_quiesce("starting firmware-main");
    handed_over = 1;                                /* from here on every fault of ours ends in a reset */
    memcpy((void *)h->load, h + 1, h->len);
    if (crc32_upd(0, (const void *)h->load, h->len) != h->crc) plat_reset_now();      /* RAM copy differs: reset, the attempt stays unconfirmed */
    svc_block(attempt, a.streak);
    fwm_jump(h->entry, BLSVC_ADDR);
}

/* ---------------- install ---------------- */
static int file_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n)
{
    UINT br;
    if (f_lseek((FIL *)ctx, off) != FR_OK || f_read((FIL *)ctx, buf, n, &br) != FR_OK || br != n) return -1;
    return 0;
}

/* is this file a firmware-main package? (first 8 bytes) */
int fwm_file_is(const char *path)
{
    static FIL f; UINT br; char m[8];
    int r = 0;
    if (f_open(&f, path, FA_READ) != FR_OK) return 0;
    if (f_read(&f, m, 8, &br) == FR_OK && br == 8 && !memcmp(m, "O705FWM1", 8)) r = 1;
    f_close(&f);
    return r;
}

/* fwinstall: verify the whole file (header, CRC-32, SHA-256), then erase / program / verify, header block last */
int fwm_install(const char *path, int dryrun)
{
    static FIL f; static struct fwm_hdr h;
    sha256_t sh; uint8_t dig[32];
    uint32_t size, crc = 0, nw = 0, ns = 0, left;
    UINT br; const char *bad; int r;
    if (f_open(&f, path, FA_READ) != FR_OK) { oprintf("ERR cannot open %s", path); return -1; }
    size = (uint32_t)f_size(&f);
    if (f_read(&f, &h, sizeof h, &br) != FR_OK || br != sizeof h) { f_close(&f); oprintf("ERR %s is too short for a firmware-main package", path); return -1; }
    if ((bad = fwm_hdr_bad(&h)) != 0) { f_close(&f); oprintf("ERR %s: %s - nothing written", path, bad); return -1; }
    if (size != 256u + h.len) { f_close(&f); oprintf("ERR %s: file is %u bytes, header says %u - nothing written", path, size, 256u + h.len); return -1; }
    led_busy(1);
    sha256_init(&sh);
    for (left = h.len; left; left -= br) {
        if (f_read(&f, blkbuf, left > 0x10000 ? 0x10000 : left, &br) != FR_OK || !br) { f_close(&f); led_busy(0); oprintf("ERR read error on %s - nothing written", path); return -1; }
        crc = crc32_upd(crc, blkbuf, br); sha256_update(&sh, blkbuf, br);
        bg_poll();
    }
    sha256_final(&sh, dig);
    if (crc != h.crc || memcmp(dig, h.sha, 32)) { f_close(&f); led_busy(0); oprintf("ERR %s: payload %s does not match the header - nothing written", path, crc != h.crc ? "CRC-32" : "SHA-256"); return -1; }
    log_printf("fwinstall: %s = firmware-main %s, %u bytes payload, CRC-32 and SHA-256 ok", path, h.version, h.len);
    if (dryrun) {
        uint32_t nd;
        r = fl_compare(FWM_OFF, size, file_reader, &f, &nd);
        f_close(&f); led_busy(0);
        if (r) { oprintf("ERR %s", fl_err); return -1; }
        oprintf("OK dryrun: %s is a valid firmware-main package (%s); %u of %u blocks differ from the flash, NOTHING written", path, h.version, nd, (size + 0xFFFFu) >> 16);
        return 0;
    }
    if (flash_gate() || selftest_auto()) { f_close(&f); led_busy(0); return -1; }
    log_printf("fwinstall: writing flash 0x%06x..0x%06x, header block last", FWM_OFF, FWM_OFF + size - 1);
    r = fl_write(FWM_OFF, size, file_reader, &f, FL_HDR_LAST, &nw, &ns);
    f_close(&f);
    led_busy(0);
    if (r) { fwm_check(0); oprintf("ERR fwinstall: %s (written %u blocks, identical %u) - firmware-main is now %s", fl_err, nw, ns, fwm_state_text()); return -1; }
    if (fwm_check(1) != FWM_OK) { oprintf("ERR fwinstall: written, but the flash content fails the check (%s)", fwm_why); return -1; }
    att_forgive();
    oprintf("OK firmware-main %s installed: %u blocks written, %u already identical, CRC-32 + SHA-256 of the flash verified", fwm_version, nw, ns);
    return 0;
}
