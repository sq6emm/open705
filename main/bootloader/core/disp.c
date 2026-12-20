/* open705 bootloader - screen: LCD picture + backlight; drawing (Nunito text of bl_fonts.h, 5x7 for the result page).
 *
 * Hardware code = the UI probes' code, compiled into the image unchanged (one copy of the register
 * values and of the sub-CPU frame allow-list for probes and image):
 *   ../../probes/common/lcd.c     LCD_PWS (P8_15), LCD_ON (P6_7), the stock VDC5 sequence (lcd_seq.h)
 *   ../../probes/common/subcpu.c  SCIF3 link to the sub-CPU IC901 (owner of the backlight); sub_tx()
 *                              sends ONLY allow-listed frames. Used here: FB A4 A4 FE (wake into its
 *                              mode 2), FC 00 00 LL FE (backlight), FB A3 A3 FE (back to standby)
 * Their documentation (docs/PROBES.md section 2, lcd.h, subcpu.h) applies word for word.
 *
 * Rules of this file (the bootloader is the radio's rescue path):
 *  - nothing here is needed by anything else: every failure ends in "display skipped", all off;
 *  - PWRS (P7_15) and every other rail / RF pin are never touched: the picture and the backlight
 *    converter are fed from the hold rails through LCD_PWS (docs/PROBES.md);
 *  - every wait is bounded (lcd.c / subcpu.c loops have time or count limits);
 *  - the on-chip watchdog is NOT used (the probes arm it while they run; the bootloader owns it for
 *    `reset` only and nothing else in the image would feed it): pr_wdt_feed() is empty here;
 *  - disp_off() is called before every reset (plat_reset), before uploaded code starts (mon_run)
 *    and after a fault in the display step; it works from any intermediate state. The one exception (0.7, owner decision
 *    2026-12-20): a normal start of firmware-main hands the lit picture over (disp_keep_for_main) instead;
 *  - a frame that broke off mid-way (SUB_E_TX after the first byte, or a CPU fault inside a
 *    transmit) leaves a partial frame in the sub-CPU: nothing more is sent in this session, not the
 *    exit frames either (subcpu.h), and the log says that the radio must be power-cycled. */
#include "svc.h"

/* 480 x 272 RGB565 = 261,120 bytes of bss, read by VDC5 straight from on-chip RAM (no D-cache) */
uint16_t disp_fb[480 * 272] __attribute__((aligned(64)));
#define LCD_FB_ADDR ((uint32_t)disp_fb)

#include "../../probes/common/lcd.c"
#include "../../probes/common/subcpu.c"

/* ---- the probe runtime calls used by the two files, on the bootloader's own services ---- */
uint32_t pr_ms(void) { return ms_now(); }
uint32_t pr_cycles(void) { return ccnt_read(); }
void pr_delay_us(uint32_t us) { delay_us(us); }
void pr_wdt_feed(void) { }                          /* no watchdog in the image: see above */
int  pr_poll(void) { return PR_RUN; }
int  pr_vsnprintf(char *b, int cap, const char *fmt, va_list ap) { return vsnprintf_(b, cap, fmt, ap); }
static void vlog(const char *fmt, va_list ap)
{
    char b[160];
    vsnprintf_(b, sizeof b, fmt, ap);
    log_printf("display: %s", b);
}
void pr_printf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(fmt, ap); va_end(ap); }
void pr_sdlog(const char *fmt, ...)  { va_list ap; va_start(ap, fmt); vlog(fmt, ap); va_end(ap); }

/* ---- state: what is switched on right now (set BEFORE the action, so that disp_off() cleans up
 * correctly when it is entered from the middle of disp_on(): POWER exit, fault) ---- */
int disp_boot_enable = 1;                   /* 0 = the boot step does nothing (tests; in .data on purpose) */
static uint8_t st_power, st_link, st_on, st_level;
static volatile uint8_t st_in_tx;           /* inside a transmit to the sub-CPU */
static uint8_t st_broken;                   /* a frame broke off: no more frames in this session */
static uint8_t rx_fail;

int disp_is_on(void) { return st_on; }
int disp_lcd_on(void) { return st_on; }

