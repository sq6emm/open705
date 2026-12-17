/* open705 - module GPS/GNSS: receiver driver (SCIF2), console `gps ...`, RTC from GPS time, track log, tests.
 *
 * Receiver: IC181, Sony GNSS module with the "@" command set (M_GPS.md). Supply / reset / pins / UART
 * set-up are gps_on() / gps_off() of t_radio.c (unchanged). Everything here is polled, as the whole image:
 * m_gps_rx_pump() (called from bg_poll, so from every wait in the image) moves the 16-byte receive FIFO
 * into a ring; lines are cut and parsed from the main loop or from this file's own waits.
 * Command sequence, order, texts and time-outs: stock firmware FUN_2011e22c / FUN_20123254 / FUN_20123714. */
#include "diag.h"
#include "i2c.h"
#include "fatfs/ff.h"
#include "fsg.h"
#include "m_gps.h"
#include "m_ntp.h"                       /* time-source record, time mode (M_NTP.md) */

void gps_on(void); void gps_off(void);                  /* t_radio.c */

int gpsd_state;
char gpsd_version[12];
const char *gpsd_note = "";
uint8_t gpsd_nodata, gps_rtc_auto, gpsd_user_off;      /* user_off: `gps off` typed; the page GPS does not start the receiver again */

/* ---- settings (RAM only: this image has no settings store) ---- */
static uint8_t cfg_sys = 0x09;                          /* @GNS mask; stock: 0x09 | GLONASS << 1 | SBAS << 2 (or | 0x20) */
static uint16_t cfg_rate = 1000;                        /* @GSOP 1 <ms> 0; stock: 1000 */
static int16_t cfg_tz;                                  /* minutes the RTC is ahead of UTC (stock keeps local time) */
static uint16_t psave_on_s, psave_off_s;                /* 0 = no power save */
static uint8_t last_kind;

/* ---- SCIF2 ---- */
#define SC2(o) (0xE8008000u + (o))
#define RING 4096u
static uint8_t ring[RING];
static volatile uint16_t rg_w, rg_r;
static uint8_t rx_on, starting, in_poll;
static uint32_t rx_lost;
static int supply_on(void) { return !(REG16(GPIO_PM(11)) & 2u) && (REG16(GPIO_P(11)) & 2u); }

void m_gps_rx_pump(void)
{
    int k, got = 0;
    if (!rx_on) return;
    if (!supply_on()) { rx_on = 0; return; }            /* someone switched the receiver off: its UART may be in standby */
    k = REG16(SC2(0x1C)) & 0x1F;
    while (k--) {
        uint8_t b = REG8(SC2(0x14)); uint16_t nx = (uint16_t)((rg_w + 1u) % RING);
        if (nx != rg_r) { ring[rg_w] = b; rg_w = nx; } else rx_lost++;
        got = 1;
    }
    if (got) REG16(SC2(0x10)) = (uint16_t)~0x0003u;     /* DR, RDF */
    if (REG16(SC2(0x24)) & 1u) { REG16(SC2(0x24)) = 0; gps.n_overrun++; }      /* ORER: bytes were lost in the FIFO */
}
static int tx(const char *s, int n)
{
    for (int i = 0; i < n; i++) {
        uint32_t t0 = ms_now();
        while (!(REG16(SC2(0x10)) & 0x0020u)) { if (ms_now() - t0 > 20) return -1; }
        REG8(SC2(0x0C)) = (uint8_t)s[i];
        REG16(SC2(0x10)) = (uint16_t)~0x0060u;
    }
    return 0;
}

/* ---- lines ---- */
static char lb[GPS_LINE_MAX + 1], rdata[40], rwant[12];
static int ll;
static uint8_t lover, awaiting, echo, rmc_event;
static int8_t reply;
static uint32_t last_rx_ms;
static void log_sentence(const char *l);
static void log_point(void);
static const char *find(const char *h, const char *n)
{
    for (; *h; h++) { int i = 0; while (n[i] && h[i] == n[i]) i++; if (!n[i]) return h; }
    return 0;
}
static void handle_line(char *l)
{
    if (l[0] == '$') {
        int r = gps_nmea_line(l, ms_now());
        if (r < 0) return;
        last_rx_ms = ms_now(); gpsd_nodata = 0;
        log_sentence(l);
        if (r == GPS_T_RMC) { rmc_event = 1; log_point(); }
        return;
    }
    if (!awaiting) return;                              /* text outside a command exchange: not ours */
    for (char *p = l; *p; p++) if ((uint8_t)*p < 0x20 || (uint8_t)*p > 0x7E) *p = '.';
    if (echo) dprintf("gps: < %s", l);
    if (l[0] == '[' && !find(l, rwant)) return;          /* the late answer to an earlier command */
    if (find(l, "Done")) reply = 1;                     /* "[GSTP] Done"; the stock matcher takes a bare "Done" too (@PSPM) */
    else if (find(l, "Err")) reply = -1;                /* "[XXX] Err -n" */
    else if (!rdata[0]) snprintf_(rdata, sizeof rdata, "%s", l);
}
static void process(void)
{
    while (rg_r != rg_w) {
        char ch = (char)ring[rg_r]; rg_r = (uint16_t)((rg_r + 1u) % RING);
        if (ch == '\n') {
            if (lover) gps.n_malformed++;
            else if (ll) { lb[ll] = 0; ll = 0; handle_line(lb); }
            ll = 0; lover = 0;
        } else if (ch != '\r') { if (ll < GPS_LINE_MAX) lb[ll++] = ch; else lover = 1; }
    }
}
static void gwait(uint32_t ms)
{
    uint32_t t0 = ms_now();
    do { m_gps_rx_pump(); process(); bg_poll(); delay_us(100); } while (ms_now() - t0 < ms);
}
/* "@<cmd>" -> 1 = Done, -1 = Err, 0 = no reply within ms. A data line before the reply is left in rdata. */
static int cmd(const char *c, uint32_t ms)
{
    char b[48]; uint32_t t0 = ms_now();
    int n = snprintf_(b, sizeof b, "@%s\r\n", c);
    m_gps_rx_pump(); process();
    { int i = 0; rwant[i++] = '['; for (; c[i - 1] && c[i - 1] != ' ' && i < (int)sizeof rwant - 2; i++) rwant[i] = c[i - 1]; rwant[i++] = ']'; rwant[i] = 0; }
    reply = 0; rdata[0] = 0; awaiting = 1;
    if (!tx(b, n)) while (!reply && ms_now() - t0 < ms) { m_gps_rx_pump(); process(); if (!reply) bg_poll(); }
    awaiting = 0;
    return reply;
}

