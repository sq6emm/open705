/* open705 product firmware - WLAN station / access point and its TCP port (M4 WP-C, docs/M4_PLAN.md, docs/API.md 14 / 16): one
 * state machine in the main loop (rtcore_poll -> wlansvc_poll), never waiting for the network.
 *
 *   OFF       MENU > WLAN > Mode off (wlan=0, the default) or the profile incomplete: the module is never powered
 *   WAIT      wlan=1|2: waits until the receiver runs (or 20 s after confirm() when it does not), so the start of the radio and
 *             its RF bring-up are never delayed by the module
 *   POWER     the module's power-up in steps (wli_power_step) in the role of the mode (station / access point: a role change is a
 *             restart of the module, in steps too); a failure powers it down and retries after the back-off
 *   station (wlan=1):
 *   JOIN      sl_WlanConnect with the profile's network
 *   DHCP      until "IPv4 acquired" (20 s); the AP refusing (wrong key: "disconnected") or no address -> BACKOFF
 *   access point (wlan=2, 20261216v04):
 *   APUP      until the access point reports its own address (192.168.59.1, 5 s); its DHCP server gives the stations theirs
 *   both:
 *   BACKOFF   10 s, 30 s, then 60 s between attempts (a success starts the count again; the access point: powered up again)
 *   LISTEN/UP address known, listening on wlanport (default 50705); ONE client at a time (a second
 *             connection is accepted and closed at once); the client's bytes are one ext.h session ("tcp"): its first byte
 *             picks CI-V (0xFE) or the framed API (0x7E). Policy from the settings: wlanctrl=1 -> EXT_POL_CTRL, wlanptt=1 ->
 *             EXT_POL_CIVPTT; default read only.
 *   IDLE      (20261216v04) station mode with an incomplete profile, powered only for a network scan (MENU > WLAN > Search
 *             networks): the pick completes the profile -> JOIN at once; nothing for 60 s -> powered down, OFF
 *   (LOST     no longer entered: the passphrase stays in the settings store, so a lost link goes to BACKOFF and joins again)
 * The scan (wlanscan=1, station mode only): its own steps (wli_scan_step) beside the station's states (IDLE, DHCP, BACKOFF with
 * the module up, LISTEN, UP); the TCP client and the link stay. The result: up to SCAN_MAX networks, one per SSID (the
 * strongest), hidden ones left out, strongest first.
 * A change in MENU > WLAN (SETTINGS_PUT -> wlancfg_load -> wlansvc_apply) takes effect at the next pass: Mode off = client
 * ended, module powered down, OFF; on = WAIT; another mode, or another AP SSID / password / security / channel in AP mode = the
 * client ended, the module powered down and up again in the role of the mode; another station SSID / password / security in
 * station mode = the client ended and a new join; another port = listening again; another control / PTT choice = the
 * session's new policy (a lease it no longer may hold is dropped). The client's end (peer closed, error) and the loss of the
 * link call ext_close() at once: the lease is gone and, when that session keyed the transmitter, TX_ABORT goes out (extport.c).
 * Never logged or printed: the passphrases. */
#include "rt.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "ext.h"
#include "wlan.h"
#include "rbn.h"                            /* 20261219: the CW skimmer's telnet spot server (rbn.c), served beside the console */

#define JOIN_DHCP_MS   20000u
#define AP_UP_MS        5000u
#define IDLE_OFF_MS    60000u               /* IDLE (powered for a scan only): powered down this long after the last scan */
uint32_t wlansvc_idle_off_ms = IDLE_OFF_MS;  /* (20261216v07: a variable - the tests shorten it) */
#define WAIT_NORX_MS   20000u               /* after confirm(): start even if the receiver did not come up */
#define LISTEN_RETRY_MS 1000u
#define SCAN_MAX 12

enum { S_OFF, S_WAIT, S_POWER, S_JOIN, S_DHCP, S_BACKOFF, S_LISTEN, S_UP, S_LOST, S_APUP, S_IDLE };
static const char *const st_name[] = { "OFF", "WAIT", "POWER", "JOIN", "DHCP", "BACKOFF", "LISTEN", "UP", "LOST", "APUP", "IDLE" };

#define RXQ 1024u
#define TXQ 2048u
static struct {
    uint8_t st, client, repower, inited, apply;
    uint32_t t, t_confirm, backoff_ms;
    int tries, last_err, lsd, csd;
    const char *why;                        /* the last thing that went wrong (a fixed text) */
    struct ext_sess *sess;
    uint32_t cip; uint16_t cport;
    uint32_t joins, join_fail, losses, clients, refused, rx_bytes, tx_bytes, powerups, ap_starts;
    uint32_t rq_r, rq_w;                    /* (the rings rq / tq are in .bss: W itself is initialised data) */
    uint32_t tq_r, tq_w;
} W = { .lsd = -1, .csd = -1 };
static uint8_t rq[RXQ], tq[TXQ];            /* the session's receive / transmit rings */
uint32_t wlansvc_poll_us_max;
static uint8_t poll_max_st, poll_max_sub;   /* (v25) the state (and the power-up step) of the longest pass: where a stall comes from */
static uint32_t poll_slow;                  /* (v25) passes over 50 ms */
uint32_t wlansvc_close_us_max;              /* longest ext_close() (lease off, TX_ABORT and the transmitter giving back) inside a pass */
uint32_t wlansvc_state;                     /* (tests) S_* */
uint32_t wlansvc_off_us_max;                /* longest power-down start by MENU > WLAN off / a mode change / a scan nobody used (20261216v07: in steps, was ~200 ms) */
uint32_t wlansvc_scan_us_max;               /* (tests) longest scan step */

