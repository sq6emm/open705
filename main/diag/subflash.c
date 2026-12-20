/* open705 diagnostic firmware - sub-CPU (IC901, STM32L051) firmware: check / install / restore.
 *
 *   subflash check                                  what the sub-CPU runs, image check (nothing written)
 *   subflash diag REPLACE-SUB-FIRMWARE              install the embedded open sub-CPU diagnostic firmware
 *   subflash diag REPLACE-SUB-FIRMWARE icomstub [<file.dat>]   the same image through ICOM's own RAM stub from the
 *                                                   official .dat (default \DIAG\SUB.DAT; no read-back, checksum only)
 *   `subflash check` also prints the result of the last update since start (kept in RAM: a console that was
 *   closed or lost during the job does not lose it; also in \DIAG\REPORT.TXT and, step by step, \DIAG\LOG.TXT)
 *   subflash icom <file.dat> REPLACE-SUB-FIRMWARE   put ICOM's application back, taken from the official
 *                                                   update file on the SD card (image AND ICOM's own RAM
 *                                                   stub, subprog_dat.c); with a 4th word `openstub` the
 *                                                   open stub is used instead (read-back verified)
 * Never part of `run all`. The LCD page "SUB-CPU" (ui.c) has the same three functions as buttons.
 *
 * Path: the main->sub updater the stock main firmware uses (subprog.c, a copy of
 * sub/subprog: FB A1 / FB A2, "ICOM4075S", key, RAM stub through ICOM's boot
 * block, FE FE <cmd> .. FD frames, SCRES pulse). Only flash offsets 0x2000..0xFFFF are programmed; the
 * ICOM boot block 0x0000..0x1FFF is never written: subprog refuses such a job, the open stub refuses
 * such an address, and job_range_ok() below refuses it before anything is sent.
 *
 * What the update uses (subprog.h, subprog_hal_rza1.c):
 *   SCIF3 + SCSCK P5_2, SCTXD P5_3, SCRXD P5_4, SCTRG P7_11, SCACK P7_9: the link the image has open anyway
 *   SCRES P10_7: driven low for 10 ms after the update (and once when the updater does not answer),
 *                otherwise an input. No other code of this image touches it.
 *   no rail: IC901 is on the permanent H3R3V. PWRS must be OFF (the command refuses otherwise), so
 *   no watchdog runs and nothing of the radio is powered while the sub-CPU has no application.
 * Afterwards: SCRES is an input again, the link is re-opened as ui.c opens it (FB A4, backlight),
 * the identity is read and reported.
 *
 * Times (subprog.c): 2.5 s per attempt to enter the updater (2 attempts), 1 s per handshake answer,
 * 15 s for the erase after the stub, 3 s per block, 2 s for the checksum. With 3.2 ms per flash
 * operation an install takes about 15 s, the ICOM image about 45 s. bg_poll() runs every 2 ms of
 * waiting (console stays alive). Ctrl-C is ignored while an update runs: stopping half-way is the one
 * thing that leaves the sub-CPU without an application. */
#include "diag.h"
#include "subcpu.h"
#include "sub_diag.h"
#include "lcd.h"
#include "rails.h"
#include "fatfs/ff.h"
#include "fsg.h"                            /* 0.4: every f_xxx() arms the FatFs deadline (0.3 did not: stale deadline -> error 1, SD dead) */
#include "subprog.h"
#include "subprog_stub_blob.h"
#include "sub_diag_image.h"                 /* generated at build time from main/diag/sub_diag_image.bin (tools/bin2c.py) */

extern int mtx_state;                       /* m_tx.c: 0 off (rehearse needs the transmit module idle, as m_power.c / m_txmod.c declare it) */
#define BL_LEVEL 60                         /* the level ui.c leaves */
#define APP_LO 0x2000u
#define APP_END 0x10000u
#define PAGE_ROW 2

static uint8_t rep[SUB_REPLY];
static char ident[13];
static uint8_t dat_work[0x11000], dat_aux1[SUBPROG_STUB_MAX], dat_aux2[0x10000];
uint32_t subflash_embedded_crc;

/* ---- LCD page state ---- */
static char pg_ident[41] = "identity: not read yet (touch CHECK)", pg_kind[41], pg_result[41], pg_prog[41], pg_hint[41];
static int pg_pct = -1, pg_confirm;         /* confirm: 0 none, 2 / 3 = button waiting for its second touch */
static uint32_t pg_confirm_t;
static int ui_req;                          /* 1 check, 2 install diag, 3 restore ICOM */
extern int ui_page;
int ui_sub_page(void);                      /* ui.c: index of the SUB-CPU page */

static void set(char *d, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt); vsnprintf_(d, 41, fmt, ap); va_end(ap);
}

