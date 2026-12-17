/* open705 diagnostic firmware - screenshot over the console (SHOT.md).
 *
 *   screenshot info            the scan-out configuration read back from the LCD controller (VDC5 channel 0)
 *   screenshot usb             the picture as a 24-bit BMP, base64 between SHOT-BEGIN / SHOT-END lines (tools/screenshot705.py)
 *   screenshot [<file>]        the same BMP to the SD card; no name: \OPEN705\SHOTnnnn.BMP, first free number
 *   (alias: shot)
 *
 * What is read: the frame buffer of the topmost graphics plane that the controller is programmed to show - base
 * address, stride, size and pixel format come from the VDC5 registers at the moment of the command, not from this
 * firmware's own variables. Only read accesses: nothing of the display is changed. The work is done line by line with
 * bg_poll() in between (console, audio stream pump, watchdog), so a running receiver keeps its audio.
 * The SD form follows the rule of this image: no SD transfer while the switched rails are on (out.c). */
#include "diag.h"
#include "fatfs/ff.h"
#include "fsg.h"

#define VDC5_BASE   0xFCFF7400u
#define PANEL_CLK   0xFCFF7A98u         /* 16 bit: bit 8 = PANEL_ICKEN */
#define STBCR9_REG  0xFCFE0438u         /* bit 1 set = VDC5 channel 0 stopped */
#define RAM_LO      0x20000000u
#define RAM_HI      0x20A00000u
#define MAX_W       1024u
#define MAX_H       1024u
/* plane register offsets: +0x04 FLM_RD, +0x0C FLM2 (base), +0x10 FLM3 (stride), +0x18 FLM5 (lines), +0x1C FLM6 (format, width),
 * +0x20 AB1 (display select), +0x24 AB2 (vertical window), +0x28 AB3 (horizontal window) */
static const struct { const char *name; uint32_t off; } plane[4] = { { "GR0", 0x200 }, { "GR1", 0x900 }, { "GR2", 0x300 }, { "GR3", 0x380 } };  /* bottom first */

struct scan { uint32_t rd, base, stride, w, h, fmt, swap, sel, vs, vw, hs, hw; };

static int vdc5_clocked(void) { return !(REG8(STBCR9_REG) & 0x02u); }
static void plane_read(int i, struct scan *s)
{
    uint32_t b = VDC5_BASE + plane[i].off, f6 = REG32(b + 0x1C);
    s->rd = REG32(b + 0x04) & 1u;
    s->base = REG32(b + 0x0C);
    s->stride = (REG32(b + 0x10) >> 16) & 0x7FFFu;
    s->h = ((REG32(b + 0x18) >> 16) & 0x7FFu) + 1u;
    s->w = ((f6 >> 16) & 0x7FFu) + 1u; s->fmt = f6 >> 28; s->swap = (f6 >> 10) & 7u;
    s->sel = REG32(b + 0x20) & 3u;
    s->vs = (REG32(b + 0x24) >> 16) & 0x7FFu; s->vw = REG32(b + 0x24) & 0x7FFu;
    s->hs = (REG32(b + 0x28) >> 16) & 0x7FFu; s->hw = REG32(b + 0x28) & 0x7FFu;
}
static int plane_shown(const struct scan *s) { return s->rd && s->sel >= 2u && s->base && s->stride; }
static const char *fmt_name(uint32_t f)
{
    static const char *const n[] = { "RGB565", "RGB888", "ARGB1555", "ARGB4444", "ARGB8888", "CLUT8", "CLUT4", "CLUT1", "YCbCr422", "YCbCr444", "RGBA5551", "RGBA8888" };
    return f < sizeof n / sizeof n[0] ? n[f] : "?";
}

