/* open705 bootloader - commands. Every command is available on the USB console (mon_register), in
 * \OPEN705\CMD.TXT and to the menu / POWER-key gestures (all three go through cmd_line()). */
#include "svc.h"
#include "fatfs/ff.h"
#include "fsg.h"
#include "xipchk.h"

int sd_mounted, pending_reset, pending_boot;
int selftest_passed;
uint32_t flash_id, flash_sr;
static int from_file;                       /* executing CMD.TXT: no interactive transfers, defer resets */
static FIL fil;

/* ---------------- helpers ---------------- */
static char *fixpath(char *p) { for (char *q = p; *q; q++) if (*q == '\\') *q = '/'; return p; }

int con_getc_t(uint32_t timeout_ms)
{
    uint8_t c; uint32_t t0 = ms_now();
    for (;;) {
        if (con_read(&c, 1) == 1) return c;
        bg_poll();
        if (ms_now() - t0 > timeout_ms) return -1;
    }
}
int con_read_t(void *p, uint32_t n, uint32_t timeout_ms)
{
    uint8_t *b = p; uint32_t t0 = ms_now();
    while (n) {
        int k = con_read(b, (int)(n > 512 ? 512 : n));
        if (k > 0) { b += k; n -= (uint32_t)k; t0 = ms_now(); continue; }
        bg_poll();
        if (ms_now() - t0 > timeout_ms) return -1;
    }
    return 0;
}

static int need_sd(void)
{
    sd_poll_settle();
    if (fs_timed_out && sd_mounted) { sd_mounted = 0; log_printf("sd: a filesystem operation timed out - continuing without SD"); }
    if (!sd_mounted) { oprintf("ERR no SD card mounted"); return -1; }
    return 0;
}

/* conditions for ANY flash write */
int flash_writable(void) { return flash_id == 0x9D6018u && !(flash_sr & 0x3Cu) && (flash_sr & 0x40u); }
int flash_gate(void)
{
    if (flash_id != 0x9D6018u) { oprintf("ERR flash id %06x is not IS25LP128 (9d6018): writes refused", flash_id); return -1; }
    if ((flash_sr & 0x3Cu) || !(flash_sr & 0x40u)) { oprintf("ERR flash SR %02x (BP set or QE clear): writes refused", flash_sr); return -1; }
    return 0;
}

static int file_sha256(const char *path, uint8_t out[32], uint32_t *size)
{
    sha256_t c; UINT br;
    if (f_open(&fil, path, FA_READ) != FR_OK) return -1;
    *size = (uint32_t)f_size(&fil);
    sha256_init(&c);
    for (;;) {
        if (f_read(&fil, blkbuf, 0x10000, &br) != FR_OK) { f_close(&fil); return -1; }
        if (!br) break;
        sha256_update(&c, blkbuf, br);
        bg_poll();
    }
    f_close(&fil);
    sha256_final(&c, out);
    return 0;
}

/* ---------------- chunked binary transfer over the console ----------------
 * chunk = 0xA5 | u16 len (<=4096) | data | u32 crc32(data); receiver answers 'A' (ok) or 'N' (resend).
 * Bytes before the 0xA5 (a stray LF after the command line) and anything but A/N as answer are skipped. */