static void draw_bar(void)
{
    int y = (PAGE_ROW + 5) * 16 + 2;
    if (pg_pct < 0) { lcd_rect(0, y - 2, LCD_W, 16, C_BLACK); return; }
    lcd_rect(0, y, LCD_W, 12, C_GREY);
    lcd_rect(0, y, LCD_W * (pg_pct > 100 ? 100 : pg_pct) / 100, 12, C_GREEN);
}
static void draw_button(int i, const char *text, uint16_t col)
{
    lcd_rect(i * 162, 9 * 16, 156, 48, col);
    lcd_text(i * 13 + 1, 10, C_WHITE, col, text);
}
void subflash_page_draw(void)
{
    uint16_t blue = RGB(0, 0, 160), red = RGB(200, 0, 0);
    if (!ui_lcd_ok || ui_hold) return;
    lcd_printf(0, 1, C_YELLOW, C_BLACK, "SUB-CPU IC901 firmware");
    lcd_printf(0, PAGE_ROW, C_WHITE, C_BLACK, "%s", pg_ident);
    lcd_printf(0, PAGE_ROW + 1, C_WHITE, C_BLACK, "%s", pg_kind);
    lcd_printf(0, PAGE_ROW + 2, C_WHITE, C_BLACK, "%s", pg_result);
    lcd_printf(0, PAGE_ROW + 3, C_WHITE, C_BLACK, "");
    lcd_printf(0, PAGE_ROW + 4, C_CYAN, C_BLACK, "%s", pg_prog);
    draw_bar();
    lcd_printf(0, PAGE_ROW + 6, C_WHITE, C_BLACK, "");
    lcd_printf(0, 9, C_WHITE, C_BLACK, ""); lcd_printf(0, 10, C_WHITE, C_BLACK, ""); lcd_printf(0, 11, C_WHITE, C_BLACK, "");
    draw_button(0, "CHECK", blue);
    draw_button(1, pg_confirm == 2 ? "AGAIN=INSTALL" : "INSTALL DIAG", pg_confirm == 2 ? red : blue);
    draw_button(2, pg_confirm == 3 ? "AGAIN=RESTORE" : "RESTORE ICOM", pg_confirm == 3 ? red : blue);
    lcd_printf(0, 12, C_GREY, C_BLACK, "RESTORE ICOM reads \\DIAG\\SUB.DAT (SD)");
    lcd_printf(0, 13, pg_confirm ? C_RED : C_GREY, C_BLACK, "%s", pg_confirm ? "touch the red button again within 5 s" : pg_hint);
}
static void page_show(void)                 /* make the page the visible one and draw it */
{
    if (!ui_lcd_ok || ui_hold) return;
    if (ui_page != ui_sub_page()) { ui_page = ui_sub_page(); ui_redraw(); }
    else subflash_page_draw();
}

int subflash_page_touch(int x, int y)
{
    int b;
    if (y < 9 * 16 || y >= 12 * 16) return 0;
    b = x / 162;
    if (b > 2 || x - b * 162 >= 156) return 0;
    if (b == 0) { pg_confirm = 0; ui_req = 1; }
    else if (pg_confirm == b + 1 && ms_now() - pg_confirm_t < 5000) { pg_confirm = 0; ui_req = b + 1; }
    else { pg_confirm = b + 1; pg_confirm_t = ms_now(); }
    subflash_page_draw();
    return 1;
}

/* ---- names ---- */
static const char *err_name(int e)
{
    switch (e) {
    case SUBPROG_OK: return "SUBPROG_OK";
    case SUBPROG_E_ARG: return "SUBPROG_E_ARG";
    case SUBPROG_E_RANGE: return "SUBPROG_E_RANGE";
    case SUBPROG_E_IMAGE: return "SUBPROG_E_IMAGE";
    case SUBPROG_E_STUBSIZE: return "SUBPROG_E_STUBSIZE";
    case SUBPROG_E_ENTER: return "SUBPROG_E_ENTER";
    case SUBPROG_E_SYNC: return "SUBPROG_E_SYNC";
    case SUBPROG_E_SYNC55: return "SUBPROG_E_SYNC55";
    case SUBPROG_E_KEY: return "SUBPROG_E_KEY";
    case SUBPROG_E_VERSION: return "SUBPROG_E_VERSION";
    case SUBPROG_E_LENGTH: return "SUBPROG_E_LENGTH";
    case SUBPROG_E_UPLOAD: return "SUBPROG_E_UPLOAD";
    case SUBPROG_E_IDENT: return "SUBPROG_E_IDENT";
    case SUBPROG_E_BOOTREAD: return "SUBPROG_E_BOOTREAD";
    case SUBPROG_E_PROGRAM: return "SUBPROG_E_PROGRAM";
    case SUBPROG_E_VERIFY: return "SUBPROG_E_VERIFY";
    case SUBPROG_E_CHECKSUM: return "SUBPROG_E_CHECKSUM";
    case SUBPROG_E_BOOTCHANGED: return "SUBPROG_E_BOOTCHANGED";
    case SUBPROG_E_TX: return "SUBPROG_E_TX";
    case SUBDAT_E_READ: return "SUBDAT_E_READ";
    case SUBDAT_E_MAGIC: return "SUBDAT_E_MAGIC";
    case SUBDAT_E_NOAUX: return "SUBDAT_E_NOAUX";
    case SUBDAT_E_SIZE: return "SUBDAT_E_SIZE";
    case SUBDAT_E_MD5: return "SUBDAT_E_MD5";
    case SUBDAT_E_LZSS: return "SUBDAT_E_LZSS";
    case SUBDAT_E_SANITY: return "SUBDAT_E_SANITY";
    }
    return "SUBPROG_E_?";
}
static const char *dat_text(int e)
{
    switch (e) {
    case SUBDAT_E_READ: return "read error or file too short";
    case SUBDAT_E_MAGIC: return "not an ICOM .dat update container (magic 44 00 77 55 missing)";
    case SUBDAT_E_NOAUX: return "this .dat carries no sub-CPU image";
    case SUBDAT_E_SIZE: return "sub-CPU part sizes in the header are not those of an IC-705 file";
    case SUBDAT_E_MD5: return "MD5 of the sub-CPU part does not match: the file is damaged";
    case SUBDAT_E_LZSS: return "sub-CPU part does not unpack: the file is damaged";
    case SUBDAT_E_SANITY: return "unpacked sub-CPU part is not a stub + 64 KiB sub image";
    }
    return subprog_strerror(e);
}
const char *sub_diag_status(uint8_t st)
{
    return st == 0x00 ? "ok" : st == 0xE0 ? "unknown command" : st == 0xE1 ? "bad argument" : st == 0xE2 ? "not in this mode" :
           st == 0xE3 ? "refused" : "?";
}

