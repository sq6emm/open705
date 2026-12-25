/* open705 release installer (main/installer/): one program that brings a radio to a complete open705 release.
 *
 * It is an ordinary firmware-main package for the open bootloader (docs/BOOTLOADER.md): the bootloader installs it
 * at flash 0x100000 like any .fwm, copies it to RAM 0x20100000 and starts it. Two ways get it there:
 *   package A  OPEN705_<ver>.dat      ICOM's own SD firmware update on a stock radio writes our bootloader
 *                                     (0x000000-0x0FFFFF) and this installer (0x100000..) - tools/mkrelease.py
 *   package B  OPEN705_<ver>_UPD.dat  the open bootloader installs it (\recovery.dat, menu item 2, `fwinstall`)
 * Since v0.5 package A carries the STEP-1 installer (this program built with STAGE1=1, bundle = bootloader part + notice): the full
 * installer outgrew ICOM's range 2. It runs steps 1-2 below, then stage1(): package B from the card, checked, handed to the
 * bootloader (docs/RELEASE_PACKAGES.md "Two-step install"). Package B is this program as below (steps 1-7).
 * Then it does, in this order (docs/RELEASE_PACKAGES.md "What the installer does"):
 *   1 checks the bundle (main/installer/policy.c pkg_check: header CRC, every part inside the bundle, CRC-32 + SHA-256 of every
 *     part; firmware-main / sub-CPU parts stored compressed (PKG_T_LZSS, or deflate PKG_T_DEFL since 20261218) are decoded into the free RAM after
 *     the image; then the .fwm header, the bootloader image as `blupdate` checks it, the sub-CPU image as subprog
 *     checks it) - nothing is written before all of it passed;
 *   2 checks the model (ICOM model key of the bootloader in flash = the package's), the running bootloader against
 *     the package minimum, and decides about the bootloader (policy.c bl_decide): identical = not written; different
 *     = written ONLY if the package carries PKG_F_BL_UPDATE (off in normal releases) AND the card holds
 *     \OPEN705\ALLOW_BL.TXT with exactly the package's bootloader build id AND the full build ids differ; any other
 *     difference refuses the whole install here, before anything is written;
 *   3 puts a copy of itself on the card as \recovery.dat (so that a power cut in step 6 heals itself);
 *   4 sub-CPU: installs the open sub-CPU firmware through the stock updater path (main/drivers/subprog.c, open stub) unless
 *     the same image already runs. Sub-CPU safety (policy.c sub_decide, docs/REGIONS.md): an application that Restore ICOM
 *     cannot put back (anything but ours and ICOM's E 1.20 on an E radio - e.g. every J radio) is replaced only when the card
 *     holds a verified copy of it (\OPEN705\BACKUP\SUB_<identity>_<CRC-32>.BIN, recorded in SUB_ACTIVE.TXT first), or - J only -
 *     the owner's written consent to lose it for good (NO_BACKUP.TXT, policy.h sub_consent_check; docs/REGIONS.md section 7); the boot
 *     block must be a known one (E, or the backup's own), else nothing is programmed and the backup goes back at once;
 *   R restore mode instead of 3-7 (\OPEN705\RESTORE_SUB.TXT = RESTORE-SUB-CPU): the recorded backup back into the sub-CPU,
 *     firmware-main invalidated, bootloader menu for Restore ICOM (the J way back to stock, docs/INSTALL_FROM_ICOM.md);
 *   5 bootloader (only when step 2 allowed it): keeps a RAM copy of the old region, rewrites 0x000000-0x0FFFFF (body
 *     first, block 0 last, as `blupdate`), ALLOW_BL.TXT deleted afterwards;
 *   6 firmware-main: writes the product .fwm over this installer (header block erased first, written last);
 *   7 confirm() of this start, \recovery.dat retired, reset -> the bootloader starts the product.
 * Any failure before a write: the reason on the screen and in \OPEN705\INSTALL.TXT, then the bootloader menu
 * (\OPEN705\CMD.TXT = an unknown line, as the product's `bootmenu`). A failed bootloader write is never followed by
 * a reset while the region is incomplete: the installer retries every 10 s for as long as the power stays on
 * (POWER short = retry now); POWER held 3 s writes the saved OLD bootloader back instead and, once that is complete
 * in flash, hands back to the bootloader menu (policy.c bl_write_loop). A CPU fault during the write enters the same
 * loop and restarts only after one image is complete.
 *
 * Copyright (C) 2026 open705 authors. This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 3 as published by the Free Software Foundation.
 * It is distributed WITHOUT ANY WARRANTY. See the NOTICE part of the package and https://www.gnu.org/licenses/. */
#include "svc.h"
#include "fatfs/ff.h"
#include "fsg.h"
#include "lcd.h"
#include "subcpu.h"
#include "sub_diag.h"
#include "subprog.h"
#include "subprog_stub_blob.h"
#include "pkg.h"
#include "policy.h"

#ifndef INST_VERSION
#define INST_VERSION "unversioned"
#endif
#ifdef INST_STAGE1                  /* the step-1 installer (two-step install) uses only the bootloader part of the bundle */
#define FULL_ONLY __attribute__((unused))
#else
#define FULL_ONLY
#endif
#ifndef INST_BUILD_ID
#define INST_BUILD_ID "unknown"
#endif

const char inst_notice[] =
    "open705 installer " INST_VERSION " (" INST_BUILD_ID "). Copyright (C) 2026 open705 authors. "
    "Free software under the GNU General Public License version 3; NO WARRANTY. Contains no ICOM code. It uses RE-derived "
    "data tables and the header format of ICOM's SD update file (docs/RELEASE_PACKAGES.md).";

extern const uint8_t __bundle_start[], __image_end[];
#define P ((const struct pkg_hdr *)__bundle_start)
#define BLIMG  ((uint8_t *)0x20700000u)       /* the bootloader region image (1 MiB) */
#define BLBODY ((uint8_t *)0x20800000u)       /* its body, decompressed (<= 1 MiB); the scratch of steps 1, 3 and 4 */
/* the bootloader region as it was in flash before step 5 (1 MiB). Since 20261225 it shares the 1 MiB of BLBODY (whose content no step
 * needs after step 4) so that the image may take 6 MiB (link.ld): the bundle carries the 4.9 MB deflated firmware-main. */
#define BLOLD  BLBODY
#define XIP ((const uint8_t *)XIP_BASE)

uint32_t boot_r1;
static FATFS fs;
int sd_mounted;
static int lcd_ok, busy_led, bl_writing, bl_changed;
static uint32_t led_t;
static char ident[13];
static uint8_t rep[SUB_REPLY];

/* ------------------------------------------------------------------ log: RAM ring + \OPEN705\INSTALL.TXT */
#define RING 0x8000u
char ring[RING];
uint32_t ring_w, ring_n;
static FIL logf;
static int log_sd, in_log;

static void ring_put(const char *s, int n)
{
    for (int i = 0; i < n; i++) { ring[ring_w] = s[i]; ring_w = (ring_w + 1) & (RING - 1); if (ring_n < RING) ring_n++; }
}
int log_printf(const char *fmt, ...)
{
    char b[220]; va_list ap; int n, h; UINT bw;
    h = snprintf_(b, 16, "[%7u] ", ms_now());
    va_start(ap, fmt); n = vsnprintf_(b + h, (int)sizeof b - h - 2, fmt, ap); va_end(ap);
    n += h;
    if (n > (int)sizeof b - 3) n = (int)sizeof b - 3;
    b[n++] = '\r'; b[n++] = '\n';
    ring_put(b, n);
    if (log_sd && !in_log) {                    /* (a log line from inside a FatFs call would re-enter FatFs) */
        in_log = 1;
        if (f_write(&logf, b, (UINT)n, &bw) != FR_OK || f_sync(&logf) != FR_OK) log_sd = 0;
        in_log = 0;
    }
    return n;
}
void dprintf(const char *fmt, ...) { char b[180]; va_list ap; va_start(ap, fmt); vsnprintf_(b, (int)sizeof b, fmt, ap); va_end(ap); log_printf("%s", b); }

/* ------------------------------------------------------------------ screen (LCD + backlight through the sub-CPU) */
static int row = 3;
static void scr(uint16_t col, const char *fmt, ...)
{
    char b[200]; va_list ap;
    va_start(ap, fmt); vsnprintf_(b, (int)sizeof b, fmt, ap); va_end(ap);
    log_printf("screen: %s", b);
    if (!lcd_ok) return;
    for (char *t = b; ; t += LCD_COLS) {                 /* long lines wrap onto the next rows */
        char seg[LCD_COLS + 1];
        int n = (int)strlen(t);
        if (row >= LCD_ROWS - 1) { lcd_rect(0, 3 * 16, LCD_W, (LCD_ROWS - 4) * 16, C_BLACK); row = 3; }
        memcpy(seg, t, n > LCD_COLS ? LCD_COLS : n); seg[n > LCD_COLS ? LCD_COLS : n] = 0;
        lcd_printf(0, row++, col, C_BLACK, "%s", seg);
        if (n <= LCD_COLS) break;
    }
}
static void scr_status(uint16_t col, const char *s)
{
    if (lcd_ok) lcd_printf(0, LCD_ROWS - 1, C_BLACK, col, "%s", s);
}
static void backlight(void)
{
    if (!lcd_ok) return;
    sub_open();
    if (sub_wake() == SUB_OK) sub_backlight(60);
}
static void screen_on(void)
{
    lcd_power(1);
    delay_ms(20);
    if (lcd_start()) { log_printf("screen: LCD start failed - continuing without the screen"); lcd_power(0); return; }
    lcd_ok = 1;
    lcd_fill(C_BLACK);
    { char v[33]; memcpy(v, P->version, 32); v[32] = 0; lcd_printf(0, 0, C_BLACK, C_CYAN, "open705 installer %s", v); }
    lcd_printf(0, 1, C_GREY, C_BLACK, "GPL-3 free software, no ICOM code");
    scr_status(C_YELLOW, "DO NOT SWITCH OFF - installing");
    backlight();
}

