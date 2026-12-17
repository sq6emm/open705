/* open705 diagnostic firmware - module m_boot: the content of IC553 saved to the SD card, and the FPGA / IF-DSP
 * booted from files on the card instead of from IC553 (description, formats, guards: M_BOOT.md).
 *
 *   ic553 backup                              read IC553 (2 MiB, READ only) twice -> \DIAG\IC553.BIN, size, CRC-32, MD5
 *   ic553 extract                             \DIAG\IC553.BIN -> \DIAG\DV_I.BIN, SHARC_I.LDR, DATA_I.BIN, FPGA_I.RBF
 *   fpga load <file> [LOAD-OWN-IMAGE]         FPGA boot source = this .rbf (passive serial from RAM), tried at once
 *   fpga load icom | fpga status              back to IC553 region 3 / what the source is
 *   fpga disc <file> [version=<w>] [LOAD-OWN-IMAGE]   discovery bitstream: load, read out, \DIAG\DISC.BIN, ICOM's bitstream again
 *   dsp load <file> [addr] [LOAD-OWN-IMAGE]   IF-DSP boot source = the stream at offset addr of the file, tried at once
 *   dsp load icom | dsp status                back to IC553 0x040008 / what the source is
 *
 * NOTHING is ever written to IC553: this file has no access to it at all, the pin side (main/drivers/dspfpga.c, M1.2;
 * before: m_boot_glue.h inside t_dsp.c) only READs. The sources live in RAM: a restart of this image always boots ICOM's images from IC553.
 * The SD card is used only with the switched rails off (out.c: SD transfers outlast the watchdog period that guards
 * PWRS): a file is read into RAM first, results are written after the rails went off.
 *
 * Guards of the three loading commands (each refusal is printed, nothing is switched):
 *   - the transmitter group is armed (tx-arm) or the transmit module is not idle
 *   - PWRS is on (receiver, receive path, audio session ...): the bus and the DSP are in use
 *   - the file fails the format check (.rbf: size range and the Cyclone 10 LP stream head; DSP stream: size range,
 *     not blank, not a region image with its 8-digit tag at the given offset, not a bitstream / C5517 table)
 *   - its CRC-32 is not in the built-in list AND the confirmation word is missing. The list holds only ICOM's own
 *     images as `ic553 extract` writes them (705E 1.40: FPGA 3.00, IF-DSP program 3.06). */
#include "m_boot.h"
#include "bootimg.h"                    /* main/drivers/bootimg.h: CRC, allow-list look-up, the no-ICOM rule */
#include "m_ifdsp.h"                    /* mif_allowed(): the receive guard for `dsp word` */
#include "rails.h"
#include "fatfs/ff.h"
#include "fsg.h"
#include "subprog_md5.h"

#define CONFIRM     "LOAD-OWN-IMAGE"
#define IMG_BASE    0x20600000u         /* 2 MiB work area in the free RAM (link.ld; the audio module's capture store: no audio
                                         * session is open while a console line other than `audio ...` runs) */
#define IMG_SIZE    0x200000u
#define RBF_MIN     0x10000u
#define DSP_MIN     0x400u

extern int mtx_state;                   /* m_tx.c: 0 = the transmit module is off */
int m_tx_active(void);                  /* m_tx.c: also 1 while a start is being set up */

/* ICOM's images as `ic553 extract` writes them: recognised (and, without -DICOM_CODE, refused: img_icom_refused) by CRC + length.
 * The look-up, the CRC and the no-ICOM rule are main/drivers/bootimg.c (M1.2); the lists are this image's own. */
static const struct img_allow allow_fpga[] = {
    { 0x82EB6EA3u, 348812u, "ICOM's FPGA bitstream 3.00 (705E 1.40, IC553 0x180008)" },
}, allow_dsp[] = {
    { 0x28D03A6Au, 144348u, "ICOM's IF-DSP program 3.06 (705E 1.40, IC553 0x040008)" },
};
/* own bitstreams proven on the radio: `fpga load` (not `fpga disc`) takes them without the confirmation word, and the RADIO
 * autostart (m_boot_fpga_auto) without fpgacrc=. Never used where ICOM's image is meant (ic553 extract, the disc refusal). */
/* VERSION of the own bitstreams known by CRC (the VERSION word itself is known only after a `fpga dbg` read) */
static const struct { uint32_t crc, version; } own_ver[] = {
    { 0x1364AEDFu, 0x46440808u }, { 0x20D6EE67u, 0x46440908u }, { 0x08FDCFFDu, 0x46440A08u }, { 0x0D3E9980u, 0x46440B08u }, { 0x4125958Du, 0x46440C08u },
};
/* the FPGA VERSION of the boot source: by its CRC, else the last `fpga dbg` read of that source; 0 = unknown / ICOM's */
static uint32_t fpga_version(void)
{
    if (!mb_fpga_src()) return 0;
    for (unsigned i = 0; i < sizeof own_ver / sizeof own_ver[0]; i++) if (own_ver[i].crc == mb_fpga_crc()) return own_ver[i].version;
    return mb_dbg_version_seen;
}
static const struct img_allow allow_own[] = {
    { 0x047E888Du, 370173u, "open705 fpga OWN18 (OWN17 + DCCLK1 64.512/56 = 1.152 MHz, A7 default a7553815; no priming)" },
    { 0x618AF177u, 386152u, "open705 fpga OWN18T (TX_EN 1 in the bitstream; transmit stays refused by m_tx; A7 default a7553815; no priming)" },
    { 0x694B048Fu, 370067u, "open705 fpga OWN17 (TX_EN 0; ADC set up by the FPGA: no priming)" },
    { 0xB8AD1A72u, 387035u, "open705 fpga OWN17T (TX_EN 1 in the bitstream; transmit stays refused by m_tx; no priming)" },
    { 0x3A1D3870u, 369054u, "open705 fpga OWN15 (wide scope spans for IF-DSP 22A / 22B)" },
    { 0x4125958Du, 367249u, "open705 fpga r12 (ADC replay, 2 mA balls; OWN13.RBF, VERSION 46440c08)" },
    { 0x0D3E9980u, 368116u, "open705 fpga r11 (ADC SPI capture + replay, VERSION 46440b08)" },
    { 0x08FDCFFDu, 360123u, "open705 fpga r10 (ADC SPI monitor; OWN11.RBF, VERSION 46440a08)" },
    { 0x20D6EE67u, 358482u, "open705 fpga r9 (OWN10.RBF, VERSION 46440908; radio 2026-12-08: S-meter as ICOM, S9+23 at -50 dBm, SINAD ~61 dB)" },
    { 0x1364AEDFu, 359465u, "open705 fpga r8 (OWN9.RBF, VERSION 46440808; radio 2026-12-08: SINAD 61.1 dB, S9+21 at -50 dBm)" },
};
/* own IF-DSP programs proven on the radio (O705RX19B 2026-12-09: SINAD 62.0 dB on ICOM's FPGA, S-meter as ICOM): `dsp load`
 * without the confirmation word, and RADIO.CFG dsp= without dspcrc=. They stay "own" for `dsp word` (src_own). */
static const struct img_allow allow_dsp_own[] = {
    { 0xDAB908F7u, 106068u, "open705 dsp_trxconv 23O" },            /* TX: SPORT3 A drained (the mic on B was stalled by A, FS_BOTH); E000004B..4D */
    { 0xF76EC319u, 106068u, "open705 dsp_trx 23P" },
    { 0xC52CCD63u, 105780u, "open705 dsp_trxconv 23M" },            /* TX: microphone path fixed / debug (E000001C..49), test tone 7E 02 03 */
    { 0x85190440u, 105780u, "open705 dsp_trx 23N" },
    { 0x2D8A136Fu, 105144u, "open705 dsp_trxconv 23K" },            /* TX debug: stock SPORT2 sequence, new watchdog, key-time words E0000013..1B */
    { 0x2AED5DE7u, 105144u, "open705 dsp_trx 23L" },
    { 0xADB9AF12u, 104568u, "open705 dsp_trxconv 23J" },            /* TX: keyed core stall fixed (FS_BOTH, non-blocking TX writes, TXERR after 10 ms) */
    { 0xFED1971Cu, 104568u, "open705 dsp_trx 23I" },
    { 0xC56BCD3Cu, 104568u, "open705 dsp_conv 24D" },               /* RX: 24B with the 22A scope steps again */
    { 0x9603F532u, 104568u, "open705 dsp_rx 24C" },
    { 0xA1F782B1u, 110348u, "open705 dsp_conv 24B" },               /* the normal RECEIVE image: frame announce + side tone, TX inert (FE4F01E5) */
    { 0x5DBA5A20u, 110348u, "open705 dsp_rx 24A" },
    { 0xEEB42580u, 110504u, "open705 dsp_trxconv 23H" },            /* TX test images: 23E / 23F + 7E 05 TX attenuation (FE4F81E7, bit 15) */
    { 0x926E4E24u, 110504u, "open705 dsp_trx 23G" },
    { 0x490EBEF1u, 110348u, "open705 dsp_trx 23E" },                /* 23C / 23D + CW side tone in receive (word 00 bit 21; 7E 00 bit 7) */
    { 0xB5436660u, 110348u, "open705 dsp_trxconv 23F" },
    { 0xEFCF9BD7u, 109880u, "open705 dsp_trx 23C" },                /* scope frame ANNOUNCED: no command word lost at a frame start */
    { 0x890C9995u, 109880u, "open705 dsp_trxconv 23D" },
    { 0x05D2E566u, 109664u, "open705 dsp_trx 23A" },                /* (receive use here; m_tx keeps refusing to transmit) */
    { 0x19950B89u, 109664u, "open705 dsp_trxconv 23B" },
    { 0x4E59D98Fu, 109496u, "open705 dsp_rx 22C" },                 /* as 22A / 22B, a cheaper wide FFT (3 % CPU) */
    { 0x124ECFD6u, 109496u, "open705 dsp_conv 22D" },
    { 0x35834DF0u, 102948u, "open705 dsp_rx 22A" },                 /* wide scope spans (needs FPGA OWN15) */
    { 0xF133BBCAu, 102948u, "open705 dsp_conv 22B" },
    { 0xF73D5091u, 75380u, "open705 dsp_rx 21C" },
    { 0x3B6C8736u, 75380u, "open705 dsp_conv 21D" },
    { 0x6BDB574Fu, 75404u, "open705 dsp_rx 21A" },
    { 0x15F18E43u, 75404u, "open705 dsp_conv 21B" },
    { 0x21D43277u, 61228u, "open705 dsp_rx 20A" },
    { 0xC017D615u, 61228u, "open705 dsp_conv 20B" },
    { 0x357B5A7Du, 58584u, "open705 dsp_rx 19B" },
    { 0x7FE90E75u, 58584u, "open705 dsp_rx 19A" },
};
/* the menu's image choice (m_settings.c): what an image of this CRC and length is, if it is on an allow-list; 0 = not allowed */
const char *mb_allowed_what(int fpga, uint32_t crc, uint32_t len)
{
    const struct img_allow *a = fpga ? img_allowed(allow_own, IMG_N(allow_own), crc, len) : img_allowed(allow_dsp_own, IMG_N(allow_dsp_own), crc, len);
    return a ? a->what : 0;
}
/* 08M: the TRANSMIT pairs (owner 2026-12-09: no ICOM code; our IF-DSP transmits). m_tx keys only when the FPGA AND the IF-DSP
 * boot sources are these images from the card, as a pair; every other combination is refused (receive-only images, a TX
 * bitstream with a receive-only program, ICOM's images). Future pairs are added here. */