/* ---- waiting without the test runner's abort (Ctrl-C does not shorten anything here) ---- */
static void pause_ms(uint32_t ms)
{
    uint32_t t0 = ms_now();
    do { bg_poll(); delay_us(200); } while (ms_now() - t0 < ms);
}

/* ---- progress + the HAL in front of subprog's RZ/A1H HAL ---- */
enum { PH_IDLE, PH_ENTER, PH_HANDSHAKE, PH_UPLOAD, PH_STUB, PH_PROGRAM, PH_FINAL };
static struct {
    const struct subprog_hal *hw;
    struct subprog_result *res;
    uint32_t tx, rx, total, t0, t_line, acc;
    unsigned nprog, nver;
    int pct_line;
    uint8_t active, phase, erased;
} up;

static const char *phase_name(void)
{
    switch (up.phase) {
    case PH_ENTER: return "entering the updater";
    case PH_HANDSHAKE: return "handshake";
    case PH_UPLOAD: return "stub upload, erase";
    case PH_STUB: return "boot block read-back";
    case PH_PROGRAM: return up.res->blocks_verified ? "verifying" : "programming";
    case PH_FINAL: return "checksum, reset";
    }
    return "";
}
static void progress(int force)
{
    uint32_t now = ms_now(), done = up.tx + up.rx;
    int pct = done >= up.total ? 99 : (int)(done * 100u / up.total);
    if (!up.active) return;
    if (pct < up.pct_line) pct = up.pct_line;
    if (!force && pct < up.pct_line + 5 && now - up.t_line < 1000) return;
    up.pct_line = pct; up.t_line = now;
    dprintf("subflash: %2d%% %s - block %u/%u programmed, %u/%u verified, %u s", pct, phase_name(), up.res->blocks_programmed, up.nprog,
            up.res->blocks_verified, up.nver, (now - up.t0) / 1000);
    set(pg_prog, "%d%% %s %u/%u", pct, phase_name(), up.res->blocks_verified ? up.res->blocks_verified : up.res->blocks_programmed,
        up.res->blocks_verified ? up.nver : up.nprog);
    pg_pct = pct;
    if (ui_lcd_ok && !ui_hold && ui_page == ui_sub_page()) {
        lcd_printf(0, PAGE_ROW + 4, C_CYAN, C_BLACK, "%s", pg_prog);
        draw_bar();
    }
    ui_status("subflash: %d%% %s", pct, phase_name());
}
/* ---- the last update's result, kept for `subflash check` (2026-12-08: the console of a radio run was lost when the host
 * process was killed; the job itself ran on, its result only in the RAM ring / \DIAG\LOG.TXT / REPORT.TXT) ---- */
enum { LAST_OK, LAST_NOTHING, LAST_UNTOUCHED, LAST_NOAPP };
static struct {
    uint8_t valid, cls;
    int e;
    uint32_t t_end, secs, fail_addr;
    unsigned prog, nprog, ver, nver, retries;
    char name[48], phase[24], stub[8], step[120];
} last;
static char cur_step[120];

static int w_tx(const uint8_t *p, unsigned n)
{
    int r = up.hw->tx(p, n);
    if (r == 0) { up.tx += n; if (!(up.tx & 0x3F)) progress(0); }
    return r;
}
static int w_rx(uint8_t *b)
{
    int r = up.hw->rx_byte(b);
    if (r == 0) { up.rx++; if (!(up.rx & 0x3F)) progress(0); }
    return r;
}
static void w_reset(void) { dprintf("subflash: SCRES pulse (sub-CPU reset)"); up.hw->reset(); }
static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }
static void w_log(const char *fmt, ...)
{
    char line[120];
    va_list ap;
    va_start(ap, fmt); vsnprintf_(line, sizeof line, fmt, ap); va_end(ap);
    if (starts(fmt, "subprog: enter updater")) up.phase = PH_ENTER;
    else if (starts(fmt, "subprog: boot block answered")) up.phase = PH_HANDSHAKE;
    else if (starts(fmt, "subprog: handshake ok")) up.phase = PH_UPLOAD;
    else if (starts(fmt, "subprog: stub running")) { up.phase = up.res && up.nver ? PH_STUB : PH_PROGRAM; up.erased = 1; }
    else if (starts(fmt, "subprog: open stub v")) up.phase = PH_PROGRAM;
    else if (starts(fmt, "subprog: %u blocks programmed")) up.phase = PH_FINAL;
    if (up.active && !starts(fmt, "subprog: result") && !starts(fmt, "subprog: note")) memcpy(cur_step, line, sizeof cur_step);
    dprintf("%s", line);
    log_printf("%s", line);
    progress(1);
}
/* the three functions subprog_hal_rza1.c asks its integrator for */
void subprog_plat_delay_us(uint32_t us)
{
    delay_us(us);
    up.acc += us + 20;
    if (up.acc >= 2000) { up.acc = 0; bg_poll(); if (up.active) progress(0); }
}
uint32_t subprog_plat_ms(void) { return ms_now(); }
void subprog_plat_log(const char *fmt, ...) { (void)fmt; }      /* the wrapper's w_log is the one in use */
static const struct subprog_hal w_hal = { w_tx, w_rx, w_reset, subprog_plat_delay_us, subprog_plat_ms, w_log };

