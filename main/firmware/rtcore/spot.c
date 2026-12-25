/* open705 product firmware - the spot reporter over the WLAN station (20261218, docs/API.md 19.4): the radio's own decodes (dg.h line
 * ring: FT8, FT4, JT4, Q65, PI4, WSPR - never CW) to PSKReporter (pskrep=1) and the WSPR decodes to WSPRnet (wsprnet=1), in the main
 * loop, never waiting for the network (wlan_inc.c wli_dns_* / wli_udp_open / wli_sendto / wli_tcp_open / wli_connect_* / wli_send /
 * wli_recv). Model: ntp.c.
 *
 * When: pskrep=1 / wsprnet=1, mycall (the operator's call) valid, a locator, the WLAN station joined with an address (wlansvc_sta_up),
 * the UTC known. The locator (owner 2026-12-18): mygrid=auto (the default) = the 6-character square of the GPS fix (gps_inc.c
 * gps_fix_locator: gpson=1 and a valid fix; looked at every pass, a move into another square = the new locator in the next receiver
 * record); a manual 4 / 6-character mygrid wins over GPS. No fix and no manual locator = no reporting ("no locator: GPS has no fix"). Lines that come while that is not so are passed over (never queued for later).
 * Which station: the TRANSMITTING one of the message (spot_sender): "CQ [DX|NA|TEST|..] CALL [GRID]" -> CALL (+ GRID), "CALL1 CALL2
 * GRID|report|RR73|RRR|73" -> CALL2 (the grid only from a 4-character locator that is not RR73), "CALL1 CALL2 R GRID" -> CALL2 + GRID,
 * "CALL GRID" (JT4 / PI4 style) -> CALL + GRID, "CALL" alone (PI4 beacon) -> CALL; WSPR "CALL GRID DBM" (type 1), "CALL DBM" (type 2),
 * "<CALL> GRID6 DBM" (type 3, the brackets dropped). A hashed call "<...>", free text, a word that is no callsign, our own call: nothing.
 * The frequency = the line's rf_hz (dial + audio); a line with no dial (rf_hz 0) or no time is not reported.
 *
 * PSKReporter (https://pskreporter.info/pskdev.html, read 2026-12-18): UDP to report.pskreporter.info:4739 (looked up; again every hour
 * and after a failure), one source socket for every datagram. IPFIX: header {00 0A, length, export time (unix), sequence = the sender
 * records sent before, random id (once per power-up)}; the receiver options template (0x9992: receiverCallsign, receiverLocator,
 * decodingSoftware) and the sender template variant D (0x9993: senderCallsign, frequency u32, sNR i8, iMD i8 = 0, mode, informationSource
 * u8 = 1, senderLocator ("" when unknown), flowStartSeconds = the decode period's start) in the first three datagrams and then once an
 * hour; then the receiver record ("open705 <fw>") and the sender records back to back, each set null padded to 4 bytes, at most
 * SPOT_DGRAM bytes (the module's datagram limit: the rest waits for the next datagram). At most one datagram every 5 minutes on a timer
 * that is not aligned to the clock (the first 2..5 minutes after the reporter became active, from the random id) unless the queue would
 * fill a datagram; an empty queue sends nothing. A call is reported once per hour per band (dedupe table of 128 call + MHz entries; a
 * spot still queued gets the locator of a later decode of the same call); never twice within 5 minutes on any band.
 *
 * WSPRnet (format of WSJT-X 2.x Network/wsprnet.cpp, GPL-3): one HTTP/1.1 POST to wsprnet.org:80 /post/ per spot, form encoded,
 * function=wspr&date=YYMMDD&time=HHMM&sig=&dt=&drift=0&tqrg=<MHz, 6 decimals>&tcall=&tgrid=&dbm=&version=open705-<fw>&rcall=&rgrid=
 * &rqrg=<dial MHz>&mode=2 (WSPR-2; the decoder gives no drift: 0). Queue of 32, sent one after another as they come. The status line of
 * the answer: 200 = sent; 5xx / no answer in 10 s / connect refused: tried again after a back-off (15 s, 30 s, 60 s, then 5 min) and the
 * name looked up again; another status: that spot dropped (counted as a failure). One connection at a time, connect / send / answer
 * each in steps of the main loop. No wsprstat ("no spot this period") reports. */
#include "rt.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "api.h"
#include "wlan.h"
#include "spot.h"
#include "dg.h"
#include "timesrc.h"                       /* gps_fix_locator (mygrid=auto) */

#define PSK_HOST     "report.pskreporter.info"
#define PSK_PORT     4739u
#define WN_HOST      "wsprnet.org"
#define WN_PORT      80u
#define SPOT_DGRAM   1400                           /* wli_sendto's limit (the module's WL_RXMAX) */
#define PSK_EVERY_MS 300000u                        /* one datagram every 5 minutes at most */
#define PSK_DESC_MS  3600000u                       /* the templates again every hour */
#define IP_TTL_MS    3600000u                       /* a looked-up address is used for an hour */
#define DNS_MS       5000u
#define WN_WAIT_MS   10000u                         /* connect / send / the answer */
#define PQ           64                             /* PSKReporter queue */
#define WQ           32                             /* WSPRnet queue */
#define DD           128                            /* dedupe table */

struct spot_cfg spot_cfg;
volatile uint32_t spot_test_send;
uint32_t spot_poll_us_max;

static const char *mode_name(int m)
{
    switch (m) { case DG_FT8: return "FT8"; case DG_FT4: return "FT4"; case DG_WSPR: return "WSPR"; case DG_JT4: return "JT4";
                 case DG_PI4: return "PI4"; case DG_Q65: return "Q65"; default: return 0; }
}

