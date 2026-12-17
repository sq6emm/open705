/* open705 bootloader - `blupdate`: replace the bootloader itself (flash 0x000000-0x0FFFFF) by a
 * 1 MiB bootloader region image (out/open705_bootloader.bin, tools/mkbl.py).
 *
 * The whole file is checked first: size, vectors, header at 0x400 (magic, format, fields, header
 * CRC-32), the CRC-32 of the whole block 0 at 0x444 (start code + header), csz/osz words at 0x10000, the LZSS body decoded in RAM and its CRC-32 compared with the
 * header, the state block 0x0F0000 and the ICOM tag position 0x4F00 empty, and the ICOM model key in
 * the new body equal to the one of the running bootloader.
 * Confirmation: `blupdate <file>` only verifies and prints the token YES-BLUPDATE-<CRC-32 of the file>;
 * `blupdate <file> <token>` writes.
 * Order: 0x010000-0x0FFFFF (body, and the state block erased), block 0 LAST, then reset.
 * THERE IS NO SECOND COPY: from the first block written until block 0 is written completely the
 * flash holds a start code whose header does not match the body (the radio only blinks "1 s + 2
 * short"), or an incomplete block 0 (nothing runs). A power cut in that window leaves a radio that
 * needs an external flash programmer. The window is the whole write: every block of the region that
 * differs (the body, 2 blocks today) and block 0 (emu/test_blupdate.py powercut lists every command). */
#include "svc.h"
#include "fatfs/ff.h"
#include "fsg.h"

#define IMG_RAM   ((uint8_t *)0x20200000u)          /* the file, 1 MiB (free RAM of the uploaded-code area) */
#define BODY_RAM  ((uint8_t *)0x20300000u)          /* its body, decompressed */
#define BODY_MAX  0x00100000u
extern const uint8_t icom_id[32];
struct blhdr { char magic[8]; uint32_t fmt, body_off, body_len, body_crc, load, body_csz; char version[32]; uint32_t hdr_crc; };

static uint32_t lzss(uint8_t *dst, const uint8_t *src, uint32_t csz, uint32_t osz)
{
    static uint8_t win[4096];
    const uint8_t *end = src + csz;
    uint32_t n = 0, r = 0xFEE, flags = 0;
    memset(win, 0, sizeof win);
    while (n < osz) {
        flags >>= 1;
        if (!(flags & 0x100u)) { if (src >= end) break; flags = *src++ | 0xFF00u; }
        if (flags & 1u) { if (src >= end) break; uint8_t c = *src++; dst[n++] = c; win[r] = c; r = (r + 1u) & 0xFFFu; }
        else {
            if (end - src < 2) break;
            uint32_t pos = src[0] | ((uint32_t)(src[1] & 0xF0u) << 4), len = (src[1] & 0x0Fu) + 3u;
            src += 2;
            for (uint32_t k = 0; k < len && n < osz; k++) { uint8_t c = win[(pos + k) & 0xFFFu]; dst[n++] = c; win[r] = c; r = (r + 1u) & 0xFFFu; }
        }
    }
    return n;
}

static const char *image_bad(const uint8_t *img, const struct blhdr **hp)
{
    const struct blhdr *h = (const struct blhdr *)(img + 0x400);
    uint32_t w[2];
    *hp = h;
    for (int i = 0; i < 8; i++) if (img[i * 4 + 3] != 0xE5 || img[i * 4 + 2] != 0x9F) return "does not start with a vector table";
    if (memcmp(h->magic, "OPEN705B", 8)) return "no bootloader header (magic)";
    if (crc32_upd(0, h, 0x40) != h->hdr_crc) return "header CRC";
    {   /* block 0 (start code + header) as a whole: CRC-32 with the CRC word itself taken as FFFFFFFF (tools/mkbl.py) */
        static const uint8_t ff[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
        uint32_t c = crc32_upd(0, img, 0x444), have;
        c = crc32_upd(c, ff, 4);
        c = crc32_upd(c, img + 0x448, 0x10000 - 0x448);
        memcpy(&have, img + 0x444, 4);
        if (c != have) return "block 0 CRC (start code damaged)";
    }
    if (h->fmt != 1 || h->body_off != 0x10000u || h->load != 0x20005000u) return "header fields";
    if (!h->body_len || h->body_len > BODY_MAX || !h->body_csz || h->body_csz > STATE_OFF - 0x10008u) return "body size";
    memcpy(w, img + 0x10000, 8);
    if (w[0] != h->body_csz || w[1] != h->body_len) return "csz/osz words do not match the header";
    if (lzss(BODY_RAM, img + 0x10008, h->body_csz, h->body_len) != h->body_len) return "body does not decompress";
    if (crc32_upd(0, BODY_RAM, h->body_len) != h->body_crc) return "body CRC";
    for (uint32_t i = STATE_OFF; i < BL_REGION_LEN; i++) if (img[i] != 0xFF) return "state block 0x0F0000 is not empty";
    for (uint32_t i = 0x4F00; i < 0x4F10; i++) if (img[i] != 0xFF) return "something at 0x4F00 (ICOM tag position)";
    if (memcmp(BODY_RAM + 0x40, icom_id, 16)) return "built for another radio model (model key)";
    return 0;
}

static int ram_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) { memcpy(buf, (const uint8_t *)ctx + off, n); return 0; }