#define CHUNK 4096
static uint8_t xbuf[CHUNK + 8];
static int send_stream(uint32_t total, int (*rd)(void *, uint32_t, uint8_t *, uint32_t), void *ctx)
{
    sha256_t c; uint8_t dig[32]; char hex[65];
    sha256_init(&c);
    oprintf("DATA %u", total);
    for (uint32_t off = 0; off < total; ) {
        uint32_t n = total - off > CHUNK ? CHUNK : total - off, crc;
        if (rd(ctx, off, xbuf + 2, n)) { oprintf("ERR source read"); return -1; }
        xbuf[0] = (uint8_t)n; xbuf[1] = (uint8_t)(n >> 8);
        crc = crc32_upd(0, xbuf + 2, n); memcpy(xbuf + 2 + n, &crc, 4);
        for (int tries = 0; ; tries++) {
            int a;
            con_write("\xA5", 1);
            con_write(xbuf, (int)n + 6);
            do a = con_getc_t(10000); while (a >= 0 && a != 'A' && a != 'N');
            if (a == 'A') break;
            if (a < 0 || tries >= 4) { oprintf("ERR transfer aborted"); return -1; }
        }
        sha256_update(&c, xbuf + 2, n);
        off += n;
    }
    sha256_final(&c, dig); bin2hex(dig, 32, hex);
    oprintf("OK %s", hex);
    return 0;
}
static int recv_stream(uint32_t total, int (*wr)(void *, uint32_t, const uint8_t *, uint32_t), void *ctx, uint8_t dig[32])
{
    sha256_t c;
    sha256_init(&c);
    oprintf("READY");
    for (uint32_t off = 0; off < total; ) {
        uint32_t n, crc; int ch;
        do ch = con_getc_t(10000); while (ch >= 0 && ch != 0xA5);
        if (ch < 0) return -1;
        if (con_read_t(xbuf, 2, 10000)) return -1;
        n = xbuf[0] | (uint32_t)xbuf[1] << 8;
        if (n == 0 || n > CHUNK || n > total - off) return -1;
        if (con_read_t(xbuf + 2, n + 4, 10000)) return -1;
        memcpy(&crc, xbuf + 2 + n, 4);
        if (crc != crc32_upd(0, xbuf + 2, n)) { con_write("N", 1); continue; }
        if (wr(ctx, off, xbuf + 2, n)) return -2;
        sha256_update(&c, xbuf + 2, n);
        off += n;
        con_write("A", 1);
    }
    sha256_final(&c, dig);
    return 0;
}
static int rd_file(void *ctx, uint32_t off, uint8_t *b, uint32_t n) { UINT br; (void)ctx; (void)off; return (f_read(&fil, b, n, &br) != FR_OK || br != n) ? -1 : 0; }
static int wr_file(void *ctx, uint32_t off, const uint8_t *b, uint32_t n) { UINT bw; (void)ctx; (void)off; return (f_write(&fil, b, n, &bw) != FR_OK || bw != n) ? -1 : 0; }
static int rd_flash(void *ctx, uint32_t off, uint8_t *b, uint32_t n) { memcpy(b, (const void *)(XIP_BASE + *(uint32_t *)ctx + off), n); return 0; }

/* ---------------- flash self-test ----------------
 * Proof that erase / program / read-back / XIP re-entry work on this chip, on the scratch block
 * 0xFF0000 (the last 64 KiB of the firmware-main space): the block is copied to RAM, two different
 * patterns are written and verified, then the original content is put back and verified.
 * If an installed, valid firmware-main reaches into the block the test is NOT run (clear message).
 * Every write operation (fwinstall, Restore ICOM, blupdate, flash erase) runs it once per session
 * before its first write (selftest_auto) and refuses to write when it fails. */
static uint8_t scratch_bak[0x10000];
static uint32_t pat_seed;
static int pat_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n)
{
    uint32_t x = pat_seed ^ (off * 2654435761u) ^ 0x9E3779B9u;
    (void)ctx;
    for (uint32_t i = 0; i < n; i += 4) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        memcpy(buf + i, &x, 4);
    }
    return 0;
}
static int bak_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) { (void)ctx; memcpy(buf, scratch_bak + off, n); return 0; }

static int scratch_in_use(void) { fwm_check(0); return fwm_end() > SCRATCH_OFF; }

int flash_selftest(int quiet)
{
    uint32_t nw, ns, id, sr;
    int r = 0, bad = 0;
    if (flash_gate()) return -1;
    if (scratch_in_use()) {
        oprintf("ERR selftest skipped: the installed firmware-main %s uses the scratch block 0x%06x - nothing written", fwm_version, SCRATCH_OFF);
        return -1;
    }
    log_printf("selftest: scratch block 0x%06x: copy to RAM, 2 pattern passes, restore", SCRATCH_OFF);
    op_inhibit++; led_busy(1);
    memcpy(scratch_bak, (const void *)(XIP_BASE + SCRATCH_OFF), 0x10000);
    if (fl_probe(&id, &sr) || id != 0x9D6018u) { log_printf("selftest: RDID %06x - abort, nothing written", id); op_inhibit--; led_busy(0); oprintf("ERR selftest: flash id"); return -1; }
    for (int pass = 0; pass < 2 && !bad; pass++) {
        pat_seed = pass ? 0xA5A5F00Du : 0x0705C0DEu;
        r = fl_write(SCRATCH_OFF, 0x10000, pat_reader, 0, 0, &nw, &ns);
        if (!r) { pat_reader(0, 0, blkbuf, 0x10000); if (memcmp((const void *)(XIP_BASE + SCRATCH_OFF), blkbuf, 0x10000)) { r = -1; fl_err = "pattern mismatch"; } }
        log_printf("selftest: pattern %d: %s", pass + 1, r ? fl_err : "erase/program/read-back/XIP ok");
        if (r) bad = 1;
    }
    r = fl_write(SCRATCH_OFF, 0x10000, bak_reader, 0, 0, &nw, &ns);
    if (!r && memcmp((const void *)(XIP_BASE + SCRATCH_OFF), scratch_bak, 0x10000)) { r = -1; fl_err = "restored content mismatch"; }
    log_printf("selftest: original content restored: %s", r ? fl_err : "ok");
    if (op_inhibit > 0) op_inhibit--;
    led_busy(0);
    if (r) { oprintf("ERR selftest: could NOT restore the scratch block (%s)", fl_err); return -1; }
    if (bad) { oprintf("ERR selftest FAILED - flash writes stay refused in this session (scratch block restored)"); return -1; }
    selftest_passed = 1;
    log_printf("selftest: PASSED");
    if (!quiet) oprintf("OK selftest passed");
    return 0;
}

