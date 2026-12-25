/* open705 product firmware - the NTP client over the WLAN station (20261218, docs/API.md 19): SNTP (RFC 4330) in the main loop,
 * never waiting for the network (wlan_inc.c wli_dns_start / wli_dns_poll / wli_udp_open / wli_sendto / wli_recvfrom).
 *
 * When: the WLAN station is joined with an address (wlansvc_sta_up) and MENU > Time > Source is auto or NTP. The first request 3 s
 * after the link came up, then every 64 s for the first four answers (so the owner sees it settle), then every 1024 s; ntpsync=1
 * (MENU > Time > NTP: Sync now) or another server = a request at once. A failure is tried again after 15 s, 30 s, 60 s, then every
 * 5 min. One request in flight, answer awaited 3 s.
 * Request: 48 bytes, LI 0 / version 4 / mode 3 (client), the transmit timestamp = a nonce (it must come back as the answer's origin
 * timestamp). The server (MENU > Time > NTP server, key ntpsrv, default pool.ntp.org) is looked up before every request (a pool gives
 * another server each time).
 * Answer accepted only from the server's address, port 123, 48 bytes or more, mode 4, version 3 / 4, stratum 1..15 (0 = kiss-o'-death:
 * refused), leap indicator not 3, origin = our nonce, transmit timestamp not 0. Then with t1 / t4 = our ms clock at send / receive
 * and T2 / T3 the server's receive / transmit times: delay = (t4 - t1) - (T3 - T2) (refused over 2 s), UTC at t4 = T3 + delay / 2 ->
 * utc_offer(NTP, quality 90 for a delay up to 100 ms, 80 up to 500 ms, else 60). t4 is the pass that saw the datagram (late by up
 * to a main-loop pass: half of that is in the delay and taken out). */
#include "rt.h"
#include "wlan.h"
#include "timesrc.h"

#define NTP_UNIX     2208988800u
#define NTP_PORT     123u
#define NTP_WAIT_MS  3000u
#define NTP_DNS_MS   5000u

enum { N_IDLE, N_DNS, N_WAIT };
static const char *const n_st_name[] = { "idle", "looking up", "waiting for the answer" };
static struct {
    uint8_t st, link, fails, kicked;
    int sd;
    uint32_t t, t_next, t_link, t1, nonce, ip;
    uint32_t reqs, answers, refused, dns_fail, timeouts, offers;
    int32_t last_off, last_delay;
    uint32_t t_last_ok, last_stratum;
    const char *why;                                /* the last failure (a fixed text) */
} N = { .sd = -1 };