static const struct { uint32_t fpga, fpga_len, dsp, dsp_len; const char *what; } tx_pairs[] = {
    { 0x618AF177u, 386152u, 0xDAB908F7u, 106068u, "FPGA OWN18T + IF-DSP 23O" },     /* (08V: 23O - SPORT3 A drained: the microphone) */
    { 0x618AF177u, 386152u, 0xC52CCD63u, 105780u, "FPGA OWN18T + IF-DSP 23M" },     /* (08U: 23M - mic path, debug words, test tone) */
    { 0x618AF177u, 386152u, 0x2D8A136Fu, 105144u, "FPGA OWN18T + IF-DSP 23K" },     /* (08T: carrier / CW proven on the radio; kept) */
};
int mb_tx_pair(char *what, int cap)
{
    if (what && cap) what[0] = 0;
    if (!mb_fpga_src() || !mb_dsp_src()) return 0;
    for (unsigned i = 0; i < sizeof tx_pairs / sizeof tx_pairs[0]; i++)
        if (mb_fpga_crc() == tx_pairs[i].fpga && mb_fpga_length() == tx_pairs[i].fpga_len && mb_dsp_crc_now() == tx_pairs[i].dsp && mb_dsp_length() == tx_pairs[i].dsp_len) {
            if (what && cap) snprintf_(what, cap, "%s", tx_pairs[i].what);
            return 1;
        }
    return 0;
}
static const struct { uint32_t start, len; const char *file, *what; } region[4] = {
    { 0x000000u, 0x040000u, "/DIAG/DV_I.BIN",    "C5517 boot tables, whole region" },
    { 0x040000u, 0x040000u, "/DIAG/SHARC_I.LDR", "IF-DSP boot stream from 0x040008, used length" },
    { 0x080000u, 0x100000u, "/DIAG/DATA_I.BIN",  "DSP data, whole region" },
    { 0x180000u, 0x080000u, "/DIAG/FPGA_I.RBF",  "FPGA bitstream from 0x180008, used length, bits reversed = .rbf order" },
};

static FIL bf;
static char why[200],src_fpga[40] = "", src_dsp[40] = "";
static int busy;
static int src_own;                     /* the IF-DSP source of the last `dsp load` is not in allow_dsp (an own program) */
static struct mb_disc disc;

static char *tok(char **p)
{
    char *s = *p, *t;
    while (*s == ' ') s++;
    t = s;
    while (*s && *s != ' ') s++;
    if (*s) *s++ = 0;
    *p = s;
    return t;
}
static uint8_t rev8(uint8_t v) { v = (uint8_t)((v >> 4) | (v << 4)); v = (uint8_t)(((v & 0xCC) >> 2) | ((v & 0x33) << 2)); return (uint8_t)(((v & 0xAA) >> 1) | ((v & 0x55) << 1)); }
/* owner 2026-12-09: no ICOM code is run. ICOM's bitstream / program are recognised by their CRC (allow_fpga / allow_dsp) and,
 * by the rule of main/drivers/bootimg.c img_icom_refused() (a build without -DICOM_CODE: the radio-shipped image), refused here as boot
 * sources from the card, as main/drivers/dspfpga.c never boots them from IC553. 1 = refused (said on the console) */
static int icom_refused(const char *cmd, const struct img_allow *a);
/* "\DIAG\X.BIN", "/DIAG/X.BIN" or "X.BIN" (= in \DIAG) -> FatFs path; 0 = too long / empty */
static int path_of(const char *in, char *out, int cap)
{
    int n = 0, slash = 0;
    if (!*in) return 0;
    for (const char *q = in; *q; q++) if (*q == '\\' || *q == '/') slash = 1;
    if (!slash) n = snprintf_(out, cap, "/DIAG/");
    else if (*in != '\\' && *in != '/') out[n++] = '/';
    for (; *in && n < cap - 1; in++) out[n++] = *in == '\\' ? '/' : *in;
    out[n] = 0;
    return !*in;
}
static void show(char *d, int cap, const char *path) { int i = 0; for (; path[i] && i < cap - 1; i++) d[i] = path[i] == '/' ? '\\' : path[i]; d[i] = 0; }

static int card(const char *cmd)
{
    int r = sd_use();
    if (r == 1) { dprintf("%s: REFUSED: no SD card in the slot", cmd); return 0; }
    if (r || !sd_mounted) { dprintf("%s: REFUSED: SD card not usable (init %d, mounted %d)", cmd, r, sd_mounted); return 0; }
    return 1;
}
static int rails_free(const char *cmd)
{
    if (rails_pwrs_is_on() || pwrs_refs || wdt_guard_on()) {
        dprintf("%s: REFUSED: PWRS is on (receiver / receive path / audio in use): switch it off first (ifdsp off, rfoff); nothing done", cmd);
        return 0;
    }
    return 1;
}
static int load_guard(const char *cmd)
{
    if (tx_armed) { dprintf("%s: REFUSED: the transmitter group is armed (tx-disarm first); nothing done", cmd); return 0; }
    if (mtx_state || m_tx_active()) { dprintf("%s: REFUSED: the transmit module is active (tx off first); nothing done", cmd); return 0; }
    return rails_free(cmd);
}
/* file -> RAM: bytes [off, off + max) of the file; 0 ok */
static int file_load(const char *cmd, const char *path, uint32_t off, uint8_t *dst, uint32_t max, uint32_t *len, uint32_t *fsize)
{
    UINT n = 0; int fr; uint32_t got = 0, want; char sp[72];
    show(sp, sizeof sp, path);
    if ((fr = f_open(&bf, path, FA_READ)) != FR_OK) { dprintf("%s: REFUSED: %s cannot be opened (FatFs error %d)", cmd, sp, fr); return -1; }
    *fsize = (uint32_t)f_size(&bf);
    if (off >= *fsize) { f_close(&bf); dprintf("%s: REFUSED: %s has %u bytes, offset 0x%x is behind its end", cmd, sp, *fsize, off); return -1; }
    if (off && (fr = f_lseek(&bf, off)) != FR_OK) { f_close(&bf); dprintf("%s: REFUSED: seek in %s failed (FatFs error %d)", cmd, sp, fr); return -1; }
    want = *fsize - off > max ? max : *fsize - off;
    while (got < want) {
        uint32_t k = want - got > 0x8000u ? 0x8000u : want - got;
        fr = f_read(&bf, dst + got, k, &n);
        if (fr != FR_OK || n != k) { f_close(&bf); dprintf("%s: REFUSED: read of %s failed at %u (FatFs error %d)", cmd, sp, got, fr); return -1; }
        got += k; bg_poll();
    }
    f_close(&bf);
    *len = got;
    return 0;
}
static int file_save(const char *cmd, const char *path, const uint8_t *src, uint32_t len)
{
    UINT n = 0; int fr; uint32_t off = 0; char sp[72];
    show(sp, sizeof sp, path);
    f_mkdir("/DIAG");
    if ((fr = f_open(&bf, path, FA_WRITE | FA_CREATE_ALWAYS)) != FR_OK) { dprintf("%s: FAILED: %s cannot be created (FatFs error %d)", cmd, sp, fr); return -1; }
    while (off < len) {
        uint32_t k = len - off > 0x8000u ? 0x8000u : len - off;
        fr = f_write(&bf, src + off, k, &n);
        if (fr != FR_OK || n != k) { f_close(&bf); dprintf("%s: FAILED: write of %s at %u (FatFs error %d%s)", cmd, sp, off, fr, fr == FR_OK ? ", card full" : ""); return -1; }
        off += k; bg_poll();
    }
    if ((fr = f_close(&bf)) != FR_OK) { dprintf("%s: FAILED: close of %s (FatFs error %d)", cmd, sp, fr); return -1; }
    return 0;
}
/* the file as it is on the card now: CRC-32 over its content, read back in blocks (work area untouched) */
static int file_crc(const char *path, uint32_t *crc, uint32_t *len)
{
    static uint8_t blk[0x4000];
    UINT n = 0; uint32_t c = 0xFFFFFFFFu, total = 0;
    if (f_open(&bf, path, FA_READ) != FR_OK) return -1;
    for (;;) {
        if (f_read(&bf, blk, sizeof blk, &n) != FR_OK) { f_close(&bf); return -1; }
        if (!n) break;
        c = mb_crc(c, blk, n); total += n; bg_poll();
    }
    f_close(&bf);
    *crc = ~c; *len = total;
    return 0;
}