/* ------------------------------------------------------------------ platform: time, LED, reset (main/firmware/rtcore/plat.c) */
uint32_t ccnt_state[3];
static int timebase_init(void)
{
    uint32_t a, n = 0;
    REG8(0xFCFE0428u) = REG8(0xFCFE0428u) & (uint8_t)~0x01u; (void)REG8(0xFCFE0428u);
    REG8(0xFCFEC418u) = 1; REG8(0xFCFEC420u) = 2; REG8(0xFCFEC414u) = 1;
    a = REG32(0xFCFEC404u);
    while (REG32(0xFCFEC404u) == a && n < 200000u) n++;
    ccnt_state[0] = REG32(0xFCFEC404u); ccnt_state[1] = 0; ccnt_state[2] = n >= 200000u;
    return (int)ccnt_state[2];
}
static uint32_t last_cyc, frac_cyc, ms_acc;
uint32_t ms_now(void)
{
    uint32_t c = ccnt_read(), d = c - last_cyc;
    last_cyc = c; frac_cyc += d % (CPU_HZ / 1000u); ms_acc += d / (CPU_HZ / 1000u);
    if (frac_cyc >= CPU_HZ / 1000u) { frac_cyc -= CPU_HZ / 1000u; ms_acc++; }
    return ms_acc;
}
void wdt_feed(void) { }                     /* the installer never starts the watchdog: no reset in the middle of a write */
void delay_us(uint32_t us)
{
    while (us) {
        uint32_t part = us > 5000u ? 5000u : us, start = ccnt_read(), need = part * (CPU_HZ / 1000000u), cap = part * 64u + 64u;
        while (ccnt_read() - start < need && cap--) { }
        us -= part;
    }
}
void delay_ms(uint32_t ms)
{
    uint32_t t0 = ms_now(), cap = ms * 20000u + 1000u;
    while (ms_now() - t0 < ms && cap--) { if (!(cap & 0xFF)) bg_poll(); }
}
void led_set(int on)
{
    uint16_t v = REG16(GPIO_P(LED_PORT));
    REG16(GPIO_P(LED_PORT)) = on ? (v | LED_BIT) : (v & (uint16_t)~LED_BIT);
}
void led_init(void)
{
    led_set(1);
    REG16(GPIO_PM(LED_PORT)) = REG16(GPIO_PM(LED_PORT)) & (uint16_t)~LED_BIT;
    REG16(GPIO_PIBC(PWRK_PORT)) = REG16(GPIO_PIBC(PWRK_PORT)) | PWRK_BIT;
}
int pwrk_pressed(void) { return (REG16(GPIO_PPR(PWRK_PORT)) & PWRK_BIT) == 0; }
int key_tick(void) { bg_poll(); return 0; }     /* main/bootloader/core/flash.c: called from its long waits */
void bg_poll(void)                          /* LED 5 Hz while working (the bootloader's "keep the power on" pattern) */
{
    uint32_t t = ms_now();
    if (busy_led && t - led_t >= 100u) { led_t = t; led_set(!(REG16(GPIO_P(LED_PORT)) & LED_BIT)); }
}
void plat_reset(void)                       /* watchdog reset, the order proven on the radio (main/firmware/rtcore/plat.c) */
{
    delay_ms(50);
    (void)REG8(WDT_WRCSR);
    REG16(WDT_WRCSR) = 0xA500; REG16(WDT_WRCSR) = 0x5A5F; REG16(WDT_WTCNT) = 0x5A00; REG16(WDT_WTCSR) = 0xA578;
    for (volatile uint32_t i = 0; i < 20000000u; i++) { }
    REG16(WDT_WRCSR) = 0x5A5F; REG16(WDT_WTCNT) = 0x5AFE; REG16(WDT_WTCSR) = 0xA55F; REG16(WDT_WTCSR) = 0xA57F;
    for (;;) { }
}

/* ------------------------------------------------------------------ faults */
struct regs exc_regs;
static const char *volatile step = "entry";
const char *exc_name(int kind)
{
    static const char *const n[] = { "?", "undefined instruction", "svc", "prefetch abort", "data abort", "reserved", "irq", "fiq" };
    return (kind >= 1 && kind <= 7) ? n[kind] : n[0];
}
static void bl_rescue(const char *why) __attribute__((noreturn));
void fault_c(struct regs *r, int kind)
{
    fl_force_xip();
    in_log = 1;                             /* never into FatFs from here: the fault may have hit inside a FatFs call */
    log_printf("FAULT %s pc=%08x lr=%08x in step %s", exc_name(kind), r->pc, r->lr, step);
    if (bl_writing) bl_rescue("CPU fault while the bootloader was written");
    scr(C_RED, "FAULT in %s - restarting", step);
    plat_reset();                           /* unconfirmed start: after 3 the bootloader shows its menu */
}

/* ------------------------------------------------------------------ the bootloader's service block / confirm() */
struct svblock { char magic[8]; uint32_t version, attempt, streak, confirm, bl_version; char text[32]; uint32_t crc; };
static uint32_t confirm_fn, run_bl_version;
static char run_bl_text[33];
static void svblock_read(void)
{
    const struct svblock *b = (const struct svblock *)boot_r1;
    if (boot_r1 != BLSVC_ADDR || memcmp(b->magic, "O705BLSV", 8) || b->version != 1 || crc32_upd(0, b, 60) != b->crc ||
        b->confirm < 0x20004000u || b->confirm > 0x20004FFCu || (b->confirm & 3)) {
        log_printf("boot: no valid service block at r1 = %08x (not started by the open bootloader?)", boot_r1);
        return;
    }
    for (int i = 0; i < 32; i++) run_bl_text[i] = (b->text[i] >= 0x20 && b->text[i] < 0x7F) ? b->text[i] : 0;
    run_bl_version = b->bl_version; confirm_fn = b->confirm;
    log_printf("boot: started by %s (%x), attempt %u, %u unconfirmed before", run_bl_text, b->bl_version, b->attempt, b->streak);
}
static void confirm_now(void)
{
    int r;
    if (!confirm_fn) return;
    if (bl_changed) { log_printf("boot: bootloader was replaced in this run: confirm() of the old one not called"); return; }
    r = ((int (*)(void))confirm_fn)();
    log_printf("boot: confirm() = %d", r);
}

/* ------------------------------------------------------------------ helpers */
static int part_find(uint32_t type)
{
    for (uint32_t i = 0; i < P->nparts && i < PKG_MAXPART; i++) if ((P->part[i].type & ~PKG_T_COMP) == type) return (int)i;
    return -1;
}
static const uint8_t *part_data(int i) { return __bundle_start + P->part[i].off; }
/* the sub-CPU part as installed: in the bundle, or (PKG_T_LZSS / PKG_T_DEFL) decompressed into the free RAM after the image
 * (__image_end .. 0x20700000 = BLIMG; the bootloader copied only the image there). Firmware-main is never decompressed into RAM
 * since 20261225 (6.2 MB): steps 1 and 6 stream it (policy.c pstream_*), only its 256-byte header is kept (fw_hdr). */
#define FREE_END ((uint8_t *)0x20700000u)
static void to_menu(const char *why) __attribute__((noreturn));
static const uint8_t *sub_data;
static uint8_t fw_hdr[256] FULL_ONLY;
static uint32_t fw_len, sub_len FULL_ONLY;
static FULL_ONLY void part_get(int i, const uint8_t **data, uint32_t *len, uint8_t **free_at, const char *what)
{
    const struct pkg_part *q = &P->part[i];
    const char *bad = pkg_part_get(__bundle_start, q, *free_at, *free_at < FREE_END ? (uint32_t)(FREE_END - *free_at) : 0, data, len);
    if (bad) { log_printf("%s part: %s", what, bad); to_menu("a part of the package does not decompress"); }
    if (q->type & PKG_T_COMP) {
        log_printf("%s part: %s %u -> %u bytes (RAM %08x)", what, (q->type & PKG_T_DEFL) ? "deflate" : "LZSS", q->len, *len, (uint32_t)*free_at);
        *free_at += (*len + 15u) & ~15u;
    }
}
static void sha_hex(const uint8_t *d, char *out) { bin2hex(d, 8, out); }     /* first 8 bytes for the log (out: 17 bytes) */
static uint32_t lzss(uint8_t *dst, const uint8_t *src, uint32_t csz, uint32_t osz) { return lzss_dec(dst, osz, src, csz, 0); }   /* policy.c */
static FULL_ONLY int contains(const char *s, const char *t)
{
    for (; *s; s++) { const char *a = s, *b = t; while (*b && *a == *b) { a++; b++; } if (!*b) return 1; }
    return 0;
}
static int ram_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) { memcpy(buf, (const uint8_t *)ctx + off, n); return 0; }

