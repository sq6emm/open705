/* open705 - WLAN module, part 3: console command `wlan <subcommand ...>` and the firmware tests of group m_wlan.
 * No passphrase or console key is ever printed or logged. Emulation-level evidence only; never run on a radio. */
#include "diag.h"
#include "m_wlan.h"
#include "m_wlan_app.h"

#define IPF "%u.%u.%u.%u"
#define IPA(a) (a) >> 24, ((a) >> 16) & 255, ((a) >> 8) & 255, (a) & 255
#define MACF "%02x:%02x:%02x:%02x:%02x:%02x"
#define MACA(m) (m)[0], (m)[1], (m)[2], (m)[3], (m)[4], (m)[5]
#define MASK "********"

static const char *role_name(int r) { return r == WL_ROLE_STA ? "STA" : r == WL_ROLE_AP ? "AP" : r == WL_ROLE_P2P ? "P2P" : "?"; }
static const char *sec_name(int s) { return s == WL_SEC_OPEN ? "open" : s == WL_SEC_WEP ? "wep" : "wpa2"; }
static void fail(const char *what, int e)
{
    if (e == WL_E_STATE && !wl.up) dprintf("wlan: FAILED: %s: the driver is off (wlan on first)", what);
    else dprintf("wlan: FAILED: %s: %s (%d)", what, wlan_errstr(e), e);
}
static char *tok(char **p)                  /* next blank-separated word, 0 = none */
{
    char *s = *p, *e;
    while (*s == ' ') s++;
    if (!*s) { *p = s; return 0; }
    for (e = s; *e && *e != ' '; e++) { }
    if (*e) *e++ = 0;
    *p = e;
    return s;
}
static int num(const char *s, uint32_t max, uint32_t *v)
{
    uint32_t x = 0;
    if (!s || !*s) return 0;
    for (; *s; s++) { if (*s < '0' || *s > '9') return 0; x = x * 10 + (uint32_t)(*s - '0'); if (x > max) return 0; }
    *v = x;
    return 1;
}
static void show(const char *what, const uint8_t *b, int n)        /* received bytes, unprintable ones escaped */
{
    char t[150]; int k = 0;
    for (int i = 0; i < n && k < (int)sizeof t - 5; i++) {
        uint8_t c = b[i];
        if (c == '\r') { t[k++] = '\\'; t[k++] = 'r'; }
        else if (c == '\n') { t[k++] = '\\'; t[k++] = 'n'; }
        else if (c >= 0x20 && c < 0x7F && c != '\\') t[k++] = (char)c;
        else { t[k++] = '\\'; t[k++] = 'x'; t[k++] = "0123456789abcdef"[c >> 4]; t[k++] = "0123456789abcdef"[c & 15]; }
    }
    t[k] = 0;
    dprintf("wlan: %s: %s", what, t);
}
/* names that come over the air (SSIDs) are printed with every unprintable byte as '?' */
static const char *clean(const char *s, char *b, int cap)
{
    int i = 0;
    for (; s[i] && i < cap - 1; i++) b[i] = (s[i] >= 0x20 && s[i] < 0x7F) ? s[i] : '?';
    b[i] = 0;
    return b;
}
static const char *profile_err(int r)
{
    return r == 1 ? "no card in the slot: \\OPEN705\\WLAN.TXT cannot be read" : r == 2 ? "\\OPEN705\\WLAN.TXT not found on the card"
         : r == 4 ? "\\OPEN705\\WLAN.TXT is larger than 1023 bytes or has a value that is too long" : "\\OPEN705\\WLAN.TXT could not be read";
}

static void usage(void)
{
    dprintf("usage: wlan on | off | status | scan | profile | ip | disconnect");
    dprintf("       wlan connect [<ssid> [<passphrase>]]      no arguments: \\OPEN705\\WLAN.TXT (ssid=, pass=, security=open|wpa2)");
    dprintf("       wlan mode [sta|ap]      stored mode (mode= in the file): wlan on joins the stored network / starts the stored access point");
    dprintf("       wlan ap on [<ssid> [<passphrase> [<channel>]]] | ap off | ap max <1..4>      no arguments: ap_ssid=, ap_pass=, ap_channel=, ap_max_sta=");
    dprintf("       wlan dns <name> | tcp <host> <port> <text> | udp <host> <port> <text>");
    dprintf("       wlan listen <port> [<seconds>] | udplisten <port> [<seconds>]");
    dprintf("       wlan http <http://host[:port]/path> <file on the card>");
    dprintf("       wlan console on [<port>] [open] | console off      TCP console, default port %u; key: console_key= in the file, `open` = none", WLAN_CONSOLE_PORT);
}

