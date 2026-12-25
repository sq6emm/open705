/* open705 product firmware - the GPS receiver as a UTC source (20261218, docs/API.md 19): main/diag/m_gps_nmea.c (the NMEA parser,
 * the time-validity rule gps_time_invalid, the calendar) compiled into this image by inclusion (not copied, not changed; as wlan_inc.c
 * does with main/diag/m_wlan.c), plus a non-blocking driver for the main loop.
 *
 * Hardware (IC-705 service manual p.85, main CPU IC: GPS_TXD = P4_14 (ball G19), GPS_RXD = P4_15 (F22), GPS_RST = P11_2 (B4),
 * GPSPWS = P11_1 (C6), PSC = P11_0 (A4)): supply and reset as main/diag/t_radio.c gps_on() / gps_off() (radio-tested 2026-12-07):
 * reset low, PSC + GPSPWS high, 10 ms, reset high, P4_14/15 function 7 = SCIF2, 115200 Bd (BRR 16). The receive FIFO holds 16 bytes
 * = 1.4 ms at that rate: the 1 kHz interrupt (tick.c -> gps_irq) moves it into a RAM ring, as bt_inc.c does for SCIF4, and notes
 * the tick at which a burst of sentences began (a quiet line for >= 200 ms before it).
 * Start-up (main/diag/m_gps.c m_gps_start = stock FUN_2011e22c, every command answered "[NAME] Done" or "Err", 1 s each, one per
 * pass): 600 ms after reset, @GSTP (again after 500 ms if silent: then the module is off and powered down), @GVI, @GSOP 1 1000 0,
 * @GSBA 1, @BSSL 0x000040EF, @ABPT 60, @ABUP 1, @AEPS 1, @PSPM 0x1, 500 ms, @GNS 0x09, @GSP (hot start). Off: @GSTP, @BUP, supply off.
 * Time: every RMC that passes gps_time_invalid() (status A twice in a row, a date, not older than 2.5 s) is offered to the selector
 * (utc_offer, quality 100) as "UTC second hh:mm:ss began gps_lat_ms before the first byte of this second's burst". gps_lat_ms is the
 * receiver's output delay: NOT measured on the radio (0 here; the emulator's model starts the burst on the second). With MENU > Time
 * > GPS receiver off (gpson=0, the default) nothing here touches a pin.
 * No rt.h here (the drivers' diag.h comes from rtcore/drvenv, whose include guard DIAG_H keeps main/diag/diag.h out). */
#include "drvenv/diag.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "../../diag/m_gps_nmea.c"
#include "o705api.h"
#include "timesrc.h"

uint32_t irq_save(void);
void irq_restore(uint32_t c);
int rx_running(void);
int boot_confirmed(void);
extern volatile uint32_t tick_ms;
uint32_t gps_lat_ms;

#define UNIX_2000 946684800u
#define SC2(o) (0xE8008000u + (o))
#define STBCR4 0xFCFE0424u
#define GRXQ 2048u

static void g_rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }
static void g_pin_out(int port, int bit, int v)     /* latch first, then direction */
{
    REG32(GPIO_PSR(port)) = (0x10000u << bit) | (v ? 1u << bit : 0u);
    g_rmw16(GPIO_PMC(port), (uint16_t)(1u << bit), 0);
    g_rmw16(GPIO_PM(port), (uint16_t)(1u << bit), 0);
}
static void g_pin_in(int port, int bit)
{
    g_rmw16(GPIO_PMC(port), (uint16_t)(1u << bit), 0);
    g_rmw16(GPIO_PM(port), 0, (uint16_t)(1u << bit));
    g_rmw16(GPIO_PIBC(port), 0, (uint16_t)(1u << bit));
}
static void g_pin_fn(int port, uint16_t mask, int fn)
{
    fn--;
    g_rmw16(GPIO_PFC(port), mask, (fn & 1) ? mask : 0); g_rmw16(GPIO_PFCE(port), mask, (fn & 2) ? mask : 0); g_rmw16(GPIO_PFCAE(port), mask, (fn & 4) ? mask : 0);
    g_rmw16(GPIO_PBDC(port), mask, 0); g_rmw16(GPIO_PIPC(port), 0, mask); g_rmw16(GPIO_PMC(port), 0, mask);
}
static void g_pin_port(int port, uint16_t mask)
{
    g_rmw16(GPIO_PMC(port), mask, 0); g_rmw16(GPIO_PIPC(port), mask, 0); g_rmw16(GPIO_PM(port), 0, mask);
    g_rmw16(GPIO_PFC(port), mask, 0); g_rmw16(GPIO_PFCE(port), mask, 0); g_rmw16(GPIO_PFCAE(port), mask, 0);
}

