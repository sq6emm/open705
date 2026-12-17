/* open705 bootloader - "Restore ICOM": install an original ICOM IC-705 .dat so that the flash ends
 * up exactly as ICOM's own updater leaves a radio - destroying this bootloader and firmware-main.
 *
 * Container (C port of tools/icom_rza1_decode.py, autokey transform only):
 *     plain[i] = stored[i] XOR ((plain[i-1] + base + i - KEY) & 255),  KEY = 0x19, base = 0x64
 *     header u32 @0x38 main-domain length 0x9C0000, @0x3C 0xC00000, @0x40 0x3C0000; domain at 0x64;
 *     16-byte MD5 of the ENCODED domain right after it.
 *     body[0x000000:0x010000] ICOM boot stage, body[0x010000:0x600000] main image (csz, osz, LZSS),
 *     body[0x600000:0x9C0000] fonts / component images.
 *
 * End state (= a stock radio that was updated twice with this file, marker on slot A):
 *     flash 0x000000-0x5FFFFF = body[0:0x600000]          0x600000-0xBEFFFF = body[0x010000:0x600000]
 *     0xBF0000-0xBFFFFF erased (marker: boot slot A)      0xC00000-0xFBFFFF = body[0x600000:0x9C0000]
 *     0xFC0000-0xFFFFFF erased
 *
 * Order of the writes (every 64 KiB block: compare, erase, program, verify; identical blocks are
 * skipped, so an interrupted run is simply started again):
 *   1  0x100000-0x5FFFFF   first block first: firmware-main's header is gone at once
 *   2  0x600000-0xBEFFFF   second copy of the main image (slot B of ICOM's layout)
 *   3  0xC00000-0xFBFFFF   4  erase 0xFC0000-0xFFFFFF
 *   5  marker block 0xBF0000 <- tag "boot slot B"
 *      -- up to here block 0 and 0x010000-0x0FFFFF are untouched: after a power cut THIS bootloader
 *         starts again and the restore can be repeated --
 *   6  block 0 <- ICOM's boot stage. The ONLY step in which a power cut leaves no bootable code.
 *      From here on ICOM's stage starts the complete main image in slot B.
 *   7  0x010000-0x0FFFFF   (this overwrites the bootloader body; it keeps running from RAM)
 *   8  marker block erased (boot slot A), whole flash compared with the file once more, reset.
 * Before any write the whole file is verified: size, header, container MD5, decode anchor, the tag
 * of ICOM's A/B boot stage, the main image header and the MODEL KEY, which must equal the one this
 * bootloader was installed with (ICOM's updater checked it against the radio at that time).
 * The second pass re-reads the file block by block; each block is checked against a CRC-32 taken in
 * the verifying pass, so a card that returns different data later is noticed before the block is written. */
#include "svc.h"
#include "md5.h"
#include "fatfs/ff.h"
#include "fsg.h"
#include "official_md5.h"

#define DAT_START   0x64u
#define DAT_KEY     0x19u
#define DOMAIN_LEN  0x9C0000u
#define NBLK        (DOMAIN_LEN >> 16)
#define MARKER_OFF  0xBF0000u
static const char TAG[16] = "SX4075 V0.10-000";
extern const uint8_t icom_id[32];           /* start.S: model key (16) + version text (16) this bootloader was built / installed with */

static FIL datf;
static uint8_t ck_prev[NBLK];               /* autokey feedback byte in front of every 64 KiB block */
static uint32_t ck_crc[NBLK];               /* CRC-32 of every decoded block (verifying pass) */

static void autokey(uint32_t pos, uint8_t *prevp, uint8_t *p, uint32_t n)
{
    uint32_t i = DAT_START + pos;
    uint8_t prev = *prevp;
    for (uint32_t k = 0; k < n; k++, i++) { prev = p[k] ^ (uint8_t)(prev + i - DAT_KEY); p[k] = prev; }
    *prevp = prev;
}

/* find the initial feedback byte like find_start(): reverse from an assumed 0xFF at the window end */
static int anchor(uint8_t *first_prev)
{
    static const uint8_t vec[8] = {0x18, 0xf0, 0x9f, 0xe5, 0x18, 0xf0, 0x9f, 0xe5};
    static const uint32_t win[2] = {0x1000, 0x10000};
    UINT br;
    for (int w = 0; w < 2; w++) {
        uint8_t p = 0xFF, first = 0;
        if (f_lseek(&datf, DAT_START) != FR_OK || f_read(&datf, blkbuf, win[w], &br) != FR_OK || br != win[w]) return -1;
        for (int32_t i = (int32_t)win[w] - 1; i >= 0; i--) {
            if (i < 8) { if (p != vec[i]) break; if (i == 0) first = 1; }
            p = (uint8_t)((blkbuf[i] ^ p) - DAT_START - (uint32_t)i + DAT_KEY);
        }
        if (first) { *first_prev = p; return 0; }
    }
    return -2;
}