/* ---- the two modes: station (joins the stored network) and access point (starts the stored AP). mode=sta|ap in
 * \OPEN705\WLAN.TXT; `wlan on` comes up in it, `wlan mode sta|ap` stores it and switches (role change + restart). ---- */
static int cfg_mode;                    /* mode= as last read or set: 0 no such line, 1 sta, 2 ap */
static const char *mode_name(int m) { return m == 2 ? "ap" : m == 1 ? "sta" : "not set"; }
static void mode_apply(int mode);
static void cmd_on(void)
{
    int r;
    if (wl.up) { dprintf("wlan: already on, role %s", role_name(wl.role)); return; }
    if ((r = wlan_start()) < 0) { fail("start", r); return; }
    dprintf("wlan: on, role %s, chip %02x%02x%02x%02x, fw %u.%u.%u.%u, phy %u.%u.%u.%u, nwp %u.%u.%u.%u, mac " MACF, role_name(wl.role),
            wl.ver[0], wl.ver[1], wl.ver[2], wl.ver[3], wl.ver[4], wl.ver[5], wl.ver[6], wl.ver[7], wl.ver[8], wl.ver[9], wl.ver[10], wl.ver[11],
            wl.ver[12], wl.ver[13], wl.ver[14], wl.ver[15], MACA(wl.mac));
    { static struct wl_profile p; if (!wlan_profile_load(&p)) cfg_mode = p.mode; memset(&p, 0, sizeof p); }
    if (cfg_mode) mode_apply(cfg_mode);                                 /* mode= in the profile file: station joins, access point starts */
}
static void cmd_status(void)
{
    uint16_t port; uint32_t cl; int cst; char nm[33];
    if (!wl.up) { if (wl.why_off) dprintf("wlan: off (%s)", wl.why_off); else dprintf("wlan: off"); return; }
    if (wl.role == WL_ROLE_AP) {
        uint8_t name[33]; int opt = 0, n = wlan_cfg_get(0x8CB6, 0, &opt, name, 32);      /* sl_WlanGet AP SSID */
        name[n > 0 ? n : 0] = 0;
        dprintf("wlan: on, role AP, '%s' ip " IPF ", %u stations (at most %d)", clean((const char *)name, nm, sizeof nm), IPA(wl.ip), wl.n_sta, wlan_ap_max_sta);
        for (int i = 0; i < WL_MAX_STA; i++) if (wl.sta[i].used) dprintf("wlan: station " MACF " ip " IPF, MACA(wl.sta[i].mac), IPA(wl.sta[i].ip));
    } else if (wl.connected) {
        dprintf("wlan: on, role %s, link up '%s' bssid " MACF ", ip " IPF " gw " IPF "%s", role_name(wl.role), clean(wl.ssid, nm, sizeof nm), MACA(wl.bssid), IPA(wl.ip), IPA(wl.gw),
                wl.ip_ok ? "" : " (no address yet)");
    } else if (wl.disc_seen) dprintf("wlan: on, role %s, link down (last disconnect reason %u)", role_name(wl.role), wl.disc_reason);
    else dprintf("wlan: on, role %s, link down", role_name(wl.role));
    dprintf("wlan: mode %s%s", mode_name(cfg_mode), cfg_mode ? " (mode= in \\OPEN705\\WLAN.TXT)" : " (wlan mode sta|ap)");
    dprintf("wlan: mac " MACF ", tx pool %u, %u commands, %u messages (%u unexpected), %d sockets%s", MACA(wl.mac), wl.txpool, wl.n_cmd, wl.n_msg, wl.n_unknown,
            wsock_count(), wl.fatal ? ", MODULE ERROR: wlan off, then wlan on" : "");
    cst = wlan_console_state(&port, &cl);
    if (cst == 2) dprintf("wlan: console on port %u, client " IPF, port, IPA(cl));
    else if (cst == 1) dprintf("wlan: console on port %u, no client", port);
    else dprintf("wlan: console off");
}
static void cmd_scan(void)
{
    static struct wl_net list[20];
    char nm[33];
    int n = wlan_scan(list, 20, 4000);
    if (n < 0) { fail("scan", n); return; }
    dprintf("wlan: scan: %d networks", n);
    for (int i = 0; i < n; i++)
        dprintf("wlan: %2d  '%s'  ch %u  %d dBm  %s  bssid " MACF, i + 1, clean(list[i].ssid, nm, sizeof nm), list[i].channel, list[i].rssi,
                (list[i].sec & 4) ? "WPA2" : (list[i].sec & 2) ? "WPA" : (list[i].sec & 1) ? "WEP" : "open", MACA(list[i].bssid));
}
static void cmd_profile(void)
{
    static struct wl_profile p;
    int r = wlan_profile_load(&p);
    if (r) dprintf("wlan: profile: %s", profile_err(r));
    else dprintf("wlan: profile \\OPEN705\\WLAN.TXT: ssid '%s', passphrase %s, security %s, ap_ssid '%s', ap_pass %s, console_key %s, url %s", p.ssid,
                 p.pass[0] ? MASK : "(none)", sec_name(p.sec), p.ap_ssid, p.ap_pass[0] ? MASK : "(none)", p.console_key[0] ? MASK : "(none)", p.url[0] ? p.url : "(none)");
    memset(&p, 0, sizeof p);
}
static void show_ip(const char *head)
{
    dprintf("wlan: %sip " IPF " mask " IPF " gw " IPF " dns " IPF " (%s)", head, IPA(wl.ip), IPA(wl.mask), IPA(wl.gw), IPA(wl.dns), wl.dhcp ? "dhcp" : "static");
}
static int do_connect(const char *ssid, const char *pass, int sec, char *msg, int cap)   /* shared with the tests; 0 ok */
{
    int r = wlan_connect(ssid, pass, sec, 15000);
    if (r == WL_E_REFUSED) snprintf_(msg, cap, "not connected to '%s': the access point ended the connection (reason %u%s)", ssid, wl.disc_reason,
                                     wl.disc_reason == 15 || wl.disc_reason == 2 ? ": wrong passphrase?" : "");
    else if (r == WL_E_TIMEOUT) snprintf_(msg, cap, "no answer from '%s' within 15 s (network not in range?)", ssid);
    else if (r == WL_E_STATE && wl.up && wl.role != WL_ROLE_STA) snprintf_(msg, cap, "the module is in the %s role: station role needed (wlan mode sta, or wlan ap off)", role_name(wl.role));
    else if (r == WL_E_STATE && !wl.up) snprintf_(msg, cap, "the driver is off (wlan on first)");
    else if (r < 0) snprintf_(msg, cap, "connect to '%s': %s (%d)", ssid, wlan_errstr(r), r);
    return r;
}
static void cmd_connect(char *a)
{
    static struct wl_profile p;
    char msg[150];
    char *ssid = tok(&a), *pass = tok(&a);
    int sec, r;
    if (!ssid) {
        if ((r = wlan_profile_load(&p)) != 0) { dprintf("wlan: FAILED: %s", profile_err(r)); return; }
        if (!p.ssid[0]) { dprintf("wlan: FAILED: \\OPEN705\\WLAN.TXT has no ssid= line"); memset(&p, 0, sizeof p); return; }
        ssid = p.ssid; pass = p.pass; sec = p.sec;
    } else sec = pass ? WL_SEC_WPA2 : WL_SEC_OPEN;
    if (sec == WL_SEC_OPEN) dprintf("wlan: connecting to '%s' (open) ...", ssid);
    else dprintf("wlan: connecting to '%s' (%s, passphrase " MASK ") ...", ssid, sec_name(sec));
    r = do_connect(ssid, pass, sec, msg, sizeof msg);
    if (r < 0) dprintf("wlan: FAILED: %s", msg);
    else { snprintf_(msg, sizeof msg, "connected to '%s' bssid " MACF ", ", wl.ssid, MACA(wl.bssid)); show_ip(msg); }
    memset(&p, 0, sizeof p);
    if (pass && ssid != p.ssid) memset(pass, 0, strlen(pass));         /* the typed passphrase leaves the line buffer */
}
static void ap_up(const char *ssid, const char *pass, int ch)
{
    uint8_t v[4]; int r, opt;
    if (pass && (strlen(pass) < 8 || strlen(pass) > 63)) { dprintf("wlan: FAILED: the passphrase must have 8 to 63 characters"); return; }
    r = wlan_ap_start(ssid, pass, ch);
    if (r < 0) { fail("ap on", r); return; }
    opt = 3; v[0] = 0;
    wlan_cfg_get(0x8CB6, 0, &opt, v, 1);                                /* channel as the module reports it */
    dprintf("wlan: access point '%s' up, channel %u%s, %s, ip " IPF " mask " IPF ", %d station%s at most", ssid, v[0], v[0] ? "" : " (module default)",
            pass ? "WPA2 (passphrase " MASK ")" : "open", IPA(wl.ip), IPA(wl.mask), wlan_ap_max_sta, wlan_ap_max_sta == 1 ? "" : "s");
}
static void mode_apply(int mode)        /* driver on: the module goes into that mode with what the profile file holds */
{
    static struct wl_profile p;
    char msg[150];
    int r = wlan_profile_load(&p);
    if (r) { dprintf("wlan: FAILED: mode %s: %s", mode_name(mode), profile_err(r)); goto out; }
    if (p.ap_max_sta) wlan_ap_max_sta = p.ap_max_sta;
    if (mode == 2) {
        if (!p.ap_ssid[0]) dprintf("wlan: FAILED: mode ap needs ap_ssid= (ap_pass=, ap_channel=) in \\OPEN705\\WLAN.TXT; the module stays in the %s role", role_name(wl.role));
        else ap_up(p.ap_ssid, p.ap_pass[0] ? p.ap_pass : 0, p.ap_channel);
    } else {
        if (wl.role != WL_ROLE_STA) {
            if ((r = wlan_sta_role()) < 0) { fail("station role", r); goto out; }
            dprintf("wlan: station role restored");
        }
        if (!p.ssid[0]) dprintf("wlan: mode sta: no ssid= in \\OPEN705\\WLAN.TXT (wlan connect <ssid> [<passphrase>])");
        else if (wl.connected && wl.ip_ok) show_ip("already connected, ");
        else {
            if (p.sec == WL_SEC_OPEN) dprintf("wlan: connecting to '%s' (open) ...", p.ssid);
            else dprintf("wlan: connecting to '%s' (%s, passphrase " MASK ") ...", p.ssid, sec_name(p.sec));
            r = do_connect(p.ssid, p.pass, p.sec, msg, sizeof msg);
            if (r < 0) dprintf("wlan: FAILED: %s", msg);
            else { snprintf_(msg, sizeof msg, "connected to '%s' bssid " MACF ", ", wl.ssid, MACA(wl.bssid)); show_ip(msg); }
        }
    }
out:
    memset(&p, 0, sizeof p);
}
static void cmd_mode(char *a)
{
    char *x = tok(&a), v[8];
    int m, r;
    if (!x) {
        r = wlan_profile_get("mode", v, sizeof v);
        if (!r) cfg_mode = streq(v, "ap") ? 2 : streq(v, "sta") ? 1 : 0;
        else if (r == 2 || r == 5) cfg_mode = 0;
        if (cfg_mode) dprintf("wlan: mode %s (mode= in \\OPEN705\\WLAN.TXT); driver %s%s", mode_name(cfg_mode), wl.up ? "on, role " : "off", wl.up ? role_name(wl.role) : "");
        else dprintf("wlan: mode not set: wlan on only starts the driver (wlan mode sta|ap stores a mode and switches to it)");
        return;
    }
    m = streq(x, "ap") ? 2 : streq(x, "sta") ? 1 : 0;
    if (!m || tok(&a)) { dprintf("wlan: usage: wlan mode [sta|ap]   sta: join the stored network (ssid=, pass=)   ap: start the stored access point (ap_ssid=, ap_pass=, ap_channel=)"); return; }
    r = wlan_profile_put("mode", x);
    cfg_mode = m;
    dprintf("wlan: mode %s (%s)%s", x, r == 0 ? "stored in \\OPEN705\\WLAN.TXT" : r == 1 ? "not stored: no card" : r == 4 ? "not stored: the file would exceed 1023 bytes" : "not stored: the card cannot be written now",
            wl.up ? "" : "; used by the next wlan on");
    if (wl.up) mode_apply(m);
}
static void cmd_ap(char *a)
{
    static struct wl_profile p;
    char *sub = tok(&a), *ssid, *pass, *chs;
    uint32_t ch = 0; int r;
    if (sub && streq(sub, "off")) {
        if ((r = wlan_sta_role()) < 0) fail("ap off", r); else dprintf("wlan: station role restored");
        return;
    }
    if (sub && streq(sub, "max")) {
        char *n = tok(&a), d[2]; uint32_t m = 0;
        if (!n || !num(n, WL_MAX_STA, &m) || m < 1) { dprintf("wlan: usage: wlan ap max <1..4>   stations the access point admits (now %d; ICOM's firmware sets 1)", wlan_ap_max_sta); return; }
        wlan_ap_max_sta = (int)m; d[0] = (char)('0' + m); d[1] = 0;
        r = wlan_profile_put("ap_max_sta", d);
        dprintf("wlan: access point admits %u station%s at most (%s); used by the next wlan ap on", m, m == 1 ? "" : "s",
                r == 0 ? "stored in \\OPEN705\\WLAN.TXT" : r == 1 ? "not stored: no card" : "not stored: the card cannot be written now");
        return;
    }
    if (!sub || !streq(sub, "on")) { usage(); return; }
    ssid = tok(&a); pass = tok(&a); chs = tok(&a);
    if (!ssid) {
        r = wlan_profile_load(&p);
        if (r || !p.ap_ssid[0]) { dprintf("wlan: FAILED: no SSID given and no ap_ssid= in \\OPEN705\\WLAN.TXT"); memset(&p, 0, sizeof p); return; }
        ssid = p.ap_ssid; pass = p.ap_pass[0] ? p.ap_pass : 0; ch = (uint32_t)p.ap_channel;
        if (p.ap_max_sta) wlan_ap_max_sta = p.ap_max_sta;
    } else if (chs && !num(chs, 13, &ch)) { usage(); return; }
    ap_up(ssid, pass, (int)ch);
    memset(&p, 0, sizeof p);
    if (pass && pass != p.ap_pass) memset(pass, 0, strlen(pass));
}
static int need_ip(void)
{
    if (!wl.up) { dprintf("wlan: FAILED: the driver is off (wlan on first)"); return 0; }
    if (!wl.ip_ok) { dprintf("wlan: FAILED: no address (wlan connect or wlan ap on first)"); return 0; }
    return 1;
}
static void cmd_tcp(char *a)
{
    static uint8_t b[256];
    char *host = tok(&a), *ps = tok(&a);
    uint32_t port, ip; int sd, r, n;
    while (*a == ' ') a++;
    if (!host || !num(ps, 65535, &port) || !port || !*a) { usage(); return; }
    if (!need_ip()) return;
    if ((r = wlan_dns(host, &ip, 10000)) < 0) { fail("name lookup", r); return; }
    if ((sd = wsock_open(WL_TCP)) < 0) { fail("socket", sd); return; }
    if ((r = wsock_connect(sd, ip, (uint16_t)port, 10000)) < 0) { fail("connect", r); wsock_close(sd); return; }
    dprintf("wlan: tcp " IPF ":%u connected (socket %d)", IPA(ip), port, sd);
    n = snprintf_((char *)b, sizeof b, "%s\r\n", a);
    if ((r = wsock_send(sd, b, n)) < 0) fail("send", r);
    else {
        dprintf("wlan: sent %d bytes", n);
        r = wsock_recv(sd, b, sizeof b, 3000);
        if (r > 0) { char h[32]; snprintf_(h, sizeof h, "received %d bytes", r); show(h, b, r); }
        else if (r == 0) dprintf("wlan: closed by the peer, nothing received");
        else if (r == WL_E_AGAIN) dprintf("wlan: no answer within 3 s");
        else fail("receive", r);
    }
    wsock_close(sd);
    dprintf("wlan: closed");
}
static void cmd_udp(char *a, int listen)
{
    static uint8_t b[256];
    char *host = listen ? 0 : tok(&a), *ps = tok(&a), h[64];
    uint32_t port, ip = 0, secs = listen ? 10 : 2, fip = 0; uint16_t fport = 0; int sd, r;
    if (listen) { char *ss = tok(&a); if (ss && !num(ss, 600, &secs)) { usage(); return; } }
    while (*a == ' ') a++;
    if ((!listen && (!host || !*a)) || !num(ps, 65535, &port) || !port) { usage(); return; }
    if (!need_ip()) return;
    if (!listen && (r = wlan_dns(host, &ip, 10000)) < 0) { fail("name lookup", r); return; }
    if ((sd = wsock_open(WL_UDP)) < 0) { fail("socket", sd); return; }
    if (listen) {
        if ((r = wsock_bind(sd, (uint16_t)port)) < 0) { fail("bind", r); wsock_close(sd); return; }
        dprintf("wlan: waiting on udp port %u (%u s)", port, secs);
    } else {
        if ((r = wsock_sendto(sd, a, (int)strlen(a), ip, (uint16_t)port)) < 0) { fail("send", r); wsock_close(sd); return; }
        dprintf("wlan: udp " IPF ":%u sent %d bytes", IPA(ip), port, r);
    }
    r = wsock_recvfrom(sd, b, sizeof b, &fip, &fport, secs * 1000);
    if (r >= 0) { snprintf_(h, sizeof h, "received %d bytes from " IPF ":%u", r, IPA(fip), fport); show(h, b, r); }
    else if (r == WL_E_AGAIN) dprintf("wlan: no answer within %u s", secs);
    else fail("receive", r);
    wsock_close(sd);
}
static void cmd_listen(char *a)
{
    static uint8_t b[256];
    char *ps = tok(&a), *ss = tok(&a), h[32];
    uint32_t port, secs = 10, ip = 0; uint16_t cport = 0; int sd, c, r;
    if (!num(ps, 65535, &port) || !port || (ss && !num(ss, 600, &secs))) { usage(); return; }
    if (!need_ip()) return;
    if ((sd = wsock_open(WL_TCP)) < 0) { fail("socket", sd); return; }
    if ((r = wsock_bind(sd, (uint16_t)port)) < 0 || (r = wsock_listen(sd, 1)) < 0) { fail("bind / listen", r); wsock_close(sd); return; }
    dprintf("wlan: listening on tcp port %u (%u s)", port, secs);
    c = wsock_accept(sd, &ip, &cport, secs * 1000);
    if (c == WL_E_AGAIN) dprintf("wlan: no connection within %u s", secs);
    else if (c < 0) fail("accept", c);
    else {
        dprintf("wlan: accepted " IPF ":%u (socket %d)", IPA(ip), cport, c);
        r = wsock_recv(c, b, sizeof b, 5000);
        if (r > 0) { snprintf_(h, sizeof h, "received %d bytes", r); show(h, b, r); if ((r = wsock_send(c, b, r)) < 0) fail("send", r); }
        else if (r == WL_E_AGAIN) dprintf("wlan: nothing received within 5 s");
        else if (r < 0) fail("receive", r);
        wsock_close(c);
    }
    wsock_close(sd);
    dprintf("wlan: closed");
}
static void cmd_http(char *a)
{
    static struct wl_http h;
    char *url = tok(&a), *path = tok(&a), hex[65];
    int r;
    if (!url || !path) { usage(); return; }
    r = wlan_http_get(url, path, &h);
    if (h.ip) dprintf("wlan: http GET " IPF ":%u, status %d, length %u%s", IPA(h.ip), h.port, h.status, h.length, h.known ? "" : " (not announced)");
    if (r < 0) { dprintf("wlan: FAILED: http: %s%s%s (%d)", h.err, *wlan_errstr(r) ? ": " : "", wlan_errstr(r), r); return; }
    bin2hex(h.sha, 32, hex); hex[64] = 0;
    dprintf("wlan: http saved %u bytes to %s", h.got, path);
    dprintf("wlan: sha256 %s", hex);
}
static void cmd_console(char *a)
{
    static struct wl_profile p;
    char *sub = tok(&a), *ps = tok(&a), *os;
    uint32_t port = WLAN_CONSOLE_PORT; int r, open_ = 0;
    if (sub && streq(sub, "off")) { wlan_console_stop(); dprintf("wlan: console service off"); return; }
    if (ps && streq(ps, "open")) { open_ = 1; ps = 0; }
    else if ((os = tok(&a)) != 0) { if (!streq(os, "open")) { usage(); return; } open_ = 1; }
    if (!sub || !streq(sub, "on") || (ps && (!num(ps, 65535, &port) || !port))) { usage(); return; }
    if (!need_ip()) return;
    r = wlan_profile_load(&p);
    if (open_) memset(&p, 0, sizeof p);                                 /* asked for on purpose: no key */
    else if (r || strlen(p.console_key) < 8) {                          /* never without a key by accident */
        dprintf("wlan: FAILED: console: %s; no key of 8 to 64 characters (console_key=) - `wlan console on [<port>] open` starts it without one",
                r ? profile_err(r) : "\\OPEN705\\WLAN.TXT read");
        memset(&p, 0, sizeof p);
        return;
    }
    r = wlan_console_start((uint16_t)port, p.console_key);
    if (r < 0) fail("console", r);
    else dprintf("wlan: console service on tcp port %u (%s)", port, p.console_key[0] ? "key required" : "no key: anyone on this network can type commands");
    memset(&p, 0, sizeof p);
}