/* `flash xipcheck YES-SCRATCH`: the XIP-after-write experiment on the scratch block (main/bootloader/core/xipchk.c). Writes
 * 0xFF0000 five times (4 patterns + the original content) through ll_erase / ll_program and their window. */
int ll_erase(uint32_t addr);
int ll_program(uint32_t addr, const uint8_t *p);
extern uint32_t win_lo, win_hi;
static uint8_t xc_prev[0x10000];
static int flash_xipcheck(int argc, char **argv)
{
    struct xc_env e = { oprintf, ll_erase, ll_program, &win_lo, &win_hi, &fl_err, scratch_bak, blkbuf, xc_prev };
    int r;
    if (argc != 3 || !streq(argv[2], "YES-SCRATCH")) {
        oprintf("ERR flash xipcheck YES-SCRATCH - rewrites the scratch block 0x%06x 5 times (4 test patterns, then its original content) - nothing done", SCRATCH_OFF);
        return -1;
    }
    if (flash_gate()) return -1;
    if (scratch_in_use()) { oprintf("ERR the installed firmware-main %s uses the scratch block 0x%06x - nothing written", fwm_version, SCRATCH_OFF); return -1; }
    log_printf("xipcheck: scratch block 0x%06x (svc/xipchk.c)", SCRATCH_OFF);
    op_inhibit++; led_busy(1);
    r = xc_run(&e);
    led_busy(0); if (op_inhibit > 0) op_inhibit--;
    if (r) { oprintf("ERR xipcheck %s", r == -2 ? "could NOT restore the scratch block" : "failed (see above)"); return -1; }
    oprintf("OK xipcheck done");
    return 0;
}

/* before the first write of a session */
int selftest_auto(void)
{
    static int failed;
    if (selftest_passed) return 0;
    if (failed) { oprintf("ERR the flash self-test failed earlier in this session: writes refused"); return -1; }
    if (scratch_in_use()) { log_printf("selftest: not run - the scratch block 0x%06x belongs to the installed firmware-main", SCRATCH_OFF); return 0; }
    if (flash_selftest(1)) { failed = 1; return -1; }
    return 0;
}

