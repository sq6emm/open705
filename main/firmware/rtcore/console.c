/* open705 product firmware - the small service console on the USB CDC port (PRODUCT_FW_PLAN 1.2: "M1: one CDC with a small
 * read-mostly console"). It exists so that the radio can be brought back to the service image remotely, without anybody at
 * the POWER key, and so that its state can be read.
 *
 *   ver                    build, API, EEPROM switch, bootloader
 *   status                 RX state, frequency / mode / filter, S-meter dBm, capabilities, confirm() result, settings, card
 *   log                    the RAM log
 *   screenshot [usb|info]  the LCD as a 24-bit BMP, base64 between SHOT-BEGIN / SHOT-END (main/diag/m_shot.c protocol;
 *                          tools/screenshot705.py works unchanged); alias shot
 *   bootmenu               \OPEN705\CMD.TXT = "stay-in-the-menu" (diag's `blmenu` mechanism: the bootloader runs the file once,
 *                          the line is no command it knows, so it stays in its menu with the USB console), then the
 *                          receiver off and the reset into the bootloader (= REBOOT_BL)
 *   reboot                 receiver off, reset
 *   help
 * Every command ends with "=DONE" and the prompt "fw> ". Writes nothing to hardware beyond the application's own reach: no
 * EEPROM, no raw word, no transmit; the one file it writes is CMD.TXT (bootmenu). Output that does not fit the transmit queue
 * waits for the host (bounded), with the watchdog fed. */
#include "rt.h"
#include "tx.h"
#include "fatfs/ff.h"
#include "dg.h"                             /* (M3: `digi ...`) */
#include "lcd.h"                           /* (v07: LCD_FB_ADDR for `screenshot front`) */
#include "ext.h"                           /* (M4: `civ on`, `ext status`) */
#include "wlan.h"                          /* (M4 WP-C: `wlan status`) */
#include "rfpath.h"                        /* (20261216v04: `touch` - cal_touch) */
#include "bt.h"                            /* (M4 BT: `bt status|on|off|discoverable`) */
#include "rbn.h"                           /* (20261219: `rbn`) */

int  con_init(void);
void con_poll(void);
int  con_read(void *buf, int max);
int  con_write(const void *buf, int n);
void con_flush(uint32_t timeout_ms);
int  con_connected(void);
int  con_space(void);
extern char ring[];
extern uint32_t ring_w, ring_n;

int con_up;
uint32_t con_cmds;                          /* (tests) */
static char line[200];                      /* (v89: 96 -> 200: `sd put2 <path> <size> <sha256>` is ~110 characters) */
static int ln;

static int src;                             /* 20261218: where the running command came from: 0 USB, 1 the WLAN console (tcp 50706) - its
                                             * answer goes there */
static void out(const char *s, int n)
{
    uint32_t t0 = ms_now();
    if (src == 1) {                         /* the WLAN console: queued; a long answer sent while written; 2 s without progress: the rest dropped */
        while (n > 0) {
            int k;
            if (!wlancon_connected()) return;
            k = wlancon_write(s, n); s += k; n -= k;
            if (n > 0) { wlancon_pump(); wdt_feed(); if (k) t0 = ms_now(); else if (ms_now() - t0 > 2000u) return; }
        }
        return;
    }
    if (!con_up || !con_connected()) return;
    while (con_space() < n) {               /* the host takes it, or 2 s without progress: the rest is dropped */
        con_poll(); wdt_feed();
        if (ms_now() - t0 > 2000u) return;
    }
    con_write(s, n);
}
static void say(const char *fmt, ...)
{
    char b[320]; va_list ap; int n;
    va_start(ap, fmt); n = vsnprintf_(b, (int)sizeof b - 2, fmt, ap); va_end(ap);
    if (n > (int)sizeof b - 3) n = (int)sizeof b - 3;
    b[n++] = '\r'; b[n++] = '\n';
    out(b, n);
}

/* ---- ver / status / log */
extern int eep_write_enable;
extern int input_knobs_open;
extern uint32_t input_key_reqs, input_ev_keys, input_ev_knobs, input_ev_touch;
static void c_ver(void)
{
    say("open705 %s, API %d.%d, settings store EEP_WRITE_ENABLE=%d, bootloader %s (%x)", rt_version(), O705API_VERSION_MAJOR,
        O705API_VERSION_MINOR, eep_write_enable, bl_text[0] ? bl_text : "-", bl_version);
}
static void c_status(void)
{
    char d[420], *pv;
    rx_describe(d, sizeof d);
    for (pv = d; *pv && !(pv[0] == ';' && pv[1] == ' ' && pv[2] == 'P' && pv[3] == 'A' && pv[4] == 'V' && pv[5] == 'G'); pv++) {}
    if (*pv) { *pv = 0; say("rx: %s", d); say("rx: %s", pv + 2); }   /* v97: the PAVG part on its own line (was cut at 160) */
    else say("rx: %s", d);
    { extern int rx_if_describe(char *o, int cap); char f[160]; rx_if_describe(f, sizeof f); say("if: %s", f); }   /* 20261220: the IF plan (sub 2.12) */
    { extern int rx_pll_describe(char *o, int cap); char f[200]; rx_pll_describe(f, sizeof f); say("pll: %s", f); }   /* 20261221: lock waits / relocks since boot */
    { char sc[240]; rx_scope_describe(sc, sizeof sc); say("scope: %s", sc); }
    say("panel: knobs %s (dialdiv %d), key requests %u, events keys %u knobs %u touch %u", input_knobs_open ? "open" : "closed (PWRS off)", input_dialdiv, input_key_reqs, input_ev_keys, input_ev_knobs, input_ev_touch);
    say("caps: rx %u..%u Hz, rx %s, tx no (ban), eeprom store %s", RX_HZ_MIN, RX_HZ_MAX, "yes", eepcfg_active() ? "active" : "off");
    say("boot: confirm() %d%s, bootloader %s, uptime %u s", bl_confirm_result, bl_confirm_result == -100 ? " (not yet)" : "", bl_text, ms_now() / 1000u);
    say("settings: %s; sd: %s", eepcfg_source() == O705_SET_EEPROM ? "EEPROM block" : "built-in defaults (RAM)", sd_mounted ? "mounted" : "no card");
}
static void c_log(void)
{
    uint32_t n = ring_n, w = ring_w, start = n < 0x8000u ? 0 : w;
    char b[128]; int k = 0;
    for (uint32_t i = 0; i < n; i++) {
        char c = ring[(start + i) & 0x7FFFu];
        b[k++] = c;
        if (k == (int)sizeof b) { out(b, k); k = 0; }
    }
    if (k) out(b, k);
}