/* ---- ic553 ---- */
static void ic553_backup(void)
{
    static const char path[] = "/DIAG/IC553.BIN", tmp[] = "/DIAG/IC553.TMP", old[] = "/DIAG/IC553.OLD";
    uint8_t *img = (uint8_t *)IMG_BASE, md[16]; char hex[33]; struct mb_bk r; uint32_t fc = 0, fl = 0; int k;
    if (!load_guard("ic553 backup") || !card("ic553 backup")) return;
    dprintf("ic553 backup: reading IC553 (2 MiB, READ only, FPGA and both DSPs held in reset), two passes ...");
    busy = 1;
    k = mb_ic553_read(img, &r, why, sizeof why);
    busy = 0;
    if (k) { dprintf("ic553 backup: FAILED: %s; no file written", why); return; }
    dprintf("ic553 backup: JEDEC %06x%s; region tags %s %s %s %s; last byte that is not ff at 0x%06x", r.jedec,
            r.jedec == 0x9D6015u ? " (IS25LP016D)" : r.jedec == 0 || r.jedec == 0xFFFFFFu ? " (no answer to RDID)" : " (NOT the IS25LP016D)",
            r.tag[0], r.tag[1], r.tag[2], r.tag[3], r.used ? r.used - 1u : 0u);
    /* an earlier backup is never truncated: the new one is written beside it, read back, and only then takes the name
     * (the earlier file stays as IC553.OLD) */
    if (file_save("ic553 backup", tmp, img, IMG_SIZE)) return;
    if (file_crc(tmp, &fc, &fl) || fl != IMG_SIZE || fc != r.crc) {
        dprintf("ic553 backup: FAILED: the file read back from the card has %u bytes, crc32 %08x - the flash gave %08x. Left as \\DIAG\\IC553.TMP, do not use it; an earlier IC553.BIN is untouched", fl, fc, r.crc);
        return;
    }
    if (f_stat(path, 0) == FR_OK) {
        f_unlink(old);
        if (f_rename(path, old) != FR_OK) { dprintf("ic553 backup: FAILED: the earlier \\DIAG\\IC553.BIN cannot be renamed to IC553.OLD; the new image stays as \\DIAG\\IC553.TMP"); return; }
        dprintf("ic553 backup: the earlier \\DIAG\\IC553.BIN is now \\DIAG\\IC553.OLD");
    }
    if (f_rename(tmp, path) != FR_OK) { dprintf("ic553 backup: FAILED: \\DIAG\\IC553.TMP cannot be renamed to IC553.BIN"); return; }
    subprog_md5(img, IMG_SIZE, md); bin2hex(md, 16, hex);
    for (char *q = hex; *q; q++) if (*q >= 'A' && *q <= 'F') *q = (char)(*q + 32);
    dprintf("ic553 backup: OK \\DIAG\\IC553.BIN %u bytes, crc32 %08x, md5 %s (two flash reads equal, file read back equal)", IMG_SIZE, r.crc, hex);
}
static uint32_t used_len(const uint8_t *p, uint32_t n) { while (n && p[n - 1] == 0xFFu) n--; return n; }
static void ic553_extract(void)
{
    static const char path[] = "/DIAG/IC553.BIN";
    uint8_t *img = (uint8_t *)IMG_BASE, *out = (uint8_t *)(IMG_BASE + IMG_SIZE); uint32_t len = 0, fsize = 0, crc; char sp[40];
    if (!rails_free("ic553 extract") || !card("ic553 extract")) return;
    if (file_load("ic553 extract", path, 0, img, IMG_SIZE, &len, &fsize)) return;
    if (fsize != IMG_SIZE || len != IMG_SIZE) { dprintf("ic553 extract: REFUSED: \\DIAG\\IC553.BIN has %u bytes, not %u (run ic553 backup)", fsize, IMG_SIZE); return; }
    dprintf("ic553 extract: \\DIAG\\IC553.BIN %u bytes, crc32 %08x", IMG_SIZE, img_crc(img, IMG_SIZE, bg_poll));
    for (int i = 0; i < 4; i++) {
        const uint8_t *src = img + region[i].start; uint32_t n = region[i].len; const struct img_allow *a = 0;
        if (i == 1 || i == 3) {
            uint32_t u = used_len(src, n);
            if (u <= 8u) { dprintf("ic553 extract: region %d (%06x) is erased: no %s", i, region[i].start, region[i].file + 6); continue; }
            src += 8; n = u - 8u;
            if (i == 1) n = (n + 3u) & ~3u;                                    /* whole 32-bit words (the bytes added are ff of the region) */
            if (i == 3) { for (uint32_t k = 0; k < n; k++) out[k] = rev8(src[k]); src = out; }
        }
        crc = img_crc(src, n, bg_poll);
        if (file_save("ic553 extract", region[i].file, src, n)) return;
        if (i == 1) a = img_allowed(allow_dsp, IMG_N(allow_dsp), crc, n);
        if (i == 3) a = img_allowed(allow_fpga, IMG_N(allow_fpga), crc, n);
        show(sp, sizeof sp, region[i].file);
        dprintf("ic553 extract: %s %u bytes, crc32 %08x (%s)%s%s", sp, n, crc, region[i].what, a ? " = " : (i == 1 || i == 3) ? " - NOT in the built-in list" : "", a ? a->what : "");
    }
    dprintf("ic553 extract: done");
}
void m_boot_ic553_cmd(char *arg)
{
    char *sub = tok(&arg);
    if (streq(sub, "backup")) ic553_backup();
    else if (streq(sub, "extract")) ic553_extract();
    else {
        dprintf("ic553 backup    IC553 (2 MiB, READ only) -> \\DIAG\\IC553.BIN; size, CRC-32, MD5. Needs PWRS off (ifdsp off, rfoff)");
        dprintf("ic553 extract   \\DIAG\\IC553.BIN -> \\DIAG\\DV_I.BIN, SHARC_I.LDR, DATA_I.BIN, FPGA_I.RBF (M_BOOT.md)");
    }
}