/* ---- RTC RX8130 (RIIC1, 0x32): 10h sec .. 16h year BCD, 13h weekday one-hot (Sunday = 01h) ---- */
static uint8_t bcd(int v) { return (uint8_t)((v / 10) << 4 | (v % 10)); }
static int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
static int rtc_read(uint32_t *e)
{
    uint8_t t[7]; int r;
    i2c_open(1); r = i2c_read(1, 0x32, 0x10, 1, t, 7); i2c_close(1);
    if (r) return r;
    t[0] &= 0x7F; t[1] &= 0x7F; t[2] &= 0x3F; t[4] &= 0x3F; t[5] &= 0x1F;
    for (int i = 0; i < 7; i++) if (i != 3 && ((t[i] & 15) > 9 || (t[i] >> 4) > 9)) return -100;
    if (unbcd(t[5]) < 1 || unbcd(t[5]) > 12 || unbcd(t[4]) < 1 || unbcd(t[4]) > 31 || unbcd(t[2]) > 23 || unbcd(t[1]) > 59 || unbcd(t[0]) > 59) return -100;
    *e = gps_epoch(2000 + unbcd(t[6]), unbcd(t[5]), unbcd(t[4]), unbcd(t[2]), unbcd(t[1]), unbcd(t[0]));
    return 0;
}
/* as the stock setter FUN_200e4698: seven bytes from 10h, then the tag byte in the RTC's RAM register 20h
 * (0xCC when the time came from RMC, 0xAA from ZDA - the stock firmware writes one of the two after every set) */
