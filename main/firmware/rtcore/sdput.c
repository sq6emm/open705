/* open705 product firmware - `sd ...` on the USB service console: files PC -> SD card at USB speed (20261221v89, owner request: optimise
 * the card's write and read speed). The 1.06 GB APRS map pack took ~5 h through the bootloader's `sd put` (4 KiB chunks, stop-and-wait);
 * here the transfer is streamed and runs inside the main loop (the radio keeps working, slices of SP_SLICE_MS).
 *
 *   sd info                                    card, SD clock / bus, the open read file's fast-seek map
 *   sd ls [dir]                                directory listing
 *   sd del <path>                              delete a file
 *   sd put2 <path> <size> <sha256>             streamed upload (tools/svcfile.py put; the bootloader's v1 `sd put` is not offered here)
 *
 * Protocol of `sd put2` (tools/svcfile.py Link._put2 is the other side):
 *   radio:  "READY2 <chunk> <window>"          the largest frame payload, the bytes the PC may send ahead of the last ack
 *   PC:     frames A5 5A | u32 offset | u16 len | u16 0 | len bytes | u32 crc32(the 8 header bytes after A5 5A + data), little endian,
 *           offsets consecutive from 0, len 1..chunk; keeps at most <window> bytes unacknowledged
 *   radio:  'A' u32 next  after each frame written to the card (cumulative: everything below `next` is on the card)
 *           'N' u32 next  a frame with a bad CRC / length: the PC goes back to `next`; frames that are not at `next` are dropped silently
 *                         until the one at `next` arrives (one 'N' per episode)
 *   radio:  at size bytes: "OK <size> bytes, sha256 verified" (or "ERR ..." - the file is removed), "=DONE", the prompt
 *   15 s without a byte: "ERR transfer aborted ...", the file is removed. The whole file is checked against the SHA-256 given.
 * v90: no f_expand any more (radio, v89: it scanned the FAT of a 15 GB card before READY2 - a main-loop stall of seconds; clusters are
 * allocated while written, consecutive on a card with free space at its end; the map's fast-seek table, rtcore/sd.c, takes up to 127
 * fragments). A put is refused while transmitting, from the WLAN console and while another runs. */
#include "rt.h"
#include "tx.h"
#include "fatfs/ff.h"

int  con_read(void *buf, int max);
int  con_write(const void *buf, int n);
void con_poll(void);
int  con_connected(void);
extern int sd_mounted;
extern uint32_t sd_clmt_frags;
void sd_file_close(void);
void sd_file_changed(void);                 /* rtcore/sd.c: the next size query answers "changed" once (app/map.c reopens the pack) */

#define SP_CHUNK    32768u                  /* largest frame payload (the card gets 64-sector CMD25 writes) */
#define SP_WINDOW   (4u * SP_CHUNK)         /* bytes the PC may have in flight */
#define SP_SLICE_MS 20u                     /* receive time a main-loop pass (the rest of the radio runs between the slices) */
#define SP_IDLE_MS  15000u

static struct {
    int on, nak;
    FIL f;
    char path[80];
    uint32_t size, next, t_last, t_start, frames, naks, t_nak;
    uint8_t want[32];
    sha256_t sha;
    int st;                                 /* 0 hunting A5, 1 after A5, 2 header, 3 payload + crc */
    uint32_t got, need;
} P;
static uint8_t fb[8 + SP_CHUNK + 4] __attribute__((aligned(8)));   /* (the payload at +8 stays word aligned: sdhi.c copies whole words) */
uint32_t sdput_frames, sdput_naks, sdput_bytes, sdput_ms;  /* (tests) the last transfer */

static int ieq(char a, char b) { if (a >= 'a' && a <= 'z') a -= 32; if (b >= 'a' && b <= 'z') b -= 32; if (a == '\\') a = '/'; if (b == '\\') b = '/'; return a == b; }
int sd_put_busy(const char *path)
{
    int i;
    if (!P.on) return 0;
    for (i = 0; path[i] && P.path[i] && ieq(path[i], P.path[i]); i++) { }
    return !path[i] && !P.path[i];
}
int sdput_active(void) { return P.on; }

static void put_u32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get_u32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void reply(char c, uint32_t v) { uint8_t b[5]; b[0] = (uint8_t)c; put_u32(b + 1, v); con_write(b, 5); }
static void line(const char *s) { con_write(s, (int)strlen(s)); con_write("\r\n", 2); }