/* ---- fpga ---- */
static int rbf_check(const char *cmd, const uint8_t *p, uint32_t len, uint32_t fsize)
{
    static const uint8_t head[7] = { 0x6A, 0xF7, 0xF7, 0xF7, 0xF7, 0xF7, 0xF7 };
    if (fsize < RBF_MIN || fsize > MB_FPGA_MAX - 8u || len != fsize) {
        dprintf("%s: REFUSED: %u bytes is not a bitstream for IC521 (%u .. %u)", cmd, fsize, RBF_MIN, MB_FPGA_MAX - 8u); return 0;
    }
    for (int i = 0; i < 32; i++) if (p[i] != 0xFFu) { dprintf("%s: REFUSED: not a .rbf (byte %d is %02x; a Cyclone 10 LP stream starts with 32 x ff)", cmd, i, p[i]); return 0; }
    if (memcmp(p + 32, head, sizeof head)) { dprintf("%s: REFUSED: not a .rbf for this device (bytes 32.. are %02x %02x %02x, not 6a f7 f7)", cmd, p[32], p[33], p[34]); return 0; }
    return 1;
}
/* file -> the FPGA store, checked; 1 = may be used (crc / len set) */
static int fpga_take(const char *cmd, char *arg, uint32_t *crc, uint32_t *len, char *sp, int spcap)
{
    char *file = tok(&arg), *word = tok(&arg), path[72]; uint32_t fsize = 0; const struct img_allow *a;
    if (!path_of(file, path, sizeof path)) { dprintf("%s: file name missing or too long", cmd); return 0; }
    if (!load_guard(cmd) || !card(cmd)) return 0;
    mb_fpga_set(0, 0);                                                         /* the store is about to change: no source points at it */
    src_fpga[0] = 0;
    if (file_load(cmd, path, 0, mb_fpga_buf(), MB_FPGA_MAX, len, &fsize)) return 0;
    show(sp, spcap, path);
    if (!rbf_check(cmd, mb_fpga_buf(), *len, fsize)) return 0;
    *crc = img_crc(mb_fpga_buf(), *len, bg_poll);
    a = img_allowed(allow_fpga, IMG_N(allow_fpga), *crc, *len);
    if (icom_refused(cmd, a)) return 0;
    if (!a && streq(cmd, "fpga load")) a = img_allowed(allow_own, IMG_N(allow_own), *crc, *len);
    dprintf("%s: %s %u bytes, crc32 %08x: %s", cmd, sp, *len, *crc, a ? a->what : "NOT in the built-in list (not ICOM's image)");
    if (!a && !streq(word, CONFIRM)) {
        dprintf("%s: REFUSED: an image that is not ICOM's needs the confirmation word: %s %s " CONFIRM "; nothing loaded", cmd, cmd, sp);
        return 0;
    }
    if (!a) dprintf("%s: confirmation word given: loading an image that is NOT ICOM's", cmd);
    return 1;
}
static void fpga_status(void)
{
    if (mb_fpga_src()) dprintf("fpga: boot source = %s (%u bytes, crc32 %08x) in RAM until `fpga load icom` or a restart", src_fpga, mb_fpga_length(), mb_fpga_crc());
    else dprintf("fpga: boot source = IC553 0x180008 (ICOM's bitstream)");
}
/* the checked image in the store becomes the boot source: trial configuration; 1 ok, 0 failed (source IC553 again) */
static int fpga_use(uint32_t len, uint32_t crc, const char *sp)
{
    char msg[100]; int ok;
    mb_fpga_set(len, crc);
    snprintf_(src_fpga, sizeof src_fpga, "%s", sp);
    busy = 1; ok = mb_fpga_trial(msg, sizeof msg); busy = 0;
    if (!ok) {
        mb_fpga_set(0, 0); src_fpga[0] = 0;
        dprintf("fpga load: FAILED: %s", msg);
        dprintf("fpga load: FPGA back in reset, rails off; boot source = IC553 (ICOM's bitstream) again");
        return 0;
    }
    dprintf("fpga load: OK passive serial from RAM: %s; FPGA in reset again, rails off", msg);
    fpga_status();
    return 1;
}
static void fpga_load(char *arg)
{
    uint32_t crc = 0, len = 0; char sp[72];
    if (streq(arg, "icom")) { mb_fpga_set(0, 0); src_fpga[0] = 0; fpga_status(); return; }
    if (!fpga_take("fpga load", arg, &crc, &len, sp, sizeof sp)) { fpga_status(); return; }
    fpga_use(len, crc, sp);
}
/* module RADIO's power-on start (\OPEN705\RADIO.CFG fpga= / fpgacrc=): the file as `fpga load` takes it, with the same guards
 * and checks, but instead of the confirmation word an image that is not in the built-in list is taken only when its CRC-32 is
 * want_crc (the fpgacrc= of the file; 0 = none). 1 = it is the FPGA boot source now; 0 = not (source IC553), why says why. */
int m_boot_fpga_auto(const char *file, uint32_t want_crc, char *why_not, int cap)
{
    char path[72], sp[72]; uint32_t len = 0, fsize = 0, crc; const struct img_allow *a;
    const char *cmd = "fpga load";
    if (!path_of(file, path, sizeof path)) { snprintf_(why_not, cap, "file name empty or too long"); return 0; }
    if (!load_guard(cmd) || !card(cmd)) { snprintf_(why_not, cap, "refused, see the line above"); return 0; }
    mb_fpga_set(0, 0); src_fpga[0] = 0;
    if (file_load(cmd, path, 0, mb_fpga_buf(), MB_FPGA_MAX, &len, &fsize)) { snprintf_(why_not, cap, "file not read"); return 0; }
    show(sp, sizeof sp, path);
    if (!rbf_check(cmd, mb_fpga_buf(), len, fsize)) { snprintf_(why_not, cap, "not a bitstream for IC521"); return 0; }
    crc = img_crc(mb_fpga_buf(), len, bg_poll);
    a = img_allowed(allow_fpga, IMG_N(allow_fpga), crc, len);
    if (icom_refused(cmd, a)) { snprintf_(why_not, cap, "ICOM's bitstream: ICOM code is not run"); return 0; }
    if (!a) a = img_allowed(allow_own, IMG_N(allow_own), crc, len);
    dprintf("%s: %s %u bytes, crc32 %08x: %s", cmd, sp, len, crc, a ? a->what : "NOT in the built-in list (not ICOM's image)");
    if (!a && (!want_crc || crc != want_crc)) {
        if (want_crc) snprintf_(why_not, cap, "crc32 %08x is not in the built-in list and not fpgacrc=%08x", crc, want_crc);
        else snprintf_(why_not, cap, "crc32 %08x is not in the built-in list and RADIO.CFG has no fpgacrc=", crc);
        return 0;
    }
    if (!a) dprintf("%s: crc32 %08x = fpgacrc of \\OPEN705\\RADIO.CFG: loading an image that is NOT ICOM's", cmd, crc);
    if (!fpga_use(len, crc, sp)) { snprintf_(why_not, cap, "trial configuration failed"); return 0; }
    return 1;
}

/* which channel is which: fpga/model/m2_map.py (EXPECT_LEVEL), fpga/STATUS.md "M3" step 5 and "Abort" */
/* Expected board level of the stock-output nets, as fpga/model/m2_map.py has it (EXPECT_LEVEL, ABORT_PORTS): { channel,
 * level, 1 = abort / 0 = review }. Test disc_table compares this table with the model at test time: when the model
 * changes, that test fails until this follows. */
const uint8_t disc_expect[][3] = { { 35, 0, 1 }, { 56, 0, 1 }, { 57, 0, 1 }, { 58, 0, 1 }, { 59, 0, 1 }, { 33, 0, 0 },
                                   { 26, 1, 0 }, { 27, 1, 0 }, { 28, 1, 0 }, { 37, 1, 0 }, { 45, 1, 0 }, { 48, 1, 0 }, { 49, 1, 0 },
                                   { 255, 0, 0 } };                     /* end mark */