/* the plane a screenshot is taken from: -1 = none shown (why = text) */
static int pick(struct scan *s, int *shown, const char **why)
{
    int top = -1;
    *shown = 0;
    if (!vdc5_clocked()) { *why = "the LCD controller (VDC5) has no clock: no picture is scanned out"; return -1; }
    for (int i = 0; i < 4; i++) { struct scan t; plane_read(i, &t); if (plane_shown(&t)) { top = i; (*shown)++; } }
    if (top < 0) { *why = "no graphics plane is shown (frame buffer read off or display select < 2)"; return -1; }
    plane_read(top, s);
    if (s->fmt != 0u) { *why = "the plane's pixel format is not RGB565"; return -1; }
    if (s->swap != 6u) { *why = "the plane's byte order (read swap) is not the 16-bit little-endian one"; return -1; }
    if (s->w > MAX_W || s->h > MAX_H || s->stride < 2u * s->w) { *why = "the plane's size / stride is not usable"; return -1; }
    if (s->base < RAM_LO || s->base >= RAM_HI || s->stride * (s->h - 1u) + 2u * s->w > RAM_HI - s->base) { *why = "the plane's frame buffer is not in RAM"; return -1; }
    return top;
}

static void cmd_info(void)
{
    struct scan s;
    int shown, top;
    const char *why = "";
    if (!vdc5_clocked()) { dprintf("screenshot: VDC5 channel 0 has no clock (STBCR9 bit 1 set): registers not readable, no picture"); return; }
    dprintf("screenshot: VDC5 channel 0 clocked, panel clock %s (register %04x)", REG16(PANEL_CLK) & 0x100u ? "on" : "OFF", REG16(PANEL_CLK));
    for (int i = 3; i >= 0; i--) {
        plane_read(i, &s);
        dprintf("screenshot: %s: %s (frame read %s, display select %u), base %08x, format %u %s, swap %u, %u x %u, stride %u, window x %u w %u y %u h %u",
                plane[i].name, plane_shown(&s) ? "SHOWN" : "not shown", s.rd ? "on" : "off", s.sel, s.base, s.fmt, fmt_name(s.fmt), s.swap, s.w, s.h, s.stride, s.hs, s.hw, s.vs, s.vw);
    }
    top = pick(&s, &shown, &why);
    if (top < 0) dprintf("screenshot: nothing to take: %s", why);
    else dprintf("screenshot: a screenshot reads %s: %u x %u RGB565 at %08x, stride %u%s", plane[top].name, s.w, s.h, s.base, s.stride,
                 shown > 1 ? " (more than one plane is shown: only the topmost one is read, not the mixed picture)" : "");
}

/* ---- the BMP: 54-byte header + rows bottom-up, B G R, padded to 4 bytes ---- */
static uint8_t lut5[32], lut6[64], row[MAX_W * 3u + 4u];
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t row_len(const struct scan *s) { return (3u * s->w + 3u) & ~3u; }
static void bmp_header(const struct scan *s, uint8_t *h)
{
    memset(h, 0, 54);
    h[0] = 'B'; h[1] = 'M'; put32(h + 2, 54u + row_len(s) * s->h); put32(h + 10, 54);
    put32(h + 14, 40); put32(h + 18, s->w); put32(h + 22, s->h); h[26] = 1; h[28] = 24;
    put32(h + 34, row_len(s) * s->h); put32(h + 38, 2835); put32(h + 42, 2835);
}
static void bmp_row(const struct scan *s, uint32_t k)                  /* file row k = picture line h-1-k */
{
    const uint8_t *p = (const uint8_t *)(s->base + s->stride * (s->h - 1u - k));
    uint8_t *o = row;
    for (uint32_t x = 0; x < s->w; x++, p += 2) {
        uint32_t px = p[0] | (uint32_t)p[1] << 8;
        *o++ = lut5[px & 31u]; *o++ = lut6[(px >> 5) & 63u]; *o++ = lut5[px >> 11];
    }
    while ((uint32_t)(o - row) < row_len(s)) *o++ = 0;
}

/* ---- sinks ---- */
static FIL sf;
static uint8_t to_file;
static uint8_t b64_in[57];
static uint32_t b64_n;
static const char *sink_err;
static char sink_msg[64];