/* ---- link after an update / a reset: as ui.c opens it; 1 = identity read into ident[] ---- */
static int relink(uint32_t ms)
{
    uint32_t t0 = ms_now();
    abort_clear();
    sub_open();
    sub_fw_open = -1;
    ident[0] = 0;
    do {
        pause_ms(20);
        if (sub_wake() == SUB_OK && sub_read_ident(rep, ident, 300) == 1) {
            sub_backlight(BL_LEVEL);
            ui_sub_ok = 1;
            return 1;
        }
        abort_clear();
    } while (ms_now() - t0 < ms);
    ui_sub_ok = 0;
    return 0;
}
static const char *ident_kind(void)
{
    if (sub_fw_open == 1) return "open705 sub-CPU diagnostic firmware";
    if (streq(ident, SUB_IDENT_E140)) return "ICOM application (identity of every 705E release so far)";
    return "unknown firmware (neither ICOM's 120E00101E00 nor O705..)";
}
static void page_ident(void)
{
    if (ident[0]) { set(pg_ident, "identity: %s", ident); set(pg_kind, "%s", sub_fw_open == 1 ? "open705 diagnostic firmware" : streq(ident, SUB_IDENT_E140) ? "ICOM application" : "unknown firmware"); }
    else { set(pg_ident, "identity: NO ANSWER"); set(pg_kind, "no application running?"); }
}

/* does the ICOM boot block's updater answer "ICOM4075S" with 0x55? (non-destructive: nothing is erased
 * before the stub upload; afterwards the boot block waits for the 00 of the handshake until reset) */
static int probe_updater(void)
{
    static const uint8_t magic[9] = { 'I', 'C', 'O', 'M', '4', '0', '7', '5', 'S' };
    const struct subprog_hal *h = subprog_rza1_hal();
    uint8_t b;
    subprog_rza1_open();
    for (int round = 0; round < 3; round++) {
        uint32_t t0;
        for (unsigned i = 0; i < sizeof magic; i++) { if (h->tx(&magic[i], 1)) break; subprog_plat_delay_us(100); }
        for (t0 = ms_now(); ms_now() - t0 < 300; subprog_plat_delay_us(100))
            if (h->rx_byte(&b) == 0 && b == 0x55) return 1;
    }
    return 0;
}

/* ---- the caller's own range rule: a job may only cover flash offsets 0x2000..0xFFFF, whole 256-byte blocks ---- */
static int job_range_ok(const struct subprog_job *j)
{
    if (!j->image || j->image_len == 0 || (j->image_base & 0xFF) || (j->image_len & 0xFF)) return 0;
    if (j->image_base < APP_LO || j->image_base >= APP_END || j->image_len > APP_END - j->image_base) return 0;
    return 1;
}

static uint32_t rd32le(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- the last update, as kept by do_update() ---- */
static void print_last(void)
{
    static const char *const left[] = { "installed, the sub-CPU was restarted", "nothing was sent: the sub-CPU was left as it was",
                                        "failed before the erase: the application flash was not touched",
                                        "after the erase: NO complete application (recovery: subflash diag / subflash icom)" };
    if (!last.valid) { rprintf("subflash check: last update: none since this diag started"); return; }
    rprintf("subflash check: last update (%u s ago): %s: %s (%s): %u blocks programmed, %u verified, %u retries, %u s, %s stub, phase %s",
            (ms_now() - last.t_end) / 1000, last.name, err_name(last.e), subprog_strerror(last.e), last.prog, last.ver, last.retries, last.secs,
            last.stub, last.phase);
    rprintf("subflash check: last update: %s", left[last.cls]);
    if (last.fail_addr) rprintf("subflash check: last update: failing block 0x%04x", last.fail_addr);
    if (last.step[0]) rprintf("subflash check: last step: %s", last.step);
}

/* ---- check ---- */
static void do_check(void)
{
    struct subprog_job j = { sub_diag_image, APP_LO, sizeof sub_diag_image, subprog_stub_blob, (uint16_t)sizeof subprog_stub_blob, SUBPROG_STUB_OPEN, 0, 0, 0, 0, 0 };
    uint32_t crc = subprog_crc32(0, sub_diag_image, 0xDFF0);
    int e = subprog_check_image(&j), r;
    uint8_t d[32], st = 0;
    subflash_embedded_crc = rd32le(sub_diag_image + 0xDFF0);
    rprintf("subflash check: embedded diagnostic image %u bytes for 0x%04x-0x%04x, crc32 %08x (%s), boot hand-over: %s",
            (unsigned)sizeof sub_diag_image, APP_LO, APP_END - 1, crc, crc == subflash_embedded_crc ? "matches its own CRC word" : "DOES NOT MATCH its CRC word",
            err_name(e));
    print_last();
    abort_clear();
    if (!ui_sub_ok) { sub_open(); if (sub_wake() == SUB_OK) ui_sub_ok = 1; }
    r = ui_sub_ok ? sub_read_ident(rep, ident, 300) : SUB_E_CLOSED;
    if (r != 1) {
        ident[0] = 0; sub_fw_open = -1;
        rprintf("subflash check: no identity from the sub-CPU (%s; SCACK %d SCRXD %d)", r < 0 ? sub_err(r) : "no report within 300 ms", sub_ack(), sub_rxd());
        if (rails_pwrs_is_on() || pwrs_refs) { rprintf("subflash check: PWRS is on: the boot block is not probed"); page_ident(); return; }
        if (probe_updater()) {
            rprintf("subflash check: the ICOM boot block's updater answers (55): no application is running");
            dprintf("subflash: SCRES pulse (sub-CPU reset)");
            subprog_rza1_hal()->reset();
            if (relink(1500)) rprintf("subflash check: after a reset the application runs again: identity '%s' = %s", ident, ident_kind());
            else {
                rprintf("subflash check: after a reset still no application: the application region is erased or incomplete");
                rprintf("subflash check: the boot block is intact and waits; install with: subflash diag " SUBFLASH_WORD "  or  subflash icom <file.dat> " SUBFLASH_WORD);
                set(pg_result, "NO APPLICATION: install one");
            }
        } else {
            sub_open();
            rprintf("subflash check: no answer from the boot block updater either: sub-CPU dead, held in reset, or link broken");
            set(pg_result, "sub-CPU does not answer");
        }
        page_ident();
        return;
    }
    rprintf("subflash check: sub-CPU identity '%s' = %s", ident, ident_kind());
    page_ident();
    if (sub_fw_open != 1) {
        rprintf("subflash check: image check of this firmware: not possible without entering its updater (not done by check)");
        set(pg_result, "check: identity only");
        return;
    }
    r = sub_diag(SD_IDENT, 0, 0, d, sizeof d, &st, 300);
    if (r >= 10 && st == 0) rprintf("subflash check: FD 01: '%c%c%c%c%c%c' version %x.%02x, mode %u, reset flags %02x", d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9]);
    else rprintf("subflash check: FD 01 (ident): %s", r < 0 ? sub_err(r) : sub_diag_status(st));
    r = sub_diag(SD_SELFTEST, 0, 0, d, sizeof d, &st, 1000);
    if (r >= 26 && st == 0) {
        uint32_t c = (uint32_t)d[2] << 24 | (uint32_t)d[3] << 16 | (uint32_t)d[4] << 8 | d[5];
        rprintf("subflash check: installed image crc32 %08x: flash CRC %s, %s the embedded image (%08x)", c, (d[1] & 4) ? "ok" : "WRONG",
                c == subflash_embedded_crc ? "same as" : "DIFFERENT from", subflash_embedded_crc);
        set(pg_result, "image crc %08x %s", c, (d[1] & 4) ? (c == subflash_embedded_crc ? "ok = embedded" : "ok, not embedded") : "WRONG");
    } else {
        rprintf("subflash check: FD 02 (self-test): %s", r < 0 ? sub_err(r) : sub_diag_status(st));
        set(pg_result, "self-test: no answer");
    }
}

