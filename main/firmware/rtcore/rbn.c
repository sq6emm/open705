/* open705 product firmware - the CW skimmer's telnet spot server for the Reverse Beacon Network (owner 2026-12-19, docs/RBN.md).
 *
 * The RBN takes spots only through its "RBN Aggregator" (Windows), which reads a CW Skimmer / Skimmer Server telnet port and
 * forwards what it reads; nothing here talks to the RBN itself. This is that telnet port on the radio's WLAN (station or access
 * point mode, while wlansvc serves: S_UP): rbnfeed=1 (default 0), tcp rbnport (default 7300, CW Skimmer's default), up to
 * RBN_CLIENTS clients. Login as CW Skimmer's telnet server: "Please enter your callsign: ", the client sends a call (any line), then
 * a greeting and the prompt "<MYCALL>-#>"; lines the client sends afterwards are ignored ("bye" / "quit" ends it). Every new
 * skimmer spot of the CW decoder (dg.h dg_cw_spots: CQ / TEST ... + a callsign repeated, deduplicated for 10 minutes within
 * 300 Hz) goes to every logged-in client as a line in CW Skimmer's native layout (rbn_line below; 20261223: the columns the RBN
 * Aggregator 6.7 parses, found by decompiling it - until then the line followed rbn-lib's regex, which parses the RBN's OUTPUT with a
 * mode field and which the Aggregator would have misread):
 *   DX de SQ6EMM-#:   7025.8  DL1ABC         12 dB  22 WPM CQ             1234Z
 * The spotter = mycall (MENU > Spots); no mycall = the port does not listen.
 * Main loop (wlansvc_poll), never waiting for the network. */
#include "rt.h"
#include "wlan.h"
#include "spot.h"
#include "dg.h"
#include "rbn.h"

#define RBN_CLIENTS 3
#define RBN_TXQ     2048u
#define RBN_RETRY   1000u
struct rbn_cfg rbn_cfg = { 0, RBN_PORT_DEF };
uint32_t rbn_lines, rbn_logins;
static struct rcl { int sd; uint8_t on, state; uint8_t rn; char rx[40]; uint32_t tq_r, tq_w; uint8_t tq[RBN_TXQ]; } cl[RBN_CLIENTS];
static struct { int lsd; uint8_t failed; uint16_t port; uint32_t t_try, seq; } R = { -1, 0, 0, 0, 0 };

static int keyis(const char *kv, const char *k, const char **v)
{
    int i = 0;
    while (k[i] && kv[i] == k[i]) i++;
    if (k[i] || kv[i] != '=') return 0;
    *v = kv + i + 1;
    return 1;
}
static uint32_t num(const char *v, int *ok) { uint32_t x = 0; *ok = *v != 0; for (; *v; v++) { if (*v < '0' || *v > '9') { *ok = 0; return 0; } x = x * 10u + (uint32_t)(*v - '0'); } return x; }
int rbn_cfg_check(const char *kv)
{
    const char *v; int ok; uint32_t p;
    if (keyis(kv, "rbnfeed", &v)) return (v[0] == '0' || v[0] == '1') && !v[1] ? 1 : -O705_ERANGE;
    if (keyis(kv, "rbnport", &v)) { p = num(v, &ok); return ok && p >= 1u && p <= 65535u ? 1 : -O705_ERANGE; }
    return 0;
}
void rbn_cfg_load(void)
{
    struct o705_setting s; int ok; uint32_t p;
    memset(&s, 0, sizeof s); memcpy(s.kv, "rbnfeed", 8); eepcfg_get(&s); rbn_cfg.on = s.kv[8] == '1';
    memset(&s, 0, sizeof s); memcpy(s.kv, "rbnport", 8); eepcfg_get(&s); p = num(s.kv + 8, &ok);
    rbn_cfg.port = ok && p >= 1u && p <= 65535u ? (uint16_t)p : RBN_PORT_DEF;
    log_printf("rbn: telnet spot server %s, tcp port %u", rbn_cfg.on ? "on" : "off", rbn_cfg.port);
}