/* ---- drawing ---- */
void disp_rect(int x, int y, int w, int h, uint16_t c) { lcd_rect(x, y, w, h, c); }
void disp_rrect(int x, int y, int w, int h, uint16_t c)       /* corner radius 6: the row insets of a quarter circle */
{
    static const uint8_t in[6] = {4, 2, 1, 1, 0, 0};
    for (int j = 0; j < 6 && 2 * j < h; j++) {
        lcd_rect(x + in[j], y + j, w - 2 * in[j], 1, c);
        lcd_rect(x + in[j], y + h - 1 - j, w - 2 * in[j], 1, c);
    }
    if (h > 12) lcd_rect(x, y + 6, w, h - 12, c);
}
/* the probes' 5x7 font (lcd.c), cell 6 x 8, integer scale: only the result page (console output, fixed width) */
void disp_text(int x, int y, int sc, uint16_t fg, const char *s)
{
    for (; *s; s++, x += 6 * sc) {
        const uint8_t *g = font[(*s < 0x20 || *s > 0x7E) ? 0 : *s - 0x20];
        for (int cx = 0; cx < 5; cx++)
            for (int cy = 0; cy < 7; cy++)
                if (g[cx] >> cy & 1) lcd_rect(x + cx * sc, y + cy * sc, sc, sc, fg);
    }
}

/* Nunito, 4-bit alpha on a common baseline (the product firmware's app/font.c, cut down: the solid colour under the
 * text is always known here, so an edge pixel is the mix of fg and bg; emu/uimodel/test_display.py renders the same) */
#include "bl_fonts.h"
#define NUF (int)(sizeof ufonts / sizeof ufonts[0])
static const struct ufglyph *uglyph(const struct ufont *F, char c)
{
    unsigned u = (unsigned char)c;
    if (u < F->first || u > F->last) u = ' ' >= F->first && ' ' <= F->last ? ' ' : F->first;
    return &F->g[u - F->first];
}
int disp_uwidth(int f, const char *s)
{
    int w = 0;
    if (f < 0 || f >= NUF) return 0;
    for (; *s; s++) w += uglyph(&ufonts[f], *s)->adv;
    return w;
}
static uint16_t mix(uint16_t fg, uint16_t bg, int a)                 /* a 0..15 */
{
    int r = ((fg >> 11) * a + (bg >> 11) * (15 - a)) / 15, g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (15 - a)) / 15,
        b = ((fg & 31) * a + (bg & 31) * (15 - a)) / 15;
    return (uint16_t)(r << 11 | g << 5 | b);
}
int disp_utext(int f, int x, int y, uint16_t fg, uint16_t bg, const char *s)
{
    uint16_t lut[16];
    const struct ufont *F;
    if (f < 0 || f >= NUF) return x;
    F = &ufonts[f];
    for (int a = 0; a < 16; a++) lut[a] = mix(fg, bg, a);
    for (; *s; s++) {
        const struct ufglyph *g = uglyph(F, *s);
        const uint8_t *p = F->bits + g->off;
        for (int j = 0; j < g->h; j++)
            for (int i = 0; i < g->w; i++) {
                int k = j * g->w + i, a = (p[k >> 1] >> ((k & 1) ? 0 : 4)) & 15;
                if (a) lcd_pixel(x + g->x + i, y + g->y + j, lut[a]);
            }
        x += g->adv;
    }
    return x;
}
void disp_ucentre(int f, int y, uint16_t fg, uint16_t bg, const char *s)
{
    disp_utext(f, (LCD_W - disp_uwidth(f, s)) / 2, y, fg, bg, s);
}

/* Boot screen = the start screen shared with the product firmware (bootloader 0.7, owner request 2026-12-20; layout spec
 * tools/splashgen.py, main/common/splash.h): rows 0..149 logo "open705" + project link + accent rule, drawn ONLY by
 * splash_draw_region() (the firmware's splash draws the same region with the same function: one picture from power-on until the
 * receiver runs). Below it, this stage's info (emu/uimodel/test_display.py renders the same on the host and compares every pixel):
 *   baseline 186  firmware-main status (19 px)   baseline 214  what happens next (14 px, accent)
 *   baseline 258  bootloader version left, POWER-key hint right (14 px, dim)
 * Build id, flash id, boot counters and the rest: console `ver` / `info`, menu item Info. */
#include "../../common/splash.h"
_Static_assert(LCD_W == SPLASH_W && LCD_H == SPLASH_H, "the shared start screen is 480 x 272");
_Static_assert(UI_BG == SPLASH_BG && UI_TEXT == SPLASH_TEXT && UI_DIM == SPLASH_DIM && UI_ACC == SPLASH_ACC && UI_ALARM == SPLASH_ALARM,
               "bootloader palette = the shared start screen's palette");