/* ---- rehearse: enter and leave the updater without erasing anything ----
 * Proves on the radio what the install relies on, before the first real flash: SCRES brings the application back, FB A1/FB A2
 * hand it over to the boot block updater, the updater answers "ICOM4075S" with 55, SCRES brings the application back again.
 * Nothing is sent after the 55 (no 00/55 sync, key, version, stub): the erase only follows the stub upload. */
static void do_rehearse(void)
{
    static const uint8_t a1[4] = { 0xFB, 0xA1, 0xA1, 0xFE }, a2[4] = { 0xFB, 0xA2, 0xA2, 0xFE };
    const struct subprog_hal *h = subprog_rza1_hal();
    char id0[13];
    int ok, answered = 0, back;
    /* state checks first: reading the identity already sends a frame, and a refusal sends nothing */
    if (rails_pwrs_is_on() || pwrs_refs) { rprintf("subflash rehearse: REFUSED: PWRS is on: switch the receiver off (ifdsp off) first; nothing sent"); return; }
    if (mtx_state) { rprintf("subflash rehearse: REFUSED: the transmit module is not idle (mtx_state %d); nothing sent", mtx_state); return; }
    abort_clear();
    if (!ui_sub_ok) { sub_open(); if (sub_wake() == SUB_OK) ui_sub_ok = 1; }
    if (!ui_sub_ok || sub_read_ident(rep, ident, 300) != 1 || !ident[0]) {
        ident[0] = 0; sub_fw_open = -1;
        rprintf("subflash rehearse: REFUSED: no identity from the sub-CPU (an application must run); nothing sent");
        return;
    }
    memcpy(id0, ident, sizeof id0);
    rprintf("subflash rehearse: identity '%s'; nothing will be erased or written", id0);
    dprintf("subflash: SCRES pulse (sub-CPU reset)");
    h->reset();
    back = relink(1500);
    ok = back && streq(ident, id0);
    rprintf("subflash rehearse: step A %s: reset: application %s, identity '%s'", ok ? "PASS" : "FAIL", back ? "back" : "NOT back", back ? ident : "none");
    if (ok) {
        subprog_rza1_open();
        h->tx(a1, 4);
        h->delay_us(50000);                     /* the gap ask_application() leaves (T_A1_MS) */
        h->tx(a2, 4);
        answered = probe_updater();
        rprintf("subflash rehearse: step B %s: FB A1 / FB A2 sent, the boot block updater %s 55 to ICOM4075S", answered ? "PASS" : "FAIL", answered ? "answered" : "did NOT answer with");
    }
    dprintf("subflash: SCRES pulse (sub-CPU reset)");     /* also after a failed B: the updater would wait for the handshake until reset */
    h->reset();
    back = relink(1500);
    rprintf("subflash rehearse: step C %s: reset: application %s, identity '%s'", back && streq(ident, id0) ? "PASS" : "FAIL", back ? "back" : "NOT back", back ? ident : "none");
    rprintf("subflash rehearse: %s - nothing was erased or written (nothing was sent after the 55)", ok && answered && back && streq(ident, id0) ? "PASS" : "FAIL");
    if (!back) {
        rprintf("subflash rehearse: the application did not come back: the boot block is intact and waits");
        rprintf("subflash rehearse: install with: subflash diag " SUBFLASH_WORD "  or  subflash icom <file.dat> " SUBFLASH_WORD);
    }
    page_ident();
}