static int usb_room(void)                       /* the console queue must not overflow: wait until the host has taken its half */
{
    uint32_t t0 = ms_now(), q0 = out_queued();
    while (out_queued() > 0x4000u) {
        bg_poll();
        if (abort_req()) { sink_err = "stopped by Ctrl-C"; return -1; }
        if (out_queued() < q0) { q0 = out_queued(); t0 = ms_now(); }
        else if (ms_now() - t0 > 5000u) { sink_err = "the console does not take the data (5 s without progress)"; return -1; }
    }
    return 0;
}
static int b64_line(void)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char l[80];
    int n = 0;
    if (!b64_n) return 0;
    for (uint32_t i = 0; i < b64_n; i += 3) {
        uint32_t left = b64_n - i, v = (uint32_t)b64_in[i] << 16 | (left > 1u ? (uint32_t)b64_in[i + 1] << 8 : 0u) | (left > 2u ? b64_in[i + 2] : 0u);
        l[n++] = A[v >> 18]; l[n++] = A[(v >> 12) & 63u]; l[n++] = left > 1u ? A[(v >> 6) & 63u] : '='; l[n++] = left > 2u ? A[v & 63u] : '=';
    }
    l[n++] = '\r'; l[n++] = '\n';
    b64_n = 0;
    if (usb_room()) return -1;
    con_raw(l, n);
    return 0;
}
static int sink(const uint8_t *d, uint32_t n)
{
    if (to_file) {
        UINT w = 0;
        int fr = f_write(&sf, d, n, &w);
        if (fr != FR_OK) { snprintf_(sink_msg, sizeof sink_msg, "write: FatFs error %d", fr); sink_err = sink_msg; return -1; }
        if (w != n) { sink_err = "card full"; return -1; }
        return 0;
    }
    while (n--) {
        b64_in[b64_n++] = *d++;
        if (b64_n == sizeof b64_in && b64_line()) return -1;
    }
    return 0;
}

/* header + all rows through the sink; -> 0 ok. *pcrc = CRC-32 of the pixel data (the rows as they are in the file), *fcrc of the whole file */
static int produce(const struct scan *s, uint32_t *pcrc, uint32_t *fcrc)
{
    uint8_t h[54];
    for (uint32_t i = 0; i < 32; i++) lut5[i] = (uint8_t)(i * 255u / 31u);
    for (uint32_t i = 0; i < 64; i++) lut6[i] = (uint8_t)(i * 255u / 63u);
    bmp_header(s, h);
    *pcrc = 0; *fcrc = crc32_upd(0, h, 54);
    if (sink(h, 54)) return -1;
    for (uint32_t k = 0; k < s->h; k++) {
        bmp_row(s, k);
        *pcrc = crc32_upd(*pcrc, row, row_len(s)); *fcrc = crc32_upd(*fcrc, row, row_len(s));
        if (sink(row, row_len(s))) return -1;
        bg_poll();
    }
    return to_file ? 0 : b64_line();
}

static void summary(int top, const struct scan *s, uint32_t pcrc, const char *where)
{
    dprintf("screenshot: %u x %u from %s, frame buffer %08x RGB565 stride %u -> %s, BMP 24 bit %u bytes, pixel data crc32 %08x",
            s->w, s->h, plane[top].name, s->base, s->stride, where, 54u + row_len(s) * s->h, pcrc);
}

static void cmd_usb(int top, const struct scan *s)
{
    char l[64];
    uint32_t pcrc, fcrc, size = 54u + row_len(s) * s->h, lost = out_dropped;
    int n, r;
    to_file = 0; b64_n = 0; sink_err = 0;
    if (!con_connected()) { dprintf("screenshot: FAILED: no USB console connected"); return; }
    n = snprintf_(l, sizeof l, "SHOT-BEGIN bmp %u %u %u\r\n", size, s->w, s->h);
    if (usb_room()) { dprintf("screenshot: FAILED: %s", sink_err); return; }
    con_raw(l, n);
    r = produce(s, &pcrc, &fcrc);
    if (r) n = snprintf_(l, sizeof l, "SHOT-ABORT\r\n");
    else n = snprintf_(l, sizeof l, "SHOT-END %u %08x\r\n", size, fcrc);
    con_raw(l, n);
    if (r) { abort_clear(); dprintf("screenshot: FAILED: %s", sink_err); return; }
    if (out_dropped != lost) dprintf("screenshot: WARNING: the console queue lost %u lines during the transfer: the picture is damaged, take it again", out_dropped - lost);
    summary(top, s, pcrc, "USB console");
}