/* ---- the scan's state and result */
static struct {
    uint8_t req, busy, done, n;
    const char *err;
    uint32_t t_done, scans;
    struct wli_net net[SCAN_MAX];
} SCN;
static struct wli_net scan_raw[20];
static void wcon_reset(const char *why, int close_it);   /* (20261218: the service console, below) */

/* ---- the session's byte pipe (ext.h: non-blocking, main loop only) */
static int l_up(void) { return W.client; }
static int l_read(void *buf, int max)
{
    uint8_t *b = buf; int n = 0;
    while (n < max && W.rq_r != W.rq_w) b[n++] = rq[W.rq_r++ % RXQ];
    return n;
}
static int l_space(void) { return W.client ? (int)(TXQ - (W.tq_w - W.tq_r)) : 0; }
static int l_write(const void *buf, int n)
{
    const uint8_t *b = buf; int k = 0, room = l_space();
    while (k < n && k < room) tq[W.tq_w++ % TXQ] = b[k++];
    return k;
}
static const struct ext_link tcp_link = { "tcp", l_up, l_read, l_write, l_space };

static unsigned policy(void)
{
    unsigned p = 0;
    if (wlan_cfg.tcp_ctrl) p |= EXT_POL_CTRL;
    if (wlan_cfg.tcp_ctrl && wlan_cfg.civ_ptt) p |= EXT_POL_CIVPTT;
    return p;
}
static int ap_mode(void) { return wlan_cfg.mode == WLAN_AP; }
static uint8_t ac;                           /* v26: a join / address command awaits its answer (wlan_inc.c ac_*) */
static void go(int st) { if (ac) { wli_async_abort(); ac = 0; } W.st = (uint8_t)st; W.t = ms_now(); wlansvc_state = (uint32_t)st; }
static void ipstr(char *o, int cap, uint32_t ip) { snprintf_(o, cap, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u); }
static int link_ok(void) { return ap_mode() ? wli_up() && wli_role() == 2 && wli_ip_ok() : wli_connected() && wli_ip_ok(); }
static void want(void) { wli_want(ap_mode() ? 2 : 0, wlan_cfg.ap_ssid, wlan_cfg.ap_sec ? wlan_cfg.ap_pass : 0, wlan_cfg.ap_ch); }

static void client_end(const char *why)
{
    if (!W.client && W.csd < 0) return;
    if (W.csd >= 0) wli_close(W.csd);
    W.csd = -1; W.client = 0;
    W.rq_r = W.rq_w; W.tq_r = W.tq_w;
    if (W.sess) { uint32_t c0 = ccnt_read(), us; ext_close(W.sess, why); us = (ccnt_read() - c0) / (CPU_HZ / 1000000u); if (us > wlansvc_close_us_max) wlansvc_close_us_max = us; }
    log_printf("wlan: tcp client ended: %s", why);
}
static void scan_fail(const char *why)
{
    if (!SCN.req && !SCN.busy) return;
    if (SCN.busy) wli_scan_abort();
    SCN.req = SCN.busy = 0; SCN.err = why; SCN.done = 1; SCN.n = 0; SCN.t_done = ms_now();
    log_printf("wlan: network scan ended: %s", why);
}
static void backoff(int err, const char *why)
{
    static const uint32_t steps[] = { 10000u, 30000u, 60000u };
    W.last_err = err; W.why = why;
    W.backoff_ms = steps[W.tries < 2 ? W.tries : 2];
    W.tries++;
    log_printf("wlan: %s (%d %s): next attempt in %u s", why, err, err ? wli_errstr(err) : "", W.backoff_ms / 1000u);
    go(S_BACKOFF);
}
static void link_down(const char *why)
{
    wcon_reset(why, 1);
    client_end(why);
    if (W.lsd >= 0) wli_close(W.lsd);
    W.lsd = -1;
    W.losses++;
    W.tries = 0;
    if (ap_mode()) W.repower = 1;           /* (the access point: started again by a power-up) */
    backoff(0, why);                        /* (the passphrase is in the settings: joined again after the back-off) */
}
static void power_down(void)                /* the module off (the stock sequence: sl_Stop, its event, 200 ms reset hold, supply off). 20261216v07: in steps
                                             * (wli_power_down; each pass wlansvc_poll -> wli_down_step), was ~200..300 ms in one pass */
{
    uint32_t c0 = ccnt_read(), us;
    wcon_reset("module powered down", 0);
    wli_power_down();
    us = (ccnt_read() - c0) / (CPU_HZ / 1000000u);
    if (us > wlansvc_off_us_max) wlansvc_off_us_max = us;
}

/* ---- 20261218 (owner): the service console over WLAN on tcp port 50706 (fixed), beside CI-V / API on wlanport: the USB console's
 * commands (console.c reads / writes through wlancon_*), ONE client (a second is closed at once). Listening while S_UP; every
 * end of the link / the module / the listening socket ends it too. */