static int rtc_write(uint32_t e, uint8_t tag)
{
    int y, mo, d, h, mi, s, wd, r; uint8_t b[7];
    gps_civil(e, &y, &mo, &d, &h, &mi, &s, &wd);
    b[0] = bcd(s); b[1] = bcd(mi); b[2] = bcd(h); b[3] = (uint8_t)(1u << wd); b[4] = bcd(d); b[5] = bcd(mo); b[6] = bcd(y % 100);
    i2c_open(1);
    r = i2c_write(1, 0x32, 0x10, b, 7);
    if (!r) r = i2c_write(1, 0x32, 0x20, &tag, 1);
    i2c_close(1);
    return r;
}
static const char *rtc_errtext(int r) { return r == -100 ? "time registers are not a valid BCD time" : i2c_err(r); }
/* the same RTC path and UTC offset for the time module (m_ntp*.c) */
int m_gps_rtc_read(uint32_t *e) { return rtc_read(e); }
int m_gps_rtc_write(uint32_t e, uint8_t tag) { return rtc_write(e, tag); }
const char *m_gps_rtc_errtext(int r) { return rtc_errtext(r); }
int m_gps_tz(void) { return cfg_tz; }
void m_gps_tz_set(int minutes) { cfg_tz = (int16_t)minutes; }
static int fmt_dt(char *b, int cap, uint32_t e)
{
    int y, mo, d, h, mi, s, wd;
    gps_civil(e, &y, &mo, &d, &h, &mi, &s, &wd);
    return snprintf_(b, cap, "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, s);
}
static uint32_t rtc_sets, t_auto;
static uint8_t auto_checked;
/* UTC now, from the last RMC + the time since it arrived; only meaningful when gps_time_invalid() is 0 */
static uint32_t gps_now_epoch(uint32_t now) { return gps.rmc_epoch + (now - gps.t_rmc_ms + 500u) / 1000u; }
static int rtc_set_from_gps(char *text, int cap)        /* 0 = written */
{
    uint32_t now = ms_now(), e, had = 0; const char *why = gps_time_invalid(now); int r, n, had_r;
    if (why) { snprintf_(text, cap, "refused: %s", why); return 1; }
    e = gps_now_epoch(now) + (uint32_t)((int32_t)cfg_tz * 60);
    had_r = rtc_read(&had);                             /* how far the RTC was off, for `time status` */
    r = rtc_write(e, 0xCC);
    if (r) { snprintf_(text, cap, "RTC error: %s", rtc_errtext(r)); return -1; }
    rtc_sets++;
    m_time_source_note(TSRC_GPS, "RMC", !had_r, (int32_t)(e - had));
    n = snprintf_(text, cap, "set to "); n += fmt_dt(text + n, cap - n, e);
    snprintf_(text + n, cap - n, " (UTC %s%d min) from RMC", cfg_tz < 0 ? "-" : "+", cfg_tz < 0 ? -cfg_tz : cfg_tz);
    return 0;
}
static void rtc_auto_step(void)
{
    uint32_t now = ms_now(), have = 0, want; char t[80]; int r; int32_t diff;
    if (!rmc_event) return;
    rmc_event = 0;
    if (!gps_rtc_auto || gps_time_invalid(now)) return;
    if (auto_checked && now - t_auto < 60000u) return;
    auto_checked = 1; t_auto = now;
    r = rtc_read(&have);
    if (r && r != -100) { log_printf("gps: RTC auto: %s", rtc_errtext(r)); return; }
    want = gps_now_epoch(now) + (uint32_t)((int32_t)cfg_tz * 60);
    diff = (int32_t)(have - want);
    if (!r && diff > -2 && diff < 2) return;
    rtc_set_from_gps(t, sizeof t);
    log_printf("gps: RTC auto (was %d s off): %s", r ? 0 : diff, t);
}

/* ---- track log: \GPS\<date>_<time>.GPX (always well-formed: the closing tags are rewritten after every
 * batch of points) or .NMEA (every accepted sentence). SD writes only with the switched rails off, as out.c. ---- */
static FIL lf;
static uint8_t log_mode;                                /* 0 off, 1 GPX, 2 NMEA */
static char log_name[40], lq[4096];
static const char *log_note = "";
static uint32_t log_n, log_drop, log_every, log_last_e, t_flush;
static FSIZE_t log_tail;
static int lq_n;
static const char gpx_end[] = "</trkseg></trk></gpx>\r\n";
int m_gps_log_active(void) { return log_mode != 0; }
static void lq_put(const char *s, int n)
{
    if (lq_n + n > (int)sizeof lq) { log_drop++; return; }
    memcpy(lq + lq_n, s, (size_t)n); lq_n += n;
}
static int fmt_deg(char *b, int cap, int32_t e7)
{
    uint32_t a = e7 < 0 ? 0u - (uint32_t)e7 : (uint32_t)e7;
    return snprintf_(b, cap, "%s%u.%07u", e7 < 0 ? "-" : "", a / 10000000u, a % 10000000u);
}
static void log_sentence(const char *l)
{
    int n = (int)strlen(l);
    if (log_mode != 2) return;
    if (lq_n + n + 2 > (int)sizeof lq) { log_drop++; return; }
    lq_put(l, n); lq_put("\r\n", 2); log_n++;
}
static void log_point(void)                             /* at every RMC */
{
    char b[224]; int n;
    if (log_mode != 1 || !gps.pos_valid || gps.rmc_status != 'A' || !gps.streak) return;
    if (log_n && gps.rmc_epoch - log_last_e < log_every) return;
    n = snprintf_(b, sizeof b, "<trkpt lat=\""); n += fmt_deg(b + n, (int)sizeof b - n, gps.lat_e7);
    n += snprintf_(b + n, (int)sizeof b - n, "\" lon=\""); n += fmt_deg(b + n, (int)sizeof b - n, gps.lon_e7);
    n += snprintf_(b + n, (int)sizeof b - n, "\">");
    if (gps.alt_valid) n += snprintf_(b + n, (int)sizeof b - n, "<ele>%s%d.%d</ele>", gps.alt_dm < 0 ? "-" : "", (gps.alt_dm < 0 ? -gps.alt_dm : gps.alt_dm) / 10, (gps.alt_dm < 0 ? -gps.alt_dm : gps.alt_dm) % 10);
    n += snprintf_(b + n, (int)sizeof b - n, "<time>%04d-%02d-%02dT%02d:%02d:%02dZ</time>", gps.year, gps.mon, gps.day, gps.hh, gps.mm, gps.ss);
    if (gps.fix_mode == 2 || gps.fix_mode == 3) n += snprintf_(b + n, (int)sizeof b - n, "<fix>%dd</fix>", gps.fix_mode);
    n += snprintf_(b + n, (int)sizeof b - n, "<sat>%d</sat>", gps.used_gga);
    if (gps.hdop != GPS_NONE16) n += snprintf_(b + n, (int)sizeof b - n, "<hdop>%d.%d</hdop>", gps.hdop / 100, gps.hdop / 10 % 10);
    n += snprintf_(b + n, (int)sizeof b - n, "</trkpt>\r\n");
    if (lq_n + n > (int)sizeof lq) { log_drop++; return; }
    lq_put(b, n); log_n++; log_last_e = gps.rmc_epoch;
}
static void log_fail(const char *why)
{
    log_mode = 0; lq_n = 0; log_note = why;
    log_printf("gps: track log %s stopped: %s", log_name, why);
}
static void log_flush(int force)
{
    UINT bw; FRESULT r;
    if (!log_mode) return;
    if (!sd_mounted) { log_fail("card removed"); return; }
    if (!lq_n || pwrs_refs || wdt_guard_on()) return;
    if (!force && ms_now() - t_flush < 1000u && lq_n < 3000) return;
    t_flush = ms_now();
    if (fs_timed_out) { log_fail("card error (FatFs time-out)"); return; }
    if (log_mode == 1) {
        r = f_lseek(&lf, log_tail);
        if (r == FR_OK) r = f_write(&lf, lq, (UINT)lq_n, &bw);
        if (r == FR_OK && bw == (UINT)lq_n) { log_tail += bw; r = f_write(&lf, gpx_end, sizeof gpx_end - 1, &bw); if (r == FR_OK && bw != sizeof gpx_end - 1) r = FR_DISK_ERR; } else if (r == FR_OK) r = FR_DISK_ERR;
    } else {
        r = f_write(&lf, lq, (UINT)lq_n, &bw);
        if (r == FR_OK && bw != (UINT)lq_n) r = FR_DISK_ERR;
    }
    if (r == FR_OK) r = f_sync(&lf);
    lq_n = 0;
    if (r != FR_OK) log_fail(sd_mounted ? "write error" : "card removed");
}
static void log_close(int verbose)
{
    uint8_t was = log_mode;
    if (!log_mode) { if (verbose) dprintf("gps: track log is off"); return; }
    log_flush(1);
    if (log_mode) { f_close(&lf); log_mode = 0; log_note = ""; }
    if (verbose) dprintf("gps: track log %s closed, %u %s%s", log_name, log_n, was == 1 ? "points" : "lines", log_note[0] ? " (with an error)" : "");
}
static void log_open(int mode, uint32_t every)
{
    char hdr[224]; FILINFO fi; UINT bw; FRESULT r; int n; const char *ext = mode == 1 ? "GPX" : "NMEA";
    if (gpsd_state == GPSD_OFF) { dprintf("gps: receiver is not on (gps on): track log refused"); return; }
    if (log_mode) log_close(1);
    if (pwrs_refs || wdt_guard_on()) { dprintf("gps: refused: the switched rails are on (no SD writes then)"); return; }
    n = sd_use();
    if (n == 1) { dprintf("gps: refused: no card in the slot"); return; }
    if (n || !sd_mounted) { dprintf("gps: refused: SD card not usable (%d)", n); return; }
    f_mkdir("/GPS");
    log_name[0] = 0;
    if (gps.have_date && gps.have_tod && gps.year >= 2024) {
        snprintf_(log_name, sizeof log_name, "/GPS/%04d%02d%02d_%02d%02d%02d.%s", gps.year, gps.mon, gps.day, gps.hh, gps.mm, gps.ss, ext);
        if (f_stat(log_name, &fi) == FR_OK) log_name[0] = 0;
    }
    for (int i = 1; !log_name[0] && i < 1000; i++) {
        snprintf_(log_name, sizeof log_name, "/GPS/TRACK_%03d.%s", i, ext);
        if (f_stat(log_name, &fi) == FR_OK) log_name[0] = 0;
    }
    if (!log_name[0] || (r = f_open(&lf, log_name, FA_WRITE | FA_CREATE_NEW)) != FR_OK) { dprintf("gps: refused: cannot create the file in \\GPS"); return; }
    if (mode == 1) {
        n = snprintf_(hdr, sizeof hdr, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n<gpx version=\"1.1\" creator=\"Open705\" xmlns=\"http://www.topografix.com/GPX/1/1\">\r\n"
                      "<trk><name>Open705 %s</name><trkseg>\r\n", log_name + 5);
        r = f_write(&lf, hdr, (UINT)n, &bw);
        if (r == FR_OK && bw != (UINT)n) r = FR_DISK_ERR;
        if (r == FR_OK) r = f_write(&lf, gpx_end, sizeof gpx_end - 1, &bw);
        if (r == FR_OK && bw != sizeof gpx_end - 1) r = FR_DISK_ERR;
        if (r == FR_OK) r = f_sync(&lf);
        if (r != FR_OK) { f_close(&lf); dprintf("gps: refused: write error on the card"); return; }
        log_tail = (FSIZE_t)n;
    }
    log_mode = (uint8_t)mode; log_n = log_drop = 0; lq_n = 0; log_every = every ? every : 1; log_note = ""; t_flush = ms_now();
    dprintf("gps: track log %s open (%s%s)", log_name, mode == 1 ? "GPX, one point every " : "NMEA, every sentence", mode == 1 ? (log_every == 1 ? "second" : "few seconds") : "");
    if (mode == 1 && log_every > 1) dprintf("gps: interval %u s", log_every);
}
const char *m_gps_log_text(char *b, int cap)
{
    if (!log_mode) snprintf_(b, cap, "off%s%s%s", log_note[0] ? " (" : "", log_note, log_note[0] ? ")" : "");
    else if (log_mode == 1) snprintf_(b, cap, "gpx %s %u points, every %u s, %u dropped", log_name, log_n, log_every, log_drop);
    else snprintf_(b, cap, "nmea %s %u lines, %u dropped", log_name, log_n, log_drop);
    return b;
}
const char *m_gps_psave_text(char *b, int cap)
{
    if (!psave_on_s) snprintf_(b, cap, "psave off"); else snprintf_(b, cap, "psave %u s on / %u s off", psave_on_s, psave_off_s);
    return b;
}

/* ---- start / stop ---- */
static uint8_t init_sent, init_acked;
static char init_bad[16];
static uint32_t t_run, t_sleep;
static int step(const char *c, uint32_t ms, int verbose)
{
    int r = cmd(c, ms);
    init_sent++;
    if (r > 0) init_acked++; else if (!init_bad[0]) snprintf_(init_bad, sizeof init_bad, "%s", c);
    if (verbose) dprintf("gps: @%s -> %s", c, r > 0 ? "Done" : r < 0 ? "ERROR reply" : "no reply");
    return r;
}
static void hex2(char *b, unsigned v) { b[0] = "0123456789ABCDEF"[v >> 4 & 15]; b[1] = "0123456789ABCDEF"[v & 15]; b[2] = 0; }
/* "GTIM yyyy m d h m s" in UTC without leading zeros, as the stock builder (FUN_20123254 case 9) writes it */
static int gtim_text(char *b, int cap)
{
    uint32_t e; int y, mo, d, h, mi, s, wd;
    if (rtc_read(&e)) return -1;
    e -= (uint32_t)((int32_t)cfg_tz * 60);
    gps_civil(e, &y, &mo, &d, &h, &mi, &s, &wd);
    if (y < 2024 || y > 2079) return -1;                /* an RTC that was never set would mislead the receiver */
    snprintf_(b, cap, "GTIM %d %d %d %d %d %d", y, mo, d, h, mi, s);
    return 0;
}
static const char *kind_cmd(int kind) { return kind == GPS_START_COLD ? "GCD" : kind == GPS_START_WARM ? "GSW" : "GSP"; }
static const char *kind_name(int kind) { return kind == GPS_START_COLD ? "cold" : kind == GPS_START_WARM ? "warm" : "hot"; }

int m_gps_start(int kind, int verbose)
{
    char b[32], h[3]; uint32_t quick = boot_flags & BF_QUICK; int r;
    if (gpsd_state == GPSD_RUN || gpsd_state == GPSD_STOPPED) { if (verbose) dprintf("gps: already on (gps off first, or gps start)"); return 0; }
    init_sent = init_acked = 0; init_bad[0] = 0; gpsd_version[0] = 0; gpsd_user_off = 0;
    starting = 1; gps_on(); starting = 0;
    rg_r = rg_w; ll = 0; lover = 0; rx_on = 1;
    gps_nmea_stale();
    gwait(quick ? 20 : 600);                            /* stock: 550 ticks between releasing reset and the first command */
    r = step("GSTP", 1000, verbose);
    if (r <= 0) { gwait(500); r = step("GSTP", 1000, verbose); }
    if (r <= 0) {
        rx_on = 0; gps_off(); gpsd_state = GPSD_OFF; gpsd_note = "module silent: no reply to @GSTP";
        if (verbose) dprintf("gps: no reply to @GSTP on SCIF2 after power-up: module silent, supply off again");
        return -1;
    }
    init_sent = 1; init_acked = 1; init_bad[0] = 0;
    if (step("GVI", 1000, verbose) > 0) {               /* version = the text before the first comma of the line ahead of "[GVI] Done" */
        int i = 0;
        for (; rdata[i] && rdata[i] != ',' && i < (int)sizeof gpsd_version - 1; i++) gpsd_version[i] = rdata[i];
        gpsd_version[i] = 0;
    }
    snprintf_(b, sizeof b, "GSOP 1 %u 0", cfg_rate); step(b, 1000, verbose);     /* operating mode: normal, fix interval, no sleep */
    step("GSBA 1", 1000, verbose);
    step("BSSL 0x000040EF", 1000, verbose);             /* sentences: GGA GLL GSA GSV RMC VTG ZDA + QSM */
    step("ABPT 60", 1000, verbose);
    step("ABUP 1", 1000, verbose);
    step("AEPS 1", 1000, verbose);
    if (!gtim_text(b, sizeof b)) step(b, 1000, verbose);    /* time assistance from the RTC */
    step("PSPM 0x1", 1000, verbose);
    gwait(quick ? 20 : 500);                            /* stock: 500 ticks before @GNS */
    hex2(h, cfg_sys); snprintf_(b, sizeof b, "GNS 0x%s", h); step(b, 1000, verbose);
    r = step(kind_cmd(kind), 1000, verbose);
    last_kind = (uint8_t)kind;
    gpsd_state = r > 0 ? GPSD_RUN : GPSD_STOPPED; gpsd_note = ""; gpsd_nodata = 0;
    t_run = last_rx_ms = ms_now(); auto_checked = 0;
    if (verbose) dprintf("gps: on, version %s, %d of %d commands acknowledged, positioning %s (%s start)", gpsd_version[0] ? gpsd_version : "?", init_acked, init_sent,
                         r > 0 ? "started" : "NOT started", kind_name(kind));
    log_printf("gps: driver on, version %s, %d/%d commands ok, %s start", gpsd_version, init_acked, init_sent, kind_name(kind));
    return 0;
}
static void halt(int verbose)                           /* stock shutdown FUN_20123714: @GSTP, @BUP, then the supply */
{
    int a = cmd("GSTP", 5000), b = cmd("BUP", 5000);
    rx_on = 0; gps_off(); gps_nmea_stale();
    if (verbose) dprintf("gps: @GSTP %s, @BUP %s, supply off", a > 0 ? "Done" : "no reply", b > 0 ? "Done" : "no reply");
}
void m_gps_stop_off(int verbose)
{
    if (gpsd_state == GPSD_RUN || gpsd_state == GPSD_STOPPED) halt(verbose);
    else if (verbose) dprintf("gps: receiver was not on");
    gpsd_state = GPSD_OFF; gpsd_note = "";
}
void m_gps_yield(void)
{
    if (starting || (gpsd_state != GPSD_RUN && gpsd_state != GPSD_STOPPED)) return;
    rx_on = 0; gpsd_state = GPSD_OFF; gpsd_note = "receiver taken by a test (gps on takes it back)";
    gps_nmea_stale();
}

void m_gps_poll(void)
{
    uint32_t now;
    if (in_poll) return;
    in_poll = 1;
    now = ms_now();
    if (gpsd_state == GPSD_RUN || gpsd_state == GPSD_STOPPED) {
        if (!supply_on()) {
            rx_on = 0; gpsd_state = GPSD_OFF; gpsd_note = "supply was switched off behind the driver"; gps_nmea_stale();
            log_printf("gps: %s", gpsd_note);
        } else {
            m_gps_rx_pump(); process();
            now = ms_now();                             /* process() stamps sentences with a later time than the one read above */
            if (gpsd_state == GPSD_RUN) {
                if (!gpsd_nodata && (int32_t)(now - last_rx_ms) > 5000) { gpsd_nodata = 1; gps_nmea_stale(); log_printf("gps: no sentence for 5 s"); }
                rtc_auto_step();
                if (psave_on_s && (int32_t)(now - t_run) >= (int32_t)(psave_on_s * 1000u)) { halt(0); gpsd_state = GPSD_SLEEP; t_sleep = ms_now(); }
            }
        }
    } else if (gpsd_state == GPSD_SLEEP && (!psave_on_s || now - t_sleep >= psave_off_s * 1000u)) {
        gpsd_state = GPSD_OFF;
        if (m_gps_start(GPS_START_HOT, 0) && psave_on_s) { gpsd_state = GPSD_SLEEP; t_sleep = ms_now(); }
    }
    log_flush(0);
    m_gps_page_poll();
    in_poll = 0;
}

/* ---- console ---- */
static int num(const char *s, uint32_t *v)              /* decimal or 0x hex */
{
    uint32_t x = 0; int n = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        for (s += 2; *s; s++, n++) { int d = (*s >= '0' && *s <= '9') ? *s - '0' : (*s >= 'a' && *s <= 'f') ? *s - 'a' + 10 : (*s >= 'A' && *s <= 'F') ? *s - 'A' + 10 : -1; if (d < 0 || n >= 8) return -1; x = x << 4 | (uint32_t)d; }
    } else for (; *s; s++, n++) { if (*s < '0' || *s > '9' || n >= 9) return -1; x = x * 10 + (uint32_t)(*s - '0'); }
    if (!n) return -1;
    *v = x;
    return 0;
}
static int on(void)
{
    if (gpsd_state == GPSD_RUN || gpsd_state == GPSD_STOPPED) return 1;
    dprintf("gps: receiver is not on (gps on)%s", gpsd_state == GPSD_SLEEP ? " - power save sleep" : "");
    return 0;
}
static const char *state_name(void) { return gpsd_state == GPSD_RUN ? "running" : gpsd_state == GPSD_STOPPED ? "stopped" : gpsd_state == GPSD_SLEEP ? "sleeping (power save)" : "off"; }
static void fmt_pos(char *b, int cap, int32_t e7, char p, char n)
{
    uint32_t a = e7 < 0 ? 0u - (uint32_t)e7 : (uint32_t)e7;
    snprintf_(b, cap, "%u.%06u %c", a / 10000000u, a % 10000000u / 10u, e7 < 0 ? n : p);
}
static void fmt_dm(char *b, int cap, int32_t dm) { uint32_t a = dm < 0 ? 0u - (uint32_t)dm : (uint32_t)dm; snprintf_(b, cap, "%s%u.%u", dm < 0 ? "-" : "", a / 10u, a % 10u); }
static void fmt_dop(char *b, int cap, uint16_t v) { if (v == GPS_NONE16) snprintf_(b, cap, "--"); else snprintf_(b, cap, "%u.%u", v / 100u, v / 10u % 10u); }
static void status(void)
{
    char a[48], b[48], c[48], d[12]; uint32_t now = ms_now(); const char *why;
    dprintf("gps driver: %s%s%s%s  version %s  sys 0x%02x  rate %u ms  %s%s", state_name(), gpsd_note[0] ? " (" : "", gpsd_note, gpsd_note[0] ? ")" : "",
            gpsd_version[0] ? gpsd_version : "?", cfg_sys, cfg_rate, m_gps_psave_text(a, sizeof a), gpsd_nodata ? "  no data from the receiver for more than 5 s" : "");
    fmt_dop(a, sizeof a, gps.pdop); fmt_dop(b, sizeof b, gps.hdop); fmt_dop(c, sizeof c, gps.vdop);
    dprintf("gps fix: %s  quality %d  used %d  view %d  pdop %s hdop %s vdop %s", gps_fix_name(), gps.quality, gps.used_gga, gps.n_sat, a, b, c);
    if (gps.pos_valid) {
        fmt_pos(a, sizeof a, gps.lat_e7, 'N', 'S'); fmt_pos(b, sizeof b, gps.lon_e7, 'E', 'W'); gps_locator(gps.lat_e7, gps.lon_e7, d);
        if (gps.alt_valid) { char g[16]; fmt_dm(c, sizeof c, gps.alt_dm); fmt_dm(g, sizeof g, gps.geoid_dm); dprintf("gps pos: lat %s  lon %s  alt %s m  geoid %s m  loc %s", a, b, c, g, d); }
        else dprintf("gps pos: lat %s  lon %s  alt --  loc %s", a, b, d);
    } else dprintf("gps pos: lat --  lon --  alt --  loc --");
    if (gps.sog_valid) dprintf("gps move: speed %u.%u kn %u.%u km/h  course %u.%u", gps.speed_ckn / 100u, gps.speed_ckn / 10u % 10u, gps.speed_ckmh / 100u, gps.speed_ckmh / 10u % 10u,
                               gps.course_cdeg / 100u, gps.course_cdeg / 10u % 10u);
    else dprintf("gps move: speed --  course --");
    why = gps_time_invalid(now);
    if (gps.have_tod && gps.have_date) dprintf("gps time: utc %04d-%02d-%02d %02d:%02d:%02d  %s%s%s  age %u ms", gps.year, gps.mon, gps.day, gps.hh, gps.mm, gps.ss,
                                               why ? "not valid (" : "valid", why ? why : "", why ? ")" : "", now - gps.t_tod_ms);
    else if (gps.have_tod) dprintf("gps time: utc ----/--/-- %02d:%02d:%02d  not valid (%s)", gps.hh, gps.mm, gps.ss, why);
    else dprintf("gps time: utc --  not valid (%s)", why);
    dprintf("gps count: %u ok, %u bad checksum, %u malformed, %u overrun; GGA %u RMC %u GSA %u GSV %u VTG %u ZDA %u GLL %u other %u ", gps.n_ok, gps.n_cksum, gps.n_malformed,
            gps.n_overrun + rx_lost, gps.n_type[0], gps.n_type[1], gps.n_type[2], gps.n_type[3], gps.n_type[4], gps.n_type[5], gps.n_type[6], gps.n_type[7]);
    dprintf("gps rtc: auto %s, set %u times, offset %s%d min, source %s", gps_rtc_auto ? "on" : "off", rtc_sets, cfg_tz < 0 ? "-" : "+", cfg_tz < 0 ? -cfg_tz : cfg_tz, m_time_source_text(a, sizeof a));
    dprintf("gps log: %s", m_gps_log_text(a, sizeof a));
}
static void sats(void)
{
    int cnt[GSYS_N], used = 0, n = 0; char b[80];
    memset(cnt, 0, sizeof cnt);
    for (int i = 0; i < gps.n_sat; i++) { cnt[gps.sat[i].sys]++; used += gps_sat_used(&gps.sat[i]); }
    for (int s = 0; s < GSYS_N; s++) if (cnt[s]) n += snprintf_(b + n, (int)sizeof b - n, "%s%s %d", n ? " " : "", gps_sys_name[s], cnt[s]);
    b[n] = 0;
    dprintf("gps sats: %d in view, %d used; %s", gps.n_sat, used, b);
    for (int i = 0; i < gps.n_sat; i++) {
        const struct gps_sat *s = &gps.sat[i]; char el[4], az[4], sn[4];
        if (s->el < 0) snprintf_(el, sizeof el, "--"); else snprintf_(el, sizeof el, "%02d", s->el);
        if (s->az == GPS_NONE16) snprintf_(az, sizeof az, "---"); else snprintf_(az, sizeof az, "%03d", s->az);
        if (s->snr == 255) snprintf_(sn, sizeof sn, "--"); else snprintf_(sn, sizeof sn, "%02d", s->snr);
        dprintf("  %s %02d el %s az %s snr %s%s", gps_sys_name[s->sys], s->prn, el, az, sn, gps_sat_used(s) ? " used" : "");
        if ((i & 7) == 7) for (int k = 0; k < 20; k++) bg_poll();
    }
}
static void usage(void)
{
    dprintf("gps on [hot|cold|warm] | off       supply + the stock start-up sequence + start / @GSTP @BUP + supply off");
    dprintf("gps start [hot|cold|warm] | stop  positioning only (@GSP @GCD @GSW / @GSTP)");
    dprintf("gps status | sats | loc [lat lon]  state, satellites, Maidenhead locator (of a position in degrees)");
    dprintf("gps sys <gps glo sbas qzss qzl1s bds gal | 0xNN>   constellations (@GNS); gps rate <100..2000 ms> (@GSOP)");
    dprintf("gps time | raw <text>              @GTIM from the RTC; any command (the @ is added)");
    dprintf("gps psave <on s> <off s> | stock <1|2|4|8> | off   duty cycle: stop + backup + supply off, hot start");
    dprintf("gps rtc | rtc set | rtc auto on|off | tz <min>     RTC from GPS time (UTC + offset)");
    dprintf("gps log on gpx [s] | on nmea | off  track to \\GPS on the SD card");
    dprintf("gps page | feed <sentence> | reset LCD page GPS; parse one sentence; forget the parsed state");
}
static int kind_arg(const char *s, int *kind)
{
    if (!s || streq(s, "hot")) *kind = GPS_START_HOT; else if (streq(s, "cold")) *kind = GPS_START_COLD; else if (streq(s, "warm")) *kind = GPS_START_WARM; else return -1;
    return 0;
}
static void restart_with(const char *c)                 /* stock order for a setting that needs the receiver stopped: @GSTP, the setting, start */
{
    int a, b, s = 1;
    if (gpsd_state == GPSD_RUN) {
        a = cmd("GSTP", 5000); gwait((boot_flags & BF_QUICK) ? 20 : 500); b = cmd(c, 1000); s = cmd("GSP", 1000);
        t_run = last_rx_ms = ms_now();
        dprintf("gps: @GSTP %s, @%s %s, @GSP %s", a > 0 ? "Done" : "no reply", c, b > 0 ? "Done" : b < 0 ? "ERROR reply" : "no reply", s > 0 ? "Done" : "no reply");
        if (s <= 0) gpsd_state = GPSD_STOPPED;
    } else if (gpsd_state == GPSD_STOPPED) { b = cmd(c, 1000); dprintf("gps: @%s %s", c, b > 0 ? "Done" : b < 0 ? "ERROR reply" : "no reply"); }
    else dprintf("gps: stored; sent at the next gps on");
}