static const char *disc_net(unsigned ch)
{
    static const struct { uint8_t ch; const char *net; } n[] = { { 35, "NASBS" }, { 56, "DCCLK1_P" }, { 57, "DCCLK1_N" }, { 58, "DCCLK2_P" }, { 59, "DCCLK2_N" },
        { 33, "AMS" }, { 26, "DFR_WFM" }, { 27, "DFR_RXIF" }, { 28, "DFR_SCIF" }, { 37, "RBT_DI_IF" }, { 45, "RBT_DI_DV" }, { 48, "MCLK" }, { 49, "BCLK" } };
    for (unsigned i = 0; i < sizeof n / sizeof n[0]; i++) if (n[i].ch == ch) return n[i].net;
    return "?";
}
static uint32_t disc_highs(const struct mb_disc *d, unsigned ch)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < d->polls; i++) n += (d->level[i][ch >> 5] >> (ch & 31u)) & 1u;
    return n;
}
static void disc_eval(const struct mb_disc *d)
{
    int abort = 0, review = 0, active = 0;
    dprintf("disc: link ok: ID %08x x3, VERSION %08x, scratch ok, wrong-magic frame %08x", d->id[0], d->version, d->badmagic);
    dprintf("disc: %u LEVEL polls; gates %u ms and %u ms; STATUS in the gate %x; oscillator CNT[61] %u / %u", d->polls, d->gate_ms[0], d->gate_ms[1], d->status_gate, d->cnt[0][61], d->cnt[1][61]);
    for (unsigned i = 0; disc_expect[i][0] != 255u; i++) {
        unsigned ch = disc_expect[i][0]; uint32_t h = disc_highs(d, ch);
        if (disc_expect[i][2]) {
            if (h || d->cnt[0][ch] || d->cnt[1][ch]) {
                abort++;
                dprintf("disc: ABORT criterion: ch %u %s (100k pull-down on the board) high in %u of %u polls, %u / %u edges", ch, disc_net(ch), h, d->polls, d->cnt[0][ch], d->cnt[1][ch]);
            }
        }
        else if (disc_expect[i][1] ? h != d->polls : h != 0) {
            review++;
            dprintf("disc: review: ch %u %s (expected %s) high in %u of %u polls", ch, disc_net(ch), disc_expect[i][1] ? "high: weak pull-up" : "low", h, d->polls);
        }
    }
    for (unsigned k = 0; k < 27; k++) {
        unsigned ch = k < 26 ? k : 60; uint32_t h = disc_highs(d, ch);
        if (!d->cnt[0][ch] && !d->cnt[1][ch]) continue;
        active++;
        dprintf("disc: hidden ch %u: %u edges in %u ms, %u in %u ms (%u Hz); high in %u of %u polls", ch, d->cnt[0][ch], d->gate_ms[0], d->cnt[1][ch], d->gate_ms[1],
                d->gate_ms[1] ? (uint32_t)((uint64_t)d->cnt[1][ch] * 1000u / d->gate_ms[1]) : 0u, h, d->polls);
    }
    dprintf("disc: %d of 27 hidden balls toggle; HF_FILS (ch 34) high in %u of %u polls (no expectation)", active, disc_highs(d, 34), d->polls);
    if (abort) dprintf("disc: RESULT: ABORT - %d abort criterion(s) met: the board is not what the drawing says. Do not repeat before the cause is understood", abort);
    else dprintf("disc: RESULT: abort criteria PASS (DCCLK1_P/N, DCCLK2_P/N, NASBS low and still)%s", review ? "; review items above" : "; the other stock outputs at their expected levels");
}
static void fpga_disc(char *arg)
{
    uint32_t crc = 0, len = 0, want = 0; char sp[72], *q; int k;
    /* an optional `version=<word>` anywhere behind the file name: the VERSION word this build of the bitstream must give */
    for (q = arg; *q; q++) if (!strncmp(q, " version=", 9)) {
        char *e = q + 9, save;
        while (*e && *e != ' ') e++;
        save = *e; *e = 0;
        if (parse_hex32(q + 9, &want) || !want) { dprintf("fpga disc: version=<word> is not a number"); return; }
        *e = save; memmove(q, e, strlen(e) + 1);
        break;
    }
    if (!fpga_take("fpga disc", arg, &crc, &len, sp, sizeof sp)) { fpga_status(); return; }
    if (img_allowed(allow_fpga, IMG_N(allow_fpga), crc, len)) {       /* P3_0..2 are ICOM's live command port there */
        dprintf("fpga disc: REFUSED: this is ICOM's bitstream: it has no read-out port, and frames on DSPCK / DSPCS / DSPR would be commands to it; nothing loaded");
        fpga_status(); return;
    }
    memset(&disc, 0, sizeof disc);
    disc.magic = 0x4344374Fu; /* "O7DC" on the card */ disc.layout = 2; disc.file_crc = crc; disc.file_len = len;
    mb_fpga_set(len, crc);
    dprintf("fpga disc: both DSPs held in reset, passive serial from RAM, read-out on P3_0..2 / P2_9 ...");
    busy = 1; k = mb_disc_run(&disc, want, why, sizeof why); busy = 0;
    mb_fpga_set(0, 0); src_fpga[0] = 0;                                        /* (mb_disc_run did it already) */
    if (k == 1 || k == 2 || k == 6) { dprintf("fpga disc: REFUSED: %s", why); fpga_status(); return; }
    if (k == 3) dprintf("fpga disc: FAILED: configuration: %s", why);
    else if (k == 4 || k == 5) dprintf("fpga disc: ABORT: %s", why);
    else disc_eval(&disc);
    if (disc.restore_done) dprintf("fpga disc: restore: ICOM's bitstream loaded from IC553 again (CONF_DONE after %u bytes, crc %08x), FPGA in reset, rails off", disc.restore_clocked, disc.restore_crc);
    else dprintf("fpga disc: RESTORE FAILED: ICOM's bitstream did not configure from IC553 (%u bytes clocked) - see log; FPGA in reset, rails off", disc.restore_clocked);
    if (card("fpga disc") && !file_save("fpga disc", "/DIAG/DISC.BIN", (const uint8_t *)&disc, sizeof disc))
        dprintf("fpga disc: \\DIAG\\DISC.BIN %u bytes, crc32 %08x (raw result, layout 2: M_BOOT.md)", (uint32_t)sizeof disc, img_crc((const uint8_t *)&disc, sizeof disc, bg_poll));
    fpga_status();
}
/* fpga opt <hex> [EXPERT]: option word A8 of OUR bitstream (fpga/SPEC.md 4.5): bits 1..3 = test pattern on DFR_RXIF
 * (02 +1 kHz -20 dBFS, 0a +1 kHz -62 dBFS, 06 / 0e -1 kHz, 00 off), bit 0 = SPI_DS_I pass-through (only with EXPERT).
 * Only with our own bitstream as the FPGA's source (ICOM's FPGA would take A8 as an unknown command) and a running
 * receiver (the FPGA is configured and the link is set up). Nothing else goes out on this path. */
static void fpga_opt(char *arg)
{
    char *a = tok(&arg), *x = tok(&arg); uint32_t w = 0; int r;
    if (parse_hex32(a, &w)) {                                                   /* always hex: `0a` = 0x0a */
        dprintf("usage: fpga opt <hex: 16-bit options (02 / 0a / 06 / 0e pattern, 10 real tone, 20 / 60 ADC format, 100..300 pair mode,");
        dprintf("                 400..c00 DFR gain code, 1000..3000 L status byte, 4000..c000 pattern frequency) or a800xxxx> [EXPERT]");
        return;
    }
    if (w <= 0xFFFFu) w |= 0xA8000000u;
    if ((w & ~MB_OPT_BITS) != 0xA8000000u) { dprintf("fpga opt: REFUSED: %08x is not A8 00 cc oo with the defined bits (0..6, 8..15: mask ff7f); nothing sent", w); return; }
    if ((w & 1u) && !streq(x, "EXPERT")) { dprintf("fpga opt: REFUSED: bit 0 (SPI_DS_I pass-through) needs the word EXPERT: fpga opt %x EXPERT; nothing sent", w & 0xFFFFu); return; }
    if (*x && !streq(x, "EXPERT")) { dprintf("fpga opt: REFUSED: unknown word '%s'; nothing sent", x); return; }
    if (!mb_fpga_src()) { dprintf("fpga opt: REFUSED: the FPGA boot source is ICOM's bitstream - it would take A8 as an unknown command; nothing sent"); return; }
    if (!mif_is_on()) { dprintf("fpga opt: REFUSED: the receiver is off (`ifdsp on` on our bitstream first); nothing sent"); return; }
    r = mb_opt_send(w);
    if (r == 1) {
        static const char *const stat[4] = { "nibble cycle of the WFM level (as before)", "nibble cycle of 0", "always 00", "always F0" };
        /* gain code: before FPGA VERSION 46440908 gain = code XOR 2 (code 00 = x4, +12 dB, the default); from 46440908 on (r9:
         * OWN10.RBF 20d6ee67) gain = code XOR 1 (code 00 = x2, +6 dB, the default; 11 = x4). The VERSION is known only after a
         * `fpga dbg` read, so the decode is keyed on the CRC of the loaded bitstream (own_ver[]); for other CRCs both are printed. */
        int v9 = fpga_version() >= 0x46440908u;
        unsigned fq = w >> 14 & 3u, g = (w >> 10 & 3u) ^ (v9 ? 1u : 2u);
        char f[12];
        snprintf_(f, sizeof f, "%u kHz", fq + 1u);
        dprintf("fpga opt: %08x sent: test pattern %s%s%s%s, ADC format %s, pair mode %u, SPI_DS_I pass-through %s", w,
                !(w & 2u) ? "off" : (w & 0x10u) ? "real tone (I = cos, Q = 0) +-" : (fq == 3u) ? "" : (w & 4u) ? "-" : "+",
                !(w & 2u) ? "" : fq == 3u ? "DC (I = Q = 0.1 FS)" : f,
                !(w & 2u) || fq == 3u ? "" : (w & 0x10u) ? " at -26 dBFS" : (w & 8u) ? " at -62 dBFS" : " at -20 dBFS",
                !(w & 2u) && (w & 0x10u) ? " (bit 4 without bit 1: no pattern)" : "",
                !(w & 0x20u) ? "automatic" : (w & 0x40u) ? "manual: offset binary" : "manual: two's complement", w >> 8 & 3u, (w & 1u) ? "ON" : "off");
        dprintf("fpga opt:   DFR gain code %u = x%u (+%u dB%s), L-word status byte %s, pattern frequency %s", w >> 10 & 3u, 1u << g, 6u * g,
                (w >> 10 & 3u) == 0u ? ", the default" : "", stat[w >> 12 & 3u], fq == 3u ? "DC" : f);
        if (v9) dprintf("fpga opt:   (gain decode of FPGA VERSION 46440908 on: crc32 %08x of the loaded bitstream)", mb_fpga_crc());
        else dprintf("fpga opt:   (gain decode of FPGA VERSION < 46440908; from 46440908 on, e.g. OWN10.RBF 20d6ee67, code %u = x%u)",
                                                     w >> 10 & 3u, 1u << ((w >> 10 & 3u) ^ 1u));
        if (w & MB_OPT_V6) dprintf("fpga opt:   bits 10..15 exist from FPGA revision 6 on (VERSION 46440608, 2bc151b0): older images ignore them");
    }
    else dprintf("fpga opt: %08x NOT sent: %s", w, r == -3 ? "HSK0 stays high (a reply waits)" : r == -4 ? "RSPI3 does not shift" : "refused");
}

/* fpga dcdc <word>: the DC-DC sync word A7 of OUR design, three exact words (main/drivers/dspfpga.c mb_dcdc_send); own bitstream and
 * receiver on, as `fpga opt` */