/* ---- screenshot (main/diag/m_shot.c: the topmost shown VDC5 plane, read only) */
#define VDC5 0xFCFF7400u
static const uint32_t plane_off[4] = { 0x200, 0x900, 0x300, 0x380 };          /* GR0..GR3, bottom first (main/diag/m_shot.c) */
static uint8_t row[480 * 3 + 4];
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint8_t b64_in[57]; static uint32_t b64_n;
static void b64_line(void)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char l[80]; int n = 0;
    if (!b64_n) return;
    for (uint32_t i = 0; i < b64_n; i += 3) {
        uint32_t left = b64_n - i, v = (uint32_t)b64_in[i] << 16 | (left > 1u ? (uint32_t)b64_in[i + 1] << 8 : 0u) | (left > 2u ? b64_in[i + 2] : 0u);
        l[n++] = A[v >> 18]; l[n++] = A[(v >> 12) & 63u]; l[n++] = left > 1u ? A[(v >> 6) & 63u] : '='; l[n++] = left > 2u ? A[v & 63u] : '=';
    }
    l[n++] = '\r'; l[n++] = '\n'; b64_n = 0;
    out(l, n);
}
static void sink(const uint8_t *d, uint32_t n) { while (n--) { b64_in[b64_n++] = *d++; if (b64_n == sizeof b64_in) b64_line(); } }
static void c_shot(const char *arg)
{
    uint32_t base, stride, w, h, f6, rl, size, crc;
    uint8_t hd[54];
    if (REG8(0xFCFE0438u) & 0x02u) { say("screenshot: FAILED: the LCD controller has no clock"); return; }
    {   /* which buffer (v07): default = the topmost plane shown; `plane N` = graphics plane N as its registers say; `front` = the
         * front buffer LCD_FLIP writes (LCD_FB_ADDR, what plane 2 should scan); `back` = the application's back buffer */
        int top = -1, want = -1;
        char sub[8]; int n = 0;
        while (arg[n] && arg[n] != ' ' && n < 7) { sub[n] = arg[n]; n++; }
        sub[n] = 0;
        if (streq(sub, "info")) {
            for (int i = 0; i < 4; i++) {
                uint32_t b = VDC5 + plane_off[i];
                say("screenshot: plane %d: read %u, display select %u, base %08x, stride %u, %u x %u, format %u", i, REG32(b + 0x04) & 1u, REG32(b + 0x20) & 3u,
                    REG32(b + 0x0C), (REG32(b + 0x10) >> 16) & 0x7FFFu, ((REG32(b + 0x1C) >> 16) & 0x7FFu) + 1u, ((REG32(b + 0x18) >> 16) & 0x7FFu) + 1u, REG32(b + 0x1C) >> 28);
            }
            say("screenshot: front buffer (LCD_FLIP target) %08x, application back buffer %08x", LCD_FB_ADDR, O705_LCD_BACK);
        }
        if (streq(sub, "plane")) { const char *p = arg + n; while (*p == ' ') p++; want = *p >= '0' && *p <= '3' ? *p - '0' : -2; if (want == -2) { say("usage: screenshot plane 0..3"); return; } }
        for (int i = 0; i < 4; i++) { uint32_t b = VDC5 + plane_off[i]; if ((REG32(b + 0x04) & 1u) && (REG32(b + 0x20) & 3u) >= 2u && REG32(b + 0x0C) && (REG32(b + 0x10) >> 16)) top = i; }
        if (want >= 0) top = want;
        if (streq(sub, "front") || streq(sub, "back")) { base = streq(sub, "front") ? LCD_FB_ADDR : O705_LCD_BACK; stride = 2u * O705_LCD_W; w = O705_LCD_W; h = O705_LCD_H; f6 = 0; }
        else {
            if (top < 0) { say("screenshot: FAILED: no graphics plane is shown"); return; }
            base = REG32(VDC5 + plane_off[top] + 0x0C); stride = (REG32(VDC5 + plane_off[top] + 0x10) >> 16) & 0x7FFFu;
            h = ((REG32(VDC5 + plane_off[top] + 0x18) >> 16) & 0x7FFu) + 1u; f6 = REG32(VDC5 + plane_off[top] + 0x1C); w = ((f6 >> 16) & 0x7FFu) + 1u;
            f6 &= 0xF0000000u;
        }
        if (streq(sub, "info")) { say("screenshot: shown plane base %08x, %u x %u, stride %u, format %u (plane %d)", base, w, h, stride, f6 >> 28, top); return; }
        if (*sub && !streq(sub, "usb") && !streq(sub, "front") && !streq(sub, "back") && !streq(sub, "plane")) { say("usage: screenshot [usb|info|front|back|plane 0..3]      (alias shot; the product has no SD form)"); return; }
        say("screenshot: source %s, base %08x", streq(sub, "front") ? "front buffer" : streq(sub, "back") ? "application back buffer" : want >= 0 ? "the plane asked for" : "topmost shown plane", base);
    }
    if ((f6 >> 28) != 0u || w > 480u || h > 480u || stride < 2u * w || base < 0x20000000u || base + stride * h > 0x20A00000u) {
        say("screenshot: FAILED: the shown plane is not a 480-wide RGB565 frame buffer in RAM (base %08x %u x %u)", base, w, h); return;
    }
    rl = (3u * w + 3u) & ~3u; size = 54u + rl * h;
    memset(hd, 0, 54);
    hd[0] = 'B'; hd[1] = 'M'; put32(hd + 2, size); put32(hd + 10, 54); put32(hd + 14, 40); put32(hd + 18, w); put32(hd + 22, h);
    hd[26] = 1; hd[28] = 24; put32(hd + 34, rl * h); put32(hd + 38, 2835); put32(hd + 42, 2835);
    say("SHOT-BEGIN bmp %u %u %u", size, w, h);
    b64_n = 0; crc = crc32_upd(0, hd, 54); sink(hd, 54);
    for (uint32_t k = 0; k < h; k++) {
        const uint8_t *p = (const uint8_t *)(base + stride * (h - 1u - k));
        uint8_t *o = row;
        for (uint32_t x = 0; x < w; x++, p += 2) {
            uint32_t px = p[0] | (uint32_t)p[1] << 8;
            *o++ = (uint8_t)((px & 31u) * 255u / 31u); *o++ = (uint8_t)(((px >> 5) & 63u) * 255u / 63u); *o++ = (uint8_t)((px >> 11) * 255u / 31u);
        }
        while ((uint32_t)(o - row) < rl) *o++ = 0;
        crc = crc32_upd(crc, row, rl); sink(row, rl);
        wdt_feed();
    }
    b64_line();
    say("SHOT-END %u %08x", size, crc);
    say("screenshot: %u x %u, frame buffer %08x -> USB console, BMP 24 bit %u bytes", w, h, base, size);
}