void m_gps_cmd(char *arg)
{
    char *av[8]; int ac = 0, kind; uint32_t v;
    char *rest = arg;
    while (*rest && *rest != ' ') rest++;
    while (*rest == ' ') rest++;                        /* text after the subcommand, untouched (raw, feed) */
    {
        static char copy[128]; char *p;
        snprintf_(copy, sizeof copy, "%s", arg);
        for (p = copy; *p && ac < 8; ) { while (*p == ' ') p++; if (!*p) break; av[ac++] = p; while (*p && *p != ' ') p++; if (*p) *p++ = 0; }
    }
    if (!ac) { usage(); return; }
    if (streq(av[0], "status")) status();
    else if (streq(av[0], "sats")) sats();
    else if (streq(av[0], "on")) {
        if (kind_arg(ac > 1 ? av[1] : 0, &kind)) { usage(); return; }
        if (gpsd_state == GPSD_SLEEP) gpsd_state = GPSD_OFF;
        m_gps_start(kind, 1);
    }
    else if (streq(av[0], "off")) { gpsd_user_off = 1; if (gpsd_state == GPSD_SLEEP) { gpsd_state = GPSD_OFF; dprintf("gps: off (was in power save sleep)"); } else m_gps_stop_off(1); log_close(0); }
    else if (streq(av[0], "start")) {
        int r;
        if (kind_arg(ac > 1 ? av[1] : 0, &kind)) { usage(); return; }
        if (!on()) return;
        r = cmd(kind_cmd(kind), 1000);
        if (r > 0) { gpsd_state = GPSD_RUN; t_run = last_rx_ms = ms_now(); gpsd_nodata = 0; last_kind = (uint8_t)kind; }
        dprintf("gps: @%s %s (%s start)", kind_cmd(kind), r > 0 ? "Done" : r < 0 ? "ERROR reply" : "no reply", kind_name(kind));
    }
    else if (streq(av[0], "stop")) {
        int r;
        if (!on()) return;
        r = cmd("GSTP", 5000);
        if (r > 0) gpsd_state = GPSD_STOPPED;
        dprintf("gps: @GSTP %s", r > 0 ? "Done" : "no reply");
    }
    else if (streq(av[0], "raw")) {
        int r;
        if (!on()) return;
        if (!*rest || strlen(rest) > 40) { dprintf("gps: usage: gps raw <command text, at most 40 characters>"); return; }
        echo = 1; r = cmd(rest, 1000); echo = 0;
        if (r > 0) dprintf("gps: @%s acknowledged", rest); else if (r < 0) dprintf("gps: @%s: error reply from the receiver", rest); else dprintf("gps: no reply to @%s within 1000 ms", rest);
    }
    else if (streq(av[0], "sys")) {
        static const struct { const char *n; uint8_t bit; } names[] = { { "gps", 0x01 }, { "glo", 0x02 }, { "sbas", 0x04 }, { "qzss", 0x08 }, { "qzl1s", 0x20 }, { "bds", 0x40 }, { "gal", 0x80 } };
        uint32_t m = 0; char c[16], h[3];
        if (ac == 2 && !num(av[1], &v)) m = v;
        else for (int i = 1; i < ac; i++) {
            unsigned k = 0;
            for (; k < sizeof names / sizeof names[0]; k++) if (streq(av[i], names[k].n)) { m |= names[k].bit; break; }
            if (k == sizeof names / sizeof names[0]) { m = 0x100; break; }
        }
        if (ac < 2 || !m || m > 0xFF) { dprintf("gps: usage: gps sys <gps glo sbas qzss qzl1s bds gal ...> or 0x01..0xFF (now 0x%02x); refused", cfg_sys); return; }
        cfg_sys = (uint8_t)m; hex2(h, cfg_sys); snprintf_(c, sizeof c, "GNS 0x%s", h);
        dprintf("gps: constellation mask 0x%s", h);
        restart_with(c);
    }
    else if (streq(av[0], "rate")) {
        char c[24];
        if (ac != 2 || num(av[1], &v) || v < 100 || v > 2000) { dprintf("gps: usage: gps rate <100..2000 ms> (now %u; the stock firmware uses 1000 only); refused", cfg_rate); return; }
        cfg_rate = (uint16_t)v; snprintf_(c, sizeof c, "GSOP 1 %u 0", cfg_rate);
        dprintf("gps: fix interval %u ms", cfg_rate);
        restart_with(c);
    }
    else if (streq(av[0], "time")) {
        char c[32]; int r;
        if (!on()) return;
        if (gtim_text(c, sizeof c)) { dprintf("gps: refused: the RTC is not readable or its date is not plausible"); return; }
        r = cmd(c, 1000);
        dprintf("gps: @%s %s", c, r > 0 ? "Done" : r < 0 ? "ERROR reply" : "no reply");
    }
    else if (streq(av[0], "psave")) {
        uint32_t a = 0, b = 0;
        if (ac == 2 && streq(av[1], "off")) { psave_on_s = psave_off_s = 0; dprintf("gps: power save off"); return; }
        if (ac == 3 && streq(av[1], "stock") && !num(av[2], &b) && (b == 1 || b == 2 || b == 4 || b == 8)) { a = 300; b *= 60; }   /* stock table 600/1200/2400/4800 after 3000 ticks */
        else if (ac != 3 || num(av[1], &a) || num(av[2], &b)) a = 0;
        if (a < 1 || a > 3600 || b < 1 || b > 3600) { dprintf("gps: usage: gps psave <on 1..3600 s> <off 1..3600 s> | stock <1|2|4|8> | off (range)"); return; }
        psave_on_s = (uint16_t)a; psave_off_s = (uint16_t)b; t_run = ms_now();
        dprintf("gps: power save: %u s on, then @GSTP @BUP and supply off for %u s, hot start", psave_on_s, psave_off_s);
    }
    else if (streq(av[0], "tz")) {
        int neg = ac == 2 && av[1][0] == '-';
        if (ac != 2 || num(av[1] + (neg || av[1][0] == '+'), &v) || v > 840) { dprintf("gps: usage: gps tz <-840..840 minutes the RTC is ahead of UTC> (range; now %d)", cfg_tz); return; }
        cfg_tz = (int16_t)(neg ? -(int)v : (int)v);
        dprintf("gps: RTC = UTC %s%d min", cfg_tz < 0 ? "-" : "+", cfg_tz < 0 ? -cfg_tz : cfg_tz);
    }
    else if (streq(av[0], "rtc")) {
        char t[96];
        if (ac == 1) {
            uint32_t have = 0, now; char a[24], g[24]; const char *why; int r = rtc_read(&have);
            now = ms_now(); why = gps_time_invalid(now);
            if (r) snprintf_(a, sizeof a, "%s", r == -100 ? "not a valid time" : i2c_err(r)); else fmt_dt(a, sizeof a, have);
            if (gps.have_tod && gps.have_date) snprintf_(g, sizeof g, "%04d-%02d-%02d %02d:%02d:%02d", gps.year, gps.mon, gps.day, gps.hh, gps.mm, gps.ss); else snprintf_(g, sizeof g, "--");
            dprintf("gps rtc: rtc %s, gps %s %s%s%s, offset %s%d min, auto %s, set %u times", a, g, why ? "not valid (" : "valid", why ? why : "", why ? ")" : "",
                    cfg_tz < 0 ? "-" : "+", cfg_tz < 0 ? -cfg_tz : cfg_tz, gps_rtc_auto ? "on" : "off", rtc_sets);
            if (!r && !why) dprintf("gps rtc: the RTC is %d s ahead of GPS time + offset", (int32_t)(have - (gps_now_epoch(now) + (uint32_t)((int32_t)cfg_tz * 60))));
        } else if (ac == 2 && streq(av[1], "set")) {
            if (gpsd_state == GPSD_RUN) {               /* write right after the next RMC: the freshest second there is */
                uint32_t s0 = gps.rmc_seq, t0 = ms_now();
                while (gps.rmc_seq == s0 && ms_now() - t0 < 2500u) gwait(5);
            }
            rtc_set_from_gps(t, sizeof t);
            dprintf("gps rtc: %s", t);
        } else if (ac == 3 && streq(av[1], "auto") && (streq(av[2], "on") || streq(av[2], "off"))) {
            m_time_alias(TSRC_GPS, streq(av[2], "on")); auto_checked = 0;       /* one selector for all sources (time source ...): this switch is an alias */
            dprintf("gps rtc: auto %s%s; %s", gps_rtc_auto ? "on" : "off", gps_rtc_auto ? " (set when the time is valid, then checked once a minute, corrected from 2 s)" : "", m_time_sel_text(t, sizeof t));
        } else dprintf("gps: usage: gps rtc | gps rtc set | gps rtc auto on|off");
    }
    else if (streq(av[0], "log")) {
        if (ac >= 3 && streq(av[1], "on") && streq(av[2], "gpx")) {
            v = 1;
            if (ac > 3 && (num(av[3], &v) || v < 1 || v > 3600)) { dprintf("gps: usage: gps log on gpx [1..3600 s]"); return; }
            log_open(1, v);
        } else if (ac == 3 && streq(av[1], "on") && streq(av[2], "nmea")) log_open(2, 1);
        else if (ac == 2 && streq(av[1], "off")) log_close(1);
        else { char t[96]; dprintf("gps log: %s", m_gps_log_text(t, sizeof t)); dprintf("gps: usage: gps log on gpx [s] | gps log on nmea | gps log off"); }
    }
    else if (streq(av[0], "loc")) {
        int32_t la, lo; char loc[9];
        if (ac == 1) { if (!gps.pos_valid) { dprintf("gps loc: no position"); return; } la = gps.lat_e7; lo = gps.lon_e7; }
        else if (ac != 3 || gps_parse_deg(av[1], &la) || gps_parse_deg(av[2], &lo)) { dprintf("gps: usage: gps loc [<lat> <lon>]  (degrees, south / west negative)"); return; }
        else if (la < -900000000 || la > 900000000) { dprintf("gps: latitude out of range"); return; }
        gps_locator(la, lo, loc);
        dprintf("gps loc: %s", loc);
    }
    else if (streq(av[0], "feed")) dprintf("gps feed: %s", gps_nmea_result(gps_nmea_line(rest, ms_now())));
    else if (streq(av[0], "reset")) { gps_nmea_reset(); rx_lost = 0; dprintf("gps: parsed state and counters cleared"); }
    else if (streq(av[0], "page")) { ui_page = ui_gps_page(); ui_redraw(); dprintf("gps: LCD page GPS (page %d)", ui_page + 1); }
    else usage();
}