/* ---- the update ---- */
static int do_update(const struct subprog_job *j, const char *name, int want_open)
{
    struct subprog_result res;
    int e, back;
    uint32_t extra = 0;
    memset(&res, 0, sizeof res);
    if (!job_range_ok(j)) {
        rprintf("subflash: REFUSED: job 0x%x..0x%x is not inside 0x2000-0xFFFF in whole blocks (%s); nothing sent", j->image_base,
                j->image_base + j->image_len - 1, err_name(SUBPROG_E_RANGE));
        set(pg_result, "refused: range");
        return SUBPROG_E_RANGE;
    }
    if ((e = subprog_check_image(j)) != SUBPROG_OK) {
        rprintf("subflash: REFUSED: %s (%s); nothing sent", err_name(e), subprog_strerror(e));
        set(pg_result, "refused: %s", err_name(e));
        return e;
    }
    if (rails_pwrs_is_on() || pwrs_refs) {
        rprintf("subflash: REFUSED: PWRS is on; the sub-CPU firmware is only replaced with the radio rails off; nothing sent");
        return SUBPROG_E_ARG;
    }
    memset(&up, 0, sizeof up);
    up.hw = subprog_rza1_hal(); up.res = &res;
    for (uint32_t o = 0; o < j->image_len; o += 256) {
        int nz = 0;
        for (unsigned i = 0; i < 256; i++) { uint8_t b = j->image[o + i]; if (b) nz = 1; if (b >= 0xFA) extra++; }
        if (nz) up.nprog++;
    }
    up.nver = j->stub_kind == SUBPROG_STUB_OPEN ? (APP_END - APP_LO) / 256 : 0;
    up.total = 60u + j->stub_len + up.nprog * 265u + extra + (up.nver ? (up.nver + 64u) * 265u : 0);
    rprintf("subflash: installing %s: %u bytes at 0x%04x-0x%04x (%u blocks with content), %s stub %u bytes", name, j->image_len, j->image_base,
            j->image_base + j->image_len - 1, up.nprog, j->stub_kind == SUBPROG_STUB_OPEN ? "open (read-back verify)" : "ICOM (checksum only)", j->stub_len);
    dprintf("subflash: the ICOM boot block 0x0000-0x1FFF is not written. Do NOT remove power; Ctrl-C is ignored until the end.");
    set(pg_result, "installing %s", name); set(pg_hint, "do not remove power"); pg_pct = 0; pg_prog[0] = 0;
    page_show();
    for (int i = 0; i < 100; i++) bg_poll();
    up.t0 = up.t_line = ms_now(); up.pct_line = -5; up.active = 1; up.phase = PH_ENTER; cur_step[0] = 0;
    subprog_rza1_open();
    e = subprog_run(&w_hal, j, &res);
    up.active = 0;
    abort_clear();
    memset(&last, 0, sizeof last);
    last.valid = 1; last.e = e; last.t_end = ms_now(); last.secs = (last.t_end - up.t0) / 1000; last.fail_addr = res.fail_addr;
    last.prog = res.blocks_programmed; last.nprog = up.nprog; last.ver = res.blocks_verified; last.nver = up.nver; last.retries = res.retries;
    set(last.name, "%s", name); memcpy(last.step, cur_step, sizeof last.step);
    snprintf_(last.phase, sizeof last.phase, "%s", phase_name());
    snprintf_(last.stub, sizeof last.stub, "%s", j->stub_kind == SUBPROG_STUB_OPEN ? "open" : "ICOM");
    last.cls = e == SUBPROG_OK ? LAST_OK : (!up.erased && up.tx == 0 && e > SUBPROG_E_ENTER) ? LAST_NOTHING
             : (!up.erased && e != SUBPROG_E_UPLOAD) ? LAST_UNTOUCHED : LAST_NOAPP;
    pg_pct = e ? pg_pct : 100;
    rprintf("subflash: result %s (%s): %u blocks programmed, %u verified, %u retries, %u s", err_name(e), subprog_strerror(e), res.blocks_programmed,
            res.blocks_verified, res.retries, (ms_now() - up.t0) / 1000);
    if (j->stub_kind == SUBPROG_STUB_OPEN && res.boot_crc_before)
        rprintf("subflash: boot block read-back crc32 %08x before, %08x after: %s%s", res.boot_crc_before, res.boot_crc_after,
                res.boot_crc_after == 0 ? "second read-back not reached" : res.boot_crc_before == res.boot_crc_after ? "unchanged" : "CHANGED",
                res.boot_matches_ref == 1 ? "; equals the boot block in the .dat" : res.boot_matches_ref == 0 ? "; DIFFERS from the boot block in the .dat" : "");
    if (e == SUBPROG_OK) {
        back = relink(3000);
        if (back) {
            int good = want_open ? sub_fw_open == 1 : sub_fw_open == 0;
            rprintf("subflash: sub-CPU restarted, identity now '%s' = %s%s", ident, ident_kind(), good ? "" : " - NOT what was installed");
            set(pg_result, "%s: %s", name, good ? "INSTALLED" : "identity unexpected");
        } else {
            rprintf("subflash: update reported ok but the new application gives no identity (SCACK %d SCRXD %d): run subflash check", sub_ack(), sub_rxd());
            set(pg_result, "installed, but no identity");
        }
    } else if (!up.erased && up.tx == 0 && e > SUBPROG_E_ENTER) {
        sub_open();
        rprintf("subflash: nothing was sent: the sub-CPU is in the state it was in");
        set(pg_result, "%s", err_name(e));
    } else if (!up.erased && e != SUBPROG_E_UPLOAD) {
        /* stopped before the erase: the application is still in the flash; the boot block waits (after a
         * refused key / version it hangs) until reset */
        rprintf("subflash: FAILED before the erase (%u bytes were sent): the sub-CPU application flash is untouched. Resetting the sub-CPU (SCRES).", up.tx);
        up.hw->reset();
        back = relink(1500);
        if (back) rprintf("subflash: the previous application runs again: identity '%s' = %s. To retry: the same subflash command.", ident, ident_kind());
        else rprintf("subflash: no identity after the reset (no sub-CPU answer, or no application): run subflash check; to retry: the same subflash command");
        set(pg_result, "%s: not changed", err_name(e));
    } else {
        sub_open();
        ui_sub_ok = 0; sub_fw_open = -1; ident[0] = 0;
        rprintf("subflash: FAILED after the erase started: the sub-CPU has NO complete application now (0x2000-0xFFFF erased or partly written%s).",
                res.fail_addr ? ", failing block in the result above" : "");
        rprintf("subflash: its ICOM boot block (not written) stays in the updater and waits, also after a power cycle. Backlight, keys and");
        rprintf("subflash: the sub-CPU tests do not work until an application is installed. RECOVERY: run  subflash diag " SUBFLASH_WORD);
        rprintf("subflash: or  subflash icom <file.dat> " SUBFLASH_WORD "  again (it resets the sub-CPU and starts over).");
        if (res.fail_addr) rprintf("subflash: failing block: flash offset 0x%04x", res.fail_addr);
        set(pg_result, "%s: NO APPLICATION", err_name(e));
    }
    page_ident();
    set(pg_hint, "%s", e ? "failed: see console / REPORT.TXT" : "");
    if (!e) set(pg_prog, "100%% done");
    page_show();
    ui_status("subflash: %s", err_name(e));
    return e;
}