/* ---------------------------------------------------------------- calls, locators, messages */
static int up(char c) { return c >= 'A' && c <= 'Z'; }
static int dig(char c) { return c >= '0' && c <= '9'; }
static char upc(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }
int spot_call_ok(const char *c)
{
    int n = (int)strlen(c), base = 0, i = 0;
    if (n < 3 || n > SPOT_CALL_MAX) return 0;
    while (i < n) {                                 /* the parts between '/' (PA/SP6ABC, SP6ABC/P, SP6ABC/QRP) */
        int j = i, l, d = 0, a = 0;
        while (j < n && c[j] != '/') { if (dig(c[j])) d = 1; else if (up(c[j])) a = 1; else return 0; j++; }
        l = j - i;
        if (!l) return 0;
        if (d && a && l >= 3 && up(c[j - 1])) base = 1;   /* (a locator JO81 ends in a digit: never a call) */
        i = j + 1;
        if (j < n && i >= n) return 0;              /* (ends in '/') */
    }
    return base;
}
static int ar(char c) { c = upc(c); return c >= 'A' && c <= 'R'; }
static int ax(char c) { c = upc(c); return c >= 'A' && c <= 'X'; }
int spot_grid_ok(const char *g)
{
    int n = (int)strlen(g);
    if (n != 4 && n != 6) return 0;
    if (!ar(g[0]) || !ar(g[1]) || !dig(g[2]) || !dig(g[3])) return 0;
    return n == 4 || (ax(g[4]) && ax(g[5]));
}
static int grid4(const char *w) { return strlen(w) == 4 && spot_grid_ok(w) && !streq(w, "RR73"); }
static int report(const char *w)                    /* -07 +05 R-15 R+05 RR73 RRR 73 */
{
    if (streq(w, "RR73") || streq(w, "RRR") || streq(w, "73")) return 1;
    if (*w == 'R') w++;
    if ((*w != '-' && *w != '+') || !dig(w[1]) || !dig(w[2]) || w[3]) return 0;
    return 1;
}
static int num(const char *w, int *v)
{
    int x = 0;
    if (!*w) return 0;
    for (; *w; w++) { if (!dig(*w)) return 0; x = x * 10 + (*w - '0'); if (x > 99) return 0; }
    *v = x;
    return 1;
}
static int take_call(const char *w, char *call)     /* a call word ("<K1ABC>" = a resolved hash: K1ABC; "<...>" = unknown) */
{
    char t[SPOT_CALL_MAX + 3];
    int n = (int)strlen(w);
    if (n >= (int)sizeof t) return 0;
    if (w[0] == '<') { if (n < 3 || w[n - 1] != '>') return 0; memcpy(t, w + 1, (size_t)(n - 2)); t[n - 2] = 0; }
    else memcpy(t, w, (size_t)n + 1);
    if (!spot_call_ok(t)) return 0;
    memcpy(call, t, strlen(t) + 1);
    return 1;
}
int spot_sender(const char *text, int mode, char *call, char *grid, int *dbm)
{
    char b[48], *w[8];
    int n = 0, i, k;
    for (i = 0; text[i] && i < (int)sizeof b - 1; i++) b[i] = upc(text[i]);
    b[i] = 0;
    for (char *p = b; *p && n < 8; ) {
        while (*p == ' ') *p++ = 0;
        if (!*p) break;
        w[n++] = p;
        while (*p && *p != ' ') p++;
    }
    if (n >= 8) return 0;
    grid[0] = 0; *dbm = 0;
    if (mode == DG_WSPR) {                          /* type 1 CALL GRID4 DBM, type 2 CALL DBM, type 3 <CALL> GRID6 DBM */
        if (n == 3 && take_call(w[0], call) && spot_grid_ok(w[1]) && num(w[2], dbm)) { memcpy(grid, w[1], strlen(w[1]) + 1); return 1; }
        if (n == 2 && take_call(w[0], call) && num(w[1], dbm)) return 1;
        return 0;
    }
    if (n >= 2 && (streq(w[0], "CQ") || streq(w[0], "QRZ"))) {
        k = 1;
        if (n >= 3 && !take_call(w[1], call)) k = 2;            /* CQ DX / NA / TEST / 145 ... */
        if (!take_call(w[k], call)) return 0;
        if (k + 1 == n) return 1;
        if (k + 2 == n && grid4(w[k + 1])) { memcpy(grid, w[k + 1], 5); return 1; }
        return 0;
    }
    if (n == 1) return take_call(w[0], call);       /* PI4 beacon */
    if (w[0][0] != '<' && !spot_call_ok(w[0])) return 0;          /* the first word: a call (the station called, or JT4's sender) or a hash */
    if (n == 2) {
        if (take_call(w[0], call) && grid4(w[1])) { memcpy(grid, w[1], 5); return 1; }     /* JT4 / PI4 "CALL GRID" */
        return take_call(w[1], call);                               /* "CALL1 CALL2" */
    }
    if (n == 3 && take_call(w[1], call)) {
        if (grid4(w[2])) { memcpy(grid, w[2], 5); return 1; }
        return report(w[2]);
    }
    if (n == 4 && streq(w[2], "R") && grid4(w[3]) && take_call(w[1], call)) { memcpy(grid, w[3], 5); return 1; }
    return 0;
}