#define BOOT_HINT "hold POWER: 3 s menu, 10 s recovery"
void disp_boot_screen(const char *status, uint16_t status_colour, const char *next)
{
    splash_draw_region(disp_fb);
    lcd_rect(0, SPLASH_REGION_H, LCD_W, LCD_H - SPLASH_REGION_H, UI_BG);
    disp_ucentre(BF_BIG, SPLASH_STATUS_BASE, status_colour, UI_BG, status);
    disp_ucentre(BF_LABEL, SPLASH_STEP_BASE, UI_ACC, UI_BG, next);
    disp_utext(BF_LABEL, SPLASH_FOOT_MARGIN, SPLASH_FOOT_BASE, UI_DIM, UI_BG, BL_VERSION_STR);
    disp_utext(BF_LABEL, LCD_W - SPLASH_FOOT_MARGIN - disp_uwidth(BF_LABEL, BOOT_HINT), SPLASH_FOOT_BASE, UI_DIM, UI_BG, BOOT_HINT);
}

/* reports the sub-CPU offers (keys + status after the wake, key changes): read and dropped, as the
 * probes and the stock firmware do - the request line is not left pending. Bounded: one frame per
 * call, at most 0x78 bytes with 1 ms per byte; after 5 failed reads in a row no more reads. */
static void read_report(void)
{
    uint8_t rep[SUB_REPLY];
    if (!st_link || st_broken || rx_fail >= 5 || sub_rxd()) return;
    if (sub_rx(rep, 0, 0, 0, 0) > 0) rx_fail = 0;
    else if (++rx_fail == 5) log_printf("display: 5 failed reads from the sub-CPU in a row - no more reads in this session");
}
static void drain(uint32_t ms)
{
    uint32_t t0 = ms_now();
    do { read_report(); delay_us(200); } while (ms_now() - t0 < ms);
}
void disp_poll(void)
{
    static uint32_t last;
    uint32_t t = ms_now();
    if (!st_on || t - last < 10) return;
    last = t;
    read_report();
}

static int tx_backlight(int level)
{
    int r;
    st_in_tx = 1; r = sub_backlight(level); st_in_tx = 0;
    if (sub_link_dead()) st_broken = 1;
    return r;
}

/* Backlight 0, sub-CPU back to standby, LCD off, every pin an input again - the exit of the
 * display_lcd probe. Safe in any state, also half-way through disp_on(). Bounded: two frames
 * (16 ms each at most) + 10 ms + 60 ms of LCD power-down order. */
static uint8_t st_kept;                     /* the picture was handed to firmware-main (disp_keep_for_main): nothing of it is ours any more */
void disp_off(const char *why)
{
    menu_touch_off();                               /* the touch controller is fed from the LCD rail: its pins go first */
    if (st_kept || (!st_power && !st_link && !lcd_running())) return;
    log_printf("display: off (%s)", why);
    st_on = 0;
    if (st_link) {
        if (st_in_tx) { st_in_tx = 0; st_broken = 1; link_dead = 1; }    /* a fault / exit inside a transmit */
        if (sub_link_dead()) st_broken = 1;
        sub_shutdown();                             /* backlight 0 + FB A3 A3 FE; nothing on a broken link (it logs why) */
        if (sub_link_dead()) st_broken = 1;
        sub_close();
        st_link = 0;
    }
    lcd_stop();
    lcd_power(0);
    st_power = 0;
}

/* Bootloader 0.7 (owner decision 2026-12-20: the screen stays lit from the bootloader into firmware-main, no dark gap). Called by
 * fwm_boot() just before a NORMAL start of firmware-main, with the payload's RAM range. When the picture is fully up (LCD running,
 * link to the sub-CPU healthy, no frame broke off) and the payload does not cover LCD_FB_MAIN: the picture is copied to LCD_FB_MAIN
 * (the product firmware's front buffer), layer 2 scans it from the next frame on, the touch pins are released, the SCIF3 link is
 * closed WITHOUT the exit frames (the sub-CPU stays in mode 2 with the backlight on) and LCD power, LCD_ON, the pixel pins and VDC5
 * stay as they are; firmware-main takes them over (lcd_adopt, main/firmware/rtcore/hmi.c). -> 1 = kept; 0 = not kept: the caller's
 * plat_quiesce() switches everything off as before. Every other exit (reset, uploaded code, `display off`) is unchanged, and the
 * bootloader's next start re-initialises the display from whatever state it finds (disp_on: disp_off("restart") + the full start). */