/* ---------------- commands ---------------- */
static int c_info(int argc, char **argv)
{
    struct att a;
    (void)argc; (void)argv;
    fwm_check(0); att_read(&a);
    oprintf("%s build %s", BL_VERSION_STR, __TIME__);
    oprintf("started by: %s", bl_started ? (const char *)(boot_arg[1] + 0x20u) : "not by the bootloader start code (loaded directly)");
    oprintf("firmware-main: %s (%s)", fwm_state_text(), fwm_why);
    if (a.usable) oprintf("boot attempts: %u counted, %u unconfirmed in a row (limit %u)", a.n, a.streak, FWM_MAX_UNCONFIRMED);
    else oprintf("boot attempts: state block not in the expected form - not counted");
    oprintf("flash id %06x sr %02x, selftest %s", flash_id, flash_sr, selftest_passed ? "passed" : "not run");
    oprintf("sd: %s, %u sectors, log %s", sd_mounted ? "mounted" : (sd_ready ? "card ok, no FAT" : "not ready"), sd_sectors(), log_sd_ok ? "on" : "off");
    if (!sd_ready) oprintf("sd error step %d info %08x", sd_err_step, sd_err_info);
    oprintf("recovery.dat: %s", recovery_kind_text(recovery_kind()));
    oprintf("usb console %s, faults recovered %d, uptime %u ms, LED code %d, idle limit %u min", con_connected() ? "connected" : "not connected", panic_count, ms_now(), led_cur_code, idle_limit_min);
    oprintf("raw-write policy: XIP window %s, SPIBSC/RIIC/SCIF3/ports %s without the session token",
            addr_write_allowed(0x18000000u, 4, 1) ? "WRITABLE(!)" : "refused", addr_write_allowed(0x3FEFA000u, 4, 0) || sec_token_ok("") ? "WRITABLE(!)" : "refused");
    oprintf("OK");
    return 0;
}
static int c_log(int argc, char **argv) { (void)argc; (void)argv; log_dump(); oprintf("OK"); return 0; }
static int c_token(int argc, char **argv)
{
    (void)argc; (void)argv;
    oprintf("session token %08x  (unlocks raw writes to SPIBSC/RIIC/SCIF3/USB0/ports/CPG/RSPI and the image RAM;", session_token);
    oprintf("flash XIP window writes stay refused; a wrong poke there can damage calibration or the radio)");
    oprintf("OK");
    return 0;
}

