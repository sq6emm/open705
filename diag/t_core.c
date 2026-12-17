/* open705 diagnostic firmware - group core: RAM, QSPI flash (read-only), SD card, USB state.
 * (clock / timer cross-check and the watchdog interval test are in t_timer.c) */
#include "diag.h"
#include "fatfs/ff.h"
#include "fsg.h"

/* ---- RAM: address-in-address + complement over everything this image does not use ---- */
extern char __bss_end[];
static int ram_region(uint32_t lo, uint32_t hi, uint32_t step, uint32_t *bad_at)
{
    for (int pass = 0; pass < 2; pass++) {
        uint32_t inv = pass ? 0xFFFFFFFFu : 0;
        for (uint32_t a = lo; a < hi; a += step) { *(volatile uint32_t *)a = a ^ inv ^ 0x5A5A0000u; if (!(a & 0xFFFFCu)) bg_poll(); }
        for (uint32_t a = lo; a < hi; a += step) {
            if (*(volatile uint32_t *)a != (a ^ inv ^ 0x5A5A0000u)) { *bad_at = a; return -1; }
            if (!(a & 0xFFFFCu)) bg_poll();
        }
    }
    return 0;
}
int t_ram(struct tctx *c)
{
    static const uint32_t reg[][2] = { { 0x20005000u, 0x20100000u }, { 0, 0x20900000u }, { 0x20940000u, 0x209E0000u } };
    uint32_t step = (boot_flags & BF_QUICK) ? 0x400u : 4u, bad = 0, total = 0;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t lo = reg[i][0] ? reg[i][0] : (((uint32_t)__bss_end + 0xFFFu) & ~0xFFFu), hi = reg[i][1];
        if (ram_region(lo, hi, step, &bad)) return t_fail(c, "mismatch at %08x (region %08x-%08x)", bad, lo, hi);
        total += hi - lo;
        if (test_expired()) return t_fail(c, "time limit");
    }
    return t_pass(c, "%u KiB ok (2 patterns, step %u)", total / 1024, step);
}

/* ---- QSPI flash: JEDEC id, status register, CRC of the bootloader region, firmware-main header ---- */
int t_qspi(struct tctx *c)
{
    uint32_t id = 0, sr = 0, crc, len = (boot_flags & BF_QUICK) ? 0x10000u : 0x100000u;
    const uint8_t *h = (const uint8_t *)(XIP_BASE + 0x100000u);
    const char *hdr = "no firmware-main header at 0x100000";
    if (qspi_probe(&id, &sr)) return t_fail(c, "SPIBSC manual-mode frame timed out (id %06x)", id);
    if (id != 0x9D6018u) return t_fail(c, "JEDEC id %06x, expected 9d6018 (IS25LP128)", id);
    crc = 0;
    for (uint32_t o = 0; o < len; o += 0x4000u) { crc = crc32_upd(crc, (const void *)(XIP_BASE + o), 0x4000u); bg_poll(); }
    if (!memcmp(h, "O705FWM1", 8)) {
        uint32_t hc = crc32_upd(0, h, 252), plen = *(const uint32_t *)(h + 56), pcrc = *(const uint32_t *)(h + 60);
        if (hc != *(const uint32_t *)(h + 252)) hdr = "firmware-main header CRC BAD";
        else if (plen > 0xEFFF00u) hdr = "firmware-main header length out of range";
        else {
            uint32_t pc = 0;
            for (uint32_t o = 0; o < plen; o += 0x4000u) { pc = crc32_upd(pc, h + 256 + o, plen - o < 0x4000u ? plen - o : 0x4000u); bg_poll(); }
            hdr = pc == pcrc ? "firmware-main header + payload CRC ok" : "firmware-main payload CRC BAD";
        }
    }
    if (!(sr & 0x40u)) return t_fail(c, "id 9d6018 but SR %02x: QE bit clear", sr);
    return t_pass(c, "id %06x sr %02x crc[0:%x]=%08x; %s", id, sr, len, crc, hdr);
}