static int install_diag(void)
{
    struct subprog_job j = { sub_diag_image, APP_LO, sizeof sub_diag_image, subprog_stub_blob, (uint16_t)sizeof subprog_stub_blob, SUBPROG_STUB_OPEN, 0, 0, 0, 0, 0 };
    return do_update(&j, "open705 sub-CPU diagnostic firmware", 1);
}

static int dat_rd(void *ctx, uint32_t off, uint8_t *buf, uint32_t n)
{
    UINT br;
    if (f_lseek((FIL *)ctx, off) != FR_OK) return -1;
    if (f_read((FIL *)ctx, buf, n, &br) != FR_OK || br != n) return -1;
    return 0;
}
/* the official .dat from the SD card: ICOM's RAM stub -> dat_aux1 (*n1 bytes), the 64 KiB sub image -> dat_aux2.
 * who = the command's name in the messages. Nothing is sent to the sub-CPU here. */
static int dat_load(const char *path, const char *who, uint32_t *n1)
{
    static FIL f;
    char p[100];
    uint32_t k;
    int e, i;
    FRESULT fr;
    for (i = 0; path[i] && i < (int)sizeof p - 1; i++) p[i] = path[i] == '\\' ? '/' : path[i];
    p[i] = 0;
    sd_use();                                                   /* 0.5: card changed / last transfer failed -> init + mount again */
    if (!sd_mounted) {
        rprintf("%s: no SD card (or no FAT32 file system on it): cannot read '%s'; nothing written", who, p);
        set(pg_result, "no SD card"); page_show();
        return SUBDAT_E_READ;
    }
    if ((fr = f_open(&f, p, FA_READ)) != FR_OK) {
        rprintf("%s: cannot open '%s' on the SD card (FatFs error %d%s); nothing written", who, p, (int)fr,
                fr == FR_NO_FILE || fr == FR_NO_PATH ? ": no such file" : fr == FR_NOT_READY || fr == FR_DISK_ERR ? ": card not readable" : "");
        set(pg_result, "no file %s", p); page_show();
        return SUBDAT_E_READ;
    }
    dprintf("%s: reading '%s' (%u bytes)", who, p, (unsigned)f_size(&f));
    e = subdat_extract(dat_rd, &f, dat_work, sizeof dat_work, dat_aux1, sizeof dat_aux1, n1, dat_aux2);
    f_close(&f);
    if (e != SUBPROG_OK) {
        rprintf("%s: '%s' refused: %s (%s); nothing written", who, p, err_name(e), dat_text(e));
        set(pg_result, "bad .dat: %s", err_name(e)); page_show();
        return e;
    }
    /* an IC-705 file? its boot block names the update key string at *(0x1FFC): "CTCSS AGC" = key 0x1E */
    k = dat_aux2[0x1FFC] | (uint32_t)dat_aux2[0x1FFD] << 8;
    if (k > 0x2000 - 9 || memcmp(dat_aux2 + k, "CTCSS AGC", 9) != 0) {
        rprintf("%s: '%s' is an ICOM container but not for the IC-705 sub-CPU (boot block key string differs); nothing written", who, p);
        set(pg_result, "bad .dat: not IC-705"); page_show();
        return SUBDAT_E_SANITY;
    }
    rprintf("%s: '%s': ICOM stub %u bytes, sub image 65536 bytes (boot block crc32 %08x, application crc32 %08x)", who, p, *n1,
            subprog_crc32(0, dat_aux2, APP_LO), subprog_crc32(0, dat_aux2 + APP_LO, APP_END - APP_LO));
    return SUBPROG_OK;
}

/* the open diagnostic application through ICOM's OWN RAM stub, taken from the official .dat: the stub, erase, upload and
 * checksum path proven on the radio by `subflash icom` (2026-12-08); only the image differs. ICOM's stub cannot read back:
 * no verify, its checksum command (the whole 64 KiB byte sum, boot block from the .dat) is the only check. */
static int install_diag_icomstub(const char *path)
{
    struct subprog_job j;
    uint32_t n1 = 0;
    int e;
    if ((e = dat_load(path, "subflash diag", &n1)) != SUBPROG_OK) return e;
    memset(&j, 0, sizeof j);
    j.image = sub_diag_image; j.image_base = APP_LO; j.image_len = sizeof sub_diag_image;
    j.boot_ref = dat_aux2;                                                                  /* summed, never written */
    j.stub = dat_aux1; j.stub_len = (uint16_t)n1; j.stub_kind = SUBPROG_STUB_ICOM;
    return do_update(&j, "open705 sub-CPU diagnostic firmware", 1);
}