/* ---- tests, group m_gps (not part of `run all`: `run m_gps` or by name) ---- */
int t_gpsparse(struct tctx *c)
{
    char m[96];
    int r = gps_selftest_parse(m, sizeof m);
    return r ? t_fail(c, "%s", m) : t_pass(c, "%s", m);
}
int t_gpsloc(struct tctx *c)
{
    char m[96];
    return gps_selftest_loc(m, sizeof m) ? t_fail(c, "%s", m) : t_pass(c, "%s", m);
}
int t_gpsinit(struct tctx *c)
{
    char loc[9] = "--"; uint32_t n0, bad0, t0, n, bad; int sent, acked; char ver[12], fix[8], first[16];
    if (gpsd_state != GPSD_OFF) { if (gpsd_state == GPSD_SLEEP) gpsd_state = GPSD_OFF; else m_gps_stop_off(0); }
    if (m_gps_start(GPS_START_HOT, 0)) return t_fail(c, "no reply to @GSTP on SCIF2 after power-up: module silent");
    sent = init_sent; acked = init_acked; snprintf_(ver, sizeof ver, "%s", gpsd_version); snprintf_(first, sizeof first, "%s", init_bad);
    n0 = gps.n_ok; bad0 = gps.n_cksum + gps.n_malformed; t0 = ms_now();
    while (ms_now() - t0 < 4000u && !test_expired() && !(gps.n_ok - n0 >= 16 && gps.pos_valid && gps.fix_mode >= 2)) gwait(20);
    n = gps.n_ok - n0; bad = gps.n_cksum + gps.n_malformed - bad0;
    snprintf_(fix, sizeof fix, "%s", gps_fix_name());
    if (gps.pos_valid) gps_locator(gps.lat_e7, gps.lon_e7, loc);
    m_gps_stop_off(0);
    if (acked != sent) return t_fail(c, "version %s, %d of %d commands acknowledged (first without: @%s)", ver, acked, sent, first);
    if (!n) return t_fail(c, "version %s, %d commands ok, but no valid sentence in 4 s (%u bad)", ver, sent, bad);
    return t_pass(c, "version %s, %d commands ok, %u sentences (%u bad), fix %s %s, stopped, backup, off", ver, sent, n, bad, fix, loc);
}