int bl_update(const char *path, const char *token)
{
    static FIL f;
    const struct blhdr *h;
    const char *bad;
    char want[32];
    uint32_t nw1 = 0, nw0 = 0, ns, crc;
    UINT br;
    int r;
    if (f_open(&f, path, FA_READ) != FR_OK) { oprintf("ERR cannot open %s", path); return -1; }
    if (f_size(&f) != BL_REGION_LEN) { f_close(&f); oprintf("ERR %s is %u bytes; a bootloader image is exactly %u - nothing written", path, (uint32_t)f_size(&f), BL_REGION_LEN); return -1; }
    led_busy(1);
    for (uint32_t o = 0; o < BL_REGION_LEN; o += 0x10000) {
        if (f_read(&f, IMG_RAM + o, 0x10000, &br) != FR_OK || br != 0x10000) { f_close(&f); led_busy(0); oprintf("ERR read error on %s - nothing written", path); return -1; }
        bg_poll();
    }
    f_close(&f);
    crc = crc32_upd(0, IMG_RAM, BL_REGION_LEN);
    bad = image_bad(IMG_RAM, &h);
    led_busy(0);
    if (bad) { oprintf("ERR %s is not a valid bootloader image: %s - nothing written", path, bad); return -1; }
    snprintf_(want, sizeof want, "YES-BLUPDATE-%08x", crc);
    if (!token) {
        oprintf("%s verified: '%s', body %u bytes, CRC ok, model key ok. Running now: %s", path, h->version, h->body_len, bl_started ? (const char *)(boot_arg[1] + 0x20u) : "(not started from flash)");
        oprintf("A power cut while the bootloader is written leaves a radio that needs a flash programmer.");
        oprintf("OK to write it: blupdate %s %s", path, want);
        return 0;
    }
    if (strcmp_nocase(token, want)) { oprintf("ERR wrong token (run `blupdate %s` to verify the file and get the token) - nothing written", path); return -1; }
    if (flash_gate() || selftest_auto()) return -1;
    log_printf("blupdate: writing bootloader '%s' from %s - DO NOT REMOVE POWER", h->version, path);
    op_inhibit++; led_busy(1);
    fl_bl_unlock();
    r = -1;
    for (int t = 0; t < 5 && r; t++) r = fl_write(0x010000, 0x0F0000, ram_reader, IMG_RAM + 0x10000, 0, &nw1, &ns);
    if (!r) { r = -1; for (int t = 0; t < 5 && r; t++) r = fl_write(0x000000, 0x010000, ram_reader, IMG_RAM, 0, &nw0, &ns); }
    fl_bl_lock();
    if (!r && memcmp((const void *)XIP_BASE, IMG_RAM, BL_REGION_LEN)) { r = -1; fl_err = "final compare"; }
    led_busy(0); if (op_inhibit > 0) op_inhibit--;
    if (r) { oprintf("ERR blupdate FAILED: %s. KEEP THE POWER ON and run the command again - the bootloader in flash may be incomplete.", fl_err); return -1; }
    oprintf("OK bootloader '%s' written (%u + %u blocks) and verified; restarting", h->version, nw1, nw0);
    log_printf("blupdate: reset");
    delay_ms(100); bg_poll();
    plat_reset();
}