void wlan_cmd(char *arg)
{
    char *sub = tok(&arg), *x;
    int r;
    abort_clear();
    wlan_toplevel();
    if (!sub) { usage(); return; }
    if (streq(sub, "on")) cmd_on();
    else if (streq(sub, "off")) { r = wlan_stop(); wl.why_off = 0; if (r < 0) dprintf("wlan: off (stop command: %s, %d)", wlan_errstr(r), r); else dprintf("wlan: off"); }
    else if (streq(sub, "status")) cmd_status();
    else if (streq(sub, "scan")) cmd_scan();
    else if (streq(sub, "profile")) cmd_profile();
    else if (streq(sub, "connect")) cmd_connect(arg);
    else if (streq(sub, "disconnect")) { if ((r = wlan_disconnect()) < 0) fail("disconnect", r); else dprintf("wlan: disconnected"); }
    else if (streq(sub, "ip")) {
        if (!wl.up) fail("ip", WL_E_STATE);
        else if (!wl.ip_ok) dprintf("wlan: no address");
        else if ((r = wlan_ip_get()) < 0) fail("ip", r);
        else show_ip("");
    }
    else if (streq(sub, "ap")) cmd_ap(arg);
    else if (streq(sub, "mode")) cmd_mode(arg);
    else if (streq(sub, "dns")) {
        uint32_t ip;
        if (!(x = tok(&arg))) usage();
        else if (wlan_parse_ip(x, &ip) || need_ip()) { if ((r = wlan_dns(x, &ip, 10000)) < 0) fail("dns", r); else dprintf("wlan: dns %s = " IPF, x, IPA(ip)); }
    }
    else if (streq(sub, "tcp")) cmd_tcp(arg);
    else if (streq(sub, "udp")) cmd_udp(arg, 0);
    else if (streq(sub, "udplisten")) cmd_udp(arg, 1);
    else if (streq(sub, "listen")) cmd_listen(arg);
    else if (streq(sub, "http")) cmd_http(arg);
    else if (streq(sub, "console")) cmd_console(arg);
    else usage();
    abort_clear();
}