/* ---------------------------------------------------------------- settings (docs/API.md 19.4) */
static int keyis(const char *kv, const char *k, const char **v)
{
    int i = 0;
    while (k[i] && kv[i] == k[i]) i++;
    if (k[i] || kv[i] != '=') return 0;
    *v = kv + i + 1;
    return 1;
}
static void call_norm(char *v) { for (; *v; v++) *v = upc(*v); }
static void grid_norm(char *v) { for (int i = 0; v[i]; i++) v[i] = i < 4 ? upc(v[i]) : (v[i] >= 'A' && v[i] <= 'Z' ? (char)(v[i] - 'A' + 'a') : v[i]); }
static int is_auto(const char *v) { return upc(v[0]) == 'A' && upc(v[1]) == 'U' && upc(v[2]) == 'T' && upc(v[3]) == 'O' && !v[4]; }
int spot_cfg_check(const char *kv)
{
    const char *v;
    char t[SPOT_CALL_MAX + 1];
    if (keyis(kv, "mycall", &v)) {
        int n = (int)strlen(v);
        if (!n) return 1;
        if (n > SPOT_CALL_MAX) return -O705_ERANGE;
        memcpy(t, v, (size_t)n + 1); call_norm(t);
        return spot_call_ok(t) ? 1 : -O705_ERANGE;
    }
    if (keyis(kv, "mygrid", &v)) return !v[0] || is_auto(v) || spot_grid_ok(v) ? 1 : -O705_ERANGE;   /* ("" / auto = from the GPS fix) */
    if (keyis(kv, "pskrep", &v) || keyis(kv, "wsprnet", &v)) return (v[0] == '0' || v[0] == '1') && !v[1] ? 1 : -O705_ERANGE;
    if (keyis(kv, "spotstat", &v) || keyis(kv, "spotloc", &v)) return -O705_EDENIED;    /* (read only) */
    return 0;
}
void spot_cfg_norm(char *kv)
{
    const char *v;
    if (keyis(kv, "mycall", &v)) call_norm(kv + 7);
    else if (keyis(kv, "mygrid", &v)) { if (is_auto(v)) memcpy(kv + 7, "auto", 4); else grid_norm(kv + 7); }
}
static const char *value(struct o705_setting *s, const char *k)    /* the stored value of k ("" when none) */
{
    int n = 0;
    memset(s, 0, sizeof *s);
    while (k[n] && n < 31) { s->kv[n] = k[n]; n++; }
    eepcfg_get(s);
    return s->kv + n + 1;
}
void spot_cfg_load(void)
{
    struct spot_cfg *c = &spot_cfg;
    struct o705_setting s;
    const char *v;
    c->gen++; c->loaded = 1;
    v = value(&s, "mycall"); snprintf_(c->call, sizeof c->call, "%s", strlen(v) <= SPOT_CALL_MAX ? v : ""); call_norm(c->call);
    if (!spot_call_ok(c->call)) c->call[0] = 0;
    v = value(&s, "mygrid"); snprintf_(c->grid, sizeof c->grid, "%s", spot_grid_ok(v) ? v : ""); grid_norm(c->grid);   /* ("" = auto: the GPS fix) */
    v = value(&s, "pskrep"); c->psk = streq(v, "1");
    v = value(&s, "wsprnet"); c->wspr = streq(v, "1");
    c->valid = c->call[0] != 0;                     /* (the locator: manual, or the GPS fix at the time: spot_loc) */
    log_printf("spot: settings: call %s, locator %s, PSKReporter %s, WSPRnet %s", c->call[0] ? c->call : "(none)", c->grid[0] ? c->grid : "auto (GPS)",
               c->psk ? "on" : "off", c->wspr ? "on" : "off");
}

/* ---------------------------------------------------------------- state */
struct pspot { char call[SPOT_CALL_MAX + 1], grid[7]; uint8_t mode; int8_t snr; uint32_t hz, t; };
struct wspot { char call[SPOT_CALL_MAX + 1], grid[7]; int16_t snr, dt_cs; int8_t dbm; uint64_t hz, dial; uint32_t t; };   /* (20261218v30: 64 bit - a transverter RF) */
struct dd { char call[SPOT_CALL_MAX + 1]; uint32_t mhz, t; };   /* t: ms_now() | 1 of the last report, 0 = free */
enum { P_IDLE, P_DNS };
enum { W_IDLE, W_DNS, W_CONN, W_SEND, W_RECV };
static const char *const w_st_name[] = { "idle", "looking up", "connecting", "sending", "waiting for the answer" };
static struct {
    uint32_t seq_seen;                              /* the last dg line looked at */
    char loc[7];                                    /* the locator in use: mygrid, or the GPS fix's (mygrid=auto), "" = none */
    uint8_t loc_gps;                                /* 1 = loc is the GPS fix's */
    uint32_t rid;                                   /* PSKReporter's random identifier */
    uint8_t link;
    /* PSKReporter */
    uint8_t p_st, p_on, p_fails, p_ndesc;
    int p_sd;
    uint32_t p_ip, p_t_ip, p_t, p_next, p_t_desc, p_t_last, p_seq, p_sent, p_dgrams, p_dropped, p_failures;
    const char *p_why;
    int p_n;
    struct pspot pq[PQ];
    struct dd dd[DD];
    /* WSPRnet */
    uint8_t w_st, w_on, w_fails;
    int w_sd, w_len, w_pos, w_rn;
    uint32_t w_ip, w_t_ip, w_t, w_next, w_t_last, w_sent, w_dropped, w_failures;
    const char *w_why;
    int w_n;
    struct wspot wq[WQ];
    char w_req[900], w_rx[64];
} S = { .p_sd = -1, .w_sd = -1 };