/* ------------------------------------------------------------------ the way out on a failure */
static void to_menu(const char *why) __attribute__((noreturn));
/* what the user can do about it: printed under the reason (which used to scroll away behind such lines), <= 40 characters each */
static char hints[5][LCD_COLS + 1];
static int n_hints;
static void hint(const char *fmt, ...)
{
    va_list ap;
    if (n_hints >= (int)(sizeof hints / sizeof hints[0])) return;
    va_start(ap, fmt); vsnprintf_(hints[n_hints++], (int)sizeof hints[0], fmt, ap); va_end(ap);
}
static void to_menu(const char *why)
{
    static FIL f; UINT bw;
    static const char txt[] = "installer-failed-see-INSTALL.TXT\r\n";   /* unknown line: the bootloader stays in its menu */
    busy_led = 0;
    log_printf("RESULT: FAILED: %s - nothing more written; going to the bootloader menu", why);
    if (lcd_ok) lcd_rect(0, 3 * 16, LCD_W, (LCD_ROWS - 4) * 16, C_BLACK);     /* a fresh page: reason + hints + 2 lines fit without a wrap */
    row = 3;
    scr(C_RED, "FAILED: %s", why);
    for (int i = 0; i < n_hints; i++) scr(C_YELLOW, "%s", hints[i]);
    scr(C_WHITE, "details: \\OPEN705\\INSTALL.TXT");
    scr(C_WHITE, "-> bootloader menu in 20 s");
    scr_status(C_RED, "FAILED - see the card");
    if (sd_mounted) {
        f_mkdir("/OPEN705");
        if (f_open(&f, "/OPEN705/CMD.TXT", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) { f_write(&f, txt, sizeof txt - 1, &bw); f_close(&f); }
    }
    for (uint32_t t0 = ms_now(); ms_now() - t0 < 20000u; ) { led_set((ms_now() / 500u) & 1); }
    if (log_sd) f_close(&logf);
    plat_reset();
}

/* ------------------------------------------------------------------ the bootloader region write (step 5, bl_rescue) */
static int write_region(const uint8_t *img, uint32_t *nw1, uint32_t *nw0)  /* one round: body blocks, then block 0; 0 = flash == img */
{
    uint32_t ns;
    int r = -1;
    if (!memcmp(XIP, img, BL_REGION_LEN)) return 0;                 /* (an earlier "failure" may have been a stale read only) */
    fl_bl_unlock();
    for (int t = 0; t < 5 && r; t++) r = fl_write(0x010000, 0x0F0000, ram_reader, (void *)(img + 0x10000), 0, nw1, &ns);
    if (!r) { r = -1; for (int t = 0; t < 5 && r; t++) r = fl_write(0x000000, 0x010000, ram_reader, (void *)img, 0, nw0, &ns); }
    fl_bl_lock();
    if (!r && memcmp(XIP, img, BL_REGION_LEN)) { r = -1; fl_err = "final compare"; }
    return r;
}
static uint32_t bl_nw1, bl_nw0;
static int op_new(void *ctx, uint32_t round)
{
    (void)ctx;
    int r = write_region(BLIMG, &bl_nw1, &bl_nw0);
    if (r) log_printf("bootloader: round %u: write FAILED: %s", round, fl_err);
    return r;
}
static int op_old(void *ctx)
{
    uint32_t a = 0, b = 0;
    (void)ctx;
    log_printf("bootloader: POWER held - writing the previous bootloader (RAM copy) back");
    scr(C_YELLOW, "  putting the OLD bootloader back");
    int r = write_region(BLOLD, &a, &b);
    log_printf("bootloader: previous bootloader %s (%u + %u blocks)", r ? "NOT complete yet" : "back in flash, compared over 1 MiB", a, b);
    return r;
}
static int op_wait(void *ctx, uint32_t round)       /* 10 s; POWER short = retry now (0), POWER held 3 s = old one back (1) */
{
    (void)ctx;
    busy_led = 0;
    scr(C_RED, "  bootloader write FAILED (round %u)", round);
    scr(C_RED, "  KEEP POWER ON - retry in 10 s");
    scr(C_WHITE, "  POWER short: retry now");
    scr(C_WHITE, "  POWER 3 s: old bootloader back + menu");
    scr_status(C_RED, "BOOTLOADER WRITE - KEEP POWER ON");
    for (uint32_t t0 = ms_now(); ms_now() - t0 < 10000u; ) {
        led_set((ms_now() / 150u) & 1);
        if (pwrk_pressed()) {
            uint32_t p0 = ms_now();
            while (pwrk_pressed() && ms_now() - p0 < 3000u) led_set((ms_now() / 50u) & 1);
            if (ms_now() - p0 >= 3000u) {
                scr(C_YELLOW, "  release POWER");
                while (pwrk_pressed()) led_set(1);
                busy_led = 1;
                return 1;
            }
            if (ms_now() - p0 >= 50u) break;            /* short press: retry now */
        }
    }
    busy_led = 1;
    scr(C_YELLOW, "  writing again - DO NOT SWITCH OFF");
    return 0;
}
static const struct bl_loop bl_ops = { op_new, op_old, op_wait, 0 };

static void bl_rescue(const char *why)      /* a fault during the write: finish one complete image, only then restart */
{
    static int rescuing;
    if (rescuing) {                         /* faulted again inside the rescue: no code can be trusted any more */
        log_printf("RESULT: STOPPED: second fault during the bootloader rescue - KEEP THE POWER ON");
        scr_status(C_RED, "STOPPED - KEEP POWER ON");
        for (;;) led_set((ms_now() / 150u) & 1);
    }
    rescuing = 1;
    sd_mounted = 0; log_sd = 0;             /* (FatFs state unknown after a fault) */
    log_printf("bootloader: %s - writing on until one complete image is in flash", why);
    scr(C_RED, "%s", why);
    if (bl_write_loop(&bl_ops) == 0) {
        log_printf("RESULT: bootloader region = the package's after the fault - restarting (the installer runs again)");
        plat_reset();
    }
    bl_writing = 0;
    to_menu("previous bootloader back after a fault");
}

/* ------------------------------------------------------------------ step 1: the bundle */
struct blhdr { char magic[8]; uint32_t fmt, body_off, body_len, body_crc, load, body_csz; char version[32]; uint32_t hdr_crc; };
static const char *bl_bad(const uint8_t *img)       /* main/bootloader/core/blupd.c image_bad(), the model key compared by the caller */
{
    const struct blhdr *h = (const struct blhdr *)(img + 0x400);
    static const uint8_t ff[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    uint32_t c, have, w[2];
    for (int i = 0; i < 8; i++) if (img[i * 4 + 3] != 0xE5 || img[i * 4 + 2] != 0x9F) return "no vector table";
    if (memcmp(h->magic, "OPEN705B", 8) || crc32_upd(0, h, 0x40) != h->hdr_crc) return "header magic / CRC";
    c = crc32_upd(0, img, 0x444); c = crc32_upd(c, ff, 4); c = crc32_upd(c, img + 0x448, 0x10000 - 0x448);
    memcpy(&have, img + 0x444, 4);
    if (c != have) return "block 0 CRC";
    if (h->fmt != 1 || h->body_off != 0x10000u || h->load != 0x20005000u) return "header fields";
    if (!h->body_len || h->body_len > 0x100000u || !h->body_csz || h->body_csz > STATE_OFF - 0x10008u) return "body size";
    memcpy(w, img + 0x10000, 8);
    if (w[0] != h->body_csz || w[1] != h->body_len) return "csz/osz words";
    if (lzss(BLBODY, img + 0x10008, h->body_csz, h->body_len) != h->body_len) return "body does not decompress";
    if (crc32_upd(0, BLBODY, h->body_len) != h->body_crc) return "body CRC";
    for (uint32_t i = STATE_OFF; i < BL_REGION_LEN; i++) if (img[i] != 0xFF) return "state block not empty";
    for (uint32_t i = 0x4F00; i < 0x4F10; i++) if (img[i] != 0xFF) return "ICOM tag position not empty";
    return 0;
}
static int i_bl = -1, i_fw = -1, i_sub = -1;
static void check_bundle(void)
{
    const struct pkg_hdr *p = P;
    struct pkg_hdr h;
    char s[17];
    const char *bad;
    uint32_t blen = (uint32_t)(__image_end - __bundle_start);
    step = "bundle";
    scr(C_WHITE, "1 checking the package ...");
    if ((bad = pkg_check(__bundle_start, blen))) {          /* bounds of every part inside the bundle, CRC-32 + SHA-256 */
        log_printf("package: %s (bundle %u bytes)", bad, blen);
        for (uint32_t i = 0; blen >= PKG_HDR_LEN && i < PKG_MAXPART; i++) {
            const struct pkg_part *q = &p->part[i];
            char nm[9]; memcpy(nm, q->name, 8); nm[8] = 0;
            for (int k = 0; k < 8; k++) if (nm[k] && (nm[k] < 0x20 || nm[k] > 0x7E)) nm[k] = '.';
            log_printf("part %u '%s' type %u: off %x len %x crc32 %08x", i, nm, q->type, q->off, q->len, q->crc);
        }
        to_menu(bad);
    }
    memcpy(&h, p, sizeof h);
    log_printf("package %s for %s, %u parts, bootloader minimum %x, flags %x, bundle %u bytes", h.version, h.model, h.nparts, h.bl_min, h.flags, blen);
    for (uint32_t i = 0; i < p->nparts; i++) {             /* (pkg_check passed: inside the bundle, CRC + SHA-256 good) */
        const struct pkg_part *q = &p->part[i];
        char nm[9]; memcpy(nm, q->name, 8); nm[8] = 0;
        sha_hex(q->sha, s);
        log_printf("part %s type %u: %u bytes crc32 %08x sha256 %s..: ok", nm, q->type, q->len, q->crc, s);
    }
    i_bl = part_find(PKG_BOOTLOADER); i_fw = part_find(PKG_FWMAIN); i_sub = part_find(PKG_SUBAPP);
#ifdef INST_STAGE1                                          /* step 1 of the two-step install: BOOTLDR (+ NOTICE) only */
    if (i_bl < 0 || !(p->flags & PKG_F_STAGE1)) to_menu("package incomplete (not a step-1 bundle)");
#else
    if (i_bl < 0 || i_fw < 0 || i_sub < 0 || (p->flags & PKG_F_STAGE1)) to_menu("package incomplete");
    /* firmware-main: decoded front to back (no RAM copy, since 20261225): .fwm header, payload CRC-32 + SHA-256, the stream ends
     * exactly (policy.c fwm_stream_check; BLBODY = its 64 KiB read buffer, filled with the bootloader body below) */
    if ((bad = fwm_stream_check(__bundle_start, &P->part[i_fw], fw_hdr, BLBODY, 0x10000u))) {
        log_printf("firmware-main part: %s", bad);
        to_menu("firmware-main part invalid");
    }
    fw_len = ((const struct fwm_hdr *)fw_hdr)->len + 256u;
    log_printf("firmware-main part: %s %u -> %u bytes, checked while decoding (no RAM copy)",
               (P->part[i_fw].type & PKG_T_DEFL) ? "deflate" : (P->part[i_fw].type & PKG_T_LZSS) ? "LZSS" : "stored", P->part[i_fw].len, fw_len);
    /* sub-CPU: decompressed into RAM when stored compressed (PKG_T_LZSS / PKG_T_DEFL) */
    {
        uint8_t *free_at = (uint8_t *)(((uint32_t)__image_end + 15u) & ~15u);
        part_get(i_sub, &sub_data, &sub_len, &free_at, "sub-CPU");
    }
    {
        const struct fwm_hdr *fh = (const struct fwm_hdr *)fw_hdr;
        char v[33]; memcpy(v, fh->version, 32); v[32] = 0;
        log_printf("firmware-main in the package: '%s', %u bytes", v, fh->len);
        if (!contains(v, p->version)) to_menu("firmware-main version differs from the package version");
    }
#endif
    /* bootloader: full 1 MiB image in RAM (part = image without its trailing FF) */
    {
        const struct pkg_part *q = &P->part[i_bl];
        if (q->arg0 != BL_REGION_LEN || q->len > BL_REGION_LEN) to_menu("bootloader part size");
        memset(BLIMG, 0xFF, BL_REGION_LEN);
        if (q->type & PKG_T_COMP) {                     /* since 20261217v01: stored compressed (deflate since 20261218), decoded straight into the 1 MiB image (the rest stays FF) */
            const uint8_t *d; uint32_t n;
            if ((bad = pkg_part_get(__bundle_start, q, BLIMG, BL_REGION_LEN, &d, &n))) { log_printf("bootloader part: %s", bad); to_menu("a part of the package does not decompress"); }
            log_printf("bootloader part: %s %u -> %u bytes", (q->type & PKG_T_DEFL) ? "deflate" : "LZSS", q->len, n);
        } else memcpy(BLIMG, part_data(i_bl), q->len);
        if ((bad = bl_bad(BLIMG))) { log_printf("bootloader part: %s", bad); to_menu("bootloader part invalid"); }
        if (memcmp(BLBODY + 0x40, p->model_key, 16)) to_menu("bootloader part: model key differs from the package");
        char v[33]; memcpy(v, ((const struct blhdr *)(BLIMG + 0x400))->version, 32); v[32] = 0;
        log_printf("bootloader in the package: '%s'", v);
    }
#ifndef INST_STAGE1
    /* sub-CPU application */
    {
        const struct pkg_part *q = &P->part[i_sub];
        struct subprog_job j = { sub_data, q->arg0, sub_len, subprog_stub_blob, (uint16_t)sizeof subprog_stub_blob, SUBPROG_STUB_OPEN, 0, 0, 0, 0, 0 };
        uint32_t w;
        int e = subprog_check_image(&j);
        if (q->arg0 != 0x2000u || sub_len != 0xE000u || e != SUBPROG_OK) { log_printf("sub-CPU part: base %x len %x check %d", q->arg0, sub_len, e); to_menu("sub-CPU part invalid"); }
        memcpy(&w, sub_data + sub_len - 0x10, 4);
        if (w != q->arg1 || subprog_crc32(0, sub_data, sub_len - 0x10) != w) to_menu("sub-CPU part: CRC word");
        log_printf("sub-CPU firmware in the package: %u.%02x, crc %08x", q->ver >> 8, q->ver & 0xFF, w);
    }
#endif
    scr(C_GREEN, "  package ok (%u parts)", p->nparts);
}

/* ------------------------------------------------------------------ step 2: model, flash, versions */
uint32_t flash_id, flash_sr;
static int bl_verdict = BL_E_VERSION;
static void check_radio(void)
{
    uint32_t csz, osz;
    uint8_t head[0x80];
    int blv_pkg, blv_run;
    step = "radio";
    scr(C_WHITE, "2 checking the radio ...");
    if (fl_probe(&flash_id, &flash_sr) || flash_id != 0x9D6018u || (flash_sr & 0x3Cu) || !(flash_sr & 0x40u)) {
        log_printf("flash: id %06x sr %02x", flash_id, flash_sr);
        to_menu("flash not writable (id / status)");
    }
    log_printf("flash: id %06x IS25LP128, sr %02x", flash_id, flash_sr);
    /* 2026-12-16: fl_probe left manual mode without a fresh XIP view; the SPIBSC read cache kept a stale line (radio 2026-12-15:
     * "no open705 bootloader in flash" twice with bootloader 0.3 in flash). Refresh the whole bootloader region before reading it. */
    fl_xip_refresh(0, STATE_OFF);
    /* the model key of the bootloader now in flash (the radio's own, carried since ICOM's updater accepted it) */
    memcpy(&csz, XIP + 0x10000, 4); memcpy(&osz, XIP + 0x10004, 4);
    if (memcmp(XIP + 0x400, "OPEN705B", 8) || csz < 8 || csz > STATE_OFF - 0x10008u || osz < 0x80 || lzss(head, XIP + 0x10008, csz, 0x80) != 0x80)
        to_menu("no open705 bootloader in flash");
    if (memcmp(head + 0x40, P->model_key, 16)) {
        char a[17], b[17];
        for (int i = 0; i < 16; i++) { a[i] = head[0x40 + i] >= 0x20 && head[0x40 + i] < 0x7F ? (char)head[0x40 + i] : '.'; b[i] = P->model_key[i] >= 0x20 && P->model_key[i] < 0x7F ? (char)P->model_key[i] : '.'; }
        a[16] = b[16] = 0;
        log_printf("model key: radio '%s', package '%s'", a, b);
        to_menu("package is for another radio model");
    }
    log_printf("model: %s, key matches the radio", P->model);
    /* bootloader: the running one against the package minimum; write it only with the package flag + token (policy.c) */
    {
        static FIL f; static char tok[65]; UINT br = 0;
        struct bl_facts bf;
        char vrun[33], vpkg[33], idp[BL_ID_MAX + 1];
        memcpy(vrun, XIP + 0x420, 32); vrun[32] = 0;
        memcpy(vpkg, ((const struct blhdr *)(BLIMG + 0x400))->version, 32); vpkg[32] = 0;
        blv_pkg = blver_parse(vpkg, 32);
        blv_run = confirm_fn ? (int)run_bl_version : blver_parse(vrun, 32);
        bf.region_equal = !memcmp(XIP, BLIMG, STATE_OFF);
        bf.run_ver = vrun; bf.pkg_ver = vpkg; bf.blv_run = blv_run; bf.bl_min = P->bl_min; bf.flags = P->flags;
        bf.token = tok; bf.token_len = -1;
        if (!bf.region_equal && sd_mounted && f_open(&f, "/OPEN705/ALLOW_BL.TXT", FA_READ) == FR_OK) {
            if (f_read(&f, tok, sizeof tok - 1, &br) != FR_OK) br = 0;
            f_close(&f);
            bf.token_len = (int)br; tok[br] = 0;
        }
        bl_verdict = bl_decide(&bf);
        if (bl_build_id(vpkg, 32, idp) < 0) { idp[0] = '?'; idp[1] = 0; }
        log_printf("bootloader: in flash '%s' (running %x '%s'), in the package '%s' (%x); package minimum %x, flags %x (bootloader update %s)",
                   vrun, blv_run, run_bl_text, vpkg, blv_pkg, P->bl_min, P->flags, (P->flags & PKG_F_BL_UPDATE) ? "ALLOWED" : "not allowed");
        log_printf("bootloader: region 0x000000-0x0EFFFF %s; \\OPEN705\\ALLOW_BL.TXT %s (%d bytes)", bf.region_equal ? "= the package" : "DIFFERS from the package",
                   bf.token_len < 0 ? "absent" : "present", bf.token_len);
        log_printf("bootloader: decision %d: %s", bl_verdict, bl_decide_text(bl_verdict));
        if (bl_verdict < 0) {
            if (bl_verdict == BL_E_FLAG || bl_verdict == BL_E_NOTOKEN || bl_verdict == BL_E_TOKEN || bl_verdict == BL_E_SAMEID)
                log_printf("bootloader: nothing written. Check on the bootloader console: `flash sha256 0 0xF0000` (docs/RELEASE_PACKAGES.md); package build id %s", idp);
            to_menu(bl_decide_text(bl_verdict));
        }
    }
    scr(C_GREEN, "  %s, flash ok, bootloader %u.%u", P->model, (uint32_t)blv_run >> 16, ((uint32_t)blv_run >> 8) & 0xFF);
}

/* ------------------------------------------------------------------ step 3: \recovery.dat = this installer */
static int rec_created, rec_saved;
static int file_matches(const char *path, const uint8_t *img, uint32_t len)
{
    static FIL f; static uint8_t buf[4096]; UINT br;
    int same = 1;
    if (f_open(&f, path, FA_READ) != FR_OK) return 0;
    if (f_size(&f) != len) { f_close(&f); return 0; }
    for (uint32_t o = 0; o < len && same; o += sizeof buf) {
        uint32_t n = len - o > sizeof buf ? sizeof buf : len - o;
        if (f_read(&f, buf, n, &br) != FR_OK || br != n || memcmp(buf, img + o, n)) same = 0;
        bg_poll();
    }
    f_close(&f);
    return same;
}
static void safety_copy(void)
{
    static FIL f; UINT bw;
    const struct fwm_hdr *h = (const struct fwm_hdr *)(XIP + FWM_OFF);
    uint32_t len = h->len + 256u;
    step = "safety copy";
    scr(C_WHITE, "3 copy for power cuts: \\recovery.dat");
    if (!sd_mounted) { log_printf("safety copy: no SD card - a power cut in step 6 leaves 'firmware-main missing'"); scr(C_YELLOW, "  no SD card - skipped"); return; }
    if (memcmp(h->magic, "O705FWM1", 8) || h->len > FWM_REGION_LEN - 256u || crc32_upd(0, XIP + FWM_OFF + 256, h->len) != h->crc) {
        log_printf("safety copy: firmware-main in flash is not this installer (header / CRC) - skipped");
        scr(C_YELLOW, "  skipped (flash copy not readable)"); return;
    }
    if (file_matches("/recovery.dat", XIP + FWM_OFF, len)) { log_printf("safety copy: \\recovery.dat already holds this installer"); scr(C_GREEN, "  present"); return; }
    if (f_stat("/recovery.dat", 0) == FR_OK) {                  /* someone else's file (e.g. the official ICOM .dat): kept aside */
        f_unlink("/recovery.sav");
        if (f_rename("/recovery.dat", "/recovery.sav") != FR_OK) { log_printf("safety copy: \\recovery.dat cannot be moved aside - skipped"); scr(C_YELLOW, "  skipped (recovery.dat busy)"); return; }
        rec_saved = 1; log_printf("safety copy: the existing \\recovery.dat moved to \\recovery.sav (put back at the end)");
    } else if (f_stat("/recovery.sav", 0) == FR_OK) rec_saved = 1;   /* moved aside by an earlier, interrupted run */
    f_unlink("/recovery.tmp");
    if (f_open(&f, "/recovery.tmp", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { log_printf("safety copy: cannot create the file"); scr(C_YELLOW, "  skipped (card)"); return; }
    for (uint32_t o = 0; o < len; o += 0x8000u) {
        uint32_t n = len - o > 0x8000u ? 0x8000u : len - o;
        memcpy(BLBODY, XIP + FWM_OFF + o, n);                   /* (through RAM: FatFs may use the SD DMA) */
        if (f_write(&f, BLBODY, n, &bw) != FR_OK || bw != n) { f_close(&f); f_unlink("/recovery.tmp"); log_printf("safety copy: write error (card full?)"); scr(C_YELLOW, "  skipped (card full?)"); return; }
        bg_poll();
    }
    if (f_close(&f) != FR_OK || !file_matches("/recovery.tmp", XIP + FWM_OFF, len) || f_rename("/recovery.tmp", "/recovery.dat") != FR_OK) {
        f_unlink("/recovery.tmp"); log_printf("safety copy: verify / rename failed"); scr(C_YELLOW, "  skipped (verify)"); return;
    }
    rec_created = 1;
    log_printf("safety copy: \\recovery.dat written (%u bytes) and read back", len);
    scr(C_GREEN, "  written and verified");
}
static void safety_retire(void)
{
    if (!sd_mounted) return;
    if (rec_created || f_stat("/recovery.tmp", 0) == FR_OK) f_unlink("/recovery.tmp");
    if (f_stat("/recovery.done", 0) == FR_OK) f_unlink("/recovery.dat");
    else f_rename("/recovery.dat", "/recovery.done");
    if (rec_saved && f_rename("/recovery.sav", "/recovery.dat") == FR_OK) log_printf("card: the earlier \\recovery.dat is back in place");
    log_printf("card: \\recovery.dat retired (the bootloader would otherwise not touch it on a valid firmware-main)");
}

/* ------------------------------------------------------------------ step 4: sub-CPU */
static uint32_t sub_crc_now(void)          /* FD 02 of the open sub firmware: CRC of the installed application, 0 = none */
{
    uint8_t d[32], st = 0;
    int r = sub_diag(SD_SELFTEST, 0, 0, d, sizeof d, &st, 1000);
    if (r >= 26 && st == 0 && (d[1] & 4)) return (uint32_t)d[2] << 24 | (uint32_t)d[3] << 16 | (uint32_t)d[4] << 8 | d[5];
    return 0;
}
static int relink(uint32_t ms)
{
    uint32_t t0 = ms_now();
    sub_open();
    sub_fw_open = -1; ident[0] = 0;
    do {
        delay_ms(20);
        if (sub_wake() == SUB_OK && sub_read_ident(rep, ident, 300) == 1) return 1;
    } while (ms_now() - t0 < ms);
    return 0;
}
void subprog_plat_delay_us(uint32_t us) { delay_us(us); bg_poll(); }
uint32_t subprog_plat_ms(void) { return ms_now(); }
void subprog_plat_log(const char *fmt, ...) { char b[160]; va_list ap; va_start(ap, fmt); vsnprintf_(b, (int)sizeof b, fmt, ap); va_end(ap); log_printf("%s", b); }
int diag_tx_frame_ok(const uint8_t *f, int n) { (void)f; (void)n; return 0; }   /* main/drivers/subcpu.c: nothing beyond its allow-list */
void irq_c(void) { }                        /* main/firmware/start.S irq_entry: interrupts stay masked in the installer */
/* ---- the radio's own sub-CPU application on the card (policy.h "sub-CPU safety", docs/REGIONS.md) */
#define SUBBK ((uint8_t *)0x20880000u)      /* the backup image (64 KiB; inside BLBODY, which step 4 does not use) */
static char bk_name[40], bk_ident[SUB_IDENT_LEN + 1];
static uint32_t bk_len, bk_boot_crc;
static int read_file(const char *path, uint8_t *buf, uint32_t max, uint32_t *len)
{
    static FIL f; UINT br;
    int r = -1;
    *len = 0;
    if (f_open(&f, path, FA_READ) != FR_OK) return -1;
    if (f_size(&f) <= max && f_read(&f, buf, (UINT)f_size(&f), &br) == FR_OK && br == f_size(&f)) { *len = br; r = 0; }
    f_close(&f);
    return r;
}
static int backup_load(const char *name)     /* SUBB_OK / SUBB_BAD; fills bk_* */
{
    char path[80]; uint32_t crc; const char *bad;
    if (sub_backup_parse_name(name, bk_ident, &crc)) { log_printf("sub-CPU backup: '%s' is not a backup file name", name); return SUBB_BAD; }
    memcpy(path, SUB_BACKUP_DIR "/", sizeof SUB_BACKUP_DIR); memcpy(path + sizeof SUB_BACKUP_DIR, name, 30);
    if (read_file(path, SUBBK, 0x10000u, &bk_len)) { log_printf("sub-CPU backup: %s cannot be read (or larger than 64 KiB)", path); return SUBB_BAD; }
    if ((bad = sub_backup_check(SUBBK, bk_len, bk_ident, crc, &bk_boot_crc))) { log_printf("sub-CPU backup: %s: %s", path, bad); return SUBB_BAD; }
    memcpy(bk_name, name, 30);
    log_printf("sub-CPU backup: %s verified: %u bytes, CRC-32 %08x = its name, identity %s%s", path, bk_len, crc, bk_ident,
               bk_boot_crc ? "" : " (application only: the radio's boot block must be a known one)");
    if (bk_boot_crc) log_printf("sub-CPU backup: its boot block crc %08x", bk_boot_crc);
    return SUBB_OK;
}
/* ident: the identity the sub-CPU reports; NULL (no identity) = the backup recorded in SUB_ACTIVE.TXT by an earlier run */
static int backup_find(const char *id)
{
    static DIR dir; static FILINFO fno;
    char nm[40], fid[SUB_IDENT_LEN + 1]; uint32_t crc, n = 0, len;
    if (!sd_mounted) { log_printf("sub-CPU backup: no SD card"); return SUBB_NONE; }
    if (!id) {
        static char t[48];
        if (read_file(SUB_ACTIVE_FILE, (uint8_t *)t, sizeof t - 1, &len)) { log_printf("sub-CPU backup: no %s", SUB_ACTIVE_FILE); return SUBB_NONE; }
        while (len && (t[len - 1] == '\r' || t[len - 1] == '\n' || t[len - 1] == ' ')) len--;
        t[len] = 0;
        log_printf("sub-CPU backup: recorded by an earlier run: '%s'", t);
        return backup_load(t);
    }
    if (f_opendir(&dir, SUB_BACKUP_DIR) != FR_OK) { log_printf("sub-CPU backup: no folder %s", SUB_BACKUP_DIR); return SUBB_NONE; }
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
        if (fno.fattrib & AM_DIR) continue;
        if (sub_backup_parse_name(fno.fname, fid, &crc) || memcmp(fid, id, SUB_IDENT_LEN)) continue;
        if (n++ == 0) memcpy(nm, fno.fname, 30);
        log_printf("sub-CPU backup: candidate %s/%s", SUB_BACKUP_DIR, fno.fname);
    }
    f_closedir(&dir);
    if (n == 0) { log_printf("sub-CPU backup: no %s/SUB_%s_<crc32>.BIN on the card", SUB_BACKUP_DIR, id); return SUBB_NONE; }
    if (n > 1) return SUBB_MANY;
    return backup_load(nm);
}
static int record_write(const char *path, const char *text)    /* SUB_ACTIVE.TXT / SUB_LOST.TXT = text, read back; 0 = ok */
{
    static FIL f; UINT bw; uint32_t len, n = (uint32_t)strlen(text); static char t[48];
    f_mkdir(SUB_BACKUP_DIR);
    if (n > sizeof t || f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -1;
    if (f_write(&f, text, n, &bw) != FR_OK || bw != n) { f_close(&f); return -1; }
    if (f_close(&f) != FR_OK) return -1;
    return read_file(path, (uint8_t *)t, sizeof t, &len) || len != n || memcmp(t, text, n) ? -1 : 0;
}
/* ---- installing without a backup (policy.h "installing WITHOUT a backup", docs/REGIONS.md section 7) */
static char lost_ident[SUB_IDENT_LEN + 1];   /* SUB_LOST.TXT: the application an earlier run gave up with the owner's consent */
static int lost_read(void)                   /* 1 = there is such a record */
{
    static char t[SUB_IDENT_LEN + 4]; uint32_t len;
    lost_ident[0] = 0;
    if (!sd_mounted || read_file(SUB_LOST_FILE, (uint8_t *)t, sizeof t, &len) || !len || len > SUB_IDENT_LEN) return 0;
    memcpy(lost_ident, t, len); lost_ident[len] = 0;
    return 1;
}
static int consent_read(const char *id)      /* SUBK_*; id = the reported identity, NULL = none */
{
    static char t[256]; uint32_t len; int k = SUBK_BAD;
    if (!sd_mounted || f_stat(SUB_CONSENT_FILE, 0) != FR_OK) { log_printf("sub-CPU consent: no %s", SUB_CONSENT_FILE); return SUBK_NONE; }
    if (!read_file(SUB_CONSENT_FILE, (uint8_t *)t, sizeof t, &len)) {       /* (else unreadable, or longer than any valid text) */
        k = sub_consent_check(t, (int)len, id);
        /* no identity because an earlier run with this very consent was interrupted after the erase */
        if (!id && k != SUBK_OK && lost_read()) { id = lost_ident; k = sub_consent_check(t, (int)len, id); }
    }
    log_printf("sub-CPU consent: %s %s (for identity %s)", SUB_CONSENT_FILE, k == SUBK_OK ? "holds the exact consent" : "is NOT the exact consent sentence + identity",
               id ? id : SUB_CONSENT_NOID);
    return k;
}
/* the last bytes received over the link: an unknown boot block (the stub sends it for the CRC check) is put on the card */
#define LKTR ((uint8_t *)0x20890000u)        /* ring of SUB_BOOT_TRACE bytes, its linear copy, the boot block (behind SUBBK, inside BLBODY) */
static const struct subprog_hal *lk_hal;
static uint32_t lk_n;
static int lk_rx(uint8_t *b) { int r = lk_hal->rx_byte(b); if (!r) LKTR[lk_n++ % SUB_BOOT_TRACE] = *b; return r; }
static int boot_save(uint32_t crc)           /* -> \OPEN705\BACKUP\SUB_BOOT_<crc>.BIN; 0 = ok */
{
    static FIL f; UINT bw; char path[64];
    uint8_t *lin = LKTR + 0x4000, *boot = LKTR + 0x8000;
    if (lk_n < SUB_BOOT_TRACE) return -1;
    for (uint32_t i = 0; i < SUB_BOOT_TRACE; i++) lin[i] = LKTR[(lk_n + i) % SUB_BOOT_TRACE];
    if (sub_boot_from_trace(lin, SUB_BOOT_TRACE, crc, boot)) return -1;
    snprintf_(path, (int)sizeof path, SUB_BACKUP_DIR "/SUB_BOOT_%08x.BIN", crc);
    if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -1;
    if (f_write(&f, boot, SUB_BOOT_LEN, &bw) != FR_OK || bw != SUB_BOOT_LEN) { f_close(&f); return -1; }
    if (f_close(&f) != FR_OK || !file_matches(path, boot, SUB_BOOT_LEN)) return -1;
    log_printf("sub-CPU: the unknown boot block is on the card: %s (8192 bytes)", path);
    return 0;
}
static uint32_t job_boot_crc;                /* the boot block the last sub_job() read */
static int sub_job(const uint8_t *img, const uint32_t *boots, int nboots, const char *what, int trace)   /* -> SUBPROG_*; 2 attempts */
{
    struct subprog_hal hal = *subprog_rza1_hal();
    struct subprog_job j = { img, 0x2000u, 0xE000u, subprog_stub_blob, (uint16_t)sizeof subprog_stub_blob, SUBPROG_STUB_OPEN, 0, 0, 0,
                             boots, (uint32_t)nboots };
    struct subprog_result res;
    int e = -1;
    for (int attempt = 1; attempt <= 2 && e != SUBPROG_OK && e != SUBPROG_E_BOOTUNKNOWN; attempt++) {
        memset(&res, 0, sizeof res);
        subprog_rza1_open();
        if (trace) { lk_hal = subprog_rza1_hal(); lk_n = 0; hal.rx_byte = lk_rx; }
        e = subprog_run(&hal, &j, &res);
        job_boot_crc = res.boot_crc_before;
        log_printf("sub-CPU: %s, attempt %d: %s: %u blocks programmed, %u verified, boot block crc %08x -> %08x", what, attempt, subprog_strerror(e),
                   res.blocks_programmed, res.blocks_verified, res.boot_crc_before, res.boot_crc_after);
    }
    return e;
}
static const uint8_t *bk_app(void) { return bk_len == 0x10000u ? SUBBK + 0x2000 : SUBBK; }
/* the boot block may have erased the application: every error after the handshake (the stub upload erases it) */
static int sub_erased(int e) { return !(e == SUBPROG_OK || e == SUBPROG_E_ENTER || e == SUBPROG_E_SYNC || e == SUBPROG_E_SYNC55 || e == SUBPROG_E_KEY ||
                                        e == SUBPROG_E_VERSION || e == SUBPROG_E_LENGTH || e == SUBPROG_E_ARG || e == SUBPROG_E_RANGE ||
                                        e == SUBPROG_E_IMAGE || e == SUBPROG_E_STUBSIZE); }
static void sub_put_back(void)
{
    int e;
    log_printf("sub-CPU: writing the radio's original application back from %s/%s", SUB_BACKUP_DIR, bk_name);
    scr(C_YELLOW, "  putting the original sub-CPU firmware back");
    e = sub_job(bk_app(), 0, 0, "original application back", 0);
    if (relink(3000)) log_printf("sub-CPU: after the write-back: identity '%s'", ident);
    log_printf("sub-CPU: original application %s", e == SUBPROG_OK ? "back, every block read back and compared" : "NOT back - run the installer again (the backup stays on the card)");
}

static void do_sub(void)
{
    const struct pkg_part *q = &P->part[i_sub];
    struct sub_facts sf;
    uint32_t c = 0, boots[4];
    int e, d, nb, answered;
    step = "sub-CPU";
    scr(C_WHITE, "4 sub-CPU firmware %u.%02x ...", q->ver >> 8, q->ver & 0xFF);
    answered = relink(1500);
    sf.cls = sub_classify(answered, ident);
    if (sf.cls == SUBC_OPEN) c = sub_crc_now();
    sf.key_e = !memcmp(P->model_key, ICOM_KEY_E, 16); sf.same_crc = sf.cls == SUBC_OPEN && c == q->arg1; sf.backup = SUBB_NONE; sf.consent = SUBK_NONE;
    if (answered) log_printf("sub-CPU: identity '%s' (%s), installed crc %08x, package crc %08x", ident,
                             sf.cls == SUBC_OPEN ? "open705" : sf.cls == SUBC_ICOM_E ? "ICOM E 1.20" : "other firmware", c, q->arg1);
    else log_printf("sub-CPU: no identity (no application running, or no answer)");
    log_printf("sub-CPU: radio family %s (model key of the package and of the bootloader in flash)", sf.key_e ? "E" : "not E (J)");
    if (sf.cls != SUBC_OPEN && !(sf.key_e && (sf.cls == SUBC_ICOM_E || sf.cls == SUBC_NONE))) sf.backup = backup_find(answered ? ident : 0);
    if (!sf.key_e && sf.cls != SUBC_OPEN) {
        if (sf.backup == SUBB_NONE) sf.consent = consent_read(answered ? ident : 0);
        else if (sd_mounted && f_stat(SUB_CONSENT_FILE, 0) == FR_OK) log_printf("sub-CPU consent: %s ignored (it only stands in for a missing backup)", SUB_CONSENT_FILE);
    }
    d = sub_decide(&sf);
    log_printf("sub-CPU: decision %d: %s", d, sub_decide_text(d));
    if (d < 0) {
        if (answered || sf.key_e) log_printf("sub-CPU: nothing was sent to the sub-CPU but the identity request. Restore ICOM with the official file returns the radio to stock");
        else log_printf("sub-CPU: nothing was sent to the sub-CPU but the identity request. If its application is gone, Restore ICOM can NOT bring it back (docs/INSTALL_FROM_ICOM.md)");
        log_printf("sub-CPU: to install open705 put the 64 KiB dump of THIS radio's sub-CPU flash on the card as %s/SUB_<identity>_<CRC-32>.BIN (docs/INSTALL_FROM_ICOM.md)", SUB_BACKUP_DIR);
        if (!sf.key_e) {
            const char *id = answered ? ident : SUB_CONSENT_NOID;
            if (d == SUBD_E_NOBACKUP || d == SUBD_E_CONSENT) {
                log_printf("sub-CPU: or give the original sub-CPU firmware up FOR GOOD (first read docs/INSTALL_FROM_ICOM.md \"Japanese radios\"): the file %s with two lines:", SUB_CONSENT_FILE);
                log_printf("sub-CPU:   %s", SUB_CONSENT_TEXT);
                log_printf("sub-CPU:   %s", id);
            }
            hint("Sub-CPU identity: %s", id);
            if (d == SUBD_E_NOBACKUP || d == SUBD_E_CONSENT) {
                hint("Missing: its dump in \\OPEN705\\BACKUP or");
                hint("%s", d == SUBD_E_CONSENT ? "the EXACT consent in NO_BACKUP.TXT. See" : "your consent in NO_BACKUP.TXT. See");
            }
            hint("INSTALL_FROM_ICOM.md \"Japanese radios\"");
        }
        to_menu(sub_decide_text(d));
    }
    if (d == SUBD_SKIP) { scr(C_GREEN, "  already installed (%s)", ident); return; }
    if (d == SUBD_WRITE_BACKED) {
        if (record_write(SUB_ACTIVE_FILE, bk_name)) to_menu("cannot record the sub-CPU backup name on the card - sub-CPU not touched");
        log_printf("sub-CPU: %s = %s (the way back: docs/INSTALL_FROM_ICOM.md, restore mode)", SUB_ACTIVE_FILE, bk_name);
        scr(C_GREEN, "  original sub-CPU firmware on the card: %s", bk_ident);
    }
    if (d == SUBD_WRITE_CONSENT) {
        const char *id = answered ? ident : lost_read() ? lost_ident : SUB_CONSENT_NOID;
        if (record_write(SUB_LOST_FILE, id)) to_menu("cannot record the consent on the card - sub-CPU not touched");
        log_printf("sub-CPU: CONSENT: the owner accepts that the original sub-CPU firmware '%s' is lost for good; no backup exists (recorded in %s)", id, SUB_LOST_FILE);
        log_printf("sub-CPU: Restore ICOM will bring back ICOM's main firmware only, never this sub-CPU firmware: the radio can not return to stock");
        scr(C_RED, "  NO BACKUP: original sub-CPU firmware");
        scr(C_RED, "  %s will be lost (consent)", id);
    }
    nb = sub_boot_list(d == SUBD_WRITE_BACKED ? bk_boot_crc : 0, boots);
    scr(C_YELLOW, "  installing, about 30 s - keep power on");
    e = sub_job(sub_data, boots, nb, "open705 firmware", d == SUBD_WRITE_CONSENT);
    if (e != SUBPROG_OK) {
        if (d == SUBD_WRITE_BACKED && sub_erased(e)) sub_put_back();
        if (d == SUBD_WRITE_CONSENT && sub_erased(e)) {      /* no backup: the sub-CPU has no (complete) application now */
            log_printf("sub-CPU: it has NO working application now and there is no backup. Do NOT use Restore ICOM in this state: ICOM's J firmware can not");
            log_printf("sub-CPU: program the sub-CPU and the open705 bootloader would be gone. docs/INSTALL_FROM_ICOM.md \"If the sub-CPU was left empty\"");
            if (e == SUBPROG_E_BOOTUNKNOWN && boot_save(job_boot_crc)) log_printf("sub-CPU: the unknown boot block %08x could not be saved on the card", job_boot_crc);
            hint("%s", e == SUBPROG_E_BOOTUNKNOWN ? "THE SUB-CPU IS EMPTY NOW." : "The sub-CPU may be EMPTY now: try again.");
            hint("Do NOT use menu 3 Restore ICOM. See");
            hint("INSTALL_FROM_ICOM.md: \"If the sub-CPU");
            hint("was left empty\"");
        }
        sub_open();
        to_menu(e == SUBPROG_E_BOOTUNKNOWN ? "sub-CPU boot block is not a known one - open705 firmware NOT programmed"
                                           : "sub-CPU update failed (installer retries at the next start)");
    }
    if (!relink(3000) || sub_fw_open != 1 || (c = sub_crc_now()) != q->arg1) {
        log_printf("sub-CPU: after the update: identity '%s', crc %08x", ident, c);
        to_menu("sub-CPU does not report the new firmware");
    }
    backlight();
    log_printf("sub-CPU: open705 firmware running, identity '%s', crc %08x", ident, c);
    scr(C_GREEN, "  installed (%s)", ident);
    if (d == SUBD_WRITE_CONSENT) {                            /* one consent = one radio: the card does not carry it to the next one */
        f_unlink(SUB_CONSENT_USED);
        log_printf("sub-CPU consent: used; %s %s", SUB_CONSENT_FILE, f_rename(SUB_CONSENT_FILE, SUB_CONSENT_USED) == FR_OK ? "renamed to NO_BACKUP.OLD" : "could NOT be renamed - delete it");
    }
}

/* ------------------------------------------------------------------ step 5: bootloader */
static void do_bootloader(void)
{
    char v[33];
    memcpy(v, ((const struct blhdr *)(BLIMG + 0x400))->version, 32); v[32] = 0;
    step = "bootloader";
    scr(C_WHITE, "5 bootloader %s", v + 11);
    if (bl_verdict == BL_SAME && !memcmp(XIP, BLIMG, STATE_OFF)) {
        log_printf("bootloader: flash 0x000000-0x0EFFFF equals the package: not written"); scr(C_GREEN, "  already installed"); return;
    }
    if (bl_verdict != BL_WRITE) to_menu("bootloader: no write permission (internal)");   /* (step 2 refused every other case) */
    memcpy(BLOLD, XIP, BL_REGION_LEN);                       /* the previous region: POWER 3 s on a failure writes it back */
    if (memcmp(BLOLD, XIP, BL_REGION_LEN)) to_menu("bootloader: RAM copy of the old region differs - nothing written");
    log_printf("bootloader: package flag + ALLOW_BL.TXT: writing '%s' over the radio's: 0x010000-0x0FFFFF, then block 0 (one copy: power cut = programmer)", v);
    scr(C_YELLOW, "  writing - DO NOT SWITCH OFF");
    bl_writing = 1; bl_changed = 1;
    if (bl_write_loop(&bl_ops) != 0) {                       /* 1 = the previous bootloader is complete in flash again */
        bl_writing = 0; bl_changed = 0;
        to_menu("bootloader write failed; the previous bootloader was put back");
    }
    bl_writing = 0;
    log_printf("bootloader: written (%u + %u blocks) and compared over 1 MiB", bl_nw1, bl_nw0);
    if (sd_mounted && f_unlink("/OPEN705/ALLOW_BL.TXT") == FR_OK) log_printf("bootloader: \\OPEN705\\ALLOW_BL.TXT used and deleted");
    scr(C_GREEN, "  written and verified");
}

/* ------------------------------------------------------------------ step 6: firmware-main */
/* the firmware-main part decoded on the way (since 20261225: 6.2 MB, no RAM copy). fl_write / fl_compare read the image front to back,
 * 64 KiB at a time (main/bootloader/core/flash.c): offset 0 starts the part again (a retry, the compare pass), any other offset must
 * be where the stream is. */
static int fw_reader(void *ctx, uint32_t off, uint8_t *buf, uint32_t n)
{
    uint32_t osz;
    const char *bad;
    (void)ctx;
    if (off == 0 && (bad = pstream_open(__bundle_start, &P->part[i_fw], &osz))) { log_printf("firmware-main part: %s", bad); return -1; }
    if (off != pstream_pos()) { log_printf("firmware-main part: read at %u, the stream is at %u", off, pstream_pos()); return -1; }
    if ((bad = pstream_read(buf, n))) { log_printf("firmware-main part: %s", bad); return -1; }
    return 0;
}
static void do_fwmain(void)
{
    const struct fwm_hdr *h = (const struct fwm_hdr *)fw_hdr;
    uint32_t len = fw_len, nw = 0, ns = 0, nd = 1;
    const char *bad;
    uint8_t d[32];
    char v[33];
    int r = -1;
    memcpy(v, h->version, 32); v[32] = 0;
    step = "firmware-main";
    scr(C_WHITE, "6 firmware %s", v);
    scr(C_YELLOW, "  writing - keep power on");
    log_printf("firmware-main: writing '%s' (%u bytes, decoded on the way) over this installer: header block erased first, written last", v, len);
    for (int t = 0; t < 3 && r; t++) {
        r = fl_write(FWM_OFF, len, fw_reader, 0, FL_HDR_LAST, &nw, &ns);
        if (!r && (bad = pstream_end())) { log_printf("firmware-main part: %s", bad); r = -1; }
    }
    if (r) { log_printf("firmware-main: write FAILED: %s", fl_err); to_menu("firmware-main write failed (recovery.dat installs again)"); }
    /* verify: every 64 KiB block of the flash against the part decoded once more, the header, the payload SHA-256 */
    r = fl_compare(FWM_OFF, len, fw_reader, 0, &nd);
    if (!r && (bad = pstream_end())) { log_printf("firmware-main part: %s", bad); r = -1; }
    fl_sha256(FWM_OFF + 256, h->len, d);
    if (r || nd || memcmp(XIP + FWM_OFF, fw_hdr, 256) || memcmp(d, h->sha, 32)) {
        log_printf("firmware-main: verify: compare %d, %u blocks differ", r, nd);
        to_menu("firmware-main verify failed");
    }
    log_printf("firmware-main: %u blocks written, %u identical; flash = package (every block compared), SHA-256 verified", nw, ns);
    scr(C_GREEN, "  written and verified");
}

/* ------------------------------------------------------------------ restore mode: the radio's original sub-CPU application back
 * (\OPEN705\RESTORE_SUB.TXT = RESTORE-SUB-CPU; docs/INSTALL_FROM_ICOM.md "Back to stock on a J radio"). Step 1 of 2 on the way back
 * to stock where ICOM's firmware does not restore the sub-CPU itself (J): the backup recorded in SUB_ACTIVE.TXT goes back (open
 * stub: every block read back and compared), then firmware-main is invalidated (its header block erased) so that nothing of
 * open705 but the bootloader starts any more, and the radio restarts into the bootloader menu for step 2, Restore ICOM. */
static int restore_requested(void)
{
    static char t[64]; uint32_t len;
    if (!sd_mounted || read_file(RESTORE_SUB_FILE, (uint8_t *)t, sizeof t, &len)) return 0;
    if (restore_token_ok(t, (int)len)) return 1;
    log_printf("restore: %s present but its content is not RESTORE-SUB-CPU - ignored, normal install", RESTORE_SUB_FILE);
    return 0;
}
static void do_restore_sub(void) __attribute__((noreturn));
static void do_restore_sub(void)
{
    uint32_t boots[4], nw = 0, ns = 0;
    int nb, e, r = -1;
    step = "restore sub-CPU";
    log_printf("restore: %s = RESTORE-SUB-CPU: writing the radio's original sub-CPU application back, then firmware-main invalidated", RESTORE_SUB_FILE);
    scr(C_YELLOW, "R RESTORE MODE: original sub-CPU firmware back");
    if (backup_find(0) != SUBB_OK) {
        if (lost_read()) {
            log_printf("restore: %s: the original sub-CPU firmware '%s' was given up without a backup, it can not be restored", SUB_LOST_FILE, lost_ident);
            log_printf("restore: Restore ICOM (menu 3) brings back ICOM's main firmware only: the radio does NOT return to stock (docs/INSTALL_FROM_ICOM.md)");
            hint("Installed WITHOUT a backup: the original");
            hint("sub-CPU firmware is lost. Restore ICOM =");
            hint("main firmware only, NOT stock. See");
            hint("INSTALL_FROM_ICOM.md \"Japanese radios\"");
        }
        to_menu("restore: no valid sub-CPU backup recorded (\\OPEN705\\BACKUP\\SUB_ACTIVE.TXT) - nothing written");
    }
    if (relink(1500)) log_printf("restore: sub-CPU identity now '%s'", ident);
    if (sub_classify(1, ident) != SUBC_OPEN && !memcmp(ident, bk_ident, SUB_IDENT_LEN)) {
        log_printf("restore: the sub-CPU already reports the backup's identity %s: not written again", bk_ident);
    } else {
        nb = sub_boot_list(bk_boot_crc, boots);
        scr(C_YELLOW, "  writing %s, about 30 s - keep power on", bk_ident);
        e = sub_job(bk_app(), boots, nb, "original application back", 0);
        if (e != SUBPROG_OK) { sub_open(); to_menu("restore: the original sub-CPU application could not be written (run again; the backup stays on the card)"); }
        if (relink(3000)) log_printf("restore: sub-CPU identity after the write-back '%s'%s", ident,
                                     memcmp(ident, bk_ident, SUB_IDENT_LEN) ? " - NOT the backup's (the write itself was verified block by block)" : " = the backup's");
        else log_printf("restore: no identity after the write-back (the write itself was verified block by block)");
    }
    f_unlink(RESTORE_SUB_FILE);
    {   const struct fwm_hdr *h = (const struct fwm_hdr *)(XIP + FWM_OFF);       /* \recovery.dat = this installer: out of the way */
        if (!memcmp(h->magic, "O705FWM1", 8) && h->len <= FWM_REGION_LEN - 256u && file_matches("/recovery.dat", XIP + FWM_OFF, h->len + 256u)) {
            f_unlink("/recovery.done");
            if (f_rename("/recovery.dat", "/recovery.done") == FR_OK) log_printf("restore: \\recovery.dat (this installer) renamed to \\recovery.done");
        } }
    for (int t = 0, r0 = -1; t < 3 && r0; t++) { r0 = fl_write(FWM_OFF, 0x10000, fl_ff_reader, 0, 0, &nw, &ns); r = r0; }
    if (r) { log_printf("restore: firmware-main header block NOT erased: %s", fl_err); to_menu("restore: sub-CPU original back, but firmware-main could not be invalidated - use bootloader menu 3 now"); }
    log_printf("restore: firmware-main header block 0x%06x erased: only the bootloader starts now", FWM_OFF);
    busy_led = 0; led_set(1);
    log_printf("RESULT: OK: original sub-CPU application back. NEXT: put the official ICOM file (705J141.dat / 705J140.dat) on the card as \\recovery.dat,"
               " bootloader menu -> 3 Restore ICOM");
    scr(C_GREEN, "  original sub-CPU firmware back");
    scr(C_WHITE, "NEXT: official ICOM .dat as \\recovery.dat,");
    scr(C_WHITE, "  bootloader menu -> 3 Restore ICOM");
    scr_status(C_GREEN, "SUB-CPU RESTORED - restarting");
    if (log_sd) { f_close(&logf); log_sd = 0; }
    delay_ms(5000);
    plat_reset();
}

/* ------------------------------------------------------------------ entry */
static void sd_up(void)
{
    int r = sd_init();
    if (r) { log_printf("sd: init failed (%d)", r); return; }
    if (f_mount(&fs, "", 1) != FR_OK) { log_printf("sd: FAT mount failed (FAT32 only)"); return; }
    sd_mounted = 1;
    f_mkdir("/OPEN705");
    if (f_open(&logf, "/OPEN705/INSTALL.TXT", FA_WRITE | FA_OPEN_APPEND) == FR_OK) {
        log_sd = 1;
        { UINT bw; const char *m = "\r\n==== open705 installer ====\r\n"; f_write(&logf, m, (UINT)strlen(m), &bw);
          if (ring_n == ring_w) f_write(&logf, ring, ring_w, &bw);         /* the lines logged before the card was up */
          f_sync(&logf); }
    }
    log_printf("sd: card mounted, log \\OPEN705\\INSTALL.TXT %s", log_sd ? "open" : "NOT writable");
}

#ifdef INST_STAGE1
/* ------------------------------------------------------------------ two-step install, step 1 (docs/RELEASE_PACKAGES.md "Two-step install")
 * Package A (ICOM's SD update; range 2 holds at most 0x110000 bytes) carries only the bootloader and this small installer. ICOM's
 * updater writes both, the bootloader starts it. It looks for the full package B on the card - \recovery.dat, else the release file
 * under its own name (OPEN705_<ver>_UPD.dat, J family OPEN705_<ver>_JA_UPD.dat) in the card root or in \IC-705 -, checks it
 * completely (policy.c stage2_check: .fwm header, CRC-32 + SHA-256, bundle, model key, the very bootloader that is in flash), puts it
 * in place as \recovery.dat, erases its own header block (firmware-main "missing") and restarts. The bootloader then installs
 * \recovery.dat by itself (docs/BOOTLOADER.md "Boot flow") and package B's installer does the rest (sub-CPU, product firmware).
 * Nothing is erased before the file passed every check. Without a usable file this installer stays in flash and hands over to the
 * bootloader menu: "2 Install open705" (or the next power-on, which starts this installer again) continues once the file is there. */
#define S2BUF ((uint8_t *)0x20180000u)      /* the step-2 file, STAGE2_MAX bytes, up to BLIMG 0x20700000 (BLIMG / BLBODY hold the checked bootloader part; 0x20600000 until 20261225) */
_Static_assert(0x20180000u + STAGE2_MAX <= 0x20700000u, "S2BUF + STAGE2_MAX must end at BLIMG");
static void vsn(char *o, int n, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vsnprintf_(o, n, fmt, ap); va_end(ap); }
static int s2_load(const char *path, uint32_t *len)    /* 0 = read, -1 = no such file, -2 = too large, -3 = read error */
{
    static FIL f; UINT br;
    uint32_t n;
    *len = 0;
    if (f_open(&f, path, FA_READ) != FR_OK) return -1;
    n = (uint32_t)f_size(&f);
    if (f_size(&f) > STAGE2_MAX) { f_close(&f); *len = n; return -2; }
    for (uint32_t o = 0; o < n; o += 0x8000u) {
        uint32_t k = n - o > 0x8000u ? 0x8000u : n - o;
        if (f_read(&f, S2BUF + o, k, &br) != FR_OK || br != k) { f_close(&f); return -3; }
        bg_poll();
    }
    f_close(&f);
    *len = n;
    return 0;
}
static void stage1(void) __attribute__((noreturn));
static void stage1(void)
{
    static char names[3][64];
    char rel[40];
    struct stage2_info si;
    const char *bad = 0;
    uint32_t len = 0, nw = 0, ns = 0;
    int found = -1, r = -1, ja = memcmp(P->model_key, ICOM_KEY_E, 16) != 0;
    step = "package B";
    if ((uint32_t)__image_end > (uint32_t)S2BUF) to_menu("step-1 installer image overlaps its file buffer (build error)");
    vsn(rel, sizeof rel, "OPEN705_%s%s_UPD.dat", P->version, ja ? "_JA" : "");
    vsn(names[0], sizeof names[0], "/recovery.dat");
    vsn(names[1], sizeof names[1], "/%s", rel);
    vsn(names[2], sizeof names[2], "/IC-705/%s", rel);
    scr(C_WHITE, "3 looking for package B (step 2) on the card ...");
    log_printf("step 1 of 2: this is the step-1 installer of release %s; package B wanted: \\recovery.dat or %s (card root or \\IC-705)", P->version, rel);
    if (!sd_mounted) to_menu("no SD card: copy package B to the card as \\recovery.dat");
    for (int i = 0; i < 3 && found < 0; i++) {
        int e = s2_load(names[i], &len);
        if (e == -1) { log_printf("package B: %s: not on the card", names[i]); continue; }
        if (e == -2) { log_printf("package B: %s: %u bytes, larger than %u: not a package B", names[i], len, STAGE2_MAX); continue; }
        if (e) { log_printf("package B: %s: read error", names[i]); continue; }
        if ((bad = stage2_check(S2BUF, len, P->model_key, &P->part[i_bl], &si))) { log_printf("package B: %s: %u bytes: %s", names[i], len, bad); continue; }
        found = i;
    }
    if (found < 0) {
        log_printf("package B: none usable on the card. NEXT: copy %s from the release to the card ROOT as recovery.dat, then bootloader menu -> 2 Install open705"
                   " (or switch off and on: this step-1 installer looks again)", rel);
        hint("Copy this file from the release:");
        hint("  %s", rel);
        hint("to the card root as recovery.dat, then");
        hint("menu 2 Install, then 1 Start firmware");
        to_menu(bad ? "package B on the card is not usable (see INSTALL.TXT)" : "package B (recovery.dat) not on the card");
    }
    si.version[31] = 0;
    log_printf("package B: %s: %u bytes, '%s', release %s, bundle at +%x: verified (CRC-32, SHA-256, every part, model key, bootloader = flash)",
               names[found], len, si.fwm_version, si.version, si.bundle_off);
    scr(C_GREEN, "  found: release %s", si.version);
    if (found != 0) {                                           /* the release file under its own name: it becomes \recovery.dat */
        if (f_stat("/recovery.dat", 0) == FR_OK) {
            f_unlink("/recovery.sav");
            if (f_rename("/recovery.dat", "/recovery.sav") != FR_OK) to_menu("\\recovery.dat cannot be moved aside - nothing changed");
            log_printf("card: the existing \\recovery.dat (not a package B for this radio) moved to \\recovery.sav");
        }
        if (f_rename(names[found], "/recovery.dat") != FR_OK) to_menu("package B cannot be renamed to \\recovery.dat - nothing changed");
        log_printf("card: %s renamed to \\recovery.dat", names[found]);
    }
    if (!file_matches("/recovery.dat", S2BUF, len)) to_menu("\\recovery.dat does not read back as the checked package B - nothing changed");
    step = "hand-over";
    scr(C_WHITE, "4 handing over to the bootloader ...");
    confirm_now();
    for (int t = 0; t < 3 && r; t++) r = fl_write(FWM_OFF, 0x10000, fl_ff_reader, 0, 0, &nw, &ns);
    if (r) { log_printf("step 1: firmware-main header block NOT erased: %s", fl_err); to_menu("step-1 installer could not hand over - bootloader menu -> 2 Install open705"); }
    log_printf("step 1: firmware-main header block 0x%06x erased: the bootloader installs \\recovery.dat (package B) by itself at the restart", FWM_OFF);
    busy_led = 0; led_set(1);
    log_printf("RESULT: OK: step 1 of 2 done (bootloader + step-1 installer of release %s) - restarting: the bootloader installs package B %s", P->version, si.version);
    scr(C_GREEN, "  step 1 of 2 done - restarting in 3 s");
    scr(C_WHITE, "  the bootloader now installs package B (step 2)");
    scr_status(C_GREEN, "STEP 1 DONE - restarting");
    if (log_sd) { f_close(&logf); log_sd = 0; }
    delay_ms(3000);
    plat_reset();
}
#endif

void fw_entry(uint32_t r0)
{
    (void)r0;
    timebase_init();
    led_init();
    busy_led = 1;
    log_printf("%s", inst_notice);
    svblock_read();
    screen_on();
    sd_up();
    check_bundle();
    check_radio();
#ifdef INST_STAGE1
    stage1();
#endif
    if (restore_requested()) do_restore_sub();
    safety_copy();
    do_sub();
    do_bootloader();
    do_fwmain();
    step = "finish";
    confirm_now();
    safety_retire();
    busy_led = 0; led_set(1);
    log_printf("RESULT: OK: release %s installed - restarting into the bootloader -> firmware-main", P->version);
    scr(C_GREEN, "7 done - restarting in 3 s");
    scr_status(C_GREEN, "INSTALLED - restarting");
    if (log_sd) { f_close(&logf); log_sd = 0; }
    delay_ms(3000);
    if (lcd_ok) { sub_backlight(0); lcd_power(0); }
    plat_reset();
}