/* ---- SCIF2 (main/diag/t_radio.c uart_open(2, 16)) and the interrupt's ring */
static volatile uint8_t g_rx[GRXQ];
static volatile uint32_t g_rx_r, g_rx_w, g_rx_drop, g_orer, g_last_tick, g_burst_tick, g_bursts;
static volatile uint8_t g_uart_on;
static void g_drain(void)                            /* interrupts off (the interrupt itself, or the caller) */
{
    uint32_t n, k;
    if (!g_uart_on) return;
    n = k = REG16(SC2(0x1C)) & 0x1Fu;
    if (n) {
        if (tick_ms - g_last_tick >= 200u) { g_burst_tick = tick_ms; g_bursts++; }      /* the first byte of a second's sentences */
        g_last_tick = tick_ms;
    }
    while (k--) {
        uint8_t c = REG8(SC2(0x14));
        if (g_rx_w - g_rx_r < GRXQ) g_rx[g_rx_w++ % GRXQ] = c; else g_rx_drop++;
    }
    if (n) REG16(SC2(0x10)) = (uint16_t)~0x0003u;
    if (REG16(SC2(0x24)) & 1u) { REG16(SC2(0x24)) = 0; g_orer++; }
}
void gps_irq(void) { g_drain(); }
static void g_uart_open(void)
{
    REG8(STBCR4) = REG8(STBCR4) & (uint8_t)~0x20u; (void)REG8(STBCR4);
    REG16(SC2(0x08)) = 0;
    REG16(SC2(0x18)) = 0x0006;
    (void)REG16(SC2(0x10)); REG16(SC2(0x10)) = 0;
    (void)REG16(SC2(0x24)); REG16(SC2(0x24)) = 0;
    REG16(SC2(0x00)) = 0;
    REG16(SC2(0x28)) = 0;
    REG8(SC2(0x04)) = 16;                           /* 115200 Bd */
    delay_us(200);
    REG16(SC2(0x18)) = 0x0030;
    REG16(SC2(0x08)) = 0x0030;
    { uint32_t c = irq_save(); g_rx_r = g_rx_w; g_last_tick = tick_ms; g_uart_on = 1; irq_restore(c); }
}
static void g_uart_close(void)
{
    uint32_t c = irq_save(); g_uart_on = 0; irq_restore(c);
    REG16(SC2(0x08)) = 0;
    REG8(STBCR4) = REG8(STBCR4) | 0x20u; (void)REG8(STBCR4);
}
static int g_put(const char *s)                     /* into the transmit FIFO (16 bytes; a command is <= 24: waits <= 1 ms for room) */
{
    for (; *s; s++) {
        uint32_t t0 = ms_now();
        while (!(REG16(SC2(0x10)) & 0x0020u)) { if (ms_now() - t0 > 20u) return -1; }
        REG8(SC2(0x0C)) = (uint8_t)*s;
        REG16(SC2(0x10)) = (uint16_t)~0x0060u;
    }
    return 0;
}

/* ---- the driver */
enum { GS_OFF, GS_RESET, GS_BOOT, GS_CMD, GS_PAUSE, GS_RUN, GS_DOWN, GS_FAIL, GS_RECONF };   /* (20261220: GS_RECONF a new @GNS mask while running) */
static const char *const g_st_name[] = { "off", "reset", "booting", "set-up", "set-up", "running", "powering down", "failed", "new systems" };
static const char *const g_cmds[] = { "GSTP", "GSTP", "GVI", "GSOP 1 1000 0", "GSBA 1", "BSSL 0x000040EF", "ABPT 60", "ABUP 1", "AEPS 1", "PSPM 0x1",
                                      "", "GNS 0x09", "GSP" };       /* "" = the stock 500 ms pause before @GNS */