static void finish(const char *err)
{
    char t[160];
    uint8_t dig[32];
    FRESULT fc = f_close(&P.f);
    sha256_final(&P.sha, dig);
    if (!err && fc != FR_OK) err = "closing the file failed";
    if (!err && memcmp(dig, P.want, 32)) err = "SHA-256 of the data differs";
    sdput_frames = P.frames; sdput_naks = P.naks; sdput_bytes = P.next; sdput_ms = ms_now() - P.t_start;
    if (err) {
        f_unlink(P.path);
        snprintf_(t, sizeof t, "ERR %s - %s removed", err, P.path);
        log_printf("sd put: %s at %u of %u bytes", err, P.next, P.size);
    } else {
        uint32_t ms = sdput_ms ? sdput_ms : 1;
        snprintf_(t, sizeof t, "OK %u bytes, sha256 verified (%u ms, %u kB/s, %u frames, %u resent%s)", P.size, ms, (uint32_t)((uint64_t)P.size / ms),
                  P.frames, P.naks, "");
        log_printf("sd put: %s %u bytes in %u ms (%u kB/s)", P.path, P.size, ms, (uint32_t)((uint64_t)P.size / ms));
    }
    P.on = 0;
    sd_file_close(); sd_file_changed();
    line(t); con_write("=DONE\r\n\r\nfw> ", 13);
}

/* 'N' = "go back to next": once per episode, again every 2 s while no good frame at `next` came (the resent frame itself damaged / its
 * start lost: the PC would otherwise wait for an ack forever) */
static void nak(void)
{
    if (P.nak && ms_now() - P.t_nak < 1000u) return;
    reply('N', P.next); P.nak = 1; P.t_nak = ms_now(); P.naks++;
}

/* v91: the card was pulled (rtcore/sd.c sd_poll): the put ends without any FatFs call (the volume is gone); on that card the file is left
 * as far as it got (its directory entry may say 0 bytes) - `sd del` it or put it again */
void sdput_card_gone(void)
{
    if (!P.on) return;
    P.on = 0;
    sdput_frames = P.frames; sdput_naks = P.naks; sdput_bytes = P.next; sdput_ms = ms_now() - P.t_start;
    log_printf("sd put: card removed at %u of %u bytes", P.next, P.size);
    line("ERR card removed during the transfer - the file on that card is incomplete"); con_write("=DONE\r\n\r\nfw> ", 13);
}

static void frame_done(void)
{
    uint32_t off = get_u32(fb), len = fb[4] | (uint32_t)fb[5] << 8, crc = get_u32(fb + 8 + len);
    UINT bw = 0;
    if (crc != crc32_upd(0, fb, 8 + len)) {
        nak();
        return;
    }
    if (off != P.next) return;              /* (in flight after an 'N': dropped until the frame at `next` comes again) */
    if (len > P.size - P.next) { nak(); return; }   /* (past the announced size: a broken sender) */
    if (f_write(&P.f, fb + 8, len, &bw) != FR_OK || bw != len) { finish("card write failed"); return; }
    sha256_update(&P.sha, fb + 8, len);
    P.next += len; P.nak = 0; P.frames++;
    reply('A', P.next);
    if (P.next == P.size) finish(0);
}

/* the console's poll while a put runs (console.c: no command input meanwhile); 1 = a put is active */
int sdput_poll(void)
{
    uint32_t t0;
    if (!P.on) return 0;
    if (!con_connected()) { finish("USB console closed"); return 1; }
    t0 = ms_now();
    do {
        int k = 0;
        con_poll();
        if (P.st <= 1) {
            uint8_t c;
            while (P.st <= 1 && con_read(&c, 1) == 1) {
                k = 1;
                if (P.st == 0) P.st = c == 0xA5;
                else if (c == 0x5A) { P.st = 2; P.got = 0; P.need = 8; }
                else P.st = c == 0xA5;
            }
        }
        if (P.st == 2) {
            int n = con_read(fb + P.got, (int)(P.need - P.got));
            if (n > 0) { P.got += (uint32_t)n; k = 1; }
            if (P.got == 8) {
                uint32_t len = fb[4] | (uint32_t)fb[5] << 8;
                if (len == 0 || len > SP_CHUNK || fb[6] || fb[7]) {          /* (a damaged header: hunt for the next frame) */
                    P.st = 0;
                    nak();
                } else { P.st = 3; P.need = 8 + len + 4; }
            }
        }
        if (P.st == 3) {
            int n = con_read(fb + P.got, (int)(P.need - P.got));
            if (n > 0) { P.got += (uint32_t)n; k = 1; }
            if (P.got == P.need) { P.st = 0; frame_done(); if (!P.on) return 1; }
        }
        if (k) P.t_last = ms_now();
        wdt_feed();
    } while (ms_now() - t0 < SP_SLICE_MS);
    if (P.nak && ms_now() - P.t_nak > 2000u) nak();
    if (ms_now() - P.t_last > SP_IDLE_MS) finish("transfer aborted: no data for 15 s");
    return 1;
}