static void cl_end(struct rcl *c, const char *why, int close_it)
{
    if (c->on && close_it) wli_close(c->sd);
    if (c->on) log_printf("rbn: client ended: %s", why);
    c->on = 0; c->sd = -1;
}
void rbn_reset(const char *why, int close_it)
{
    for (int i = 0; i < RBN_CLIENTS; i++) cl_end(&cl[i], why, close_it);
    if (R.lsd >= 0 && close_it) wli_close(R.lsd);
    R.lsd = -1;
}
static void put(struct rcl *c, const char *s)
{
    for (; *s && c->tq_w - c->tq_r < RBN_TXQ; s++) c->tq[c->tq_w++ % RBN_TXQ] = (uint8_t)*s;
}

/* one spot as CW Skimmer's NATIVE telnet line (20261223: the column layout the RBN Aggregator 6.7 parses - docs/RBN.md "Spot line"):
 *   0         1         2         3         4         5         6         7
 *   0123456789012345678901234567890123456789012345678901234567890123456789012345
 *   DX de SQ6EMM-#:   7025.8  DL1ABC         12 dB  22 WPM CQ             1234Z
 * spotter field 10 wide from column 6 ("<call>-#:" for calls up to 7 characters, the call alone for 8..10, cut at 10); the frequency
 * in kHz with one decimal, right-aligned in columns 16..23 (the '.' at 22); the call from column 26, 14 wide; the SNR right-aligned
 * in 40..42, "dB" 44..45, the speed in 47..49, "WPM" 51..53, "CQ" / "DE" at 55..56, "hhmmZ" at 70..74 (the Aggregator takes
 * "DX de " lines longer than 70 and refuses one with "dB" in columns 50..52). No mode field: "WPM" means CW. */
int rbn_line(const struct dg_cwspot *p, const char *mycall, char *o, int cap)
{
    char sp[12], cs[16];
    int n = (int)strlen(mycall);
    uint32_t t = p->utc_s % 86400u, d10 = (p->rf_hz + 50u) / 100u;      /* (0.1 kHz) */
    const char *kind = !strcmp(p->kw, "BEACON") || !strcmp(p->kw, "NCDXF") ? "DE" : "CQ";
    if (n <= 7) snprintf_(sp, sizeof sp, "%s-#:", mycall);
    else { if (n > 10) n = 10; memcpy(sp, mycall, (size_t)n); sp[n] = 0; }
    snprintf_(cs, sizeof cs, "%s", p->call);
    cs[14] = 0;
    return snprintf_(o, cap, "DX de %-10s%6u.%u  %-14s%3d dB %3u WPM %s             %02u%02uZ\r\n", sp, d10 / 10u, d10 % 10u, cs, p->snr, p->wpm,
                     kind, t / 3600u, t / 60u % 60u);
}

static void rx_line(struct rcl *c)
{
    char g[96];
    c->rx[c->rn] = 0;
    if (c->state == 0) {                        /* the login: any call */
        c->state = 1; rbn_logins++;
        snprintf_(g, sizeof g, "\r\nHello %s, this is the open705 CW skimmer of %s.\r\n\r\n%s-#>\r\n", c->rn ? c->rx : "(no call)",
                  spot_cfg.call, spot_cfg.call);
        put(c, g);
        log_printf("rbn: client logged in as %s", c->rn ? c->rx : "(no call)");
    } else if (streq(c->rx, "bye") || streq(c->rx, "BYE") || streq(c->rx, "quit") || streq(c->rx, "QUIT")) cl_end(c, "bye", 1);
    c->rn = 0;
}