/* ---- bootmenu / reboot */
static void leave(const char *why)
{
    int d = 0;
    state_flush();                                  /* 20261221v85: the operating state + every pending setting written first (power.c) */
    if (rx_running()) rx_command(O705_MSG_RX_STOP, 0, 0, &d);
    say("%s: watchdog reset now", why);
    for (uint32_t t0 = ms_now(); con_space() < 4096 && ms_now() - t0 < 300u; ) { con_poll(); wdt_feed(); }   /* (con_flush would starve the watchdog) */
    log_printf("console: %s: receiver off, watchdog reset", why);
    safe_state();
    plat_reset();
}
static void c_bootmenu(void)
{
    static FIL f;
    static const char txt[] = "stay-in-the-menu\r\n";
    UINT wr = 0; int fr;
    if (!sd_mounted) { say("bootmenu: FAILED: no SD card mounted - \\OPEN705\\CMD.TXT cannot be written (POWER held 3 s at power-on instead)"); return; }
    f_mkdir("/OPEN705");
    fr = f_open(&f, "/OPEN705/CMD.TXT", FA_WRITE | FA_CREATE_ALWAYS);
    if (fr == FR_OK) { fr = f_write(&f, txt, sizeof txt - 1, &wr); if (f_close(&f) != FR_OK && fr == FR_OK) fr = FR_DISK_ERR; }
    if (fr != FR_OK || wr != sizeof txt - 1) { say("bootmenu: FAILED: \\OPEN705\\CMD.TXT could not be written (FatFs %d)", fr); return; }
    say("bootmenu: \\OPEN705\\CMD.TXT written - the bootloader stays in its menu after this restart (USB console)");
    leave("bootmenu");
}

/* ---- `scope dump | ui` (v05): the last frame the RT-core put in the stream ring, and what the application did with the frames.
 * The application's numbers are read straight from its variables (read only; a service aid, not an API). */
extern uint8_t rx_scope_last[O705_SCOPE_BINS], rx_scope_last_span, rx_scope_last_flags; extern uint32_t rx_scope_last_seq;
extern int rad_scope, rad_scope3d, rad_scope_ref, rad_scope_floor, rad_scope_range, rad_wf_speed, rad_3d_speed, rad_span, ui_cur;
extern uint32_t rad_hist_lines, rad_scope_drawn, rad_scope_t_draw, rad_scope_frames, scope_records, scope_bad, gfx_flips, gfx_flip_px, rad_scope_us;
extern uint8_t rad_scope_bins[O705_SCOPE_BINS], rad_hist_last[O705_SCOPE_BINS];
static void stats(const char *what, const uint8_t *b)
{
    uint16_t h[256]; int mn = 255, mx = 0, med = 0, n = 0, distinct = 0;
    for (int i = 0; i < 256; i++) h[i] = 0;
    for (unsigned i = 0; i < O705_SCOPE_BINS; i++) { h[b[i]]++; if (b[i] < mn) mn = b[i]; if (b[i] > mx) mx = b[i]; }
    for (int i = 0; i < 256; i++) distinct += h[i] != 0;
    while (med < 255 && n + h[med] <= (int)O705_SCOPE_BINS / 2) n += h[med++];
    say("%s: min %d median %d max %d, %d distinct values (0.5 dB a unit: %d dBFS median)", what, mn, med, mx, distinct, med / 2 - 160);
}
static void c_scope(const char *a)
{
    if (streq(a, "dump")) {
        char l[8 * 3 * 4 + 8]; int k;
        say("scope frame seq %u span %u flags %02x (header of the last frame the RT-core put in the ring)", rx_scope_last_seq, rx_scope_last_span, rx_scope_last_flags);
        for (unsigned i = 0; i < O705_SCOPE_BINS; i += 24) {
            k = 0;
            for (unsigned j = i; j < i + 24 && j < O705_SCOPE_BINS; j++) k += snprintf_(l + k, (int)sizeof l - k, "%02x ", rx_scope_last[j]);
            say("  %3u: %s", i, l);
        }
        stats("bins", rx_scope_last);
    } else if (streq(a, "ui")) {
        say("app: scope %s %s, screen %d, span %d, REF offset %d dB, floor %d (bin units), range index %d, speed 2D %d 3D %d", rad_scope ? "ON" : "off",
            rad_scope3d ? "3D" : "2D", ui_cur, rad_span, rad_scope_ref, rad_scope_floor, rad_scope_range, rad_wf_speed, rad_3d_speed);
        say("app: records taken %u (bad %u), frames %u, drawn %u, last drawn %u ms ago (draw %u us), waterfall lines pushed %u, LCD_FLIPs %u (%u px)",
            scope_records, scope_bad, rad_scope_frames, rad_scope_drawn, rad_scope_t_draw ? ms_now() - rad_scope_t_draw : 0u, rad_scope_us, rad_hist_lines, gfx_flips, gfx_flip_px);
        { extern uint32_t app_poll_us, app_poll_us_max, rad_3d_frames, rad_3d_px; say("app: pass %u us (longest %u us since the last `scope ui`), 3D frames %u (%u px last)", app_poll_us, app_poll_us_max, rad_3d_frames, rad_3d_px); app_poll_us_max = 0; }
        { extern uint32_t rad_prof_us[4], rad_3d_us, rad_wf_rows; extern int rad_3d_fast;     /* 20261219: docs/WATERFALL.md */
          say("app: scope draw us: spectrum %u waterfall %u 3D strip %u present %u; 3D surface %u us (%s), waterfall rows %u", rad_prof_us[0], rad_prof_us[1],
              rad_prof_us[2], rad_prof_us[3], rad_3d_us, rad_3d_fast ? "fast: every frame" : "10 a second", rad_wf_rows); }
        { extern uint32_t rad_3d_strip_max, rad_3d_strips, rad_3d_starts, rad_3d_frames, rad_3d_px;   /* 20261219v14: the radio's 3D cost per stage */
          say("app: 3D last surface: %u strips, longest strip %u us, %u px; surfaces begun %u, finished %u", rad_3d_strips, rad_3d_strip_max, rad_3d_px, rad_3d_starts, rad_3d_frames); }
        { extern int rad_mpop, rad_mstep, rad_step; extern uint32_t rad_mpop_t, rad_mpop_opens, rad_mpop_closes, rad_mpop_timeouts, rad_mpop_resets;
          say("app: MULTI pop-up %s (last activity %d ms ago), opened %u closed %u (by the 10 s time-out %u), activity %u; MULTI step %s%d Hz (VFO step %d)", rad_mpop ? "OPEN" : "closed",
              rad_mpop ? (int)(ms_now() - rad_mpop_t) : -1, rad_mpop_opens, rad_mpop_closes, rad_mpop_timeouts, rad_mpop_resets, rad_mstep ? "" : "Auto ", rad_mstep ? rad_mstep : rad_step * 10, rad_step); }   /* v02 */
        stats("app last frame", rad_scope_bins);
        stats("app last waterfall line", rad_hist_last);
    } else say("usage: scope dump | scope ui");
}
/* ---- v06: `dsp words | report` (the IF-DSP's state as the link sees it - compare with diag's `ifdsp words` / `ifdsp peek` on the
 * same radio), `panel off|on` and `app pause|run` (bisect aids: stop the panel / supply polling, stop the application's drawing) */