#define CON_PORT 50706u
#define CRXQ 512u
#define CTXQ 8192u
static struct { int lsd, csd; uint8_t client, failed; uint32_t t_try, rq_r, rq_w, tq_r, tq_w, clients, refused, cip; uint16_t cport; } C = { .lsd = -1, .csd = -1 };
static uint8_t crq[CRXQ], ctq[CTXQ];
static void wcon_end(const char *why, int close_it)
{
    if (C.csd >= 0 && close_it) wli_close(C.csd);
    if (C.client) log_printf("wlan: console client ended: %s", why);
    C.csd = -1; C.client = 0; C.rq_r = C.rq_w; C.tq_r = C.tq_w;
}
static void wcon_reset(const char *why, int close_it)   /* the client and the listening socket (close_it 0: the module is gone) */
{
    wcon_end(why, close_it);
    if (C.lsd >= 0 && close_it) wli_close(C.lsd);
    C.lsd = -1;
    rbn_reset(why, close_it);                   /* (20261219: the skimmer port goes with it) */
}
static void wcon_send(void)
{
    uint8_t b[512];
    uint32_t n = C.tq_w - C.tq_r;
    int r;
    if (!C.client || !n || !wli_send_room()) return;
    if (n > sizeof b) n = sizeof b;
    for (uint32_t i = 0; i < n; i++) b[i] = ctq[(C.tq_r + i) % CTXQ];
    r = wli_send(C.csd, b, (int)n);
    if (r > 0) C.tq_r += (uint32_t)r;
    else if (r < 0 && r != WLI_E_TXPOOL) wcon_end("tcp send error", 1);
}
static void wcon_poll(void)
{
    uint32_t ip = 0; uint16_t port = 0;
    int r;
    if (C.lsd < 0) {
        if (C.t_try && ms_now() - C.t_try < LISTEN_RETRY_MS) return;
        C.t_try = ms_stamp_of(ms_now());
        r = wli_listen(CON_PORT);
        if (r < 0) { if (!C.failed) log_printf("wlan: console listen on tcp %u failed (%d %s): again every 1 s", CON_PORT, r, wli_errstr(r)); C.failed = 1; return; }
        C.lsd = r; C.failed = 0;
        log_printf("wlan: service console listening on tcp port %u (one client)", CON_PORT);
    }
    r = wli_accept(C.lsd, &ip, &port);
    if (r >= 0) {
        char a[16]; ipstr(a, sizeof a, ip);
        if (C.client) { wli_close(r); C.refused++; log_printf("wlan: console %s:%u refused (one client at a time)", a, port); }
        else {
            C.csd = r; C.client = 1; C.cip = ip; C.cport = port; C.clients++;
            C.rq_r = C.rq_w = 0; C.tq_r = C.tq_w = 0;
            log_printf("wlan: console client %s:%u", a, port);
        }
    } else if (r != WLI_E_AGAIN) {
        log_printf("wlan: console listening socket failed (%d %s): listening again", r, wli_errstr(r));
        wcon_reset("console listen error", 1);
        return;
    }
    if (C.client) {
        uint32_t room = CRXQ - (C.rq_w - C.rq_r);
        if (room >= 64u) {
            uint8_t b[128];
            r = wli_recv(C.csd, b, (int)(room < sizeof b ? room : sizeof b));
            if (r > 0) { for (int i = 0; i < r; i++) crq[C.rq_w++ % CRXQ] = b[i]; }
            else if (r == 0) { wcon_end("closed by the client", 1); return; }
            else if (r != WLI_E_AGAIN) { wcon_end(r == WLI_E_CLOSED ? "tcp connection lost" : "tcp receive error", 1); return; }
        }
        wcon_send();
    }
}
/* the console's side (console.c; main loop only) */
int wlancon_connected(void) { return C.client; }
int wlancon_read(void *buf, int max)
{
    uint8_t *b = buf; int n = 0;
    while (n < max && C.rq_r != C.rq_w) b[n++] = crq[C.rq_r++ % CRXQ];
    return n;
}
int wlancon_space(void) { return C.client ? (int)(CTXQ - (C.tq_w - C.tq_r)) : 0; }
int wlancon_write(const void *buf, int n)
{
    const uint8_t *b = buf; int k = 0, room = wlancon_space();
    while (k < n && k < room) ctq[C.tq_w++ % CTXQ] = b[k++];
    return k;
}
void wlancon_pump(void) { if (C.client) { (void)wli_pump(8); wcon_send(); } }   /* a long answer (log, screenshot): sent while it is written */