void rbn_poll(void)
{
    uint32_t ip = 0; uint16_t port = 0;
    int r, i;
    struct dg_cwspot sp[8];
    static uint8_t loaded;
    if (!loaded) { loaded = 1; rbn_cfg_load(); }
    snprintf_(dg_cw_mycall, sizeof dg_cw_mycall, "%s", spot_cfg.call);          /* (no spot of our own call) */
    if (!rbn_cfg.on || !spot_cfg.call[0]) { if (R.lsd >= 0) rbn_reset("rbnfeed off", 1); return; }
    if (R.lsd >= 0 && R.port != rbn_cfg.port) rbn_reset("rbnport changed", 1);
    if (R.lsd < 0) {
        if (R.t_try && ms_now() - R.t_try < RBN_RETRY) return;
        R.t_try = ms_now() | 1u;
        r = wli_listen(rbn_cfg.port);
        if (r < 0) { if (!R.failed) log_printf("rbn: listen on tcp %u failed (%d %s): again every 1 s", rbn_cfg.port, r, wli_errstr(r)); R.failed = 1; return; }
        R.lsd = r; R.failed = 0; R.port = rbn_cfg.port;
        { struct dg_cwspot t[1]; uint32_t s = 0; while (dg_cw_spots(t, 1, s) == 1) s = t[0].seq; R.seq = s; }   /* (only new spots) */
        log_printf("rbn: CW skimmer telnet server on tcp port %u (spotter %s-#)", rbn_cfg.port, spot_cfg.call);
    }
    r = wli_accept(R.lsd, &ip, &port);
    if (r >= 0) {
        for (i = 0; i < RBN_CLIENTS && cl[i].on; i++) ;
        if (i == RBN_CLIENTS) { wli_close(r); log_printf("rbn: client refused (%d clients)", RBN_CLIENTS); }
        else {
            memset(&cl[i], 0, sizeof cl[i]);
            cl[i].sd = r; cl[i].on = 1;
            put(&cl[i], "Please enter your callsign: ");
            log_printf("rbn: client %u.%u.%u.%u:%u", ip >> 24, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u, port);
        }
    } else if (r != WLI_E_AGAIN) { rbn_reset("listening socket failed", 1); return; }
    /* new spots to every logged-in client */
    while ((r = dg_cw_spots(sp, 8, R.seq)) > 0) {
        for (int k = 0; k < r; k++) {
            char ln[120];
            rbn_line(&sp[k], spot_cfg.call, ln, sizeof ln);
            for (i = 0; i < RBN_CLIENTS; i++) if (cl[i].on && cl[i].state == 1) put(&cl[i], ln);
            R.seq = sp[k].seq; rbn_lines++;
            log_printf("rbn: %s", ln);
        }
    }
    for (i = 0; i < RBN_CLIENTS; i++) {
        struct rcl *c = &cl[i];
        uint8_t b[128];
        if (!c->on) continue;
        r = wli_recv(c->sd, b, sizeof b);
        if (r > 0) {
            for (int k = 0; k < r && c->on; k++) {
                if (b[k] == '\r' || b[k] == '\n') { if (c->rn || c->state == 0) { if (b[k] == '\n' && !c->rn && c->state == 0) continue; rx_line(c); } }
                else if (c->rn < sizeof c->rx - 1u && b[k] >= ' ') c->rx[c->rn++] = (char)b[k];
            }
        } else if (r == 0) { cl_end(c, "closed by the client", 1); continue; }
        else if (r != WLI_E_AGAIN) { cl_end(c, r == WLI_E_CLOSED ? "tcp connection lost" : "tcp receive error", 1); continue; }
        if (c->on && c->tq_w != c->tq_r && wli_send_room()) {
            uint8_t o[512]; uint32_t n = c->tq_w - c->tq_r, k;
            if (n > sizeof o) n = sizeof o;
            for (k = 0; k < n; k++) o[k] = c->tq[(c->tq_r + k) % RBN_TXQ];
            r = wli_send(c->sd, o, (int)n);
            if (r > 0) c->tq_r += (uint32_t)r;
            else if (r < 0 && r != WLI_E_TXPOOL) cl_end(c, "tcp send error", 1);
        }
    }
}

int rbn_console(const char *args, char *o, int cap)
{
    int n = 0, k = 0;
    (void)args;
    for (int i = 0; i < RBN_CLIENTS; i++) k += cl[i].on;
    n += snprintf_(o + n, cap - n, "rbn: %s, tcp port %u, %s, clients %d, spot lines %u, logins %u; spots made %u, repeated (not sent) %u",
                   rbn_cfg.on ? "on" : "off", rbn_cfg.port, R.lsd >= 0 ? "listening" : spot_cfg.call[0] ? "not listening" : "no mycall",
                   k, rbn_lines, rbn_logins, dg_cw_spots_made, dg_cw_spots_dup);
    return n;
}