#define G_NCMD (int)(sizeof g_cmds / sizeof g_cmds[0])
static struct {
    uint8_t st, ci, waiting, down_i, said_silent;
    int8_t reply;
    uint32_t t, t_cmd, t_conf, t_rx, t_on;
    uint32_t acked, sent, starts, offers, rmc_ok, no_data;
    char want[12], version[12], line[GPS_LINE_MAX + 2];
    int ll; uint8_t lover;
    uint32_t burst_ms;                              /* ms_now() of the first byte of the latest burst */
    uint32_t burst_seen;                            /* g_bursts taken */
    uint8_t hold, gns, rc_i, ttff_seen;             /* 20261220: hold bit 0 the application (the GPS screen), bit 1 an external client; the @GNS mask sent; GS_RECONF step */
    uint32_t ttff_ms, seq;                          /* time to first fix after the start command (0 = none yet); +1 per accepted sentence */
} G;

static void g_power_on(void)
{
    g_pin_out(11, 2, 0); g_pin_out(11, 0, 1); g_pin_out(11, 1, 1);         /* reset low, PSC, GPSPWS high */
    G.st = GS_RESET; G.t = ms_now();
}
static void g_power_off(void)
{
    g_uart_close();
    g_pin_port(4, 0xC000);
    g_pin_out(11, 2, 0); g_pin_out(11, 1, 0); g_pin_out(11, 0, 0);
    g_pin_in(11, 2); g_pin_in(11, 1); g_pin_in(11, 0);
    gps_nmea_stale();
}
static void g_send(const char *c)
{
    char b[32], gn[12]; int i = 0, k = 0;
    if (c[0] == 'G' && c[1] == 'N' && c[2] == 'S' && c[3] == ' ') {     /* 20261220: @GNS with the mask of MENU > Time > GNSS systems (gpssys) */
        G.gns = utc_cfg.gns ? utc_cfg.gns : 0x09; { static const char hx[] = "0123456789ABCDEF"; snprintf_(gn, sizeof gn, "GNS 0x%c%c", hx[G.gns >> 4], hx[G.gns & 15]); } c = gn;   /* (upper case, as M_GPS.md) */
    }
    b[k++] = '@';
    for (; c[i] && k < 28; i++) b[k++] = c[i];
    b[k++] = '\r'; b[k++] = '\n'; b[k] = 0;
    k = 0; G.want[k++] = '[';
    for (i = 0; c[i] && c[i] != ' ' && k < (int)sizeof G.want - 2; i++) G.want[k++] = c[i];
    G.want[k++] = ']'; G.want[k] = 0;
    G.reply = 0; G.waiting = 1; G.t_cmd = ms_now(); G.sent++;
    if (g_put(b)) G.reply = -2;                     /* (transmitter stuck: as no reply) */
}
static const char *g_find(const char *h, const char *n)
{
    for (; *h; h++) { int i = 0; while (n[i] && h[i] == n[i]) i++; if (!n[i]) return h; }
    return 0;
}
static void g_burst_now(void)                       /* the interrupt's burst tick -> the ms_now() clock */
{
    uint32_t c, bt, bn, tk, now;
    c = irq_save(); bt = g_burst_tick; bn = g_bursts; tk = tick_ms; now = ms_now(); irq_restore(c);
    if (bn == G.burst_seen) return;
    G.burst_seen = bn;
    G.burst_ms = now - (tk - bt);
}
static void g_line(char *l)
{
    uint32_t now = ms_now();
    if (l[0] == '$') {
        int r;
        g_burst_now();
        r = gps_nmea_line(l, now);
        if (r < 0) return;
        G.t_rx = now; G.no_data = 0; G.seq++;
        if (!G.ttff_seen && G.st == GS_RUN && gps.pos_valid && gps.fix_mode >= 2) {          /* 20261220: time to first fix */
            G.ttff_seen = 1; G.ttff_ms = now - G.t_on ? now - G.t_on : 1u; log_printf("gps: first fix %u ms after the start", G.ttff_ms);
        }
        if (r == GPS_T_RMC && utc_cfg.gps_on && !gps_time_invalid(now)) {   /* (20261220: a receiver held only by the GPS screen is not a time source) */
            G.rmc_ok++;
            if (now - G.burst_ms < 950u) {          /* (the RMC of this burst: its second began gps_lat_ms before the burst) */
                char note[24];
                snprintf_(note, sizeof note, "RMC, %u sats", gps.used_gga);
                utc_offer(O705_UTC_GPS, gps.rmc_epoch + UNIX_2000, 0, G.burst_ms - gps_lat_ms, 100, note);
                G.offers++;
            }
        }
        return;
    }
    if (!G.waiting) return;
    if (l[0] == '[' && !g_find(l, G.want)) return;   /* the late answer to an earlier command */
    if (g_find(l, "Done")) G.reply = 1;
    else if (g_find(l, "Err")) G.reply = -1;
    else if (G.ci == 2 && !G.version[0]) {          /* @GVI: the version line ahead of "[GVI] Done" */
        int i = 0;
        for (; l[i] && l[i] != ',' && i < (int)sizeof G.version - 1; i++) G.version[i] = l[i];
        G.version[i] = 0;
    }
}
static void g_lines(void)
{
    uint32_t c, r, w;
    int budget = 600;                               /* (bytes per pass: a second's burst is ~600) */
    c = irq_save(); g_drain(); r = g_rx_r; w = g_rx_w; irq_restore(c);
    while (r != w && budget-- > 0) {
        char ch = (char)g_rx[r++ % GRXQ];
        if (ch == '\n') {
            if (!G.lover && G.ll) { G.line[G.ll] = 0; g_line(G.line); }
            G.ll = 0; G.lover = 0;
        } else if (ch != '\r') { if (G.ll < GPS_LINE_MAX) G.line[G.ll++] = ch; else G.lover = 1; }
    }
    c = irq_save(); g_rx_r = r; irq_restore(c);
}
void gps_poll(void)
{
    uint32_t now = ms_now();
    int want = utc_cfg.gps_on || G.hold;            /* (20261220: or held by the GPS screen / an external client) */
    if (!boot_confirmed()) return;
    if (!G.t_conf) G.t_conf = ms_stamp_of(now);
    if (G.st != GS_OFF && G.st != GS_FAIL) g_lines();
    if (!want && G.st != GS_OFF && G.st != GS_DOWN) {            /* switched off: @GSTP @BUP when it ran, then the supply */
        if (G.st == GS_RUN) { G.st = GS_DOWN; G.down_i = 0; G.waiting = 0; }
        else { g_power_off(); G.st = GS_OFF; log_printf("gps: off"); return; }
    }
    if (!want && G.st == GS_FAIL) G.st = GS_OFF;
    switch (G.st) {
    case GS_OFF:
        if (!want || (!rx_running() && now - G.t_conf < 20000u)) return;    /* (after the receiver's start, as WLAN) */
        memset(G.version, 0, sizeof G.version); G.acked = G.sent = 0; G.ll = 0; G.lover = 0; G.said_silent = 0;
        gps_nmea_stale();
        G.ttff_seen = 0; G.ttff_ms = 0; G.gns = 0;
        g_power_on(); G.starts++;
        log_printf("gps: receiver on (SCIF2, P11_1 GPSPWS, P11_2 GPS_RST)");
        return;
    case GS_RESET:
        if (now - G.t < 10u) return;
        g_pin_out(11, 2, 1);                        /* out of reset */
        g_pin_fn(4, 0xC000, 7);
        g_uart_open();
        G.st = GS_BOOT; G.t = ms_now();
        return;
    case GS_BOOT:
        if (now - G.t < 600u) return;               /* stock: 550 ticks between the reset and the first command */
        G.ci = 0; G.st = GS_CMD; g_send(g_cmds[0]);
        return;
    case GS_PAUSE:
        if (now - G.t < 500u) return;
        G.ci++; G.st = GS_CMD; g_send(g_cmds[G.ci]);
        return;
    case GS_CMD:
        if (G.waiting && !G.reply && now - G.t_cmd < 1000u) return;
        G.waiting = 0;
        if (G.reply > 0) G.acked++;
        if (G.ci == 0 && G.reply > 0) G.ci = 1;     /* (the first @GSTP answered: the repeat is not needed) */
        else if (G.ci <= 1 && G.reply <= 0) {
            if (G.ci == 0) { G.st = GS_PAUSE; G.t = now; return; }   /* (500 ms, then @GSTP again: g_cmds[1]) */
            log_printf("gps: no reply to @GSTP on SCIF2 after power-up: module silent, supply off");
            g_power_off(); G.st = GS_FAIL; G.t = now;
            return;
        }
        if (G.ci + 1 >= G_NCMD) {
            G.st = GS_RUN; G.t_on = G.t_rx = now; G.no_data = 0;
            log_printf("gps: running, version %s, %u of %u commands acknowledged, hot start", G.version[0] ? G.version : "?", G.acked, G.sent);
            return;
        }
        if (!g_cmds[G.ci + 1][0]) { G.ci++; G.st = GS_PAUSE; G.t = now; return; }   /* (the pause entry: PAUSE sends the one after it) */
        G.ci++; g_send(g_cmds[G.ci]);
        return;
    case GS_RUN:
        if (!G.no_data && (int32_t)(now - G.t_rx) > 5000) {   /* (signed: t_rx may be later than now - g_lines ran after it was read) */ G.no_data = 1; gps_nmea_stale(); log_printf("gps: no sentence for 5 s"); }
        if (G.gns && G.gns != (utc_cfg.gns ? utc_cfg.gns : 0x09)) { G.st = GS_RECONF; G.rc_i = 0; G.waiting = 0; log_printf("gps: systems changed (gpssys): @GSTP, @GNS, @GSP"); }
        return;
    case GS_RECONF:                                 /* 20261220: a setting change while running, the stock order (M_GPS.md): @GSTP, 500 ms, the setting, @GSP */
        if (G.waiting && !G.reply && now - G.t_cmd < 1000u) return;
        G.waiting = 0;
        if (G.rc_i == 0) { g_send("GSTP"); G.rc_i = 1; G.t = now; return; }
        if (G.rc_i == 1) { if (now - G.t < 500u) return; g_send("GNS 0x09"); G.rc_i = 2; return; }   /* (g_send puts the mask of gpssys in) */
        if (G.rc_i == 2) { g_send("GSP"); G.rc_i = 3; return; }
        G.st = GS_RUN; G.t_rx = now; G.no_data = 0;
        log_printf("gps: running with @GNS 0x%02X", G.gns);
        return;
    case GS_DOWN:                                   /* stock shutdown FUN_20123714: @GSTP, @BUP, then the supply */
        if (G.waiting && !G.reply && now - G.t_cmd < 1000u) return;
        G.waiting = 0;
        if (G.down_i < 2) { g_send(G.down_i ? "BUP" : "GSTP"); G.down_i++; return; }
        g_power_off(); G.st = GS_OFF;
        log_printf("gps: off (@GSTP, @BUP, supply off)");
        return;
    case GS_FAIL:
        if (now - G.t > 60000u) G.st = GS_OFF;      /* (another try a minute later) */
        return;
    }
}
int gps_stat(char *o, int cap)
{
    uint32_t now = ms_now();
    const char *why;
    if (!utc_cfg.gps_on) return snprintf_(o, cap, "receiver off (MENU > Time > GPS)");
    if (G.st == GS_FAIL) return snprintf_(o, cap, "module silent (retry in 1 min)");
    if (G.st != GS_RUN) return snprintf_(o, cap, "starting (%s)", g_st_name[G.st]);
    if (G.no_data) return snprintf_(o, cap, "no data from the receiver");
    why = gps_time_invalid(now);
    if (!why) return snprintf_(o, cap, "fix %s, %u sats", gps_fix_name(), gps.used_gga);
    return snprintf_(o, cap, "searching, %u sats seen", gps.n_sat);
}
/* 20261218 (owner): the receiver's position as a 6-character Maidenhead locator for the spot reporter (spot.c, mygrid=auto): 1 = a valid
 * fix (gpson=1, the receiver running and talking, a position not older than 5 s), loc = "AA00aa"; 0 = no fix, loc = "" */