static void up_poll(void)
{
    uint32_t ip = 0; uint16_t port = 0;
    int r;
    if (!link_ok()) { link_down(ap_mode() ? "access point lost" : "wlan link lost"); return; }
    if (W.lsd < 0) return;
    r = wli_accept(W.lsd, &ip, &port);
    if (r >= 0) {
        char a[16]; ipstr(a, sizeof a, ip);
        if (W.client) {                     /* one client: the next one is closed at once */
            wli_close(r); W.refused++;
            log_printf("wlan: tcp %s:%u refused (one client at a time)", a, port);
        } else {
            W.csd = r; W.client = 1; W.cip = ip; W.cport = port; W.clients++;
            W.rq_r = W.rq_w = 0; W.tq_r = W.tq_w = 0;
            if (W.sess) ext_policy(W.sess, policy());
            log_printf("wlan: tcp client %s:%u (session %s)", a, port, policy() & EXT_POL_CTRL ? (policy() & EXT_POL_CIVPTT ? "control + CI-V PTT" : "control") : "read only");
        }
    } else if (r != WLI_E_AGAIN) {
        log_printf("wlan: listening socket failed (%d %s): listening again", r, wli_errstr(r));
        client_end("tcp listen error");
        wli_close(W.lsd); W.lsd = -1;
        go(S_LISTEN);
        return;
    }
    if (W.client) {
        uint32_t room = RXQ - (W.rq_w - W.rq_r);
        if (room >= 64u) {
            uint8_t b[256];
            r = wli_recv(W.csd, b, (int)(room < sizeof b ? room : sizeof b));
            if (r > 0) { for (int i = 0; i < r; i++) rq[W.rq_w++ % RXQ] = b[i]; W.rx_bytes += (uint32_t)r; }
            else if (r == 0) { client_end("tcp closed by the client"); return; }
            else if (r != WLI_E_AGAIN) { client_end(r == WLI_E_CLOSED ? "tcp connection lost" : "tcp receive error"); return; }
        }
        if (W.tq_r != W.tq_w && wli_send_room()) {
            uint8_t b[512];
            uint32_t n = W.tq_w - W.tq_r;
            if (n > sizeof b) n = sizeof b;
            for (uint32_t i = 0; i < n; i++) b[i] = tq[(W.tq_r + i) % TXQ];
            r = wli_send(W.csd, b, (int)n);
            if (r > 0) { W.tq_r += (uint32_t)r; W.tx_bytes += (uint32_t)r; }
            else if (r < 0 && r != WLI_E_TXPOOL) client_end("tcp send error");
        }
    }
}

/* ---- the scan's steps (beside the station's states; the module up in the station role) */
static int scan_state_ok(void)
{
    if (ap_mode() || !wli_up() || wli_role() != 0 || W.repower || wli_fatal()) return 0;
    return W.st == S_IDLE || W.st == S_DHCP || W.st == S_BACKOFF || W.st == S_LISTEN || W.st == S_UP;
}
static void scan_finish(int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) {           /* one entry per SSID (the strongest), no hidden network, strongest first */
        int j;
        if (!scan_raw[i].ssid[0]) continue;
        for (j = 0; j < k && !streq(SCN.net[j].ssid, scan_raw[i].ssid); j++) { }
        if (j < k) { if (scan_raw[i].rssi > SCN.net[j].rssi) { SCN.net[j].rssi = scan_raw[i].rssi; SCN.net[j].sec = scan_raw[i].sec; } continue; }
        if (k < SCAN_MAX) SCN.net[k++] = scan_raw[i];
        else {                              /* full: it replaces the weakest when stronger */
            int w = 0;
            for (j = 1; j < k; j++) if (SCN.net[j].rssi < SCN.net[w].rssi) w = j;
            if (scan_raw[i].rssi > SCN.net[w].rssi) SCN.net[w] = scan_raw[i];
        }
    }
    for (int i = 1; i < k; i++) {           /* insertion sort, strongest first (stable) */
        struct wli_net t = SCN.net[i]; int j = i;
        while (j > 0 && SCN.net[j - 1].rssi < t.rssi) { SCN.net[j] = SCN.net[j - 1]; j--; }
        SCN.net[j] = t;
    }
    SCN.n = (uint8_t)k; SCN.busy = 0; SCN.done = 1; SCN.err = 0; SCN.t_done = ms_now(); SCN.scans++;
    log_printf("wlan: network scan: %d networks (%d answers)", k, n);
}
static void scan_poll(void)
{
    int r;
    uint32_t c0;
    if (!SCN.req && !SCN.busy) return;
    if (!scan_state_ok()) return;           /* (WAIT / POWER / JOIN: the scan waits for the module) */
    if (SCN.req) { SCN.req = 0; SCN.busy = 1; }
    c0 = ccnt_read();
    r = wli_scan_step(scan_raw, (int)(sizeof scan_raw / sizeof scan_raw[0]));
    { uint32_t us = (ccnt_read() - c0) / (CPU_HZ / 1000000u); if (us > wlansvc_scan_us_max) wlansvc_scan_us_max = us; }
    if (r == WLI_AGAIN || r == -30011) return;                 /* (-30011: the driver busy - not from the main loop) */
    if (r < 0) { scan_fail("the module did not scan"); return; }
    scan_finish(r);
}
int wlansvc_scan_start(void)
{
    if (wlan_cfg.mode != WLAN_STA) { log_printf("wlan: network scan refused: station mode only"); return O705_ESTATE; }
    if (SCN.req || SCN.busy) return O705_OK;
    SCN.req = 1; SCN.done = 0; SCN.n = 0; SCN.err = 0;
    log_printf("wlan: network scan requested%s", W.st == S_OFF ? " (the module is powered for it)" : "");
    return O705_OK;
}
int wlansvc_scan_get(const char *k, char *o, int cap)
{
    int i = 0;
    o[0] = 0;
    if (!k[8]) {                                            /* "wlanscan" */
        if (wlan_cfg.mode != WLAN_STA) return snprintf_(o, cap, "station mode only");
        if (SCN.req || SCN.busy) return snprintf_(o, cap, "busy");
        if (!SCN.done) return 0;
        if (SCN.err) return snprintf_(o, cap, "failed: %s", SCN.err);
        return snprintf_(o, cap, "%u", SCN.n);
    }
    for (const char *p = k + 8; *p; p++) { if (*p < '0' || *p > '9' || i > 99) return -1; i = i * 10 + (*p - '0'); }
    if (!SCN.done || SCN.err || i >= SCN.n) return 0;
    return snprintf_(o, cap, "%d,%s,%s", SCN.net[i].rssi, SCN.net[i].sec == 0 ? "open" : SCN.net[i].sec == 1 ? "wep" : "wpa2", SCN.net[i].ssid);
}