/* decoded 64 KiB block of the body, random access (after the verifying pass) */
static int body_block(uint32_t body_off, uint8_t *buf)
{
    UINT br; uint8_t prev;
    uint32_t i = body_off >> 16;
    if ((body_off & 0xFFFF) || i >= NBLK) return -1;
    if (f_lseek(&datf, DAT_START + body_off) != FR_OK || f_read(&datf, buf, 0x10000, &br) != FR_OK || br != 0x10000) return -1;
    prev = ck_prev[i];
    autokey(body_off, &prev, buf, 0x10000);
    if (crc32_upd(0, buf, 0x10000) != ck_crc[i]) { log_printf("icom: block 0x%06x of the file reads differently than in the verifying pass", body_off); return -1; }
    return 0;
}
/* reader for fl_write / fl_compare: ctx = body offset that belongs to flash offset 0 of the range */
static int body_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) { (void)n; return body_block(*(const uint32_t *)ctx + off, buf); }
static int tag_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) { (void)ctx; memset(buf, 0xFF, n); if (!off) memcpy(buf, TAG, 16); return 0; }

/* first 0x80 bytes of the LZSS main image whose stream starts at s */
static int lzss_head(const uint8_t *s, uint8_t out[0x80])
{
    static uint8_t ring[4096];
    uint32_t cur = 0xFEE, p = 0, n = 0, flags = 0;
    memset(ring, 0, sizeof ring);
    while (n < 0x80 && p < 0x400) {
        flags >>= 1;
        if (!(flags & 0x100)) flags = s[p++] | 0xFF00u;
        if (flags & 1) { uint8_t v = s[p++]; if (n < 0x80) out[n] = v; n++; ring[cur] = v; cur = (cur + 1) & 4095; }
        else {
            uint32_t lo = s[p], hi = s[p + 1], idx = lo | ((hi & 0xF0u) << 4), len = (hi & 0x0Fu) + 3;
            p += 2;
            for (uint32_t j = 0; j < len; j++) { uint8_t v = ring[(idx + j) & 4095]; if (n < 0x80) out[n] = v; n++; ring[cur] = v; cur = (cur + 1) & 4095; }
        }
    }
    return n >= 0x80 ? 0 : -1;
}

/* is this file an ICOM IC-705 container? (header fields only) */
int icom_file_is(const char *path)
{
    static FIL f; UINT br; uint32_t hdr[3];
    int r = 0;
    if (f_open(&f, path, FA_READ) != FR_OK) return 0;
    if (f_lseek(&f, 0x38) == FR_OK && f_read(&f, hdr, 12, &br) == FR_OK && br == 12 &&
        hdr[0] == DOMAIN_LEN && hdr[1] == 0xC00000u && hdr[2] == 0x3C0000u && f_size(&f) >= DAT_START + DOMAIN_LEN + 16) r = 1;
    f_close(&f);
    return r;
}