static uint32_t g32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void p32be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static int64_t ts_ms(const uint8_t *p)              /* NTP timestamp -> unix ms (era 0, and era 1 from 2036) */
{
    uint32_t s = g32be(p), f = g32be(p + 4);
    int64_t u = (int64_t)s - NTP_UNIX;
    if (s < 0x80000000u) u += 4294967296ll;         /* (era 1: after 2036-02-07) */
    return u * 1000 + (int64_t)(((uint64_t)f * 1000u) >> 32);
}
static int enabled(void) { return utc_cfg.mode == TS_AUTO || utc_cfg.mode == TS_NTP; }
static void sock_drop(void)
{
    if (N.sd >= 0) { if (wli_up()) wli_close(N.sd); N.sd = -1; }
}
static void fail(const char *why)
{
    uint32_t back = N.fails == 0 ? 15000u : N.fails == 1 ? 30000u : N.fails == 2 ? 60000u : 300000u;
    N.why = why; N.st = N_IDLE; N.t_next = ms_now() + back;
    if (N.fails < 255) N.fails++;
    log_printf("ntp: %s (%s): next try in %u s", why, utc_cfg.ntp_server, back / 1000u);
}
void ntp_kick(void) { N.kicked = 1; }
static void send_req(void)
{
    uint8_t p[48];
    int r;
    if (N.sd < 0 && (N.sd = wli_udp_open()) < 0) { int e = N.sd; N.sd = -1; log_printf("ntp: socket: %s (%d)", wli_errstr(e), e); fail("no UDP socket"); return; }
    if (!wli_send_room()) return;                   /* (the module's buffers: next pass) */
    memset(p, 0, sizeof p);
    p[0] = 0x23;                                    /* LI 0, VN 4, mode 3 */
    N.nonce = N.nonce * 1103515245u + 12345u + ms_now();
    p32be(p + 40, N.nonce | 1u); p32be(p + 44, ~N.nonce);    /* transmit timestamp = the nonce (never 0) */
    N.t1 = ms_now();
    r = wli_sendto(N.sd, p, sizeof p, N.ip, NTP_PORT);
    if (r < 0) { sock_drop(); fail("send failed"); return; }
    N.reqs++; N.st = N_WAIT; N.t = N.t1;
}
static void answer(const uint8_t *p, int n, uint32_t t4)
{
    int64_t t2, t3, d;
    int mode = p[0] & 7, vn = (p[0] >> 3) & 7, li = p[0] >> 6, q;
    uint32_t o0 = N.nonce | 1u, o1 = ~N.nonce;
    char note[32];
    if (n < 48) { N.refused++; fail("short answer"); return; }
    if (mode != 4 || (vn != 3 && vn != 4)) { N.refused++; fail("not a server answer"); return; }
    if (p[1] == 0 || p[1] > 15) { N.refused++; fail(p[1] ? "stratum 16 (server not synchronised)" : "kiss-o'-death (stratum 0)"); return; }
    if (li == 3) { N.refused++; fail("server not synchronised (LI 3)"); return; }
    if (g32be(p + 24) != o0 || g32be(p + 28) != o1) { N.refused++; fail("origin is not our request"); return; }
    if (!g32be(p + 40) && !g32be(p + 44)) { N.refused++; fail("transmit time 0"); return; }
    t2 = ts_ms(p + 32); t3 = ts_ms(p + 40);
    d = (int64_t)(int32_t)(t4 - N.t1) - (t3 - t2);
    if (d < 0) d = 0;
    if (d > 2000) { N.refused++; fail("round trip over 2 s"); return; }
    t3 += d / 2;
    q = d <= 100 ? 90 : d <= 500 ? 80 : 60;
    N.answers++; N.fails = 0; N.why = 0; N.last_delay = (int32_t)d; N.last_stratum = p[1]; N.t_last_ok = t4;
    snprintf_(note, sizeof note, "stratum %u, delay %d ms", p[1], (int)d);
    utc_offer(O705_UTC_NTP, (uint32_t)(t3 / 1000), (uint16_t)(t3 % 1000), t4, q, note);
    N.offers++;
    N.st = N_IDLE; N.t_next = ms_now() + (N.answers <= 4 ? 64000u : 1024000u);
}
void ntp_poll(void)
{
    uint32_t now = ms_now();
    int up = wlansvc_sta_up();
    if (!up) {
        if (N.link) { N.link = 0; sock_drop(); N.st = N_IDLE; }  /* (the module powered down: the driver forgot the sockets) */
        return;
    }
    if (!N.link) { N.link = 1; N.t_link = now; N.t_next = now + 3000u; N.fails = 0; }
    if (!enabled()) { N.st = N_IDLE; return; }
    if (N.kicked && N.st == N_IDLE) { N.kicked = 0; N.t_next = now; }
    switch (N.st) {
    case N_IDLE: {
        int r;
        if ((int32_t)(now - N.t_next) < 0) return;
        r = wli_dns_start(utc_cfg.ntp_server, &N.ip);
        if (r == 1) { send_req(); return; }
        if (r == WLI_E_BUSY) return;                /* 20261218: the spot reporter's lookup in flight: again next pass */
        if (r < 0) { N.dns_fail++; log_printf("ntp: DNS lookup: %s (%d)", wli_errstr(r), r); fail("DNS lookup not sent"); return; }
        N.st = N_DNS; N.t = now;
        return; }
    case N_DNS: {
        int r = wli_dns_poll(&N.ip);
        if (r == WLI_AGAIN) { if (now - N.t > NTP_DNS_MS) { N.dns_fail++; fail("DNS: no answer"); } return; }
        if (r < 0) { N.dns_fail++; log_printf("ntp: DNS lookup of %s: %s (%d)", utc_cfg.ntp_server, wli_errstr(r), r); fail("DNS: name not found"); return; }   /* (20261225: the module's code) */
        send_req();                                 /* (stays N_DNS when the module had no buffer: again next pass) */
        return; }
    case N_WAIT: {
        uint8_t p[68]; uint32_t ip = 0; uint16_t port = 0;
        int n = wli_recvfrom(N.sd, p, sizeof p, &ip, &port);
        if (n == WLI_E_AGAIN) { if (now - N.t > NTP_WAIT_MS) { N.timeouts++; fail("no answer in 3 s"); } return; }
        if (n < 0) { sock_drop(); fail("receive failed"); return; }
        if (ip != N.ip || port != NTP_PORT) { N.refused++; return; }     /* (not the server: wait on) */
        answer(p, n, ms_now());
        return; }
    }
}
int ntp_stat(char *o, int cap)
{
    if (!enabled()) return snprintf_(o, cap, "off (Source is not auto / NTP)");
    if (!wlansvc_sta_up()) return snprintf_(o, cap, "no WLAN link (MENU > WLAN: station)");
    if (N.st != N_IDLE) return snprintf_(o, cap, "%s", n_st_name[N.st]);
    if (N.why) return snprintf_(o, cap, "%s", N.why);
    if (!N.answers) return snprintf_(o, cap, "first request in %d s", (int)(N.t_next - ms_now()) / 1000);
    return snprintf_(o, cap, "%s, stratum %u, delay %d ms", utc_cfg.ntp_server, N.last_stratum, (int)N.last_delay);
}
int ntp_describe(char *o, int cap)
{
    char a[16];
    snprintf_(a, sizeof a, "%u.%u.%u.%u", N.ip >> 24, (N.ip >> 16) & 255u, (N.ip >> 8) & 255u, N.ip & 255u);
    return snprintf_(o, cap, "ntp: %s, server %s (%s), link %s, requests %u, answers %u, refused %u, DNS failures %u, time-outs %u, last delay %d ms, "
                     "next in %d s%s%s", n_st_name[N.st], utc_cfg.ntp_server, a, N.link ? "up" : "down", N.reqs, N.answers, N.refused, N.dns_fail, N.timeouts,
                     (int)N.last_delay, (int)(N.t_next - ms_now()) / 1000, N.why ? ", last failure: " : "", N.why ? N.why : "");
}