static void snap(void);
static int sess_open(void)
{
    if (!W.sess) W.sess = ext_open(&tcp_link, policy());
    if (!W.sess) log_printf("wlan: no free external session slot: WLAN off");
    return W.sess != 0;
}
static void step(void)
{
    int r;
    switch (W.st) {
    case S_OFF:
        if (!W.inited && wlan_cfg.loaded) {       /* (rtcore_poll runs once before eepcfg_init: wait for the settings) */
            W.inited = 1;
            if (wlan_cfg.usable) {
                if (sess_open()) { log_printf("wlan: on (%s): the module starts once the receiver runs", ap_mode() ? "access point" : "station"); go(S_WAIT); }
                snap();
            } else if (wlan_cfg.net_on) log_printf("wlan: on, but %s: WLAN off", wlan_cfg.why);
        }
        if (W.inited && SCN.req && wlan_cfg.mode == WLAN_STA) { W.powerups++; go(S_POWER); }     /* powered for the scan only */
        return;
    case S_WAIT:
        if (boot_confirmed() && !W.t_confirm) W.t_confirm = ms_stamp_of(ms_now());
        if (rx_running() || (W.t_confirm && ms_now() - W.t_confirm >= WAIT_NORX_MS)) { W.powerups++; go(S_POWER); }
        return;
    case S_POWER:
        want();
        r = wli_power_step();
        if (r == 1) {
            if (ap_mode()) { log_printf("wlan: module up (access point role)"); W.ap_starts++; go(S_APUP); }
            else if (!wlan_cfg.usable) { log_printf("wlan: module up (station role, for the network scan)"); go(S_IDLE); }
            else { log_printf("wlan: module up (station)"); go(S_JOIN); }
        } else if (r < 0) {
            if (!wlan_cfg.usable) { log_printf("wlan: module power-up for the scan failed (%d)", r); scan_fail("the module did not start"); go(S_OFF); return; }
            W.repower = 1; W.join_fail++; backoff(r, "module power-up failed");
        }
        return;
    case S_APUP:
        if (wli_ip_ok()) {
            char a[16];
            if (!ac) { if ((r = wli_ip_start()) == 0) { ac = 1; return; } log_printf("wlan: address read failed (%d)", r); }
            else { if ((r = wli_ip_poll()) == WLI_AGAIN) return; ac = 0; if (r < 0) log_printf("wlan: address read failed (%d)", r); }
            W.tries = 0; W.why = 0; W.last_err = 0;
            ipstr(a, sizeof a, wli_ip());
            log_printf("wlan: access point '%s' up (%s, channel %u), address %s", wlan_cfg.ap_ssid, wlan_cfg.ap_sec ? "WPA2" : "open", wlan_cfg.ap_ch, a);
            go(S_LISTEN);
            return;
        }
        if (ms_now() - W.t >= AP_UP_MS) { W.join_fail++; W.repower = 1; backoff(WLI_E_TIMEOUT, "the access point did not start in 5 s"); }
        return;
    case S_IDLE:                                  /* powered for a scan; the profile incomplete */
        if (!SCN.req && !SCN.busy && ms_now() - (SCN.t_done ? SCN.t_done : W.t) >= wlansvc_idle_off_ms) {
            power_down(); go(S_OFF);               /* 20261216v07: in steps (radio v06: 295 ms in one pass) */
            log_printf("wlan: no network picked after the scan: module powering down");
        }
        return;
    case S_JOIN:
        if (!ac) {                                  /* v26: the command now, its answer (~300 ms on the radio) in later passes */
            W.joins++;
            r = wli_join(wlan_cfg.ssid, wlan_cfg.sec ? wlan_cfg.pass : 0, wlan_cfg.sec);
            if (r < 0) { W.join_fail++; if (wli_fatal()) W.repower = 1; backoff(r, "join command failed"); return; }
            ac = 1;
            return;
        }
        if ((r = wli_join_poll()) == WLI_AGAIN) return;
        ac = 0;
        if (r < 0) { W.join_fail++; if (wli_fatal()) W.repower = 1; backoff(r, "join command failed"); return; }
        log_printf("wlan: joining '%s'", wlan_cfg.ssid);
        go(S_DHCP);
        return;
    case S_DHCP:
        if (wli_ip_ok()) {
            char a[16], g[16];
            if (!ac) { if ((r = wli_ip_start()) == 0) { ac = 1; return; } log_printf("wlan: address read failed (%d)", r); }
            else { if ((r = wli_ip_poll()) == WLI_AGAIN) return; ac = 0; if (r < 0) log_printf("wlan: address read failed (%d)", r); }
            W.tries = 0; W.why = 0; W.last_err = 0;
            ipstr(a, sizeof a, wli_ip()); ipstr(g, sizeof g, wli_gw());
            log_printf("wlan: joined '%s', address %s gateway %s", wlan_cfg.ssid, a, g);
            go(S_LISTEN);
            return;
        }
        if ((r = wli_disc_seen()) != 0) { W.join_fail++; backoff(-r, "the access point refused the join (wrong passphrase?)"); return; }
        if (ms_now() - W.t >= JOIN_DHCP_MS) { W.join_fail++; wli_disconnect(); backoff(WLI_E_TIMEOUT, "no network / no address in 20 s"); }
        return;
    case S_BACKOFF:
        if (ms_now() - W.t < W.backoff_ms) return;
        if (SCN.busy) return;                       /* (a scan running: it ends first) */
        if (W.repower || wli_fatal() || !wli_up() || ap_mode()) { W.repower = 0; power_down(); W.powerups++; go(S_POWER); }
        else go(S_JOIN);
        return;
    case S_LISTEN:
        if (!link_ok()) { link_down(ap_mode() ? "access point lost" : "wlan link lost"); return; }
        if (ms_now() - W.t < (W.lsd == -2 ? LISTEN_RETRY_MS : 0u)) return;
        r = wli_listen(wlan_cfg.tcp_port);
        if (r < 0) { log_printf("wlan: listen on tcp %u failed (%d %s): again in 1 s", wlan_cfg.tcp_port, r, wli_errstr(r)); W.lsd = -2; W.t = ms_now(); return; }
        W.lsd = r;
        log_printf("wlan: listening on tcp port %u (one client)", wlan_cfg.tcp_port);
        go(S_UP);
        return;
    case S_UP:
        up_poll();
        if (W.st == S_UP) wcon_poll();         /* (20261218: the service console on tcp 50706) */
        if (W.st == S_UP) rbn_poll();          /* (20261219: the CW skimmer telnet port, rbnfeed=1) */
        return;
    case S_LOST:
        return;
    }
}