static int psk_active(void) { return spot_cfg.psk && spot_cfg.valid && S.loc[0] && S.link; }
static int wn_active(void) { return spot_cfg.wspr && spot_cfg.valid && S.loc[0] && S.link; }
static void loc_update(void)                        /* 20261218 (owner): mygrid=auto (the default) = the GPS fix's 6-character square */
{
    char l[7];
    int g = !spot_cfg.grid[0];
    if (g) gps_fix_locator(l); else memcpy(l, spot_cfg.grid, sizeof l);
    if (!streq(l, S.loc) || g != S.loc_gps) {
        if (l[0]) log_printf("spot: locator %s (%s)", l, g ? "GPS" : "manual");
        else log_printf("spot: no locator: GPS has no fix");
        memcpy(S.loc, l, sizeof S.loc); S.loc_gps = (uint8_t)g;
    }
}
static uint32_t backoff(uint8_t f) { return f == 0 ? 15000u : f == 1 ? 30000u : f == 2 ? 60000u : 300000u; }

/* ---------------------------------------------------------------- the decode lines -> the queues */
static uint32_t age(uint32_t now, uint32_t t) { return (int32_t)(now - t) < 0 ? 0u : now - t; }   /* (t = ms | 1: may be 1 ms ahead) */
static struct dd *dd_find(const char *call, uint32_t mhz, uint32_t now, int *recent)
{
    struct dd *same = 0;
    *recent = 0;
    for (int i = 0; i < DD; i++) {
        struct dd *e = &S.dd[i];
        if (!e->t || !streq(e->call, call)) continue;
        if (age(now, e->t) < PSK_EVERY_MS) *recent = 1;             /* (any band: not twice in 5 minutes) */
        if (e->mhz == mhz && age(now, e->t) < 3600000u) same = e;  /* (this band: once an hour) */
    }
    return same;
}
static void dd_put(const char *call, uint32_t mhz, uint32_t now)
{
    struct dd *e = &S.dd[0];
    for (int i = 0; i < DD; i++) {                                  /* a free / expired slot, else the oldest */
        struct dd *x = &S.dd[i];
        if (!x->t || age(now, x->t) >= 3600000u) { e = x; break; }
        if (age(now, x->t) > age(now, e->t)) e = x;
    }
    snprintf_(e->call, sizeof e->call, "%s", call); e->mhz = mhz; e->t = ms_stamp_of(now);
}
static void psk_take(const struct dg_line *l, const char *call, const char *grid, uint32_t now)
{
    int recent;
    uint32_t mhz = (uint32_t)(l->rf_hz / 1000000u);
    struct dd *e = dd_find(call, mhz, now, &recent);
    if (e || recent) {                                              /* reported (or queued) already: a locator for a queued one */
        if (grid[0]) for (int i = 0; i < S.p_n; i++)
            if (streq(S.pq[i].call, call) && S.pq[i].hz / 1000000u == mhz && !S.pq[i].grid[0]) snprintf_(S.pq[i].grid, sizeof S.pq[i].grid, "%s", grid);
        return;
    }
    if (S.p_n >= PQ) { S.p_dropped++; return; }
    {
        struct pspot *p = &S.pq[S.p_n++];
        snprintf_(p->call, sizeof p->call, "%s", call); snprintf_(p->grid, sizeof p->grid, "%s", grid);
        p->mode = l->mode; p->snr = (int8_t)(l->snr < -128 ? -128 : l->snr > 127 ? 127 : l->snr); p->hz = (uint32_t)l->rf_hz; p->t = l->utc_s;   /* (lines() passes only rf_hz < 2^32 here) */
    }
    dd_put(call, mhz, now);
}
static void wn_take(const struct dg_line *l, const char *call, const char *grid, int dbm)
{
    struct wspot *w;
    if (S.w_n >= WQ) { S.w_dropped++; return; }
    w = &S.wq[S.w_n++];
    snprintf_(w->call, sizeof w->call, "%s", call); snprintf_(w->grid, sizeof w->grid, "%s", grid);
    w->snr = l->snr; w->dt_cs = l->dt_cs; w->dbm = (int8_t)dbm; w->hz = l->rf_hz; w->dial = l->rf_hz - l->audio_hz; w->t = l->utc_s;
}
static void lines(uint32_t now)
{
    struct dg_line b[16];
    int n = dg_lines(b, 16, S.seq_seen);
    for (int i = 0; i < n; i++) {
        const struct dg_line *l = &b[i];
        char call[SPOT_CALL_MAX + 1], grid[7];
        int dbm, p = psk_active() && l->rf_hz <= 0xFFFFFFFFull, w = wn_active() && l->mode == DG_WSPR;   /* (20261218v30: PSKReporter's frequency is u32: a transverter RF above 4.29 GHz is not sent there) */
        S.seq_seen = l->seq;
        if ((!p && !w) || !l->rf_hz || !l->utc_s || !mode_name(l->mode)) continue;
        if (!spot_sender(l->text, l->mode, call, grid, &dbm) || streq(call, spot_cfg.call)) continue;
        if (p) psk_take(l, call, grid, now);
        if (w) wn_take(l, call, grid, dbm);
    }
}

/* ---------------------------------------------------------------- PSKReporter: one IPFIX datagram */
static const uint8_t rx_tmpl[36] = { 0x00, 0x03, 0x00, 0x24, 0x99, 0x92, 0x00, 0x03, 0x00, 0x01,
    0x80, 0x02, 0xFF, 0xFF, 0x00, 0x00, 0x76, 0x8F, 0x80, 0x04, 0xFF, 0xFF, 0x00, 0x00, 0x76, 0x8F, 0x80, 0x08, 0xFF, 0xFF, 0x00, 0x00, 0x76, 0x8F,
    0x00, 0x00 };