static void fpga_dcdc(char *arg)
{
    char *a = tok(&arg); uint32_t w; int r;
    if (parse_hex32(a, &w) || *tok(&arg)) { dprintf("usage: fpga dcdc a7000000 | a7aa0000 | a7553615 | a7553815   DC-DC sync of OUR design: static low / static high (forced PWM) / clocks"); return; }
    if (!mb_dcdc_ok(w)) { dprintf("fpga dcdc: REFUSED: %08x is not one of a7000000, a7aa0000, a7553615, a7553815 (the modes checked against the converters' data sheets); nothing sent", w); return; }
    if (!mb_fpga_src()) { dprintf("fpga dcdc: REFUSED: the FPGA boot source is ICOM's bitstream - A7 is our design's word; nothing sent"); return; }
    if (!mif_is_on()) { dprintf("fpga dcdc: REFUSED: the receiver is off (`ifdsp on` on our bitstream first); nothing sent"); return; }
    r = mb_dcdc_send(w);
    if (r != 1) { dprintf("fpga dcdc: %08x NOT sent: %s", w, r == -3 ? "HSK0 stays high (a reply waits)" : r == -4 ? "RSPI3 does not shift" : "refused"); return; }
    if (w == 0xA7000000u) dprintf("fpga dcdc: %08x sent: all four DCCLK static low (automatic PWM / power save on the converters' own oscillators; the power-on state)", w);
    else if (w == 0xA7AA0000u) dprintf("fpga dcdc: %08x sent: all four DCCLK static high (forced PWM on the converters' own oscillators)", w);
    else {
        if (w == 0xA7553815u) dprintf("fpga dcdc: %08x sent: DCCLK1_P / _N = 64.512 MHz / 56 = 1.152 MHz (IC2, IC3 ADP2370 0.8 .. 1.6 MHz; IC1 TPS62110 0.8 .. 1.4 MHz)", w);
        else dprintf("fpga dcdc: %08x sent: DCCLK1_P / _N = 64.512 MHz / 54 = 1.195 MHz (IC2, IC3 ADP2370 0.8 .. 1.6 MHz; IC1 TPS62110 0.8 .. 1.4 MHz)", w);
        dprintf("fpga dcdc:   DCCLK2_P / _N = 64.512 MHz / 21 = 3.072 MHz (IC41, IC201, IC501, IC502 TPS62300 2.65 .. 3.35 MHz)");
    }
    if (w != mb_dcdc_default()) dprintf("fpga dcdc: `ifdsp off` puts this image's default %08x back", mb_dcdc_default());
}

/* 08M fpga aa <word>: our FPGA's DAC sample order for the FPGA agent's DAC-order test (AA002000 forward, AA006000 reversed).
 * Coordinator 2026-12-09: only with a minimum-drive carrier, i.e. only when the IF-DSP reports the carrier-level word 7E 05
 * (capability bit MIF_CAP_CARRIER_LEVEL, 0 until the IF-DSP agent assigns it: refused until then). Own bitstream, receiver on. */
static void fpga_aa(char *arg)
{
    char *a = tok(&arg); uint32_t w; int r, caps = mif_dsp_caps();
    if (parse_hex32(a, &w) || *tok(&arg)) { dprintf("usage: fpga aa aa002000 | aa006000   DAC sample order of OUR design: forward / reversed"); return; }
    if (w != 0xAA002000u && w != 0xAA006000u) { dprintf("fpga aa: REFUSED: %08x is not aa002000 or aa006000; nothing sent", w); return; }
    if (!mb_fpga_src()) { dprintf("fpga aa: REFUSED: the FPGA boot source is ICOM's bitstream - AA is our design's word; nothing sent"); return; }
    if (!mif_is_on()) { dprintf("fpga aa: REFUSED: the receiver is off (`ifdsp on` / `radio on` on our bitstream first); nothing sent"); return; }
    if (!MIF_CAP_CARRIER_LEVEL || caps < 0 || !(caps & MIF_CAP_CARRIER_LEVEL)) {
        dprintf("fpga aa: REFUSED: the IF-DSP does not report the carrier-level word 7E 05 (7E 00 caps %s%04x, bit 15 clear): the DAC-order test needs the minimum-drive carrier; nothing sent",
                caps < 0 ? "none / " : "", caps < 0 ? 0u : (unsigned)caps);
        return;
    }
    r = mb_aa_send(w);
    if (r != 1) { dprintf("fpga aa: %08x NOT sent: %s", w, r == -3 ? "HSK0 stays high (a reply waits)" : r == -4 ? "RSPI3 does not shift" : "refused"); return; }
    dprintf("fpga aa: %08x sent: DAC sample order %s", w, w == 0xAA002000u ? "forward" : "REVERSED");
}

static void fpga_adcreplay(char *arg);
void m_boot_fpga_cmd(char *arg)
{
    char *sub = tok(&arg);
    while (*arg == ' ') arg++;
    if (streq(sub, "load") && *arg) fpga_load(arg);
    else if (streq(sub, "adcreplay")) fpga_adcreplay(arg);
    else if (streq(sub, "disc") && *arg) fpga_disc(arg);
    else if (streq(sub, "status")) fpga_status();
    else if (streq(sub, "dbg")) mb_dbg_twice(dprintf);         /* our design's debug block A9, read twice (needs it configured: receiver on) */
    else if (streq(sub, "opt")) fpga_opt(arg);                 /* our design's option word A8 (receiver on) */
    else if (streq(sub, "dcdc")) fpga_dcdc(arg);               /* our design's DC-DC sync word A7, three exact words (receiver on) */
    else if (streq(sub, "aa")) fpga_aa(arg);                   /* 08M: our design's DAC sample order AA, two exact words (needs the 7E 05 carrier level) */
    else {
        dprintf("fpga load <file> [" CONFIRM "]   boot source of the FPGA = this .rbf from the SD card (tried at once); word needed unless it is ICOM's image");
        dprintf("fpga dbg                           debug block of OUR design (A9 read-out, 32 words decoded), while it runs (receiver on / kept DSP)");
        dprintf("fpga dcdc a7000000|a7aa0000|a7553615|a7553815   DC-DC sync of OUR design, receiver on: static low / static high / 1.195 or 1.152 + 3.072 MHz clocks");
        dprintf("fpga aa aa002000|aa006000             DAC sample order of OUR design (forward / reversed), receiver on, only with an IF-DSP that has the 7E 05 carrier level");
        dprintf("fpga opt <hex> [EXPERT]            option word A8 of OUR design, receiver on: 02 / 0a +1 kHz test tone -20 / -62 dBFS, 06 / 0e -1 kHz, 00 off");
        dprintf("fpga load icom | fpga status         back to IC553 (also after every restart) / show the source");
        dprintf("fpga disc <file> [version=<word>] [" CONFIRM "]   discovery bitstream: load, read out -> \\DIAG\\DISC.BIN, then ICOM's bitstream again (M_BOOT.md)");
        fpga_status();
    }
}

/* ---- dsp ---- */
static void dsp_status(void)
{
    if (mb_dsp_src()) dprintf("dsp: IF-DSP boot source = %s (%u bytes, crc32 %08x) in RAM until `dsp load icom` or a restart", src_dsp, mb_dsp_length(), mb_dsp_crc_now());
    else dprintf("dsp: IF-DSP boot source = IC553 0x040008 (ICOM's program)");
}
static int ldr_check(const uint8_t *p, uint32_t len, uint32_t off)
{
    int digits = 1, zero = 1;
    if (len < DSP_MIN) { dprintf("dsp load: REFUSED: %u bytes of stream (after the trailing ff) is less than %u: not a boot stream", len, DSP_MIN); return 0; }
    for (int i = 0; i < 8; i++) if (p[i] < '0' || p[i] > '9') digits = 0;
    if (digits) { dprintf("dsp load: REFUSED: 8 digits at offset 0x%x: a region image with its version tag - the stream starts 8 bytes later (addr 0x%x)", off, off + 8u); return 0; }
    if (p[0] == 0x09 && p[1] == 0xAA) { dprintf("dsp load: REFUSED: this is a C5517 boot table (09 aa), not an IF-DSP stream"); return 0; }
    for (int i = 0; i < 16; i++) if (p[i] != 0xFFu) goto not_ff;
    dprintf("dsp load: REFUSED: starts with 16 x ff: a bitstream or an erased region, not an IF-DSP stream"); return 0;
not_ff:
    for (uint32_t i = 0; i < 256u; i++) if (p[i]) zero = 0;
    if (zero) { dprintf("dsp load: REFUSED: the first 256 bytes are 00: not a boot stream"); return 0; }
    return 1;
}
static void dsp_load(char *arg)
{
    char *file, *t, *word = "", path[72], sp[72], msg[110]; uint32_t off = 0, len = 0, fsize = 0, crc; const struct img_allow *a; int ok, keep = 0;
    if (streq(arg, "icom")) { mb_dsp_set(0, 0); src_dsp[0] = 0; dsp_status(); return; }
    file = tok(&arg); t = tok(&arg);
    if (*t && !streq(t, CONFIRM) && !streq(t, "keep")) {                       /* the second word is addr unless it is the confirmation / keep */
        if (parse_u32(t, &off)) { dprintf("dsp load: REFUSED: addr %s is not a number (decimal or 0x...); nothing loaded", t); dsp_status(); return; }
        t = tok(&arg);
    }
    if (streq(t, "keep")) { keep = 1; t = ""; }
    word = t;
    t = tok(&arg);
    if (streq(t, "keep")) keep = 1;
    else if (*t) { dprintf("dsp load: REFUSED: unknown word '%s' (dsp load <file> [addr] [" CONFIRM "] [keep]); nothing loaded", t); dsp_status(); return; }
    if (!path_of(file, path, sizeof path)) { dprintf("dsp load: file name missing or too long"); return; }
    if (!load_guard("dsp load") || !card("dsp load")) return;
    mb_dsp_set(0, 0); src_dsp[0] = 0;
    memset(mb_dsp_buf(), 0xFF, MB_DSP_MAX + 8u);
    if (file_load("dsp load", path, off, mb_dsp_buf(), MB_DSP_MAX, &len, &fsize)) { dsp_status(); return; }
    show(sp, sizeof sp, path);
    len = (used_len(mb_dsp_buf(), len) + 3u) & ~3u;                            /* trailing ff is what the loader sends anyway; whole words */
    if (!ldr_check(mb_dsp_buf(), len, off)) { dsp_status(); return; }
    crc = img_crc(mb_dsp_buf(), len, bg_poll);
    a = img_allowed(allow_dsp, IMG_N(allow_dsp), crc, len);
    if (icom_refused("dsp load", a)) { dsp_status(); return; }
    src_own = !a;
    if (!a) a = img_allowed(allow_dsp_own, IMG_N(allow_dsp_own), crc, len);
    dprintf("dsp load: %s offset 0x%x: %u bytes of stream, crc32 %08x: %s", sp, off, len, crc, a ? a->what : "NOT in the built-in list (not ICOM's program)");
    if (!a && !streq(word, CONFIRM)) {
        dprintf("dsp load: REFUSED: a program that is not ICOM's needs the confirmation word: dsp load %s 0x%x " CONFIRM "; nothing loaded", sp, off);
        dsp_status(); return;
    }
    if (!a) dprintf("dsp load: confirmation word given: loading a program that is NOT ICOM's");
    mb_dsp_set(len, crc);
    snprintf_(src_dsp, sizeof src_dsp, "%s", sp);
    busy = 1; ok = mb_dsp_trial(msg, sizeof msg, keep); busy = 0;
    if (ok == MB_KEPT) {
        dprintf("dsp load: FAILED after the SHARC took the stream: %s", msg);
        dprintf("dsp load: KEPT for analysis: SHARC running (DRESD high), FPGA configured, boot select 2 sent, PWRS on");
        dprintf("dsp load: `dsp pins <ms>`, `dsp word <hex>`, `dsp status`; `dsp release`, any other command or %u s end it", mb_keep_ms / 1000u);
        dprintf("dsp load: (reset, rails off); transmit is refused meanwhile");
        return;
    }
    if (!ok) {
        mb_dsp_set(0, 0); src_dsp[0] = 0;
        dprintf("dsp load: FAILED: %s", msg);
        dprintf("dsp load: FPGA and DSP back in reset, rails off; IF-DSP boot source = IC553 (ICOM's program) again");
        return;
    }
    dprintf("dsp load: OK SPI-slave boot from RAM: %s; FPGA and DSP in reset again, rails off", msg);
    dsp_status();
}
/* module RADIO (RADIO.CFG dsp= / dspcrc=): the file as `dsp load <file>` takes it (offset 0, same guards and checks, trial boot
 * with the FPGA source as set), but instead of the confirmation word a program outside the built-in lists is taken only when
 * its CRC-32 is want_crc. 1 = IF-DSP boot source = file; 0 = not (IC553), why_not says why */