/* ---- MENU > WLAN changed (wlansvc_apply from the SETTINGS_PUT path): what is in use against what the settings say now */
static struct { uint8_t sec, pol, mode; uint16_t port; uint32_t key, apkey; } A;
static uint32_t key_of(const struct wlan_cfg *c)  /* (a CRC of SSID + passphrase: only "changed or not"; never shown) */
{
    return crc32_upd(crc32_upd(0, c->ssid, (uint32_t)strlen(c->ssid) + 1u), c->pass, (uint32_t)strlen(c->pass) + 1u);
}
static uint32_t apkey_of(const struct wlan_cfg *c)
{
    uint8_t x[2] = { c->ap_sec, c->ap_ch };
    return crc32_upd(crc32_upd(crc32_upd(0, c->ap_ssid, (uint32_t)strlen(c->ap_ssid) + 1u), c->ap_pass, (uint32_t)strlen(c->ap_pass) + 1u), x, 2);
}
static void snap(void) { A.sec = wlan_cfg.sec; A.pol = (uint8_t)policy(); A.port = wlan_cfg.tcp_port; A.key = key_of(&wlan_cfg); A.apkey = apkey_of(&wlan_cfg); A.mode = wlan_cfg.mode; }
static void listen_end(const char *why)
{
    wcon_reset(why, 1);
    client_end(why);
    if (W.lsd >= 0) wli_close(W.lsd);
    W.lsd = -1;
}
void wlansvc_apply(void) { W.apply = 1; }
static void apply(void)
{
    const struct wlan_cfg *c = &wlan_cfg;
    W.apply = 0;
    if (!W.inited) return;                  /* (the first OFF step takes the settings as they are) */
    if (c->mode != WLAN_STA) scan_fail(c->mode == WLAN_AP ? "access point mode" : "WLAN off");
    if (!c->usable) {
        if (c->mode == WLAN_STA && A.mode == WLAN_STA && (W.st == S_IDLE || (W.st == S_POWER && (SCN.req || SCN.busy)))) {
            snap(); return;                 /* (powered for a scan, the profile still incomplete: the module stays for the pick) */
        }
        if (W.st != S_OFF) {
            listen_end("wlan off (settings)");
            scan_fail("WLAN off");
            power_down();
            W.tries = 0; W.why = 0;
            go(S_OFF);
            log_printf("wlan: off (settings): module powered down");
        }
        if (c->net_on) log_printf("wlan: on, but %s: WLAN off", c->why);
        snap();
        return;
    }
    if (W.st == S_OFF) {
        if (!sess_open()) return;
        W.tries = 0; W.why = 0; W.t_confirm = 0;
        log_printf("wlan: on (settings, %s): the module starts once the receiver runs", c->mode == WLAN_AP ? "access point" : "station");
        go(S_WAIT); snap();
        return;
    }
    if (c->mode != A.mode || (c->mode == WLAN_AP && apkey_of(c) != A.apkey)) {     /* another role / another access point: restart */
        if (W.st != S_WAIT) {
            listen_end(c->mode != A.mode ? "wlan mode changed" : "access point settings changed");
            if (W.st == S_POWER || W.st == S_IDLE || wli_up()) power_down();
            W.repower = 0; W.tries = 0; W.why = 0;
            log_printf("wlan: %s: the module starts again as %s", c->mode != A.mode ? "mode changed" : "access point settings changed",
                       c->mode == WLAN_AP ? "access point" : "station");
            if (!sess_open()) { go(S_OFF); snap(); return; }
            W.powerups++; go(S_POWER);
        }
        snap();
        return;
    }
    if (W.st == S_IDLE) {                   /* the pick after a scan: the profile is complete now */
        if (!sess_open()) return;
        W.tries = 0; W.why = 0;
        log_printf("wlan: network settings complete: joining '%s'", c->ssid);
        go(S_JOIN); snap();
        return;
    }
    if ((uint8_t)policy() != A.pol && W.sess) { ext_policy(W.sess, policy()); log_printf("wlan: session policy now %s", policy() & EXT_POL_CTRL ? (policy() & EXT_POL_CIVPTT ? "control + CI-V PTT" : "control") : "read only"); }
    if (c->mode == WLAN_STA && (key_of(c) != A.key || c->sec != A.sec)) {
        if (W.st != S_WAIT && W.st != S_POWER) {
            listen_end("wlan settings changed");
            if (wli_connected()) wli_disconnect();
            W.tries = 0; W.why = 0;
            log_printf("wlan: network settings changed: joining '%s' again", c->ssid);
            if (!wli_up() || wli_fatal()) W.repower = 1;
            W.backoff_ms = 500u; go(S_BACKOFF);        /* (the module's disconnect event is read first; then the join) */
        }
    } else if (c->tcp_port != A.port && (W.st == S_UP || W.st == S_LISTEN)) {
        listen_end("tcp port changed");
        log_printf("wlan: tcp port now %u", c->tcp_port);
        go(S_LISTEN);
    }
    snap();
}