static const uint8_t tx_tmpl[68] = { 0x00, 0x02, 0x00, 0x44, 0x99, 0x93, 0x00, 0x08,
    0x80, 0x01, 0xFF, 0xFF, 0x00, 0x00, 0x76, 0x8F,  0x80, 0x05, 0x00, 0x04, 0x00, 0x00, 0x76, 0x8F,  0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x76, 0x8F,
    0x80, 0x07, 0x00, 0x01, 0x00, 0x00, 0x76, 0x8F,  0x80, 0x0A, 0xFF, 0xFF, 0x00, 0x00, 0x76, 0x8F,  0x80, 0x0B, 0x00, 0x01, 0x00, 0x00, 0x76, 0x8F,
    0x80, 0x03, 0xFF, 0xFF, 0x00, 0x00, 0x76, 0x8F,  0x00, 0x96, 0x00, 0x04 };
static uint8_t dgram[SPOT_DGRAM];
static void p16be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void p32be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static int pstr(uint8_t *p, const char *s) { int n = (int)strlen(s); p[0] = (uint8_t)n; memcpy(p + 1, s, (size_t)n); return n + 1; }
static int pad4(uint8_t *set, int n) { while (n & 3) set[n++] = 0; p16be(set + 2, (uint32_t)n); return n; }
static int rec_len(const struct pspot *p) { return 1 + (int)strlen(p->call) + 4 + 1 + 1 + 1 + (int)strlen(mode_name(p->mode)) + 1 + 1 + (int)strlen(p->grid) + 4; }
static int psk_desc(uint32_t now) { return S.p_ndesc < 3 || now - S.p_t_desc >= PSK_DESC_MS; }
static int psk_fixed(int desc) { return 16 + (desc ? (int)sizeof rx_tmpl + (int)sizeof tx_tmpl : 0) + 4 + 3 + (int)strlen(spot_cfg.call) + (int)strlen(S.loc)
                                        + 8 + (int)strlen(FW_VERSION) + 3 + 4; }
static int psk_full(uint32_t now)                   /* the queue fills a datagram */
{
    int n = psk_fixed(psk_desc(now)) + 3;
    for (int i = 0; i < S.p_n; i++) if ((n += rec_len(&S.pq[i])) > SPOT_DGRAM) return 1;
    return S.p_n >= PQ;
}
static int psk_build(uint32_t unix_s, int desc, int *nrec)          /* the datagram's length; *nrec = sender records in it */
{
    uint8_t *b = dgram, *set;
    int n = 16, k = 0, m;
    char sw[40];
    if (desc) { memcpy(b + n, rx_tmpl, sizeof rx_tmpl); n += (int)sizeof rx_tmpl; memcpy(b + n, tx_tmpl, sizeof tx_tmpl); n += (int)sizeof tx_tmpl; }
    set = b + n; p16be(set, 0x9992); m = 4;                         /* the receiver record */
    snprintf_(sw, sizeof sw, "open705 %s", FW_VERSION);
    m += pstr(set + m, spot_cfg.call); m += pstr(set + m, S.loc); m += pstr(set + m, sw);
    n += pad4(set, m);
    set = b + n; p16be(set, 0x9993); m = 4;                         /* the sender records, back to back */
    while (k < S.p_n && n + m + rec_len(&S.pq[k]) + 3 <= SPOT_DGRAM) {
        const struct pspot *p = &S.pq[k++];
        uint8_t *r = set + m;
        int j = pstr(r, p->call);
        p32be(r + j, p->hz); j += 4;
        r[j++] = (uint8_t)p->snr; r[j++] = 0;                       /* sNR, iMD 0 */
        j += pstr(r + j, mode_name(p->mode));
        r[j++] = 1;                                                 /* informationSource: automatically extracted */
        j += pstr(r + j, p->grid);
        p32be(r + j, p->t); j += 4;                                 /* flowStartSeconds: the period's start */
        m += j;
    }
    n += pad4(set, m);
    p16be(b, 10); p16be(b + 2, (uint32_t)n); p32be(b + 4, unix_s); p32be(b + 8, S.p_seq); p32be(b + 12, S.rid);
    *nrec = k;
    return n;
}
static void p_sock_drop(void) { if (S.p_sd >= 0) { if (wli_up()) wli_close(S.p_sd); S.p_sd = -1; } }
static void p_fail(const char *why, uint32_t now)
{
    uint32_t b = backoff(S.p_fails);
    S.p_why = why; S.p_st = P_IDLE; S.p_failures++; S.p_ip = 0;
    S.p_next = now + b;
    if (S.p_fails < 255) S.p_fails++;
    log_printf("spot: PSKReporter: %s: next try in %u s", why, b / 1000u);
}
static void psk_send(uint32_t now)
{
    struct o705_utc u;
    int len, k, r, desc = psk_desc(now);
    if (!api_utc_get(&u)) return;                                   /* (no time: later) */
    if (S.p_sd < 0 && (S.p_sd = wli_udp_open()) < 0) { int e = S.p_sd; S.p_sd = -1; log_printf("spot: PSKReporter socket: %s (%d)", wli_errstr(e), e); p_fail("no UDP socket", now); return; }
    if (!wli_send_room()) return;                                   /* (the module's buffers: next pass) */
    len = psk_build(u.unix_s, desc, &k);
    r = wli_sendto(S.p_sd, dgram, len, S.p_ip, PSK_PORT);
    if (r < 0) { p_sock_drop(); p_fail("send failed", now); return; }
    S.p_seq += (uint32_t)k; S.p_sent += (uint32_t)k; S.p_dgrams++; S.p_fails = 0; S.p_why = 0; S.p_t_last = ms_stamp_of(now); S.p_st = P_IDLE;
    if (desc) { S.p_t_desc = now; if (S.p_ndesc < 3) S.p_ndesc++; }
    S.p_n -= k; memmove(S.pq, S.pq + k, (size_t)S.p_n * sizeof S.pq[0]);
    S.p_next = now + PSK_EVERY_MS;
    log_printf("spot: PSKReporter: %d spots in %d bytes%s, %d queued", k, len, desc ? " (with the templates)" : "", S.p_n);
}
static void psk_poll(uint32_t now, int kick)
{
    if (!psk_active()) {
        if (S.p_on) { S.p_on = 0; S.p_st = P_IDLE; if (!spot_cfg.psk || !spot_cfg.valid) S.p_n = 0; }
        if (!S.link) p_sock_drop();
        return;
    }
    if (!S.p_on) { S.p_on = 1; S.p_fails = 0; S.p_next = now + 120000u + S.rid % 180000u; }   /* (the first timed send 2..5 min later) */
    switch (S.p_st) {
    case P_IDLE: {
        int r;
        if (kick) S.p_next = now;
        if ((int32_t)(now - S.p_next) < 0 && !(S.p_n && psk_full(now) && (!S.p_fails))) return;
        if (!S.p_n) { S.p_next = now + PSK_EVERY_MS; return; }       /* (nothing to say: no datagram) */
        if (S.p_ip && now - S.p_t_ip < IP_TTL_MS) { psk_send(now); return; }
        r = wli_dns_start(PSK_HOST, &S.p_ip);
        if (r == WLI_E_BUSY) return;                                /* (another lookup in flight) */
        if (r == 1) { S.p_t_ip = now; psk_send(now); return; }
        if (r < 0) { p_fail("DNS lookup not sent", now); return; }
        S.p_st = P_DNS; S.p_t = now;
        return; }
    case P_DNS: {
        int r = wli_dns_poll(&S.p_ip);
        if (r == WLI_AGAIN) { if (now - S.p_t > DNS_MS) p_fail("DNS: no answer", now); return; }
        if (r < 0) { p_fail("DNS: name not found", now); return; }
        S.p_t_ip = now;
        psk_send(now);                                              /* (stays P_DNS when the module had no buffer: again next pass) */
        return; }
    }
}