int gps_fix_locator(char loc[7])
{
    char l8[9];
    loc[0] = 0;
    if (!utc_cfg.gps_on || G.st != GS_RUN || G.no_data || !gps.pos_valid || ms_now() - gps.t_any_ms > 5000u) return 0;
    gps_locator(gps.lat_e7, gps.lon_e7, l8);
    for (int i = 0; i < 6; i++) loc[i] = i < 4 ? l8[i] : (char)(l8[i] - 'A' + 'a');
    loc[6] = 0;
    return 1;
}
int gps_describe(char *o, int cap)
{
    const char *why = gps_time_invalid(ms_now());
    return snprintf_(o, cap, "gps: %s (gpson=%u), version %s, %u starts, commands %u/%u acknowledged, sentences ok %u bad checksum %u, RMC with valid time %u, "
                     "offered %u, sats seen %u used %u, fix %s, time %s, rx overruns %u lost %u, output delay %u ms (not measured)",
                     g_st_name[G.st], utc_cfg.gps_on, G.version[0] ? G.version : "?", G.starts, G.acked, G.sent, gps.n_ok, gps.n_cksum, G.rmc_ok, G.offers,
                     gps.n_sat, gps.used_gga, gps_fix_name(), why ? why : "valid", g_orer, g_rx_drop, gps_lat_ms);
}
/* 20261218 (API 0.9 addition, APRS): EV_GPS once a second while the receiver has a position (the application's APRS beacon, map, distances),
 * one event with fix = 0 when it is lost */