/* ---- SD: identification (done at start, repeated here if it failed) + file write / read-back ---- */
static int sd_files(struct tctx *c);
int t_sd(struct tctx *c)
{
    for (int pass = 0; ; pass++) {
        int r;
        if (!sd_card_present()) { sd_use(); return t_skip(c, "no card in the slot (SD_INFO1 card-detect)"); }
        if (wdt_guard_on()) return t_skip(c, "rails on: no SD file access under the watchdog guard");
        r = sd_use();                           /* re-init + re-mount + output files after a card change / failed transfer */
        if (r == 1) return t_skip(c, "no card in the slot (SD_INFO1 card-detect)");
        if (r) return t_fail(c, "card present, init failed at step %d (INFO %08x)", -r, sd_err_info);
        if (!sd_mounted) return t_fail(c, "card ok (%u MiB) but no FAT32 volume", sd_sectors() / 2048);
        r = sd_files(c);
        if (r != T_FAIL || pass || !(sd_err_step || fs_timed_out)) return r;
        /* a transfer failed: the card's state is unknown (reset / swapped unseen): once more after a fresh init */
    }
}
static int sd_files(struct tctx *c)
{
    static FIL f; static uint8_t buf[4096];
    UINT n; FRESULT fr; uint32_t seed = ms_now() ^ 0x705D1A6u, x;
    x = seed;
    for (unsigned i = 0; i < sizeof buf; i++) { x = x * 1664525u + 1013904223u; buf[i] = (uint8_t)(x >> 24); }
    f_mkdir("/DIAG");
    if ((fr = f_open(&f, "/DIAG/SDTEST.BIN", FA_WRITE | FA_CREATE_ALWAYS)) != FR_OK) return t_fail(c, "create SDTEST.BIN: FatFs error %d", fr);
    fr = f_write(&f, buf, sizeof buf, &n);
    if (fr == FR_OK) fr = f_close(&f); else f_close(&f);
    if (fr != FR_OK || n != sizeof buf) return t_fail(c, "write: FatFs error %d (%u bytes)", fr, n);
    memset(buf, 0, sizeof buf);
    if ((fr = f_open(&f, "/DIAG/SDTEST.BIN", FA_READ)) != FR_OK) return t_fail(c, "re-open: FatFs error %d", fr);
    fr = f_read(&f, buf, sizeof buf, &n);
    f_close(&f);
    if (fr != FR_OK || n != sizeof buf) return t_fail(c, "read: FatFs error %d (%u bytes)", fr, n);
    x = seed;
    for (unsigned i = 0; i < sizeof buf; i++) { x = x * 1664525u + 1013904223u; if (buf[i] != (uint8_t)(x >> 24)) return t_fail(c, "read-back differs at byte %u", i); }
    return t_pass(c, "%u MiB, FAT ok, 4 KiB file written + read back%s", sd_sectors() / 2048, out_sd_ok ? ", report file open" : ", REPORT.TXT NOT open");
}

/* ---- USB0 device state ---- */
#include "usb/usb0.h"
int t_usb(struct tctx *c)
{
    struct usb_stat s;
    const char *sp;
    unsigned rhst;
    int vb;
    usb0_stat(&s);
    REG16(GPIO_PIBC(3)) = REG16(GPIO_PIBC(3)) | 0x0200u;            /* /VBUS sense P3_9 (low = present) */
    vb = !(REG16(GPIO_PPR(3)) & 0x0200u);
    if (!s.up) return t_fail(c, "USB0 controller did not start (SYSCFG0 %04x)", s.syscfg);
    if (!(REG16(GPIO_P(UPWS_PORT)) & UPWS_BIT)) return t_fail(c, "UPWS (P7_13) is not high");
    /* Bus speed: DVSTCTR0.RHST as it reads NOW (function mode: 2 = full speed, 3 = high speed, 4 = reset handshake
     * running, 0 = not determined). usb_stat.speed is not used: usb0.c copies RHST only when its poll catches the
     * bus-reset state (DVSQ = 1), and a host that moves on to the address state before the next poll (the QEMU
     * machine's scripted host does, 10 ms after the reset: usb0.c usb0_host_step) leaves that copy at 0. */
    rhst = s.dvstctr & 7u;
    sp = rhst == 2 ? "full speed" : rhst == 3 ? "high speed" : (rhst & 4) ? "bus reset" : "no speed";
    return t_pass(c, "ctrl up, VBUS0 %d, /VBUS pin %s, %s, %s, dtr %u, rx %u tx %u", s.vbus, vb ? "low(present)" : "high",
                  s.configured ? "configured" : s.pullup ? "pull-up on, not configured" : "detached", sp, s.dtr, s.rx_bytes, s.tx_bytes);
}