static void cmd_file(int top, const struct scan *s, const char *name)
{
    char path[80];
    uint32_t pcrc, fcrc;
    int r, fr = FR_OK;
    to_file = 1; sink_err = 0;
    if (pwrs_refs || wdt_guard_on()) { dprintf("screenshot: FAILED: the SD card is not used while the switched rails are on (receiver / audio running) - use `screenshot usb`"); return; }
    r = sd_use();
    if (r == 1) { dprintf("screenshot: FAILED: no card in the slot - use `screenshot usb`"); return; }
    if (r || !sd_mounted) { dprintf("screenshot: FAILED: SD card not usable (%s)", r ? "init error" : "no FAT volume"); return; }
    f_mkdir("/OPEN705");
    if (name) {
        int n = snprintf_(path, sizeof path, "%s%s", name[0] == '/' || name[0] == '\\' ? "" : "/OPEN705/", name);
        if (n >= (int)sizeof path - 1) { dprintf("screenshot: FAILED: file name too long"); return; }
        for (char *q = path; *q; q++) if (*q == '\\') *q = '/';
        fr = f_open(&sf, path, FA_WRITE | FA_CREATE_ALWAYS);
    } else {
        for (int i = 1; i <= 9999; i++) {
            snprintf_(path, sizeof path, "/OPEN705/SHOT%04d.BMP", i);
            fr = f_open(&sf, path, FA_WRITE | FA_CREATE_NEW);
            if (fr != FR_EXIST) break;
            bg_poll();
        }
        if (fr == FR_EXIST) { dprintf("screenshot: FAILED: \\OPEN705\\SHOT0001.BMP .. SHOT9999.BMP all exist"); return; }
    }
    if (fr != FR_OK) { dprintf("screenshot: FAILED: %s: FatFs error %d", path, fr); return; }
    r = produce(s, &pcrc, &fcrc);
    fr = f_close(&sf);
    if (r || fr != FR_OK) {
        f_unlink(path);
        if (r) dprintf("screenshot: FAILED: %s: %s (no file left)", path, sink_err); else dprintf("screenshot: FAILED: %s: close: FatFs error %d (no file left)", path, fr);
        return;
    }
    for (char *q = path; *q; q++) if (*q == '/') *q = '\\';
    summary(top, s, pcrc, path);
}

int m_shot_line(const char *l)
{
    static const char *const w[] = { "screenshot", "shot" };
    for (int k = 0; k < 2; k++) {
        int i = 0;
        while (w[k][i] && l[i] == w[k][i]) i++;
        if (!w[k][i] && (l[i] == 0 || l[i] == ' ')) return 1;
    }
    return 0;
}

void m_shot_cmd(char *arg)
{
    struct scan s;
    const char *why = "";
    char *x = arg, *e;
    int shown, top;
    abort_clear();                              /* a Ctrl-C from before this line does not stop this transfer */
    while (*x == ' ') x++;
    for (e = x; *e && *e != ' '; e++) { }
    if (*e) { *e++ = 0; while (*e == ' ') e++; if (*e) { dprintf("usage: screenshot [<file>] | screenshot usb | screenshot info      (alias shot; SHOT.md)"); return; } }
    if (streq(x, "info")) { cmd_info(); return; }
    if (streq(x, "help") || streq(x, "?")) { dprintf("usage: screenshot [<file>] | screenshot usb | screenshot info      (alias shot; SHOT.md)"); return; }
    top = pick(&s, &shown, &why);
    if (top < 0) { dprintf("screenshot: FAILED: %s (screenshot info)", why); return; }
    if (shown > 1) dprintf("screenshot: note: %d planes are shown, only the topmost one (%s) is read", shown, plane[top].name);
    if (streq(x, "usb")) cmd_usb(top, &s); else cmd_file(top, &s, *x ? x : 0);
}