#include "ifdsp.h"
#include "images.h"
int panel_off, app_paused;
static void sayv(const char *fmt, ...) { char b[200]; va_list ap; va_start(ap, fmt); vsnprintf_(b, (int)sizeof b, fmt, ap); va_end(ap); say("%s", b); }
extern int rx_pavg_db100(uint32_t f);       /* rx.c: 10 log10 of a positive float, hundredths of a dB */
static void db_txt(char *o, int cap, uint32_t f, int how)   /* 20261216v07: float bits -> "-41.0" (how 1: a power, -1: an amplitude = 20 log10; 0: no reply) */
{
    int d;
    if (!how) { snprintf_(o, cap, "none"); return; }
    if (!(f & 0x7F800000u) || (f >> 31)) { snprintf_(o, cap, "-inf"); return; }
    d = rx_pavg_db100(f) * (how < 0 ? 2 : 1);
    d = d < 0 ? d - 5 : d + 5;                                  /* (tenths, rounded) */
    snprintf_(o, cap, "%s%d.%d", d < 0 ? "-" : "", (d < 0 ? -d : d) / 100, ((d < 0 ? -d : d) / 10) % 10);
}
static void c_dsp(const char *a)
{
    if (streq(a, "words")) {
        char l[120]; int k = 0;
        for (int i = 0; i < IFD_NWORDS; i++) {
            k += snprintf_(l + k, (int)sizeof l - k, "%08x ", ifd.w[i]);
            if (i % 9 == 8 || i == IFD_NWORDS - 1) { say("  %s", l); k = 0; }
        }
        say("sent %u refused %u resent %u; status polls %u replies %u, raw %u", ifd.sent, ifd.refused, mif_resent, ifd.m.polls, ifd.m.replies, ifd.m.raw);
    } else if (streq(a, "report")) {
        if (!rx_running()) { say("dsp: the receiver is not running"); return; }
        ifd_report(sayv);
        if (img_dsp_crc_seen == IMG_DSP_USBIF_CRC) {
            uint32_t drops;
            if (ifd_dbg_raw(0xE0000082u, &drops)) say("ifdsp peek: E0000082 -> %08x  USB output frames dropped", drops);
            else say("ifdsp peek: E0000082 -> no reply  USB output frames dropped");
        }
    } else if (streq(a, "bt")) {                /* 20261216v06: the headset mic (BT MOD, IC301 LIN1 -> SPORT0 A L) as our IF-DSP sees it:
                                                 * E6E peak since the last read, E6F mean square (~0.5 s), E70 flags + words read (CONTRACT 7.1) */
        uint32_t pk, ms, fl;
        if (!rx_running()) { say("dsp: the receiver is not running"); return; }
        if (!ifd_dbg_raw(0xE000006Eu, &pk) || !ifd_dbg_raw(0xE000006Fu, &ms) || !ifd_dbg_raw(0xE0000070u, &fl)) { say("dsp bt: no reply"); return; }
        { union { uint32_t u; float f; } a1 = { pk }, a2 = { ms };
          int p6 = (int)(a1.f * 1000000.0f), m9 = (int)(a2.f * 1.0e9f);
          say("dsp bt: BT MOD peak %d.%06d FS (%08x), mean square %d e-9 (%08x); SPORT0 A %s, BTON %u, BTSEL %u, words read %u (word 00 %08x, 01 %08x)",
              p6 / 1000000, p6 % 1000000, pk, m9, ms, fl >> 31 ? "ON" : "off", (unsigned)(fl >> 30) & 1u, (unsigned)(fl >> 29) & 1u, (unsigned)(fl & 0x1FFFFFFFu), ifd.w[0], ifd.w[1]); }
        {   /* 20261216v07 (IF-DSP 25Q): the RMS of BT MOD in dBFS, the gain in effect (E71 = 80000000 | dB) and the BT term at the mix (E72 =
             * E6F x gain^2, the level the transmit chain gets); then the chain's own readbacks (25O and before: E5A modulator input mean
             * square re the mode's full scale, E5B / E5C limiter gain now / lowest since the key, E5F lowest after-modulator ALC bound).
             * Speech wants about -20..-15 dBFS at the mix. A debug read while keyed is one link word (the monitor batch is off by default). */
            uint32_t g = 0, mx = 0, mi = 0, l = 0, lm = 0, al = 0; char t1[16], t2[16], t3[16], t4[16], t5[16], t6[16];
            int hg = ifd_dbg_raw(0xE0000071u, &g) && (g >> 31) && (g & 0x7FFFFF00u) == 0, hm = hg && ifd_dbg_raw(0xE0000072u, &mx);
            int ha = ifd_dbg_raw(0xE000005Au, &mi), hl = ifd_dbg_raw(0xE000005Bu, &l), hlm = ifd_dbg_raw(0xE000005Cu, &lm), hal = ifd_dbg_raw(0xE000005Fu, &al);
            db_txt(t1, sizeof t1, ms, 1); db_txt(t2, sizeof t2, mx, hm); db_txt(t3, sizeof t3, mi, ha);
            db_txt(t4, sizeof t4, l, -hl); db_txt(t5, sizeof t5, lm, -hlm); db_txt(t6, sizeof t6, al, -hal);
            if (hg) say("dsp bt: BT MOD RMS %s dBFS, gain +%u dB (E71 %08x) -> at the mix RMS %s dBFS (E72; speech wants about -20..-15)", t1, (unsigned)(g & 0xFFu), g, t2);
            else say("dsp bt: BT MOD RMS %s dBFS; no gain word (E71 %08x): an IF-DSP image before 25Q (BT MOD x 1.0 into the mix)", t1, g);
            say("dsp bt: transmit chain: modulator input %s dBFS (E5A), limiter %s dB now (E5B), lowest %s dB (E5C), ALC bound lowest %s dB (E5F)", t3, t4, t5, t6);
        }
    } else if (streq(a, "codec")) {            /* 20261218v17 (IF-DSP 25U): the codec board variant and the codec register writes of the
                                                 * IF-DSP's start (dsp/src/board.inc twi_wr log: E0000022 count, E23..E4A / E74..E7B entries) */
        uint32_t n, e;
        int b;
        if (!rx_running()) { say("dsp codec: the receiver is not running"); return; }
        b = rx_codec_board();
        if (b < 0) say("dsp codec: board variant: no answer (IF-DSP image before 25U)");
        else say("dsp codec: board variant (straps FLAG11 / FLAG12 = %u / %u): IC251 (speaker / mic) %s, IC301 (USB / BT) %s", b & 1, (b >> 1) & 1,
                 (b & 1) ? "AK4951 at 0x12" : "ICOM's 0x18 codec", (b & 2) ? "AK4951 at 0x12" : "ICOM's 0x18 codec");
        if (!ifd_dbg_raw(0xE0000022u, &n)) { say("dsp codec: write log: no answer"); return; }
        say("dsp codec: %u register writes logged; per write the raw TWIIRPTL low byte after it (bit 4 MCOM done, bit 5 MERR) and whether the "
            "wait ran out - raw, not judged: on the owner's working radio (AK4951) every write reads MERR set", n);
        for (uint32_t k = 0; k < n && k < 48u; k++) {
            if (!ifd_dbg_raw(k < 40u ? 0xE0000023u + k : 0xE0000074u + (k - 40u), &e)) { say("  %2u: no answer", k); continue; }
            say("  %2u: reg %02x = %02x  TWIIRPTL %02x%s%s%s", k, e >> 24, (e >> 16) & 0xFFu, e & 0xFFu, (e & 0x10u) ? " MCOM" : "",
                (e & 0x20u) ? " MERR" : "", (e & 0x100u) ? " WAIT RAN OUT" : "");
        }
    } else say("usage: dsp words | dsp report | dsp bt | dsp codec");
}
/* ---- v08: `touch` - the last touch sample as the RT-core read it (raw 12-bit X / Y of IC41, its screen point by ICOM's conversion
 * with the table in use: this radio's from the EEPROM or the stock one - 20261216v04) and what the application hit with its last
 * touch-down; the last panel key events (read only, a service aid) */