/* ---------------------------------------------------------------- WSPRnet: one HTTP POST per spot */
static int urlenc(char *o, int cap, const char *s)
{
    int n = 0;
    for (; *s && n < cap - 4; s++) {
        char c = *s;
        if (up(c) || dig(c) || (c >= 'a' && c <= 'z') || c == '-' || c == '.' || c == '_') o[n++] = c;
        else { o[n++] = '%'; o[n++] = "0123456789ABCDEF"[(c >> 4) & 15]; o[n++] = "0123456789ABCDEF"[c & 15]; }
    }
    o[n] = 0;
    return n;
}
static void civil(uint32_t unix_s, int *y, int *mo, int *d, int *h, int *mi)      /* (H. Hinnant's civil_from_days, as utc.c) */
{
    int32_t z = (int32_t)(unix_s / 86400u) + 719468, era = z / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    uint32_t r = unix_s % 86400u;
    *d = doy - (153 * mp + 2) / 5 + 1; *mo = mp < 10 ? mp + 3 : mp - 9; *y = yoe + era * 400 + (*mo <= 2);
    *h = (int)(r / 3600u); *mi = (int)(r / 60u % 60u);
}
static int wn_request(const struct wspot *w)
{
    char body[480], tc[40], rc[40], vs[40];
    int y, mo, d, h, mi, n, dt = w->dt_cs >= 0 ? (w->dt_cs + 5) / 10 : -((-w->dt_cs + 5) / 10), adt = dt < 0 ? -dt : dt;
    civil(w->t, &y, &mo, &d, &h, &mi);
    urlenc(tc, sizeof tc, w->call); urlenc(rc, sizeof rc, spot_cfg.call); snprintf_(vs, sizeof vs, "open705-%s", FW_VERSION);
    n = snprintf_(body, sizeof body, "function=wspr&date=%02d%02d%02d&time=%02d%02d&sig=%d&dt=%s%d.%d&drift=0&tqrg=%u.%06u&tcall=%s&tgrid=%s&dbm=%d"
                  "&version=%s&rcall=%s&rgrid=%s&rqrg=%u.%06u&mode=2", y % 100, mo, d, h, mi, (int)w->snr, dt < 0 ? "-" : "", adt / 10, adt % 10,
                  (uint32_t)(w->hz / 1000000u), (uint32_t)(w->hz % 1000000u), tc, w->grid, (int)w->dbm, vs, rc, S.loc, (uint32_t)(w->dial / 1000000u), (uint32_t)(w->dial % 1000000u));
    if (n >= (int)sizeof body) return -1;
    n = snprintf_(S.w_req, sizeof S.w_req, "POST /post/ HTTP/1.1\r\nHost: " WN_HOST "\r\nUser-Agent: open705/%s\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                  "Content-Length: %d\r\nConnection: close\r\n\r\n%s", FW_VERSION, n, body);
    return n < (int)sizeof S.w_req ? n : -1;
}
static void w_close(void) { if (S.w_sd >= 0) { if (wli_up()) wli_close(S.w_sd); S.w_sd = -1; } }
static void w_fail(const char *why, uint32_t now, int drop)
{
    uint32_t b = backoff(S.w_fails);
    w_close();
    S.w_why = why; S.w_st = W_IDLE; S.w_failures++;
    if (drop && S.w_n) { S.w_n--; memmove(S.wq, S.wq + 1, (size_t)S.w_n * sizeof S.wq[0]); S.w_dropped++; }
    if (S.w_fails) S.w_ip = 0;                                      /* (looked up again from the second failure on) */
    S.w_next = now + b;
    if (S.w_fails < 255) S.w_fails++;
    log_printf("spot: WSPRnet: %s%s: next try in %u s", why, drop ? " (spot dropped)" : "", b / 1000u);
}
static void wn_answer(uint32_t now)                                 /* the status line "HTTP/1.x NNN ..." */
{
    int code = 0;
    S.w_rx[S.w_rn] = 0;
    if (!strncmp(S.w_rx, "HTTP/1.", 7) && S.w_rx[8] == ' ' && dig(S.w_rx[9]) && dig(S.w_rx[10]) && dig(S.w_rx[11]))
        code = (S.w_rx[9] - '0') * 100 + (S.w_rx[10] - '0') * 10 + (S.w_rx[11] - '0');
    if (code == 200) {
        w_close();
        S.w_sent++; S.w_fails = 0; S.w_why = 0; S.w_t_last = ms_stamp_of(now); S.w_st = W_IDLE; S.w_next = now;
        log_printf("spot: WSPRnet: %s sent (%d queued)", S.wq[0].call, S.w_n - 1);
        S.w_n--; memmove(S.wq, S.wq + 1, (size_t)S.w_n * sizeof S.wq[0]);
        return;
    }
    if (!code) { w_fail("no HTTP answer", now, 0); return; }
    { static char why[24]; snprintf_(why, sizeof why, "HTTP status %d", code); w_fail(why, now, code < 500); }
}
static void wn_poll(uint32_t now, int kick)
{
    int r;
    if (!wn_active()) {
        if (S.w_on) { S.w_on = 0; w_close(); S.w_st = W_IDLE; if (!spot_cfg.wspr || !spot_cfg.valid) S.w_n = 0; }
        if (!S.link) S.w_sd = -1;
        return;
    }
    if (!S.w_on) { S.w_on = 1; S.w_fails = 0; S.w_next = now; }
    if (kick && S.w_st == W_IDLE) { S.w_next = now; S.w_fails = 0; }
    switch (S.w_st) {
    case W_IDLE:
        if (!S.w_n || (int32_t)(now - S.w_next) < 0) return;
        if (!api_utc_get(&(struct o705_utc){ 0 })) return;
        if (S.w_ip && now - S.w_t_ip < IP_TTL_MS) { S.w_st = W_CONN; return; }
        r = wli_dns_start(WN_HOST, &S.w_ip);
        if (r == WLI_E_BUSY) return;
        if (r == 1) { S.w_t_ip = now; S.w_st = W_CONN; return; }
        if (r < 0) { w_fail("DNS lookup not sent", now, 0); return; }
        S.w_st = W_DNS; S.w_t = now;
        return;
    case W_DNS:
        r = wli_dns_poll(&S.w_ip);
        if (r == WLI_AGAIN) { if (now - S.w_t > DNS_MS) w_fail("DNS: no answer", now, 0); return; }
        if (r < 0) { w_fail("DNS: name not found", now, 0); return; }
        S.w_t_ip = now; S.w_st = W_CONN;
        return;
    case W_CONN:
        if (S.w_sd < 0) {                                           /* one step: the socket + sl_Connect */
            if ((S.w_len = wn_request(&S.wq[0])) < 0) { w_fail("request too long", now, 1); return; }
            if ((S.w_sd = wli_tcp_open()) < 0) { int e = S.w_sd; S.w_sd = -1; log_printf("spot: WSPRnet socket: %s (%d)", wli_errstr(e), e); w_fail("no TCP socket", now, 0); return; }
            if ((r = wli_connect_start(S.w_sd, S.w_ip, WN_PORT)) < 0) { w_fail("connect not sent", now, 0); return; }
            S.w_t = now;
            return;
        }
        r = wli_connect_poll(S.w_sd);
        if (r == WLI_AGAIN) { if (now - S.w_t > WN_WAIT_MS) w_fail("connect: no answer in 10 s", now, 0); return; }
        if (r < 0) { w_fail(r == -111 ? "connection refused" : "connect failed", now, 0); return; }
        S.w_pos = 0; S.w_rn = 0; S.w_st = W_SEND; S.w_t = now;
        return;
    case W_SEND:
        if (!wli_send_room()) { if (now - S.w_t > WN_WAIT_MS) w_fail("send: no module buffer in 10 s", now, 0); return; }
        r = wli_send(S.w_sd, S.w_req + S.w_pos, S.w_len - S.w_pos);
        if (r < 0) { w_fail("send failed", now, 0); return; }
        S.w_pos += r;
        if (S.w_pos >= S.w_len) { S.w_st = W_RECV; S.w_t = now; }
        return;
    case W_RECV:
        r = wli_recv(S.w_sd, S.w_rx + S.w_rn, (int)sizeof S.w_rx - 1 - S.w_rn);
        if (r == WLI_E_AGAIN) { if (now - S.w_t > WN_WAIT_MS) w_fail("no answer in 10 s", now, 0); return; }
        if (r < 0) { w_fail("receive failed", now, 0); return; }
        if (r > 0) { S.w_rn += r; S.w_rx[S.w_rn] = 0; }
        if (r == 0 || S.w_rn >= (int)sizeof S.w_rx - 1 || strchr(S.w_rx, '\n')) wn_answer(now);    /* (the status line is all we need) */
        return;
    }
}

/* ---------------------------------------------------------------- the main loop */
void spot_poll(void)
{
    uint32_t c0 = ccnt_read(), now = ms_now(), us;
    int kick = 0, up_ = wlansvc_sta_up();
    if (!S.rid) { S.rid = ccnt_read() ^ (now * 2654435761u) ^ 0x6F703735u; if (!S.rid) S.rid = 1; }
    if (S.link && !up_) { S.p_sd = -1; S.w_sd = -1; S.p_st = P_IDLE; S.w_st = W_IDLE; }   /* (the module went down: the driver forgot the sockets) */
    S.link = (uint8_t)up_;
    if (spot_test_send) { spot_test_send = 0; kick = 1; }
    loc_update();                                   /* (mygrid=auto: a move into another square = the new locator in the next datagram) */
    lines(now);
    psk_poll(now, kick);
    wn_poll(now, kick);
    us = (ccnt_read() - c0) / (CPU_HZ / 1000000u);
    if (us > spot_poll_us_max) spot_poll_us_max = us;
}

/* ---------------------------------------------------------------- status: spotstat (MENU > Spots > Status), console `spot` */
static void ago(char *o, int cap, uint32_t t)
{
    uint32_t s = (ms_now() - t) / 1000u;
    if (!t) snprintf_(o, cap, "never");
    else if (s < 120u) snprintf_(o, cap, "%u s ago", s);
    else if (s < 7200u) snprintf_(o, cap, "%u min ago", s / 60u);
    else snprintf_(o, cap, "%u h ago", s / 3600u);
}
static const char *why_not(int on)
{
    if (!on) return "off";
    if (!spot_cfg.call[0]) return "no call (My call)";
    if (!S.loc[0]) return "no locator: GPS has no fix";
    if (!wlansvc_sta_up()) return "no WLAN link";
    return 0;
}
static int loc_text(char *o, int cap)               /* the locator in use and where it comes from */
{
    loc_update();
    if (S.loc[0]) return snprintf_(o, cap, "%s (%s)", S.loc, S.loc_gps ? "GPS" : "manual");
    return snprintf_(o, cap, "none: GPS has no fix (mygrid=auto)");
}
int spot_cfg_get(char *kv, int cap)
{
    const char *a, *b;
    int n;
    if (streq(kv, "spotloc")) { n = snprintf_(kv, cap, "spotloc="); loc_text(kv + n, cap - n); return 1; }   /* 20261218: MENU > Spots > Locator in use */
    if (!streq(kv, "spotstat")) return 0;
    loc_update();
    n = snprintf_(kv, cap, "spotstat=");
    a = why_not(spot_cfg.psk); b = why_not(spot_cfg.wspr);
    if (a && b && streq(a, b)) { snprintf_(kv + n, cap - n, "%s", a); return 1; }
    if (a) n += snprintf_(kv + n, cap - n, "PSK %s", a); else n += snprintf_(kv + n, cap - n, "PSK %u sent, %d queued%s%s", S.p_sent, S.p_n, S.p_why ? ", " : "", S.p_why ? S.p_why : "");
    if (n < cap) {
        if (b) snprintf_(kv + n, cap - n, "; WSPRnet %s", b);
        else snprintf_(kv + n, cap - n, "; WSPRnet %u sent, %d queued%s%s", S.w_sent, S.w_n, S.w_why ? ", " : "", S.w_why ? S.w_why : "");
    }
    return 1;
}
static int ipt(char *o, int cap, uint32_t ip) { return ip ? snprintf_(o, cap, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u) : snprintf_(o, cap, "not looked up"); }
int spot_console(const char *args, char *o, int cap)
{
    char a[20], l[24], ip[20];
    const char *w;
    int n = 0;
    while (*args == ' ') args++;
    if (streq(args, "send")) { spot_test_send = 1; n = snprintf_(o, cap, "spot: send what is queued now\n"); }
    else if (*args && !streq(args, "stat") && !streq(args, "status")) return snprintf_(o, cap, "usage: spot [stat|send]");
    n += snprintf_(o + n, cap - n, "spot: receiver %s, locator ", spot_cfg.call[0] ? spot_cfg.call : "(no call)");
    n += loc_text(o + n, cap - n);
    n += snprintf_(o + n, cap - n, ", mygrid=%s, WLAN station %s, poll max %u us\n", spot_cfg.grid[0] ? spot_cfg.grid : "auto", wlansvc_sta_up() ? "up" : "down", spot_poll_us_max);
    w = why_not(spot_cfg.psk); ago(a, sizeof a, S.p_t_last); ipt(ip, sizeof ip, S.p_ip);
    if (S.p_on) snprintf_(l, sizeof l, "next in %d s", (int)(S.p_next - ms_now()) / 1000); else l[0] = 0;
    n += snprintf_(o + n, cap - n, "spot: PSKReporter: %s%s%s, " PSK_HOST " %s, %u sent in %u datagrams, %d queued, %u dropped, last send %s%s%s, failures %u%s%s\n",
                   w ? w : "on", w ? "" : ", ", w ? "" : (S.p_st == P_DNS ? "looking up" : "idle"), ip, S.p_sent, S.p_dgrams, S.p_n, S.p_dropped, a,
                   l[0] ? ", " : "", l, S.p_failures, S.p_why ? ", last error: " : "", S.p_why ? S.p_why : "");
    w = why_not(spot_cfg.wspr); ago(a, sizeof a, S.w_t_last); ipt(ip, sizeof ip, S.w_ip);
    n += snprintf_(o + n, cap - n, "spot: WSPRnet: %s%s%s, " WN_HOST " %s, %u sent, %d queued, %u dropped, last send %s, failures %u%s%s",
                   w ? w : "on", w ? "" : ", ", w ? "" : w_st_name[S.w_st], ip, S.w_sent, S.w_n, S.w_dropped, a, S.w_failures,
                   S.w_why ? ", last error: " : "", S.w_why ? S.w_why : "");
    return n;
}