int rt_event(uint16_t type, const void *payload, uint16_t n);
void gps_ev_poll(void)
{
    static uint32_t t_last; static uint8_t had;
    struct o705_gps e;
    uint32_t now = ms_now();
    int ok;
    if (now - t_last < 1000u) return;
    t_last = now;
    ok = utc_cfg.gps_on && G.st == GS_RUN && !G.no_data && gps.pos_valid && now - gps.t_any_ms <= 5000u;
    if (!ok && !had) return;
    for (unsigned i = 0; i < sizeof e; i++) ((uint8_t *)&e)[i] = 0;
    e.fix = (uint8_t)(ok ? 1 : 0); e.sats = (uint8_t)gps.used_gga;
    e.lat_e7 = gps.lat_e7; e.lon_e7 = gps.lon_e7;
    e.course_deg = gps.sog_valid ? (uint16_t)(gps.course_cdeg / 100u % 360u) : 0xFFFFu;
    e.speed_kmh10 = gps.sog_valid ? (uint16_t)(gps.speed_ckmh / 10u) : 0u;
    e.alt_m = gps.alt_valid ? (int16_t)(gps.alt_dm / 10) : 0;
    if (rt_event(O705_EV_GPS, &e, sizeof e)) had = (uint8_t)ok;
}

/* ==== 20261220: the GPS screen (app/gnssview.c) - the hold, the state for the screen and MSG_GNSS, the console's `gps [sats]` ==== */
int gnss_command(int who, uint8_t op)               /* who: 0 the application, 1 an external client */
{
    switch (op) {
    case O705_GNSS_OP_RELEASE: G.hold &= (uint8_t)~(1u << who); return O705_OK;
    case O705_GNSS_OP_HOLD:
        if (!(G.hold & (1u << who))) log_printf("gps: held by the %s%s", who ? "external client" : "GPS screen", utc_cfg.gps_on ? "" : " (gpson=0: not a time source)");
        G.hold |= (uint8_t)(1u << who); return O705_OK;
    case O705_GNSS_OP_GET: return O705_OK;
    }
    return O705_EINVAL;
}
static int g_live(uint32_t now) { return (G.st == GS_RUN || G.st == GS_RECONF) && !G.no_data && now - gps.t_any_ms <= 5000u; }
void api_gnss_get(struct o705_gnss *o)
{
    uint32_t now = ms_now();
    int live;
    memset(o, 0, sizeof *o);
    o->held = G.hold; o->gns = G.gns ? G.gns : (utc_cfg.gns ? utc_cfg.gns : 0x09);
    o->sentences = gps.n_ok; o->cksum_bad = gps.n_cksum; o->ttff_ms = G.ttff_ms;
    o->hdop = o->pdop = o->vdop = 0xFFFFu;
    if (G.st == GS_OFF || G.st == GS_FAIL || G.st == GS_DOWN) { o->state = O705_GNSS_OFF; return; }
    if (G.st != GS_RUN && G.st != GS_RECONF) { o->state = O705_GNSS_STARTING; return; }
    o->on_ms = now - G.t_on;
    live = g_live(now);
    if (!live) { o->state = O705_GNSS_NODATA; return; }
    o->in_view = gps.n_sat; o->used = gps.n_used;
    for (int i = 0; i < gps.n_sat; i++) if (gps.sat[i].sys < 8) o->view_sys[gps.sat[i].sys]++;
    for (int i = 0; i < gps.n_used; i++) if (gps.used[i].sys < 8) o->used_sys[gps.used[i].sys]++;
    o->fix = gps.pos_valid ? (gps.fix_mode >= 2 ? gps.fix_mode : 2) : 0;
    o->state = o->fix ? O705_GNSS_FIX : O705_GNSS_SEARCHING;
    o->hdop = gps.hdop; o->pdop = gps.pdop; o->vdop = gps.vdop;
    if (gps.pos_valid) {
        char l8[9];
        o->flags |= O705_GNSS_F_POS; o->lat_e7 = gps.lat_e7; o->lon_e7 = gps.lon_e7;
        gps_locator(gps.lat_e7, gps.lon_e7, l8);
        for (int i = 0; i < 6; i++) o->locator[i] = i < 4 ? l8[i] : (char)(l8[i] - 'A' + 'a');
    }
    if (gps.alt_valid) { o->flags |= O705_GNSS_F_ALT; o->alt_dm = gps.alt_dm; }
    if (gps.sog_valid) { o->flags |= O705_GNSS_F_SOG; o->speed_kmh10 = (uint16_t)((gps.speed_ckmh + 5u) / 10u); o->course_d10 = (uint16_t)((gps.course_cdeg + 5u) / 10u % 3600u); }
    if (gps.have_tod) { o->flags |= O705_GNSS_F_TIME; o->hh = gps.hh; o->mm = gps.mm; o->ss = gps.ss; }
    if (gps.have_date) { o->flags |= O705_GNSS_F_DATE; o->year = gps.year; o->mon = gps.mon; o->day = gps.day; }
}
int api_gnss_sats(struct o705_gnss_sat *s, int max)
{
    int n = 0;
    if (!g_live(ms_now())) return 0;
    for (int i = 0; i < gps.n_sat && n < max; i++, n++) {
        const struct gps_sat *g = &gps.sat[i];
        s[n].prn = g->prn; s[n].az = g->az; s[n].el = g->el; s[n].snr = g->snr; s[n].sys = g->sys; s[n].used = (uint8_t)gps_sat_used(g);
    }
    return n;
}
uint32_t api_gnss_seq(void) { return G.seq; }
int gps_console(const char *a, char *o, int cap)
{
    struct o705_gnss g;
    int n;
    api_gnss_get(&g);
    n = gps_describe(o, cap);
    n += snprintf_(o + n, cap - n, "\ngps: screen state %u, fix %u, used %u / %u in view (G %u S %u R %u E %u C %u J %u), TTFF %u ms, @GNS 0x%02X, held %x",
                   g.state, g.fix, g.used, g.in_view, g.view_sys[0], g.view_sys[1], g.view_sys[2], g.view_sys[3], g.view_sys[4], g.view_sys[5], g.ttff_ms, g.gns, g.held);
    if (streq(a, "sats")) {
        struct o705_gnss_sat s[GPS_MAX_SATS];
        int k = api_gnss_sats(s, GPS_MAX_SATS);
        for (int i = 0; i < k && n < cap - 48; i++) {
            char az[6], sn[4];
            if (s[i].az == 0xFFFFu) snprintf_(az, sizeof az, "-"); else snprintf_(az, sizeof az, "%u", s[i].az);
            if (s[i].snr == 255) snprintf_(sn, sizeof sn, "-"); else snprintf_(sn, sizeof sn, "%u", s[i].snr);
            n += snprintf_(o + n, cap - n, "\ngps: %c%02u el %d az %s snr %s%s", gps_sys_letter[s[i].sys < GSYS_N ? s[i].sys : GSYS_N - 1], s[i].prn, s[i].el, az, sn, s[i].used ? " used" : "");
        }
    } else if (a[0]) n += snprintf_(o + n, cap - n, "\nusage: gps [sats]");
    return n;
}