static int c_sd(int argc, char **argv)
{
    static DIR dir; static FILINFO fi;
    uint8_t dig[32], want[32]; char hex[65]; uint32_t size;
    if (argc < 2) { oprintf("ERR sd ls|del|sha256|get|put"); return -1; }
    if (need_sd()) return -1;
    if (streq(argv[1], "ls")) {
        if (f_opendir(&dir, argc > 2 ? fixpath(argv[2]) : "/") != FR_OK) { oprintf("ERR opendir"); return -1; }
        while (f_readdir(&dir, &fi) == FR_OK && fi.fname[0])
            oprintf("%10u %s%s", (uint32_t)fi.fsize, fi.fname, (fi.fattrib & AM_DIR) ? "/" : "");
        f_closedir(&dir); oprintf("OK"); return 0;
    }
    if (argc < 3) { oprintf("ERR path missing"); return -1; }
    fixpath(argv[2]);
    if (streq(argv[1], "del")) { if (f_unlink(argv[2]) != FR_OK) { oprintf("ERR unlink"); return -1; } oprintf("OK"); return 0; }
    if (streq(argv[1], "sha256")) {
        if (file_sha256(argv[2], dig, &size)) { oprintf("ERR cannot read %s", argv[2]); return -1; }
        bin2hex(dig, 32, hex); oprintf("OK %s %u", hex, size); return 0;
    }
    if (from_file) { oprintf("ERR sd %s works on the console only", argv[1]); return -1; }
    if (streq(argv[1], "get")) {
        int r;
        if (f_open(&fil, argv[2], FA_READ) != FR_OK) { oprintf("ERR cannot open %s", argv[2]); return -1; }
        r = send_stream((uint32_t)f_size(&fil), rd_file, 0);
        f_close(&fil); return r;
    }
    if (streq(argv[1], "put") && argc == 5) {
        int r;
        if (parse_u32(argv[3], &size) || hex2bin(argv[4], want, 32)) { oprintf("ERR sd put <path> <size> <sha256>"); return -1; }
        if (f_open(&fil, argv[2], FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { oprintf("ERR cannot create %s", argv[2]); return -1; }
        r = recv_stream(size, wr_file, 0, dig);
        if (f_close(&fil) != FR_OK) r = -2;
        if (r || memcmp(dig, want, 32)) { f_unlink(argv[2]); oprintf("ERR transfer failed (%d), file removed", r); return -1; }
        oprintf("OK %u bytes, sha256 verified", size); return 0;
    }
    oprintf("ERR sd ls|del|sha256|get|put"); return -1;
}


static int c_flash(int argc, char **argv)
{
    uint8_t dig[32]; char hex[65]; uint32_t off, len; int rg;
    if (argc < 2) { oprintf("ERR flash id|regions|selftest|xipcheck|sha256|read|erase"); return -1; }
    if (streq(argv[1], "selftest") || streq(argv[1], "id") || streq(argv[1], "regions")) {
        if (argc != 2) { oprintf("ERR unknown argument '%s' - nothing done", argv[2]); return -1; }
    }
    if (streq(argv[1], "selftest")) return flash_selftest(0);
    if (streq(argv[1], "xipcheck")) return flash_xipcheck(argc, argv);
    if (streq(argv[1], "id")) {
        int r = fl_probe(&flash_id, &flash_sr);
        oprintf("%s id %06x sr %02x%s", r ? "ERR" : "OK", flash_id, flash_sr, flash_id == 0x9D6018u ? " (IS25LP128)" : " (UNEXPECTED)");
        return r;
    }
    if (streq(argv[1], "regions")) {
        oprintf("bootloader 0x000000 +0x100000  written only by blupdate / restoreicom (state block 0x0f0000: boot-attempt bits)");
        oprintf("main       0x100000 +0xf00000  firmware-main: fwinstall, flash erase main YES-MAIN-ERASE");
        oprintf("scratch    0xff0000 +0x010000  flash selftest (last block of main; skipped when firmware-main uses it)");
        oprintf("all        0x000000 +0x1000000 read only (dump all <file>)");
        oprintf("OK"); return 0;
    }
    if (streq(argv[1], "sha256") || streq(argv[1], "read")) {
        if (argc == 3 && (rg = region_find(argv[2])) >= 0) { off = regions[rg].off; len = regions[rg].len; }
        else if (argc == 4 && !parse_u32(argv[2], &off) && !parse_u32(argv[3], &len) && off < FLASH_SIZE && len <= FLASH_SIZE - off) { }
        else { oprintf("ERR flash %s <region> | <off> <len>", argv[1]); return -1; }
        if (argv[1][0] == 's') { fl_sha256(off, len, dig); bin2hex(dig, 32, hex); oprintf("OK %s 0x%06x+0x%x", hex, off, len); return 0; }
        if (from_file) { oprintf("ERR console only (use dump)"); return -1; }
        return send_stream(len, rd_flash, &off);
    }
    if (streq(argv[1], "erase")) {
        uint32_t nw; int r;
        if (argc < 3 || (rg = region_find(argv[2])) < 0) { oprintf("ERR unknown region"); return -1; }
        if (argc > 4) { oprintf("ERR unknown argument '%s' - nothing done (flash erase main YES-MAIN-ERASE)", argv[4]); return -1; }
        if (rg != RG_MAIN) { oprintf("ERR only `flash erase main YES-MAIN-ERASE` exists (the bootloader region is written by blupdate / restoreicom only) - nothing done"); return -1; }
        if (argc != 4 || !streq(argv[3], "YES-MAIN-ERASE")) { oprintf("ERR erasing firmware-main needs the confirm token YES-MAIN-ERASE - nothing done"); return -1; }
        if (flash_gate() || selftest_auto()) return -1;
        log_printf("flash: erasing firmware-main 0x%06x-0x%06x", FWM_OFF, FLASH_SIZE - 1);
        led_busy(1); r = fl_write(FWM_OFF, FWM_REGION_LEN, fl_ff_reader, 0, FL_HDR_LAST, &nw, 0); led_busy(0);
        fwm_check(0);
        if (r) { oprintf("ERR %s", fl_err); return -1; }
        oprintf("OK firmware-main erased (%u blocks)", nw); return 0;
    }
    oprintf("ERR flash id|regions|selftest|xipcheck|sha256|read|erase"); return -1;
}

static int c_dump(int argc, char **argv)                /* dump <region> <file> */
{
    int rg; UINT bw; uint8_t dig[32]; char hex[65];
    if (argc != 3 || (rg = region_find(argv[1])) < 0) { oprintf("ERR dump bootloader|main|scratch|all <file>"); return -1; }
    if (need_sd()) return -1;
    if (f_open(&fil, fixpath(argv[2]), FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { oprintf("ERR cannot create %s", argv[2]); return -1; }
    led_busy(1);
    for (uint32_t o = 0; o < regions[rg].len; o += 0x10000) {
        memcpy(blkbuf, (const void *)(XIP_BASE + regions[rg].off + o), 0x10000);
        if (f_write(&fil, blkbuf, 0x10000, &bw) != FR_OK || bw != 0x10000) { f_close(&fil); led_busy(0); oprintf("ERR write error (card full?)"); return -1; }
        bg_poll();
    }
    led_busy(0);
    if (f_close(&fil) != FR_OK) { oprintf("ERR close"); return -1; }
    fl_sha256(regions[rg].off, regions[rg].len, dig); bin2hex(dig, 32, hex);
    oprintf("OK %s -> %s sha256 %s", regions[rg].name, argv[2], hex);
    return 0;
}

static void do_reset(void)
{
    if (from_file) { pending_reset = 1; oprintf("OK reset after the command file"); return; }
    oprintf("OK resetting"); log_printf("reset requested");
    delay_ms(100); bg_poll();
    plat_reset();
}
static int c_reset(int argc, char **argv) { if (argc != 1) { oprintf("ERR unknown argument '%s' - nothing done", argv[1]); return -1; } do_reset(); return 0; }

/* boot [force]: hand over to firmware-main now */
static int c_boot(int argc, char **argv)
{
    int force = argc == 2 && streq(argv[1], "force");
    if (argc > 2 || (argc == 2 && !force)) { oprintf("ERR boot [force] - nothing done"); return -1; }
    if (from_file) {                                    /* started when the command file has been retired */
        struct att a;
        if (fwm_check(0) != FWM_OK) { oprintf("ERR firmware-main %s (%s) - not started", fwm_state_text(), fwm_why); return -1; }
        att_read(&a);
        if (a.usable && a.streak >= FWM_MAX_UNCONFIRMED && !force) { oprintf("ERR firmware-main was started %u times without confirming (`boot force` tries again)", a.streak); return -1; }
        pending_boot = force ? 2 : 1;
        oprintf("OK firmware-main %s starts after the command file", fwm_version);
        return 0;
    }
    return fwm_boot(force);
}

/* fwinstall <file.fwm> [dryrun] */
static int c_fwinstall(int argc, char **argv)
{
    int dry = argc == 3 && streq(argv[2], "dryrun");
    if (argc < 2 || argc > 3 || (argc == 3 && !dry)) { oprintf("ERR fwinstall <file.fwm> [dryrun] - nothing done"); return -1; }
    if (need_sd()) return -1;
    return fwm_install(fixpath(argv[1]), dry);
}

/* fwinfo [verify]: the installed firmware-main */
static int c_fwinfo(int argc, char **argv)
{
    const struct fwm_hdr *h = (const struct fwm_hdr *)(XIP_BASE + FWM_OFF);
    struct att a;
    int deep = argc == 2 && streq(argv[1], "verify");
    if (argc > 2 || (argc == 2 && !deep)) { oprintf("ERR fwinfo [verify]"); return -1; }
    fwm_check(deep); att_read(&a);
    oprintf("firmware-main: %s (%s%s)", fwm_state_text(), fwm_why, deep && fwm_state == FWM_OK ? ", CRC-32 + SHA-256 checked" : "");
    if (fwm_state != FWM_MISSING) oprintf("header: load 0x%08x entry 0x%08x payload %u bytes crc32 %08x", h->load, h->entry, h->len, h->crc);
    if (a.usable) oprintf("boot attempts: %u counted, %u unconfirmed in a row (limit %u)", a.n, a.streak, FWM_MAX_UNCONFIRMED);
    else oprintf("boot attempts: state block not in the expected form - not counted");
    oprintf("OK");
    return 0;
}

/* ---------------- recovery.dat ---------------- */
static const char REC[] = "/recovery.dat", REC_DONE[] = "/recovery.done";
int recovery_kind(void)
{
    static FILINFO fi;
    if (!sd_mounted || fs_timed_out || f_stat(REC, &fi) != FR_OK) return REC_NONE;
    if (fwm_file_is(REC)) return REC_FWM;
    if (icom_file_is(REC)) return REC_ICOM;
    return REC_UNKNOWN;
}
const char *recovery_kind_text(int k)
{
    return k == REC_FWM ? "firmware-main package" : k == REC_ICOM ? "original ICOM firmware file" : k == REC_UNKNOWN ? "present, but neither a firmware-main package nor an ICOM file" : "not on the card";
}
static void recovery_done(void)
{
    f_unlink(REC_DONE);
    if (f_rename(REC, REC_DONE) == FR_OK) log_printf("recovery: \\recovery.dat renamed to \\recovery.done");
    else log_printf("recovery: \\recovery.dat could NOT be renamed - remove it from the card");
}

/* restoreicom <file.dat> dryrun | restoreicom <file.dat> YES-RESTORE-ICOM */
static int c_restoreicom(int argc, char **argv)
{
    int dry = argc == 3 && streq(argv[2], "dryrun"), is_rec;
    if (argc != 3 || (!dry && !streq(argv[2], "YES-RESTORE-ICOM"))) {
        oprintf("ERR restoreicom <file.dat> dryrun | restoreicom <file.dat> YES-RESTORE-ICOM  (the second form REPLACES this bootloader and firmware-main by ICOM's firmware) - nothing done");
        return -1;
    }
    if (need_sd()) return -1;
    fixpath(argv[1]);
    is_rec = (argv[1][0] == '/' ? !strcmp_nocase(argv[1], REC) : !strcmp_nocase(argv[1], REC + 1));
    return icom_restore(argv[1], dry, is_rec ? recovery_done : 0);
}

/* recovery [dryrun | YES-RESTORE-ICOM]: \recovery.dat, whatever it is. An ICOM file needs the token. */
static int c_recovery(int argc, char **argv)
{
    int dry = argc == 2 && streq(argv[1], "dryrun"), yes = argc == 2 && streq(argv[1], "YES-RESTORE-ICOM"), k, r;
    if (argc > 2 || (argc == 2 && !dry && !yes)) { oprintf("ERR recovery [dryrun | YES-RESTORE-ICOM] - nothing done"); return -1; }
    if (need_sd()) return -1;
    k = recovery_kind();
    log_printf("recovery: \\recovery.dat: %s", recovery_kind_text(k));
    if (k == REC_FWM) {
        r = fwm_install(REC, dry);
        if (!r && !dry) recovery_done();
        return r;
    }
    if (k == REC_ICOM) {
        if (!dry && !yes) { oprintf("ERR \\recovery.dat is an ICOM firmware file: it REPLACES this bootloader and firmware-main. Use menu item 3 (Restore ICOM) or `recovery YES-RESTORE-ICOM` - nothing done"); return -1; }
        return icom_restore(REC, dry, recovery_done);
    }
    oprintf("ERR \\recovery.dat: %s - nothing done", recovery_kind_text(k));
    return -1;
}

/* blupdate <file> [YES-BLUPDATE-<crc32 of the file>] */
static int c_blupdate(int argc, char **argv)
{
    if (argc < 2 || argc > 3) { oprintf("ERR blupdate <bootloader-image.bin> [YES-BLUPDATE-<8 hex>] - nothing done"); return -1; }
    if (need_sd()) return -1;
    return bl_update(fixpath(argv[1]), argc == 3 ? argv[2] : 0);
}

/* idle <minutes> | idle off : restart (which starts firmware-main, if it is valid) after that long
 * without console or key activity; default 20 min. Nothing happens while firmware-main cannot be started. */
static int c_idle(int argc, char **argv)
{
    uint32_t v;
    if (argc == 2 && streq(argv[1], "off")) idle_limit_min = 0;
    else if (argc == 2 && !parse_u32(argv[1], &v) && v >= 1 && v <= 1440) idle_limit_min = v;
    else if (argc != 1) { oprintf("ERR idle <minutes 1..1440> | off"); return -1; }
    idle_touch();
    if (idle_limit_min) oprintf("OK idle limit %u min", idle_limit_min); else oprintf("OK idle limit off");
    return 0;
}
/* display | display off | display on [level 1..100]: the screen (LCD + backlight), for this session */
static int c_display(int argc, char **argv)
{
    uint32_t lvl = DISP_LEVEL_DEFAULT;
    if (argc == 2 && streq(argv[1], "off")) disp_off("display off");
    else if ((argc == 2 || argc == 3) && streq(argv[1], "on")) {
        if (argc == 3 && (parse_u32(argv[2], &lvl) || lvl < 1 || lvl > 100)) { oprintf("ERR backlight level 1..100 - nothing done"); return -1; }
        if (disp_on((int)lvl)) { oprintf("ERR display not started - see the log"); return -1; }
        menu_redraw();
        if (sd_mounted && !fs_timed_out) f_unlink("/OPEN705/DISPLAY.TRY");      /* it works: the boot step may try again */
    } else if (argc != 1) { oprintf("ERR display | display off | display on [level 1..100] - nothing done"); return -1; }
    disp_report();
    oprintf("OK");
    return 0;
}
static int c_nonce(int argc, char **argv) { (void)argv; if (argc != 2) { oprintf("ERR nonce <id>"); return -1; } oprintf("OK"); return 0; }
static int c_menu(int argc, char **argv) { return menu_cmd(argc, argv); }
/* `stay-in-the-menu` (written to CMD.TXT by the firmware's and diag's `bootmenu`): keep the bootloader in its menu after the
 * command file, as an ordinary result - not as a failed file (until 0.5 the unknown line failed the file, which kept the
 * menu too, but showed "the last operation failed" / LED code 6). It wins over a `boot` in the same file. */
int cmd_stay;
static int c_stay(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (from_file) { cmd_stay = 1; oprintf("OK the bootloader stays in its menu after this command file"); }
    else oprintf("OK (only in \\OPEN705\\CMD.TXT: keeps the bootloader in its menu; here you are in it already)");
    return 0;
}

static const struct { const char *name, *help; mon_cmd_fn fn; } cmds[] = {
    {"info", "status: bootloader, firmware-main, boot attempts, flash, sd, usb", c_info},
    {"log", "print the boot/operation log", c_log},
    {"menu", "menu | menu <n> | menu next | menu select | menu yes | menu no  (the on-screen menu from the console)", c_menu},
    {"boot", "boot [force]  (start firmware-main now; force = also after 3 unconfirmed starts)", c_boot},
    {"fwinfo", "fwinfo [verify]  (installed firmware-main: header, CRC-32, with verify also SHA-256; boot attempts)", c_fwinfo},
    {"fwinstall", "fwinstall <file.fwm> [dryrun]  (verify the package, then write firmware-main at 0x100000)", c_fwinstall},
    {"recovery", "recovery [dryrun | YES-RESTORE-ICOM]  (install \\recovery.dat: firmware-main package, or ICOM file with the token)", c_recovery},
    {"restoreicom", "restoreicom <icom.dat> dryrun | YES-RESTORE-ICOM  (put ICOM's firmware back; REPLACES bootloader + firmware-main)", c_restoreicom},
    {"blupdate", "blupdate <open705_bootloader.bin> [YES-BLUPDATE-<8 hex>]  (replace this bootloader; without token: verify + print the token)", c_blupdate},
    {"reboot", "restart the radio (watchdog reset)", c_reset},
    {"reset", "same as reboot", c_reset},
    {"token", "show this session's unlock token for dangerous raw writes", c_token},
    {"sd", "sd ls [dir] | del <f> | sha256 <f> | get <f> | put <f> <size> <sha256>", c_sd},
    {"flash", "flash id | regions | selftest | xipcheck YES-SCRATCH | sha256 <rg|off len> | read <rg|off len> | erase main YES-MAIN-ERASE", c_flash},
    {"dump", "dump bootloader|main|scratch|all <file>  (flash -> SD file)", c_dump},
    {"idle", "idle <minutes> | off  (restart into firmware-main when idle in the menu; default 20)", c_idle},
    {"display", "display | display off | display on [level 1..100]  (screen: LCD + backlight)", c_display},
    {"nonce", "nonce <id>  (in CMD.TXT: run this file only once, recorded in LOG.TXT)", c_nonce},
    {"stay-in-the-menu", "stay-in-the-menu  (in CMD.TXT: stay in the menu after the file, e.g. from the firmware's bootmenu)", c_stay},
};

void cmd_register_all(void)
{
    for (unsigned i = 0; i < sizeof cmds / sizeof cmds[0]; i++) mon_register(cmds[i].name, cmds[i].help, cmds[i].fn);
}

/* one command line; sink = SINK_LOG for \OPEN705\CMD.TXT, SINK_LOG | SINK_CON for the menu / key gestures */
int cmd_line(char *line, int sink)
{
    char *argv[8]; int argc = 0, r = -1, old = cur_sink, oldf = from_file;
    for (char *p = line; *p && argc < 8; ) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '#') break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = 0;
    }
    if (!argc) return 0;
    cur_sink = sink; from_file = (sink == SINK_LOG);
    for (unsigned i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        if (streq(argv[0], cmds[i].name)) { r = cmds[i].fn(argc, argv); goto done; }
    oprintf("ERR unknown command %s", argv[0]);
done:
    cur_sink = old; from_file = oldf;
    return r;
}
/* an action of the menu / a POWER-key gesture: the same command, logged and echoed on the console */
int cmd_action(const char *cmd)
{
    char b[96];
    int r;
    snprintf_(b, sizeof b, "%s", cmd);
    log_printf("action: %s", cmd);
    r = cmd_line(b, SINK_LOG | SINK_CON);
    log_printf("action: %s -> %s", cmd, r ? "FAILED" : "ok");
    return r;
}