/* verifying pass; leaves datf open and the block tables filled. 0 = the file may be installed on this radio */
static int verify(const char *path)
{
    md5_t mfile, mdom;
    uint8_t dig[16], cdig[16], stored[16], prev, head[0x80];
    char hex[33], ver[17];
    uint32_t hdr[3], size;
    UINT br;
    int known = 0;

    if (f_open(&datf, path, FA_READ) != FR_OK) { oprintf("ERR cannot open %s", path); return -1; }
    size = (uint32_t)f_size(&datf);
    if (f_lseek(&datf, 0x38) != FR_OK || f_read(&datf, hdr, 12, &br) != FR_OK || br != 12) goto ioerr;
    if (hdr[0] != DOMAIN_LEN || hdr[1] != 0xC00000u || hdr[2] != 0x3C0000u || size < DAT_START + DOMAIN_LEN + 16) {
        oprintf("ERR %s is not an IC-705 firmware container (header %x %x %x, size %u) - nothing written", path, hdr[0], hdr[1], hdr[2], size);
        goto fail;
    }
    log_printf("icom: %s size %u - checking the container MD5", path, size);
    md5_init(&mfile); md5_init(&mdom);
    if (f_lseek(&datf, 0) != FR_OK) goto ioerr;
    for (uint32_t pos = 0; pos < size; ) {
        uint32_t n = size - pos > 0x10000 ? 0x10000 : size - pos;
        if (f_read(&datf, blkbuf, n, &br) != FR_OK || br != n) goto ioerr;
        md5_update(&mfile, blkbuf, n);
        uint32_t a = pos < DAT_START ? DAT_START : pos, b = pos + n < DAT_START + DOMAIN_LEN ? pos + n : DAT_START + DOMAIN_LEN;
        if (a < b) md5_update(&mdom, blkbuf + (a - pos), b - a);
        for (uint32_t k = 0; k < 16; k++) { uint32_t fo = DAT_START + DOMAIN_LEN + k; if (fo >= pos && fo < pos + n) stored[k] = blkbuf[fo - pos]; }
        pos += n;
        bg_poll();
    }
    md5_final(&mfile, dig); md5_final(&mdom, cdig);
    bin2hex(dig, 16, hex);
    if (memcmp(cdig, stored, 16)) { oprintf("ERR %s: container MD5 mismatch (file md5 %s) - nothing written", path, hex); goto fail; }
    for (unsigned i = 0; i < sizeof official_md5 / sizeof official_md5[0]; i++)
        if (!memcmp(dig, official_md5[i].md5, 16)) { known = 1; log_printf("icom: known official file %s (md5 %s)", official_md5[i].name, hex); }
    if (!known) log_printf("icom: file md5 %s is not on the built-in list of official files; container MD5 is valid", hex);

    /* decode everything once: feedback byte + CRC-32 per block, structure checks */
    { int r = anchor(&prev); if (r) { oprintf("ERR %s: the body does not start with a boot stage (%d) - nothing written", path, r); goto fail; } }
    if (f_lseek(&datf, DAT_START) != FR_OK) goto ioerr;
    for (uint32_t i = 0; i < NBLK; i++) {
        ck_prev[i] = prev;
        if (f_read(&datf, blkbuf, 0x10000, &br) != FR_OK || br != 0x10000) goto ioerr;
        autokey(i << 16, &prev, blkbuf, 0x10000);
        ck_crc[i] = crc32_upd(0, blkbuf, 0x10000);
        if (i == 0 && memcmp(blkbuf + 0x4F00, TAG, 16)) {
            oprintf("ERR %s: its boot stage does not carry the tag of ICOM's A/B stage - this file is not supported, nothing written", path); goto fail;
        }
        if (i == 1) {
            uint32_t csz, osz; memcpy(&csz, blkbuf, 4); memcpy(&osz, blkbuf + 4, 4);
            if (csz < 8 || csz > 0x251FF8u || osz < 0x1000 || osz > 0x37B000u || lzss_head(blkbuf + 8, head)) {
                oprintf("ERR %s: main image header is not plausible (csz %x osz %x) - nothing written", path, csz, osz); goto fail;
            }
            memcpy(ver, head + 0x50, 16); ver[16] = 0;
            for (int k = 0; k < 16; k++) if (ver[k] < 0x20 || ver[k] > 0x7E) ver[k] = '?';
            if (memcmp(head + 0x40, icom_id, 16)) {
                oprintf("ERR %s is for another radio model (model key differs from the one of this radio) - nothing written", path); goto fail;
            }
            log_printf("icom: main image '%s', csz 0x%x osz 0x%x, model key matches this radio", ver, csz, osz);
        }
        bg_poll();
    }
    return 0;
ioerr:
    oprintf("ERR read error on %s - nothing written", path);
fail:
    f_close(&datf);
    return -1;
}

static const struct { uint32_t fl, len, body; const char *what; } part[] = {
    {0x000000, 0x600000, 0x000000, "boot stage + main image"},
    {0x600000, 0x5F0000, 0x010000, "second copy of the main image"},
    {0xC00000, 0x3C0000, 0x600000, "fonts / component images"},
};