static int restore_icom(const char *path, int open_stub)
{
    struct subprog_job j;
    uint32_t n1 = 0;
    int e;
    if ((e = dat_load(path, "subflash icom", &n1)) != SUBPROG_OK) return e;
    memset(&j, 0, sizeof j);
    j.image = dat_aux2 + APP_LO; j.image_base = APP_LO; j.image_len = APP_END - APP_LO;     /* the application part only */
    j.boot_ref = dat_aux2;                                                                  /* compared / summed, never written */
    if (open_stub) { j.stub = subprog_stub_blob; j.stub_len = (uint16_t)sizeof subprog_stub_blob; j.stub_kind = SUBPROG_STUB_OPEN; }
    else { j.stub = dat_aux1; j.stub_len = (uint16_t)n1; j.stub_kind = SUBPROG_STUB_ICOM; }
    return do_update(&j, "ICOM application from the .dat", 0);
}

/* the range rule, shown without any traffic: every job that touches the boot block or leaves the flash is refused */
static void guard_selftest(void)
{
    static const struct { uint32_t base, len; } bad[] = { { 0x0000, 0x10000 }, { 0x1F00, 0xE100 }, { 0x1000, 0x2000 }, { 0x2000, 0xE100 },
                                                          { 0x2080, 0xDF80 }, { 0xFF00, 0x200 }, { 0x10000, 0x100 }, { 0x2000, 0 } };
    struct subprog_job j = { sub_diag_image, APP_LO, sizeof sub_diag_image, subprog_stub_blob, (uint16_t)sizeof subprog_stub_blob, SUBPROG_STUB_OPEN, 0, 0, 0, 0, 0 };
    int n = 0;
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        j.image_base = bad[i].base; j.image_len = bad[i].len;
        if (!job_range_ok(&j) && do_update(&j, "guard test", 1) == SUBPROG_E_RANGE) n++;
    }
    j.image_base = APP_LO; j.image_len = sizeof sub_diag_image;
    dprintf("subflash guard: %d of %u out-of-range jobs refused, the real job is %s", n, (unsigned)(sizeof bad / sizeof bad[0]), job_range_ok(&j) ? "accepted by the range rule" : "REFUSED");
    set(pg_result, "guard: %d/%u refused", n, (unsigned)(sizeof bad / sizeof bad[0]));
}

static void usage(void)
{
    dprintf("usage: subflash check");
    dprintf("       subflash diag " SUBFLASH_WORD);
    dprintf("       subflash diag " SUBFLASH_WORD " icomstub [<path-to-official.dat>]   (default " SUBFLASH_DAT ")");
    dprintf("       subflash icom <path-to-official.dat> " SUBFLASH_WORD " [openstub]");
    dprintf("       subflash rehearse");
    dprintf("  check   identity of the sub-CPU firmware + image check; writes nothing");
    dprintf("  diag    replaces the sub-CPU application (flash 0x2000-0xFFFF) by the embedded open diagnostic firmware");
    dprintf("          (open stub, read-back verified; with icomstub: ICOM's own stub from the .dat, checksum only)");
    dprintf("  icom    puts ICOM's application back from the official update file on the SD card, e.g. \\DIAG\\SUB.DAT");
    dprintf("  rehearse  non-destructive: SCRES reset, enter the boot block updater (55), SCRES reset; receiver off, nothing erased");
    dprintf("  the ICOM boot block 0x0000-0x1FFF is never written; without the exact word nothing is sent");
}

void subflash_cmd(char *arg)
{
    char *tok[4] = { "", "", "", "" };
    int n = 0;
    while (*arg && n < 4) {
        tok[n++] = arg;
        while (*arg && *arg != ' ') arg++;
        if (*arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    }
    if (*arg) n = 9;                                            /* more words than any form has */
    if (n == 1 && streq(tok[0], "check")) do_check();
    else if (n == 1 && streq(tok[0], "rehearse")) do_rehearse();
    else if (n == 1 && streq(tok[0], "guard")) guard_selftest();
    else if (streq(tok[0], "diag")) {
        if (n == 2 && streq(tok[1], SUBFLASH_WORD)) install_diag();
        else if ((n == 3 || n == 4) && streq(tok[1], SUBFLASH_WORD) && streq(tok[2], "icomstub")) install_diag_icomstub(n == 4 ? tok[3] : SUBFLASH_DAT);
        else { dprintf("refused: nothing sent to the sub-CPU. Type exactly: subflash diag " SUBFLASH_WORD " [icomstub [<file.dat>]]"); usage(); }
    } else if (streq(tok[0], "icom")) {
        if ((n == 3 || (n == 4 && streq(tok[3], "openstub"))) && streq(tok[2], SUBFLASH_WORD)) restore_icom(tok[1], n == 4);
        else { dprintf("refused: nothing sent to the sub-CPU. Type exactly: subflash icom <path-to-official.dat> " SUBFLASH_WORD); usage(); }
    } else usage();
}

/* main loop: what a touch button asked for */
void subflash_poll(void)
{
    int r = ui_req;
    if (!r) {
        if (pg_confirm && ms_now() - pg_confirm_t >= 5000) { pg_confirm = 0; if (ui_page == ui_sub_page()) subflash_page_draw(); }
        return;
    }
    ui_req = 0;
    dprintf("subflash: LCD button %s", r == 1 ? "CHECK" : r == 2 ? "INSTALL DIAG (confirmed by a second touch)" : "RESTORE ICOM (confirmed by a second touch)");
    if (r == 1) { do_check(); page_show(); }
    else if (r == 2) install_diag();
    else restore_icom(SUBFLASH_DAT, 0);
    dprintf("=DONE");
}