int wlansvc_sta_up(void) { return !ap_mode() && (W.st == S_LISTEN || W.st == S_UP) && link_ok(); }   /* 20261218: the NTP client (ntp.c) */
void wlansvc_poll(void)
{
    uint32_t c0 = ccnt_read(), us;
    uint8_t st0 = W.st, sub0 = (uint8_t)wli_pw_step();
    if (wli_powering_down()) (void)wli_down_step();            /* 20261216v07: the power-down after a scan, one step a pass */
    if (W.apply) apply();
    if (W.st != S_OFF && W.st != S_WAIT) {
        int r = wli_pump(8);
        int busy = W.st != S_POWER && W.st != S_BACKOFF && W.st != S_LOST;
        if ((r < 0 || wli_fatal()) && W.st == S_IDLE) { scan_fail("module error"); power_down(); go(S_OFF); }
        else if (r < 0 && busy) { wcon_reset("wlan module error", 0); client_end("wlan module error"); scan_fail("module error"); W.lsd = -1; W.repower = 1; W.losses++; backoff(r, "module transport error"); }
        else if (wli_fatal() && busy) { wcon_reset("wlan module fatal error", 0); client_end("wlan module fatal error"); scan_fail("module error"); W.lsd = -1; W.repower = 1; W.losses++; backoff(WLI_E_DEVICE, "module fatal error"); }
    }
    step();
    scan_poll();
    us = (ccnt_read() - c0) / (CPU_HZ / 1000000u);
    if (us > wlansvc_poll_us_max) { wlansvc_poll_us_max = us; poll_max_st = st0; poll_max_sub = sub0; }
    if (us > 50000u) {                       /* (v25, the owner's radio: one pass of 293 ms, source unknown) */
        poll_slow++;
        log_printf("wlan: slow pass %u ms in state %s -> %s (power-up step %u -> %u)", us / 1000u, st_name[st0], st_name[W.st], sub0, (unsigned)wli_pw_step());
    }
}