int m_boot_dsp_auto(const char *file, uint32_t want_crc, char *why_not, int cap)
{
    char path[72], sp[72], msg[110]; uint32_t len = 0, fsize = 0, crc; const struct img_allow *a; int ok, icom;
    const char *cmd = "dsp load";
    if (!path_of(file, path, sizeof path)) { snprintf_(why_not, cap, "file name empty or too long"); return 0; }
    if (!load_guard(cmd) || !card(cmd)) { snprintf_(why_not, cap, "refused, see the line above"); return 0; }
    mb_dsp_set(0, 0); src_dsp[0] = 0;
    memset(mb_dsp_buf(), 0xFF, MB_DSP_MAX + 8u);
    if (file_load(cmd, path, 0, mb_dsp_buf(), MB_DSP_MAX, &len, &fsize)) { snprintf_(why_not, cap, "file not read"); return 0; }
    show(sp, sizeof sp, path);
    len = (used_len(mb_dsp_buf(), len) + 3u) & ~3u;
    if (!ldr_check(mb_dsp_buf(), len, 0)) { snprintf_(why_not, cap, "not an IF-DSP boot stream"); return 0; }
    crc = img_crc(mb_dsp_buf(), len, bg_poll);
    a = img_allowed(allow_dsp, IMG_N(allow_dsp), crc, len);
    if (icom_refused(cmd, a)) { snprintf_(why_not, cap, "ICOM's program: ICOM code is not run"); return 0; }
    icom = a != 0;
    if (!a) a = img_allowed(allow_dsp_own, IMG_N(allow_dsp_own), crc, len);
    dprintf("%s: %s %u bytes of stream, crc32 %08x: %s", cmd, sp, len, crc, a ? a->what : "NOT in the built-in list (not ICOM's program)");
    if (!a && (!want_crc || crc != want_crc)) {
        if (want_crc) snprintf_(why_not, cap, "crc32 %08x is not in the built-in lists and not dspcrc=%08x", crc, want_crc);
        else snprintf_(why_not, cap, "crc32 %08x is not in the built-in lists and RADIO.CFG has no dspcrc=", crc);
        return 0;
    }
    if (!a) dprintf("%s: crc32 %08x = dspcrc of \\OPEN705\\RADIO.CFG: loading a program that is NOT ICOM's", cmd, crc);
    src_own = !icom;
    mb_dsp_set(len, crc);
    snprintf_(src_dsp, sizeof src_dsp, "%s", sp);
    busy = 1; ok = mb_dsp_trial(msg, sizeof msg, 0); busy = 0;
    if (ok != 1) {
        mb_dsp_set(0, 0); src_dsp[0] = 0;
        dprintf("dsp load: FAILED: %s", msg);
        dprintf("dsp load: FPGA and DSP back in reset, rails off; IF-DSP boot source = IC553 (ICOM's program) again");
        snprintf_(why_not, cap, "trial boot failed");
        return 0;
    }
    dprintf("dsp load: OK SPI-slave boot from RAM: %s; FPGA and DSP in reset again, rails off", msg);
    dsp_status();
    return 1;
}
const char *m_boot_dsp_name(void) { return src_dsp; }
const char *m_boot_fpga_name(void) { return src_fpga; }

/* fpga adcreplay <k> CONFIRM (revision 11, VERSION 46440b08): our FPGA replays the ADC SPI words it captured from ICOM's DSP
 * on candidate balls k (A8 word a88k0000). Own bitstream with a known VERSION >= 46440b08 and the receiver on only. */
static void fpga_adcreplay(char *arg)
{
    static const char *const cand[6] = { "J2 / N1 / P1", "J2 / P1 / N1", "J1 / N1 / P1", "J1 / P1 / N1", "P2 / N1 / P1", "P2 / P1 / N1" };
    char *k = tok(&arg), *word = tok(&arg); uint32_t v = fpga_version(); int r, test = 0;
    if (streq(word, "test") || streq(word, "icom")) { test = streq(word, "test"); word = tok(&arg); }       /* (`<k> CONFIRM` alone = icom, as 07E) */
    dprintf("fpga adcreplay: candidates k -> CSB / SCLK / SDIO balls:");
    for (int i = 0; i < 6; i++) dprintf("fpga adcreplay:   %d  %s", i, cand[i]);
    if (!(k[0] >= '0' && k[0] <= '5' && !k[1]) || !streq(word, "CONFIRM")) {
        dprintf("usage: fpga adcreplay <0-5> test|icom CONFIRM   (icom: A8 word a88k0000, the captured ICOM list; test: a8ck0000, only 001480 + 00ff01 = output format offset binary)");
        return;
    }
    if (!mb_fpga_src()) { dprintf("fpga adcreplay: REFUSED: the FPGA boot source is ICOM's bitstream; nothing sent"); return; }
    if (v < 0x46440B08u) { dprintf("fpga adcreplay: REFUSED: FPGA VERSION %08x (by CRC / last `fpga dbg`) is not 46440b08 or later; nothing sent", v); return; }
    if (!mif_is_on()) { dprintf("fpga adcreplay: REFUSED: the receiver is off (`ifdsp on` on our bitstream first); nothing sent"); return; }
    r = mb_adcreplay_send((unsigned)(k[0] - '0'), test);
    if (r == 1 && test) dprintf("fpga adcreplay: a8c%c0000 sent: TEST on %s (CSB / SCLK / SDIO): 001480 = reg 0x014 output mode <- 0x80 (offset binary), 00ff01 = reg 0x0ff transfer; `fpga dbg`: ADC format, replays (word 60)", k[0], cand[k[0] - '0']);
    else if (r == 1) dprintf("fpga adcreplay: a88%c0000 sent: the captured ICOM list replayed on %s (CSB / SCLK / SDIO); `fpga dbg` shows replays done (word 60)", k[0], cand[k[0] - '0']);
    else dprintf("fpga adcreplay: NOT sent: %s", r == -3 ? "HSK0 stays high (a reply waits)" : r == -4 ? "RSPI3 does not shift" : "refused");
}