/* how many 64 KiB blocks of the flash differ from the end state? (XIP reads only) */
static int compare_all(uint32_t *total, int say)
{
    uint32_t nd;
    *total = 0;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t b = part[i].body;
        if (fl_compare(part[i].fl, part[i].len, body_reader, &b, &nd)) return -1;
        if (say) oprintf("  0x%06x-0x%06x %-30s %u of %u blocks differ", part[i].fl, part[i].fl + part[i].len - 1, part[i].what, nd, part[i].len >> 16);
        *total += nd;
    }
    if (fl_compare(MARKER_OFF, 0x10000, fl_ff_reader, 0, &nd)) return -1;
    if (say) oprintf("  0x%06x-0x%06x %-30s %u of 1 blocks differ", MARKER_OFF, MARKER_OFF + 0xFFFF, "marker block (erased)", nd);
    *total += nd;
    if (fl_compare(0xFC0000, 0x40000, fl_ff_reader, 0, &nd)) return -1;
    if (say) oprintf("  0x%06x-0x%06x %-30s %u of 4 blocks differ", 0xFC0000, 0xFFFFFF, "picture area (erased)", nd);
    *total += nd;
    return 0;
}

static int step(int no, const char *what, uint32_t fl, uint32_t len, blk_reader rd, void *ctx, int tries)
{
    uint32_t nw = 0, ns = 0;
    int r = -1;
    log_printf("icom: step %d: %s (flash 0x%06x-0x%06x)", no, what, fl, fl + len - 1);
    for (int t = 0; t < tries && r; t++) {
        if (t) log_printf("icom: step %d failed (%s) - trying again (%d of %d)", no, fl_err, t + 1, tries);
        r = fl_write(fl, len, rd, ctx, 0, &nw, &ns);
    }
    log_printf("icom: step %d: %u blocks written, %u already identical: %s", no, nw, ns, r ? fl_err : "ok");
    return r;
}

/* restoreicom: dryrun = verify + compare only. The caller has checked the confirmation. On success of
 * a real run the function calls done() (rename of recovery.dat) and resets the radio: it does not return. */
int icom_restore(const char *path, int dryrun, void (*done)(void))
{
    uint32_t nd, b;
    int r;
    led_busy(1);
    if (verify(path)) { led_busy(0); return -1; }
    if (dryrun) {
        oprintf("Restore ICOM dry run: %s verified (container MD5, structure, model key). Flash compared with the end state:", path);
        r = compare_all(&nd, 1);
        f_close(&datf); led_busy(0);
        if (r) { oprintf("ERR %s", fl_err); return -1; }
        oprintf("OK dryrun: %u of 256 blocks would be written, NOTHING written", nd);
        return 0;
    }
    if (flash_gate() || selftest_auto()) { f_close(&datf); led_busy(0); return -1; }
    log_printf("icom: RESTORE ICOM from %s - this bootloader and firmware-main will be replaced by ICOM's firmware", path);
    b = 0x100000; r = step(1, "main image, part above 0x100000", 0x100000, 0x500000, body_reader, &b, 2);
    if (!r) { b = 0x010000; r = step(2, "second copy of the main image", 0x600000, 0x5F0000, body_reader, &b, 2); }
    if (!r) { b = 0x600000; r = step(3, "fonts / component images", 0xC00000, 0x3C0000, body_reader, &b, 2); }
    if (!r) r = step(4, "picture area erased", 0xFC0000, 0x40000, fl_ff_reader, 0, 2);
    if (!r) r = step(5, "marker block: boot the second copy", MARKER_OFF, 0x10000, tag_reader, 0, 2);
    if (r) {
        f_close(&datf); led_busy(0);
        oprintf("ERR Restore ICOM stopped before the bootloader was touched: %s. The bootloader is intact; run it again.", fl_err);
        return -1;
    }
    log_printf("icom: steps 1-5 done. Writing ICOM's boot stage to block 0 now - DO NOT REMOVE POWER");
    fl_bl_unlock();
    b = 0x000000; r = step(6, "ICOM boot stage (block 0)", 0x000000, 0x10000, body_reader, &b, 5);
    if (!r) { b = 0x010000; r = step(7, "main image, first 960 KiB (over the bootloader body)", 0x010000, 0xF0000, body_reader, &b, 5); }
    fl_bl_lock();
    if (!r) r = step(8, "marker block erased: boot the first copy", MARKER_OFF, 0x10000, fl_ff_reader, 0, 5);
    if (!r) { r = compare_all(&nd, 0); if (!r && nd) { fl_err = "final compare: blocks differ"; r = -1; } }
    f_close(&datf); led_busy(0);
    if (r) {
        oprintf("ERR Restore ICOM FAILED in the bootloader region: %s. KEEP THE POWER ON and run `restoreicom` again from this console - the bootloader in flash is no longer complete.", fl_err);
        return -1;
    }
    oprintf("OK Restore ICOM complete: all 256 blocks equal the file. Resetting into ICOM's firmware.");
    if (done) done();
    log_printf("icom: reset");
    delay_ms(100); bg_poll();
    plat_reset();
}