int disp_keep_for_main(uint32_t load, uint32_t len)
{
    menu_touch_off();
    if (!st_on || !st_link || st_broken || st_in_tx || sub_link_dead() || !lcd_running()) return 0;
    if (load < LCD_FB_MAIN + sizeof disp_fb && load + len > LCD_FB_MAIN) {
        log_printf("display: off for firmware-main (its payload covers 0x%08x)", LCD_FB_MAIN);
        return 0;
    }
    memcpy((void *)LCD_FB_MAIN, disp_fb, sizeof disp_fb);   /* the picture as it is (the boot screen, or the menu when started from it) */
    lcd_scan_from(LCD_FB_MAIN);
    boot_screen("starting ...");                    /* the start screen into disp_fb, out of sight now; then over in one copy: */
    memcpy((void *)LCD_FB_MAIN, disp_fb, sizeof disp_fb);   /* (from a normal start the same pixels: nothing changes on the panel) */
    sub_close();                                  /* (no frame: backlight level + mode 2 stay in the sub-CPU) */
    st_link = 0; st_on = 0; st_power = 0; st_kept = 1;
    log_printf("display: stays on for firmware-main (picture at 0x%08x, backlight %u, sub-CPU mode 2)", LCD_FB_MAIN, st_level);
    return 1;
}

/* last resort after a fault inside disp_off(): plain port writes only (LCD_ON low, LCD_PWS off) */
void disp_force_off(void)
{
    menu_touch_off();
    REG32(GPIO_PSR(6)) = 0x00800000u;
    lcd_power(0);
    st_power = st_on = 0;
    if (st_link) { st_link = 0; st_broken = 1; }    /* the link state is unknown now */
}

/* LCD + backlight on, boot screen drawn. 0 = on; <0 = not started, everything is off again. */
int disp_on(int level)
{
    int r;
    if (level < 1) level = 1;
    if (level > 100) level = 100;
    if (st_on) {                                    /* already on: only the level */
        if (level != st_level && (r = tx_backlight(level)) != SUB_OK) {
            log_printf("display: skipped - backlight frame: %s", sub_err(r));
            disp_off("backlight frame failed");
            return -3;
        }
        st_level = (uint8_t)level;
        return 0;
    }
    if (st_broken) {
        log_printf("display: skipped - a frame to the sub-CPU broke off earlier in this session (power cycle needed)");
        return -4;
    }
    disp_off("restart");                            /* left-overs of an interrupted start */
    log_printf("display: LCD_PWS (P8_15) on, stock VDC5 sequence, frame buffer %08x", LCD_FB_ADDR);
    st_power = 1;
    lcd_power(1);
    for (int i = 0; i < 10; i++) { delay_ms(10); bg_poll(); }     /* 100 ms, as the probe waits before VDC5 */
    disp_boot_screen("", UI_BG, "");
    if ((r = lcd_start()) != 0) {
        log_printf("display: skipped - VDC5 sequence stopped at step %d (clock acknowledge timeout)", -r);
        disp_off("VDC5 did not start");
        return -1;
    }
    st_link = 1; rx_fail = 0;
    sub_open();
    st_in_tx = 1; r = sub_wake(); st_in_tx = 0;
    if (r == SUB_OK) r = tx_backlight(level);
    if (r != SUB_OK) {
        log_printf("display: skipped - no backlight, sub-CPU: %s", sub_err(r));
        disp_off("sub-CPU did not take the frames");
        return -2;
    }
    drain(20);
    st_on = 1; st_level = (uint8_t)level;
    log_printf("display: on, backlight %d of 100 (frames FB A4 A4 FE, FC 00 00 %02x FE)", level, level);
    return 0;
}

void disp_report(void)
{
    if (st_on) oprintf("display on, backlight %d of 100, frame buffer %08x (480x272 RGB565)", st_level, LCD_FB_ADDR);
    else oprintf("display off%s", st_broken ? " - a frame to the sub-CPU broke off: power cycle the radio (battery + DC + USB off, LED dark + 10 s)" : "");
}