/* ---- the kept program (`dsp load ... keep`): read-only looks at HSK0 / HSK1 and receive words, then reset ---- */
void m_boot_keep_end(const char *why_end)
{
    if (!mb_dsp_kept()) return;
    mb_keep_close();
    mb_dsp_set(0, 0); src_dsp[0] = 0;
    dprintf("dsp: kept IF-DSP program ended (%s): FPGA and DSP in reset, rails off; IF-DSP boot source = IC553 (ICOM's program) again", why_end);
}
void m_boot_before_cmd(const char *line)
{
    char w[8]; int n = 0;
    if (!mb_dsp_kept()) return;
    while (*line == ' ') line++;
    if (line[0] == 'd' && line[1] == 's' && line[2] == 'p' && line[3] == ' ') {
        line += 4; while (*line == ' ') line++;
        while (line[n] && line[n] != ' ' && n < 7) { w[n] = line[n]; n++; }
        w[n] = 0;
        if (streq(w, "pins") || streq(w, "word") || streq(w, "status") || streq(w, "release")) return;
    }
    if (!memcmp(line, "fpga dbg", 8) && (!line[8] || line[8] == ' ')) return;  /* reads our FPGA design's debug block: the keep stays */
    m_boot_keep_end("another console command");
}
void m_boot_poll(void)
{
    if (mb_dsp_kept() && mb_kept_ms() >= mb_keep_ms) m_boot_keep_end("time limit");
}
static void edges_print(const char *who, uint32_t us, const struct mb_edge *e, uint32_t n, uint32_t max, uint8_t start, uint32_t samples)
{
    char l[100]; int k = 0; uint32_t c[2] = { 0, 0 }; uint8_t prev = start;
    for (uint32_t i = 0; i < n && i < max; i++) { if ((e[i].lv ^ prev) & 1u) c[0]++; if ((e[i].lv ^ prev) & 2u) c[1]++; prev = e[i].lv; }
    uint32_t per = samples ? us * 10u / samples : 0;                            /* 0.1 us (us <= 2 000 000: no overflow) */
    dprintf("%s: %u.%03u ms, %u samples (%u.%u us apart); start HSK0=%u HSK1=%u; %u edges%s (HSK0 %u, HSK1 %u%s), end HSK0=%u HSK1=%u", who, us / 1000u, us % 1000u, samples, per / 10u, per % 10u,
            start & 1u, start >> 1 & 1u, n, n > max ? " - the first ones stored" : "", c[0], c[1], n > max ? " of the stored" : "", prev & 1u, prev >> 1 & 1u);
    for (uint32_t i = 0, nl = 0; i < n && i < max; i++) {                      /* every stored edge (up to 512 = 86 lines), "t_ms:HSK0HSK1", six to a line */
        k += snprintf_(l + k, (int)sizeof l - k, " %u.%02u:%u%u", e[i].t_us / 1000u, e[i].t_us % 1000u / 10u, e[i].lv & 1u, e[i].lv >> 1 & 1u);
        if ((i % 6u) == 5u || i + 1 == n || i + 1 == max) {
            dprintf("%s: ms:HSK0HSK1%s", who, l); k = 0; l[0] = 0;
            if (++nl % 12u == 0) bg_poll();                                     /* (the 64 KiB console queue holds it all; drained as it goes) */
        }
    }
    if (n > 1u) {                                                               /* summary: last stored edge, shortest / longest gap */
        uint32_t lim = n < max ? n : max, gmin = 0xFFFFFFFFu, gmax = 0;
        for (uint32_t i = 1; i < lim; i++) { uint32_t g = e[i].t_us - e[i - 1].t_us; if (g < gmin) gmin = g; if (g > gmax) gmax = g; }
        dprintf("%s: %u stored edges up to %u.%03u ms, gaps %u .. %u us", who, lim, e[lim - 1].t_us / 1000u, e[lim - 1].t_us % 1000u, gmin, gmax);
    }
}
#define MB_EDGES 512u
static struct mb_edge edges[MB_EDGES];
static void dsp_pins(char *arg)
{
    uint32_t ms = 0, n, s, t; uint8_t st;
    if (parse_u32(tok(&arg), &ms) || ms < 1 || ms > 2000u) { dprintf("usage: dsp pins <ms 1..2000>   HSK0 (P7_6) / HSK1 (P7_7) every ~10 us, edges with times (read only)"); return; }
    if (!mb_dsp_kept()) dprintf("dsp pins: (no program kept: the pins as they are, the IF-DSP may be unpowered)");
    t = mb_hsk_sample(ms * 1000u, edges, MB_EDGES, &n, &st, &s);
    edges_print("dsp pins", t, edges, n, MB_EDGES, st, s);
}
static int word_ok(uint32_t w)              /* the receive guard of the receiver module, or one of the boot-select words of df_mux */
{
    return mif_allowed(w) || ((w & ~0xB0u) == 0x02000000u && ((w >> 4) & 3u) != 0);
}
/* the TRANSMIT set: words refused even to an own program (radio 2026-12-08: its probe words 7e000000 / 22001300 are no
 * receive words of ICOM's program). Taken from the receive guard (dsplink.c dl_allowed: word 00 bits 23 TX, 20 tone,
 * 19, 16 CW key, 15 FSK key, 10 routing, 4 TX modulation, 3 tone key; words 58 / 59 TX audio level / monitor not zero)
 * and from the transmit module (m_txmod.c W00_KEY: also bit 21, the keyer carrier, which the receive guard does not list);
 * A8 is our FPGA's option word (`fpga opt` has its own rules). The receive guard itself is unchanged. */
#define W00_TXSET 0x00B98418u
static int tx_word(uint32_t w)
{
    uint32_t op = w >> 24;
    return (op == 0x00 && (w & W00_TXSET)) || ((op == 0x58 || op == 0x59) && (w & 0x00FFFFFFu)) || op == 0xA8
        || op == 0xA7                       /* A7 = our FPGA's DC-DC sync word: only through `fpga dcdc` and its three words */
        || op == 0xAA;                      /* 08M: AA (DAC sample order) only through `fpga aa` */
}
static void dsp_word(char *arg)
{
    uint32_t w, n, s, t, v = 0; uint8_t st; int r;
    if (parse_hex32(tok(&arg), &w)) { dprintf("usage: dsp word <hex word, 0x optional, e.g. 020000a0>   one word on RSPI3 to the kept program, then HSK0 / HSK1 for 5 ms"); return; }
    if (!mb_dsp_kept()) { dprintf("dsp word: REFUSED: no program is kept running (`dsp load <file> [addr] " CONFIRM " keep`)"); return; }
    if (tx_word(w)) { dprintf("dsp word: REFUSED: %08x belongs to the refused set (word 00 TX / key / tone / modulation / routing bits, 58 / 59 not 0; A8 / A7 / AA: `fpga opt` / `fpga dcdc` / `fpga aa`); nothing sent", w); return; }
    if (!src_own && !word_ok(w)) { dprintf("dsp word: REFUSED: %08x is not a receive word (ICOM's program kept: receive guard / boot-select words only); nothing sent", w); return; }
    if (!mb_word(w)) { dprintf("dsp word: %08x NOT sent: RSPI3 does not shift", w); return; }
    t = mb_hsk_sample(5000u, edges, MB_EDGES, &n, &st, &s);
    dprintf("dsp word: %08x sent (RSPI3, 4 x 8 bit, SPCMD0 e70c, no HSK0 wait)", w);
    edges_print("dsp word", t, edges, n, MB_EDGES, st, s);
    r = mb_read_reply(&v);
    if (r > 0) dprintf("dsp word: HSK0 high: reply word %08x", v);
    else if (r < 0) dprintf("dsp word: HSK0 high, but RSPI3 did not shift for the read");
    else dprintf("dsp word: HSK0 low: no reply waiting");
}
void m_boot_dsp_cmd(char *arg)
{
    char *sub = tok(&arg);
    while (*arg == ' ') arg++;
    if (streq(sub, "load") && *arg) dsp_load(arg);
    else if (streq(sub, "status")) {
        dsp_status();
        if (mb_dsp_kept()) dprintf("dsp: a program is KEPT running for %u s (limit %u s): `dsp pins`, `dsp word`, `dsp release`", mb_kept_ms() / 1000u, mb_keep_ms / 1000u);
    }
    else if (streq(sub, "release")) { if (mb_dsp_kept()) m_boot_keep_end("dsp release"); else dprintf("dsp release: no program is kept"); }
    else if (streq(sub, "pins")) dsp_pins(arg);
    else if (streq(sub, "word")) dsp_word(arg);
    else {
        dprintf("dsp load <file> [addr] [" CONFIRM "] [keep]   IF-DSP boot stream from the SD card (offset addr in the file, default 0), tried at once;");
        dprintf("                     keep: a failure after the SHARC took the stream leaves it running for the two commands below");
        dprintf("dsp pins <ms> | dsp word <hex> | dsp release   HSK0 / HSK1 edges (read only); one receive word to the kept program; reset it");
        dprintf("dsp load icom | dsp status                 back to IC553 0x040008 (also after every restart) / show the source");
        dsp_status();
    }
}

/* a CPU fault inside one of the commands above: the rails are off already (safe_state); pins released, sources = ICOM */
void m_boot_fault(void)
{
    if (mb_dsp_kept()) { mb_keep_close(); mb_dsp_set(0, 0); src_dsp[0] = 0; dprintf("dsp: kept IF-DSP program ended by a fault"); }
    if (!busy) return;
    busy = 0;
    mb_fault_quiet();
    mb_fpga_set(0, 0); mb_dsp_set(0, 0); src_fpga[0] = src_dsp[0] = 0;
    dprintf("m_boot: fault inside a command: pins released, boot sources = IC553 (ICOM's images)");
}

static int icom_refused(const char *cmd, const struct img_allow *a)
{
    if (!img_icom_refused(a)) return 0;
    dprintf("%s: REFUSED: %s is ICOM's code - not run by this image (owner's rule 2026-12-09); nothing loaded", cmd, a->what);
    return 1;
}