static const char *arg(const char **a, char *w, int cap)
{
    int i = 0;
    while (**a == ' ') (*a)++;
    while (**a && **a != ' ' && i < cap - 1) w[i++] = *(*a)++;
    w[i] = 0;
    while (**a && **a != ' ') (*a)++;
    return w;
}
static void fix(char *p) { for (; *p; p++) if (*p == '\\') *p = '/'; }

/* `sd ...`: the answer text in o; 1 = a put started (the console prints no =DONE / prompt now: sdput_poll does at the end) */
int sdput_console(const char *a, int usb, char *o, int cap)
{
    char cmd[12], p[80], sz[16], hx[72];
    arg(&a, cmd, sizeof cmd);
    if (!sd_mounted) { snprintf_(o, cap, "ERR no SD card mounted"); return 0; }
    if (streq(cmd, "info") || !cmd[0]) {
        snprintf_(o, cap, "sd: %u MiB card, SD clock %u kHz, 4-bit, multi-block PIO; open read file: %s; put: %s", sd_sectors() / 2048, sd_clk_khz,
                  sd_clmt_frags ? "fast seek" : "none / no fast seek", P.on ? P.path : "idle");
        return 0;
    }
    if (streq(cmd, "ls")) {
        static DIR d; static FILINFO fi;
        int n = 0;
        arg(&a, p, sizeof p); fix(p);
        if (f_opendir(&d, p[0] ? p : "/") != FR_OK) { snprintf_(o, cap, "ERR cannot open the directory"); return 0; }
        while (f_readdir(&d, &fi) == FR_OK && fi.fname[0] && n < cap - 80)
            n += snprintf_(o + n, cap - n, "%10u %s%s\n", (uint32_t)fi.fsize, fi.fname, (fi.fattrib & AM_DIR) ? "/" : "");
        f_closedir(&d);
        snprintf_(o + n, cap - n, "OK");
        return 0;
    }
    if (streq(cmd, "del")) {
        arg(&a, p, sizeof p); fix(p);
        if (P.on) { snprintf_(o, cap, "ERR a put is running"); return 0; }
        sd_file_close(); sd_file_changed();
        snprintf_(o, cap, f_unlink(p) == FR_OK ? "OK" : "ERR cannot delete %s", p);
        return 0;
    }
    if (streq(cmd, "put2")) {
        uint32_t size;
        arg(&a, p, sizeof p); arg(&a, sz, sizeof sz); arg(&a, hx, sizeof hx); fix(p);
        if (!usb) { snprintf_(o, cap, "ERR sd put2 works on the USB console only"); return 0; }
        if (P.on) { snprintf_(o, cap, "ERR a put is running"); return 0; }
        if (tx_rx_busy()) { snprintf_(o, cap, "ERR transmitting - no upload now"); return 0; }
        if (!p[0] || parse_u32(sz, &size) || !size || hex2bin(hx, P.want, 32)) { snprintf_(o, cap, "ERR sd put2 <path> <size> <sha256>"); return 0; }
        sd_file_close(); sd_file_changed();
        if (f_open(&P.f, p, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { snprintf_(o, cap, "ERR cannot create %s", p); return 0; }
        for (int i = 0; ; i++) { P.path[i] = p[i]; if (!p[i]) break; }
        P.size = size; P.next = 0; P.nak = 0; P.st = 0; P.frames = P.naks = 0;
        sha256_init(&P.sha);
        P.t_start = P.t_last = ms_now();
        P.on = 1;
        log_printf("sd put: %s, %u bytes", p, size);
        snprintf_(o, cap, "READY2 %u %u", SP_CHUNK, SP_WINDOW);
        return 1;
    }
    snprintf_(o, cap, "ERR sd info | ls [dir] | del <path> | put2 <path> <size> <sha256>");
    return 0;
}