int wlansvc_describe(char *o, int cap)
{
    const struct wlan_cfg *c = &wlan_cfg;
    char a[16], g[16], ci[16];
    int n = 0, rssi = 0, have_rssi, ap = ap_mode();
    uint32_t msgs = 0, unk = 0, cmds;
    if (!c->loaded) return snprintf_(o, cap, "wlan: OFF (settings not loaded yet)");
    if (!c->net_on && W.st == S_OFF) return snprintf_(o, cap, "wlan: OFF (MENU > WLAN > Mode is off: the module is never powered)");
    if (!c->usable && W.st == S_OFF) return snprintf_(o, cap, "wlan: OFF (%s)", c->why ? c->why : "?");
    have_rssi = !ap && W.st == S_UP && wli_rssi(&rssi) == 0;
    ipstr(a, sizeof a, wli_ip()); ipstr(g, sizeof g, wli_gw()); ipstr(ci, sizeof ci, W.cip);
    cmds = wli_counts(&msgs, &unk);
    if (ap) {
        n += snprintf_(o + n, cap - n, "wlan: state %s, access point '%s' (%s, password %s, channel %u), module %s", st_name[W.st], c->ap_ssid,
                       c->ap_sec ? "wpa2" : "open", c->ap_has_pass ? "***" : "none", c->ap_ch, wli_up() ? "on" : "off");
        if (n < cap) n += snprintf_(o + n, cap - n, "\nwlan: ip %s, stations %d", wli_ip_ok() ? a : "-", wli_up() ? wli_n_sta() : 0);
    } else {
        n += snprintf_(o + n, cap - n, "wlan: state %s, ssid '%s' (%s, password %s), module %s", st_name[W.st], c->ssid,
                       c->sec == 0 ? "open" : c->sec == 1 ? "wep" : "wpa2", c->has_pass ? "***" : "none", wli_up() ? "on" : "off");
        if (n < cap) n += snprintf_(o + n, cap - n, "\nwlan: ip %s gateway %s, link %s, rssi %s%d%s", wli_ip_ok() ? a : "-", wli_ip_ok() ? g : "-",
                                   wli_connected() ? "up" : "down", have_rssi ? "" : "n/a (", have_rssi ? rssi : 0, have_rssi ? " dBm" : ")");
    }
    if (n < cap) n += snprintf_(o + n, cap - n, "\nwlan: tcp port %u %s, client %s, policy %s", c->tcp_port, W.st == S_UP ? "listening" : "closed",
                               W.client ? ci : "none", policy() & EXT_POL_CTRL ? (policy() & EXT_POL_CIVPTT ? "control + CI-V PTT" : "control") : "read only");
    if (n < cap && W.client) n += snprintf_(o + n, cap - n, " (client port %u)", W.cport);
    if (n < cap) {                                      /* (20261218) the service console */
        char cc[16]; ipstr(cc, sizeof cc, C.cip);
        if (C.client) n += snprintf_(o + n, cap - n, "\nwlan: console tcp %u listening, client %s:%u (clients %u, refused %u)", CON_PORT, cc, C.cport, C.clients, C.refused);
        else n += snprintf_(o + n, cap - n, "\nwlan: console tcp %u %s, client none (clients %u, refused %u)", CON_PORT, C.lsd >= 0 ? "listening" : "closed", C.clients, C.refused);
    }
    if (n < cap) n += snprintf_(o + n, cap - n, "\nwlan: joins %u (failed %u), AP starts %u, link losses %u, clients %u (refused %u), tcp rx %u B tx %u B, module cmds %u msgs %u unknown %u, poll max %u us (in %s, power-up step %u; %u passes over 50 ms) (ext_close max %u us)",
                               W.joins, W.join_fail, W.ap_starts, W.losses, W.clients, W.refused, W.rx_bytes, W.tx_bytes, cmds, msgs, unk, wlansvc_poll_us_max, st_name[poll_max_st], (unsigned)poll_max_sub, poll_slow, wlansvc_close_us_max);
    if (n < cap && (SCN.done || SCN.busy || SCN.req)) n += snprintf_(o + n, cap - n, "\nwlan: network scan %s, %u networks (scans %u, longest step %u us)",
                                                                   SCN.busy || SCN.req ? "running" : SCN.err ? SCN.err : "done", SCN.n, SCN.scans, wlansvc_scan_us_max);
    if (n < cap && W.why) n += snprintf_(o + n, cap - n, "\nwlan: last problem: %s%s", W.why, W.st == S_BACKOFF ? " (back-off)" : "");
    return n;
}
int wlansvc_stat(char *o, int cap)                  /* MENU > WLAN > Status (SETTINGS_GET wlanstat): one short line, never a secret */
{
    const struct wlan_cfg *c = &wlan_cfg;
    char a[16];
    if (W.st == S_OFF) return snprintf_(o, cap, "%s", !c->net_on ? "off" : c->usable ? "starting" : SCN.req ? "searching networks" : c->why ? c->why : "off");
    switch (W.st) {
    case S_WAIT: return snprintf_(o, cap, "waits for the receiver");
    case S_POWER: return snprintf_(o, cap, "module starting");
    case S_APUP: return snprintf_(o, cap, "access point starting");
    case S_IDLE: return snprintf_(o, cap, "%s", SCN.req || SCN.busy ? "searching networks" : c->why ? c->why : "idle");
    case S_JOIN: case S_DHCP: return snprintf_(o, cap, "joining %s", c->ssid);
    case S_BACKOFF: { uint32_t e = ms_now() - W.t; return snprintf_(o, cap, "retry in %u s: %s", e < W.backoff_ms ? (W.backoff_ms - e + 999u) / 1000u : 0u, W.why ? W.why : "-"); }
    case S_LISTEN: case S_UP:
        ipstr(a, sizeof a, wli_ip());
        if (ap_mode()) return snprintf_(o, cap, "AP %s, IP %s%s", c->ap_ssid, a, W.client ? ", client" : "");
        return snprintf_(o, cap, "joined %s, IP %s%s", c->ssid, a, W.client ? ", client" : "");
    }
    return snprintf_(o, cap, "%s", st_name[W.st]);
}
int wlansvc_console(const char *arg, char *o, int cap)
{
    if (!*arg || streq(arg, "status")) return wlansvc_describe(o, cap);
    return snprintf_(o, cap, "wlan: usage: wlan status");
}