/* ---- firmware tests, group m_wlan (TF_NOAUTO). A test that finds the driver off leaves it off. ---- */
static int t_begin(struct tctx *c, int *was)
{
    int r;
    wlan_toplevel();
    *was = wlan_active();
    if (*was) return 0;
    if ((r = wlan_start()) < 0) { t_fail(c, "driver start: %s (%d)", wlan_errstr(r), r); return r; }
    return 0;
}
static void t_end(int was) { if (!was) wlan_stop(); }

int t_wlstart(struct tctx *c)
{
    int was;
    if (t_begin(c, &was)) return T_FAIL;
    t_end(was);
    return t_pass(c, "role %s, fw %u.%u.%u.%u nwp %u.%u.%u.%u, mac " MACF "%s", role_name(wl.role), wl.ver[4], wl.ver[5], wl.ver[6], wl.ver[7],
                  wl.ver[12], wl.ver[13], wl.ver[14], wl.ver[15], MACA(wl.mac), was ? "" : ", stopped");
}
int t_wlscan(struct tctx *c)
{
    static struct wl_net list[20];
    char nm[33];
    int was, n, best = 0;
    if (t_begin(c, &was)) return T_FAIL;
    n = wlan_scan(list, 20, 4000);
    t_end(was);
    if (n < 0) return t_fail(c, "scan: %s (%d)", wlan_errstr(n), n);
    if (!n) return t_warn(c, "scan ran, no network found in 4 s (none in range?)");
    for (int i = 1; i < n; i++) if (list[i].rssi > list[best].rssi) best = i;
    return t_pass(c, "%d networks, strongest '%s' ch %u %d dBm", n, clean(list[best].ssid, nm, sizeof nm), list[best].channel, list[best].rssi);
}
static int t_join(struct tctx *c, struct wl_profile *p, int need_url)      /* -> T_PASS when connected */
{
    char msg[150];
    int r = wlan_profile_load(p);
    if (r || !p->ssid[0]) { memset(p, 0, sizeof *p); return t_skip(c, "no \\OPEN705\\WLAN.TXT with ssid= on the card"); }
    if (need_url && !p->url[0]) { memset(p, 0, sizeof *p); return t_skip(c, "no url= line in \\OPEN705\\WLAN.TXT"); }
    if (wl.role != WL_ROLE_STA) { memset(p, 0, sizeof *p); return t_skip(c, "module is in the %s role (wlan ap off)", role_name(wl.role)); }
    r = do_connect(p->ssid, p->pass, p->sec, msg, sizeof msg);
    memset(p->pass, 0, sizeof p->pass);
    if (r < 0) return t_fail(c, "%s", msg);
    return T_PASS;
}
int t_wlsta(struct tctx *c)
{
    static struct wl_profile p;
    int was, st;
    if (t_begin(c, &was)) return T_FAIL;
    st = t_join(c, &p, 0);
    if (st == T_PASS) {
        t_pass(c, "'%s': ip " IPF " gw " IPF " dns " IPF " (%s), disconnected", wl.ssid, IPA(wl.ip), IPA(wl.gw), IPA(wl.dns), wl.dhcp ? "dhcp" : "static");
        wlan_disconnect();
    }
    memset(&p, 0, sizeof p);
    t_end(was);
    return st;
}
int t_wlnet(struct tctx *c)
{
    static struct wl_profile p;
    static struct wl_http h;
    int was, st, r;
    if (t_begin(c, &was)) return T_FAIL;
    st = t_join(c, &p, 1);
    if (st == T_PASS) {
        r = wlan_http_get(p.url, "/OPEN705/WLTEST.BIN", &h);
        if (r < 0) st = t_fail(c, "GET: %s %s (%d)", h.err, wlan_errstr(r), r);
        else st = t_pass(c, "GET from " IPF ":%u ok: %u bytes to \\OPEN705\\WLTEST.BIN, sha256 %02x%02x%02x%02x..", IPA(h.ip), h.port, h.got, h.sha[0], h.sha[1], h.sha[2], h.sha[3]);
        wlan_disconnect();
    }
    memset(&p, 0, sizeof p);
    t_end(was);
    return st;
}
int t_wlap(struct tctx *c)
{
    char pass[20];
    int was, r, r2;
    uint32_t ip;
    if (t_begin(c, &was)) return T_FAIL;
    if (wl.role != WL_ROLE_STA) { t_end(was); return t_skip(c, "module is already in the %s role (wlan ap off)", role_name(wl.role)); }
    /* a throw-away passphrase nobody needs to know: the test only brings the AP up and takes it down again */
    snprintf_(pass, sizeof pass, "%08x%08x", ccnt_read() ^ 0x705A5A5Au, (uint32_t)(wl.mac[5] << 24 | wl.mac[4] << 16 | wl.mac[3] << 8) ^ ms_now() * 2654435761u);
    r = wlan_ap_start("O705-DIAG", pass, 0);
    memset(pass, 0, sizeof pass);
    ip = wl.ip;
    r2 = wlan_sta_role();
    t_end(was);
    if (r < 0) return t_fail(c, "AP start: %s (%d)%s", wlan_errstr(r), r, r2 < 0 ? "; station role NOT restored" : "");
    if (r2 < 0) return t_fail(c, "AP was up at " IPF ", but the station role was not restored: %s (%d)", IPA(ip), wlan_errstr(r2), r2);
    return t_pass(c, "AP 'O705-DIAG' (WPA2) up at " IPF ", station role restored", IPA(ip));
}