extern uint16_t input_t_raw[2]; extern int input_t_xy[2]; extern uint32_t input_t_ms, input_t_downs;
extern uint16_t input_kh_code[8]; extern uint8_t input_kh_act[8]; extern uint32_t input_kh_ms[8], input_kh_n;
extern int ui_last_touch[6]; extern const char *ui_last_touch_text;
int rad_console_freq(const char *arg, char *o, int cap);       /* app/radio.c (v23) */
int rad_console_span(const char *arg, char *o, int cap), rad_console_ref(const char *arg, char *o, int cap);   /* app/radio.c (v24) */
static void c_touch(void)
{
    const uint16_t *t = cal_touch();
    say("touch: last sample raw X %u Y %u (0x%x / 0x%x) -> screen %d, %d, %u ms ago; touch-downs %u",
        input_t_raw[0], input_t_raw[1], input_t_raw[0], input_t_raw[1], input_t_xy[0], input_t_xy[1], input_t_ms ? ms_now() - input_t_ms : 0u, input_t_downs);
    say("touch: calibration %s t=%03x %03x %03x %03x %03x %03x %03x %03x (ICOM's: points 25 px inside the edges, x 25 / 454, y 25 / 246)",
        cal_touch_from_eeprom() ? "from EEPROM (this radio's)" : "stock defaults", t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7]);
    say("touch: app's last touch-down at %d, %d on screen %d: widget %d type %d tap action %d text '%s'", ui_last_touch[0], ui_last_touch[1], ui_last_touch[2],
        ui_last_touch[3], ui_last_touch[4], ui_last_touch[5], ui_last_touch_text ? ui_last_touch_text : "");
    for (uint32_t i = input_kh_n > 8 ? input_kh_n - 8 : 0; i < input_kh_n; i++)
        say("key: code %02x %s at %u ms", input_kh_code[i & 7u], input_kh_act[i & 7u] == 0 ? "PRESS" : input_kh_act[i & 7u] == 1 ? "HOLD" : "RELEASE", input_kh_ms[i & 7u]);
}
/* ---- 20261220v78: `ref duty|ppm|off|stock|trim` / `refosc` - the reference trim REFV (rtcore/ref.c) */
static void ref_say(const char *a)
{
    static char d[900]; char *s0 = d;
    extern int ref_console(const char *a, char *o, int cap);
    ref_console(a, d, sizeof d);
    for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; }
}
static void prompt(void) { out("fw> ", 4); }
static void run(char *l)
{
    char *a;
    while (*l == ' ') l++;
    for (a = l; *a && *a != ' '; a++) { }
    if (*a) { *a++ = 0; while (*a == ' ') a++; }
    con_cmds++;
    if (!*l) { prompt(); return; }
    if (streq(l, "ver") || streq(l, "version")) c_ver();
    else if (streq(l, "status")) c_status();
    else if (streq(l, "log")) c_log();
    else if (streq(l, "screenshot") || streq(l, "shot")) c_shot(a);
    else if (streq(l, "bootmenu") || streq(l, "blmenu")) c_bootmenu();
    else if (streq(l, "reboot")) leave("reboot");
    else if (streq(l, "touch")) c_touch();
    else if (streq(l, "cw")) { char d[300]; if (streq(a, "on") || streq(a, "off")) cw_practice(streq(a, "on")); cw_describe(d, sizeof d); say("cw: %s", d); cw_lat_describe(d, sizeof d); say("cw: %s", d); }
    else if (streq(l, "rx") && streq(a, "restart")) { if (!rx_running()) say("rx: not running"); else { int r; tx_link_main++; r = rx_restart(4); tx_link_main--; say("rx: restarted, status %d", r); } }
    else if (streq(l, "rx") && (streq(a, "mute on") || streq(a, "mute off"))) {   /* v07: the speaker from the console (night rule of the bench; the app's MUTE state is not changed) */
        uint8_t v = streq(a, "mute on"); int d = 0, r = rx_command(O705_MSG_SET_MUTE, &v, 1, &d);
        say("rx: mute %s: status %d", v ? "on" : "off", r);
    }
    else if (streq(l, "rx") && a[0] == 'e' && a[1] == 'q' && (!a[2] || a[2] == ' ')) { char d[240]; rx_eq_console(a + 2, d, sizeof d); say("%s", d); }   /* v21: the receive equalizer */
    else if (streq(l, "poweroff")) { say("poweroff: deep standby now (wake: POWER key)"); out("=DONE\r\n\r\n", 9); power_off("console poweroff"); }
    else if (streq(l, "charger")) { static char d[1400]; char *s0 = d; pw_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261216: the charge manager (power.c) */
    else if (streq(l, "state")) { static char d[1200]; char *s0 = d; eepcfg_state_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261218v25: the operating state kept over power-off (eepcfg.c) */
    else if (streq(l, "scope")) c_scope(a);
    else if (streq(l, "dsp")) c_dsp(a);
    else if (streq(l, "panel") && (streq(a, "off") || streq(a, "on"))) { panel_off = streq(a, "off"); say("panel: key / touch / supply polling %s", panel_off ? "OFF (POWER key and knobs only)" : "on"); }
    else if (streq(l, "tx")) {                                    /* v13: the transmit client (tx.c tx_console: through the API path, every check / interlock) */
        static char d[3600]; char *s0 = d;                        /* (v17: 2400, the mic monitor's split line; v22: 3200, the 23Y blank line; 20261225 (issue 12): 3600, the CESSB line) */
        tx_console(a, d, sizeof d);
        for (char *q = d; ; q++) if (*q == '\n' || !*q) { char c = *q; *q = 0; if (*s0) say("%s", s0); if (!c) break; s0 = q + 1; }
    }
    else if (streq(l, "send")) {                                  /* 20261218v29: the SEND jack (= `tx send`) */
        char d[900]; char *s0 = d;
        tx_console("send", d, sizeof d);
        for (char *q = d; ; q++) if (*q == '\n' || !*q) { char c = *q; *q = 0; if (*s0) say("%s", s0); if (!c) break; s0 = q + 1; }
    }
    else if (streq(l, "freq")) { char d[200]; rad_console_freq(a, d, sizeof d); say("%s", d); }   /* v23: tune as the UI does */
    else if (streq(l, "span")) { char d[240]; rad_console_span(a, d, sizeof d); say("%s", d); }   /* v24: the scope span as the SPAN key */
    else if ((streq(l, "ref") && *a >= 'a' && *a <= 'z') || streq(l, "refosc")) ref_say(a);  /* 20261220v78: the TCXO trim: ref duty|ppm|off|stock|trim */
    else if (streq(l, "ref")) { char d[120]; rad_console_ref(a, d, sizeof d); say("%s", d); if (!*a) ref_say(""); }   /* v24: the scope REF offset; bare `ref`: + the TCXO trim */
    else if (streq(l, "vfo")) { char d[300]; vfo_describe(d, sizeof d); say("%s", d); vfo_dup_describe(d, sizeof d); say("%s", d); }   /* 0.9: split / RIT / dTX / XFC (vfo.c); 20261225: duplex */
    else if (streq(l, "digi") || streq(l, "iq") || streq(l, "iqw") || streq(l, "datv") || streq(l, "utc")) {          /* M3: main/firmware/dg dg_console, rtcore/iq.c, rtcore/utc.c */
        static char d[2048]; char *s0 = d;
        if (streq(l, "digi") && streq(a, "selftest")) dg_selftest(d, sizeof d);      /* (M3-LEAD: NEON FFT check) */
        else if (streq(l, "digi")) dg_console(a, d, sizeof d); else if (streq(l, "iq")) iq_console(a, d, sizeof d);
        else if (streq(l, "iqw")) iqw_console(a, d, sizeof d); else if (streq(l, "datv")) datv_console(a, d, sizeof d);   /* wide IQ (rtcore/iqw.c), DVB-S (rtcore/datv.c) */
        else utc_console(a, d, sizeof d);
        for (char *q = d; ; q++) if (*q == '\n' || !*q) { char c = *q; *q = 0; if (*s0) say("%s", s0); if (!c) break; s0 = q + 1; }
    }
    else if (streq(l, "accel") || streq(l, "gps")) {             /* 20261220: the accelerometer (rtcore/accel.c), the GPS receiver for its screen (gps_inc.c) */
        static char d[2400]; char *s0 = d;
        extern int accel_console(const char *a, char *o, int cap); extern int gps_console(const char *a, char *o, int cap);
        if (streq(l, "accel")) accel_console(a, d, sizeof d); else gps_console(a, d, sizeof d);
        for (char *q = d; ; q++) if (*q == '\n' || !*q) { char c = *q; *q = 0; if (*s0) say("%s", s0); if (!c) break; s0 = q + 1; }
    }
    else if (streq(l, "mod")) { static char d[1600]; char *s0 = d; extern int mod_console(const char *a, char *o, int cap); mod_console(a, d, sizeof d);   /* 20261219: loadable modules (rtcore/mod.c) */
        for (char *q = d; ; q++) if (*q == '\n' || !*q) { char c = *q; *q = 0; if (*s0) say("%s", s0); if (!c) break; s0 = q + 1; } }
    else if (streq(l, "rec") || streq(l, "play")) { static char d[900]; char *s0 = d; rec_console(l, a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261225 (issue 7): the tape recorder (rtcore/rec.c) */
    else if (streq(l, "apath")) { static char d[700]; char *s0 = d; apath_describe(d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261219v12: the CPU audio paths (rtcore/apath.c, txa.c) */
    else if (streq(l, "rds")) { static char d[900]; char *s0 = d; dg_rds_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261218v33: RDS in WFM (main/firmware/dg/dg_rds.c) */
    else if (streq(l, "fdv")) { static char d[1200]; extern int fdv_console(const char *a, char *o, int cap); fdv_console(a, d, sizeof d); say("%s", d); }   /* 20261218: FreeDV (main/firmware/fdv) */
    else if (streq(l, "time")) {                                  /* 20261218: the UTC sources (rtcore/utc.c) + `time lf dcf77|eczas|stop|status` (app/timesync.c) */
        static char d[2400]; char *s0 = d; int n;
        extern int ts_console(const char *a, char *o, int cap);
        if (a[0] == 'l' && a[1] == 'f' && (!a[2] || a[2] == ' ')) n = ts_console(a + 2, d, sizeof d);
        else { n = utc_console(a, d, sizeof d); if (n < (int)sizeof d - 2) { d[n++] = '\n'; ts_console("", d + n, (int)sizeof d - n); } }
        for (char *q = d; ; q++) if (*q == '\n' || !*q) { char c = *q; *q = 0; if (*s0) say("%s", s0); if (!c) break; s0 = q + 1; }
    }
    else if (streq(l, "civ") && streq(a, "on") && src == 1) say("civ on: on the USB console only (it turns that port over)");
    else if (streq(l, "civ") && streq(a, "on")) { say(usbcon_civ_on() ? "civ: this port is now the CI-V / framed API port (address A4) until DTR drops; a non-protocol byte gives the console back" : "civ: FAILED: no session slot"); }   /* M4 fallback */
    else if (streq(l, "ext")) { char d[1200]; char *s0 = d; ext_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* M4: `ext status` */
    else if (streq(l, "wlan")) { char d[1200]; char *s0 = d; wlansvc_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* M4 WP-C: `wlan status` (never a secret) */
    else if (streq(l, "rbn")) { char d[300]; rbn_console(a, d, sizeof d); say("%s", d); }   /* 20261219: the CW skimmer telnet server (rbn.c) */
    else if (streq(l, "spot")) { char d[1000]; char *s0 = d; extern int spot_console(const char *a, char *o, int cap); spot_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261218: the spot reporter (spot.c) */
    else if (streq(l, "ota")) { static char d[1800]; char *s0 = d; extern int ota_console(const char *a, char *o, int cap); ota_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261224: the online update (ota.c, docs/OTA.md) */
    else if (streq(l, "mic")) { static char d[1200]; char *s0 = d; extern int mickey_console(const char *a, char *o, int cap); mickey_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261225: the HM-243 keys (mickey.c) */
    else if (streq(l, "mem")) { static char d[8200]; char *s0 = d; memch_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261225: the memory channels (memch.c): mem [load|save] */
    else if (streq(l, "dvdsp")) { static char d[2400]; char *s0 = d; dvdsp_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* 20261219v02: the DV-DSP coprocessor (dvdsp.c) */
    else if (streq(l, "bt")) { char d[1600]; char *s0 = d; btsvc_console(a, d, sizeof d); for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; } }   /* M4 BT: `bt status|on|off|discoverable` (RAM only, never the PIN) */
    else if (streq(l, "rf")) { char d[400]; rfp_ovr_console(a, d, sizeof d); say("%s", d); }   /* 20261222v95: `rf ovr` - a RAM-only receive-word override of the current HF row (4 m front-end experiment) */
    else if (streq(l, "idle")) { char d[300]; extern int idle_console(const char *a, char *o, int cap); idle_console(a, d, sizeof d); say("%s", d); }   /* 20261222v94: auto power-off / backlight timer state (app/idle.c); RAM-only overrides */
    else if (streq(l, "app") && (streq(a, "pause") || streq(a, "run"))) { app_paused = streq(a, "pause"); say("app: %s", app_paused ? "PAUSED (no events taken, nothing drawn)" : "running"); }
    else if (streq(l, "sd")) {                                    /* v89: card info / ls / del / streamed upload (rtcore/sdput.c) */
        static char d[2400]; char *s0 = d; int started;
        extern int sdput_console(const char *a, int usb, char *o, int cap);
        started = sdput_console(a, src == 0, d, sizeof d);
        for (char *q = d; ; q++) if (*q == '\n' || !*q) { char ch = *q; *q = 0; if (*s0) say("%s", s0); if (!ch) break; s0 = q + 1; }
        if (started) return;                                      /* (binary data follows: =DONE and the prompt come at its end) */
    }
    else if (streq(l, "ui")) {                  /* 20261222v96: `ui` = the screen shown and the METER screen's drawing cost; `ui screen <NAME>` shows a
                                                 * screen (as a tap would: nothing stored) - a bench aid for screenshots and timings without the touch panel */
        extern const char *const ui_scr_name[]; extern const int ui_scr_n; extern int ui_cur, ui_home; void ui_go(int s);
        extern uint32_t am_frames, am_us, am_us_max, am_face_us, am_face_pass_us, am_px; extern int am_pm, am_pk_pm, am_peak_on;
        if (a[0] == 's' && a[1] == 'c' && a[2] == 'r' && a[3] == 'e' && a[4] == 'e' && a[5] == 'n' && a[6] == ' ') {
            int k = -1;
            for (int i = 0; i < ui_scr_n; i++) if (streq(a + 7, ui_scr_name[i])) k = i;
            if (k < 0) say("ui: no screen '%s'", a + 7); else { ui_go(k); say("ui: screen %s", ui_scr_name[k]); }
        } else if (a[0] == 's' && a[1] == 'w' && a[2] == 'e' && a[3] == 'e' && a[4] == 'p' && a[5] == ' ' && a[6] >= '1' && a[6] <= '9') {
            extern uint32_t am_sweep_t0, am_sweep_ms; uint32_t n = 0;
            for (const char *q = a + 6; *q >= '0' && *q <= '9' && n < 600; q++) n = n * 10 + (uint32_t)(*q - '0');
            am_sweep_t0 = ms_now(); am_sweep_ms = n * 1000u; am_us_max = 0;
            say("ui: METER needle swept for %u s (a 2 s triangle over the scale, UI only); needle moves now %u", n, am_frames);
        } else {
            say("ui: screen %s, home %s", ui_scr_name[ui_cur], ui_scr_name[ui_home]);
            say("ui: METER face %u us (longest pass %u us); needle moves %u, last %u us, longest %u us (since the last `ui`), last %u px; needle %d, peak %d per mille, peak needle %s",
                am_face_us, am_face_pass_us, am_frames, am_us, am_us_max, am_px, am_pm, am_pk_pm, am_peak_on ? "on" : "off");
            am_us_max = 0;
        }
    }
    else if (streq(l, "help") || streq(l, "?")) { say("commands: ver | status | scope dump|ui | log | screenshot [usb|info|front|back|plane N] | bootmenu | reboot | poweroff | touch | cw [on|off] | rx restart | rx mute on|off | rx eq L M H|on|off | dsp words|report | panel off|on | app pause|run | vfo | wlan status | freq [<Hz> [mode]] | span [0..8] | ref [-30..30] | tx enable on|off, power N, tune <s>, mode usb|lsb|cw|am|fm, key <s> [tone|twotone], scope on|off|nodraw, off, status, help | civ on | ext status | time [status|source <m>|ntp|lf dcf77|eczas|stop] | spot [stat|send]   (service console)"); say("commands: state [save]   (20261218v25: the operating state kept over power-off)"); say("commands: ref duty 0..511|ppm <x>|off|stock|trim <n> (alias refosc; bare ref shows it too)   (20261220v78: the TCXO reference trim REFV, RAM only except trim)"); say("commands: accel [on|off|zero|clear] | gps [sats]   (20261220: the accelerometer KX123, the GPS receiver's satellites)"); say("commands: sd [info] | sd ls [dir] | sd del <path> | sd put2 <path> <size> <sha256>   (20261221v89: the card; put2 = streamed upload, tools/svcfile.py put)"); say("commands: dvdsp on [Mbit/s]|off|status|ping|bench [bytes] [n]|busy <ms>|sleep|wake|clock 98|196|rate N   (20261219v02: the DV-DSP coprocessor, phase 1)"); say("commands: idle [bl|apo <s>|off|wake]   (20261222v94: the auto power-off / backlight timer; bl / apo = a RAM-only override in seconds for a bench test)"); say("commands: ui [screen <NAME>|sweep <s>]   (20261222v96: the screen shown, the METER screen's drawing cost; show a screen, nothing stored; sweep the METER needle)"); say("commands: ota [stat] | check | list | get <tag> [bl] | cancel | ca [del]   (20261224: the online update from GitHub Releases, docs/OTA.md)"); say("commands: rec [stat]|start|stop|ls | play <name>|stop   (20261225: the tape recorder, \\OPEN705\\REC\\*.WAV)"); say("commands: mic [clear]   (20261225: the HM-243 keys A / B / UP / DN on AN6: line, key, the levels held since `mic clear`)"); say("commands: mem [load|save]   (20261225: the memory channels, \\OPEN705\\MEMORY.CSV; vfo shows the duplex)"); }
    else say("unknown command '%s' (help)", l);
    out("=DONE\r\n\r\n", 9);
    prompt();
}

/* 20261219v08: `dvdsp on` runs for seconds (thousands of RSPI3 words, the DSP boot): it calls this to keep the USB CDC and the WLAN
 * console link served meanwhile (radio run 3: its answer never reached the console capture) */
extern void (*dvdsp_pump)(void);
static void con_pump(void) { if (con_up) con_poll(); if (wlancon_connected()) wlancon_pump(); }
void console_init(void)
{
    con_up = con_init() == 0;
    dvdsp_pump = con_pump;
    log_printf("console: USB CDC service console %s", con_up ? "up (ver, status, log, screenshot, bootmenu, reboot)" : "NOT up (USB0 controller)");
}
static int has(const char *s, const char *w) { for (; *s; s++) { int i = 0; while (w[i] && s[i] == w[i]) i++; if (!w[i]) return 1; } return 0; }
uint32_t con_echo_drops;                    /* (tests) echoed banner lines dropped / echoed prompts taken off a command (tty echo) */
static void usb_poll(void)
{
    char c[64]; int n;
    static int was;
    if (!con_up) return;
    con_poll();
    if (usbcon_fallback) return;                                   /* M4: `civ on` - the port is the CI-V / API engine's (usbcon.c) */
    { extern int sdput_poll(void); if (sdput_poll()) return; }     /* v89: an `sd put2` runs (rtcore/sdput.c): the input is its data */
    if (con_connected() != was) { was = con_connected(); if (was) { say("open705 %s service console (help)", rt_version()); prompt(); ln = 0; } }
    n = con_read(c, sizeof c);
    /* 20261220 (bench: the first command after opening the port was sometimes lost): a Linux tty echoes what arrives until the
     * program has switched it to raw mode - the banner and the prompt came back as typed input, so the first real command became
     * "open705 ... fw> ver" = unknown. A line that is the echoed banner is dropped, an echoed prompt in front of a command is
     * taken off (counted); a session starts with an empty line. */
    for (int i = 0; i < n; i++) {
        if (c[i] == '\r' || c[i] == '\n') {
            char *l = line;
            out("\r\n", 2); line[ln] = 0; ln = 0;
            if (!strncmp(l, "open705 ", 8) && has(l, "service console")) { con_echo_drops++; continue; }
            while (!strncmp(l, "fw> ", 4)) { l += 4; con_echo_drops++; }
            run(l);
        }
        else if (c[i] == 0x7F || c[i] == 0x08) { if (ln) { ln--; out("\b \b", 3); } }
        else if (c[i] >= 0x20 && c[i] < 0x7F && ln < (int)sizeof line - 1) { line[ln++] = c[i]; out(&c[i], 1); }
    }
}
/* 20261218 (owner): the same console over WLAN (wlansvc.c, tcp 50706): no echo (the client's own line editing - nc / telnet),
 * CR LF = one line end, telnet negotiation (IAC ...) skipped */
static char wline[96];
static int wln;
static void wlan_poll(void)
{
    char c[64]; int n;
    static int was, cr;
    static uint8_t iac;                     /* 1: after IAC, 2: skip one option byte, 3: inside a sub-negotiation until IAC SE */
    if (wlancon_connected() != was) {
        was = wlancon_connected(); wln = 0; iac = 0; cr = 0;
        if (was) { src = 1; say("open705 %s service console over WLAN (help)", rt_version()); prompt(); src = 0; }
    }
    if (!was) return;
    n = wlancon_read(c, sizeof c);
    for (int i = 0; i < n; i++) {
        uint8_t b = (uint8_t)c[i];
        if (iac == 1) { iac = b >= 251u && b <= 254u ? 2 : b == 250u ? 3 : 0; continue; }
        if (iac == 2) { iac = 0; continue; }
        if (iac == 3) { if (b == 0xFFu) iac = 4; continue; }
        if (iac == 4) { iac = b == 240u ? 0 : 3; continue; }
        if (b == 0xFFu) { iac = 1; continue; }
        if (b == '\n' && cr) { cr = 0; continue; }
        cr = b == '\r';
        if (b == '\r' || b == '\n') { wline[wln] = 0; wln = 0; src = 1; run(wline); src = 0; }
        else if (b == 0x7F || b == 0x08) { if (wln) wln--; }
        else if (b >= 0x20 && b < 0x7F && wln < (int)sizeof wline - 1) wline[wln++] = (char)b;
    }
}
void console_poll(void)
{
    usb_poll();
    wlan_poll();
}
