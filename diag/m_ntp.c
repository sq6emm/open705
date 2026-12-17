/* open705 - time module, part 2: software clock, one NTP request / answer over the WLAN module's UDP sockets,
 * server names, the SNTP client (`ntp sync | query | auto ...`), RTC writing and the time-source record.
 * Rules implemented (RFC 4330): client mode 3, version 4; the answer must come from the address and port asked,
 * be mode 4 and carry the request's transmit timestamp as its origin timestamp (the request carries a number
 * made for this one request, not the time); kiss-o'-death (stratum 0), leap indicator 3 and stratum > 15 end the
 * query without a retry; automatic queries are never closer than 15 s and back off on failure.
 * Emulation-level evidence only; never run on a radio. */
#include "diag.h"
#include "m_ntp.h"
#include "m_gps.h"
#include "m_wlan.h"
#include "m_wlan_app.h"

#define IPF "%u.%u.%u.%u"
#define IPA(a) (a) >> 24, ((a) >> 16) & 255, ((a) >> 8) & 255, (a) & 255
#define Y2024 1704067200ll              /* 2024-01-01 00:00:00 UTC */
#define Y2100 4102444800ll              /* 2100-01-01 00:00:00 UTC */
#define QUERY_TIMEOUT_MS 2000u
#define QUERY_ATTEMPTS   3
#define AUTO_MIN_GAP_MS  15000          /* RFC 4330: never more often than once in 15 s */
#define AUTO_FIRST_MS    5000           /* first automatic query this long after the link came up */

struct ntp_server ntp_srv[NTP_MAX_SERVERS] = { { "pool.ntp.org", NTP_PORT } };
int ntp_n_srv = 1;
uint8_t time_sel, time_net_chrony;
int time_chrony_on(void) { return time_sel == TSEL_CHRONY || (time_sel == TSEL_AUTO && time_net_chrony); }

/* ================= software clock ================= */
static uint32_t mono_last;
static int64_t mono_acc;
static uint8_t mono_init, seeded, seed_rtc;
static int64_t raw_base_us;             /* raw clock = raw_base_us + mono ms * 1000 */
static int64_t c0_us, c_t0_ms, slew_end_ms;     /* correction C(t) = c0 + (t - t0) * freq + slew part */
static int32_t freq_ppb, slew_ppb;

int64_t tk_mono_ms(void)
{
    uint32_t n = ms_now();
    if (!mono_init) { mono_init = 1; mono_last = n; mono_acc = n; }
    mono_acc += (uint32_t)(n - mono_last);
    mono_last = n;
    return mono_acc;
}
static void tk_seed(void)                /* first use: the RTC (local time) minus the UTC offset, else 2026-01-01 */
{
    uint32_t e = 0;
    int r;
    if (seeded) return;
    seeded = 1;
    r = m_gps_rtc_read(&e);
    seed_rtc = !r;
    raw_base_us = ((r ? 1767225600ll : (int64_t)e + NTP_UNIX_2000 - (int64_t)m_gps_tz() * 60)) * 1000000 - tk_mono_ms() * 1000;
}
int tk_seeded_from_rtc(void) { tk_seed(); return seed_rtc; }
int64_t tk_raw_us(int64_t mono_ms) { tk_seed(); return raw_base_us + mono_ms * 1000; }
int64_t tk_corr_us(int64_t t)
{
    int64_t el = t - c_t0_ms, c = c0_us + el * freq_ppb / 1000000;
    if (slew_end_ms > c_t0_ms) { int64_t e1 = t < slew_end_ms ? el : slew_end_ms - c_t0_ms; c += e1 * slew_ppb / 1000000; }
    return c;
}
int64_t tk_now_us(void) { int64_t t = tk_mono_ms(); return tk_raw_us(t) + tk_corr_us(t); }
static void tk_rebase(void)
{
    int64_t t = tk_mono_ms();
    c0_us = tk_corr_us(t); c_t0_ms = t;
    if (slew_end_ms <= t) { slew_end_ms = 0; slew_ppb = 0; }
}
void tk_step(int64_t d_us) { tk_rebase(); c0_us += d_us; }
void tk_set_freq(int32_t ppb) { tk_rebase(); freq_ppb = ppb; }
int32_t tk_freq(void) { return freq_ppb; }
void tk_slew(int64_t d_us, int32_t rate_ppb)
{
    int64_t dur, a = d_us < 0 ? -d_us : d_us;
    tk_rebase();
    slew_end_ms = 0; slew_ppb = 0;
    if (!a || rate_ppb <= 0) return;
    dur = a * 1000000 / rate_ppb;                       /* ms needed at that rate */
    if (dur < 1) dur = 1;
    slew_ppb = (int32_t)(d_us * 1000000 / dur);         /* exactly d_us over dur ms */
    slew_end_ms = c_t0_ms + dur;
}
int64_t tk_slew_left_us(void)
{
    int64_t t = tk_mono_ms();
    return slew_end_ms > t ? (slew_end_ms - t) * slew_ppb / 1000000 : 0;
}

/* ================= time source record + RTC ================= */
static struct { uint8_t src, corr_known; int32_t corr_s; int64_t when_ms; uint32_t n[TSRC_N]; char detail[72];
                int64_t at_ms[TSRC_N]; char what[TSRC_N][72]; } tsrc;       /* at_ms / what: the last write of every source */
void m_time_source_note(int src, const char *detail, int corr_known, int32_t corr_s)
{
    if (src <= TSRC_NONE || src >= TSRC_N) return;
    tsrc.src = (uint8_t)src; tsrc.when_ms = tk_mono_ms(); tsrc.corr_known = (uint8_t)corr_known; tsrc.corr_s = corr_s;
    tsrc.n[src]++;
    snprintf_(tsrc.detail, sizeof tsrc.detail, "%s", detail ? detail : "");
    tsrc.at_ms[src] = tsrc.when_ms; memcpy(tsrc.what[src], tsrc.detail, sizeof tsrc.detail);
}
int m_time_last(int src, uint32_t *ago_s, const char **detail)
{
    if (src <= TSRC_NONE || src >= TSRC_N || !tsrc.n[src]) return 0;
    *ago_s = (uint32_t)((tk_mono_ms() - tsrc.at_ms[src]) / 1000); *detail = tsrc.what[src];
    return 1;
}
static const char *const src_nm[] = { "none", "GPS", "NTP", "chrony", "DCF77", "e-CzasPL" };
const char *m_time_source_text(char *b, int cap)
{
    if (tsrc.src == TSRC_NONE) snprintf_(b, cap, "none since start");
    else snprintf_(b, cap, "%s (%s), %u s ago", src_nm[tsrc.src], tsrc.detail, (uint32_t)((tk_mono_ms() - tsrc.when_ms) / 1000));
    return b;
}
int ntp_gps_valid(void) { return gpsd_state == GPSD_RUN && !gps_time_invalid(ms_now()); }
static int64_t gps_now_unix(void) { uint32_t now = ms_now(); return (int64_t)gps.rmc_epoch + NTP_UNIX_2000 + (now - gps.t_rmc_ms + 500u) / 1000u; }

/* RTC := software clock + UTC offset. The second is written when the clock reaches it (up to 1 s of waiting), tag
 * 0xAA in the RTC RAM register 20h: what the stock setter FUN_200e4698 writes for a source other than RMC. */
int ntp_rtc_write(int src, const char *detail, char *text, int cap)
{
    int tz = m_gps_tz(), r, n;
    int64_t sec = tk_now_us() / 1000000 + 1, local;
    uint32_t t0 = ms_now();
    while (tk_now_us() < sec * 1000000 && ms_now() - t0 < 1200u) bg_poll();
    local = sec + (int64_t)tz * 60;
    if (local < NTP_UNIX_2000 || local >= Y2100) { snprintf_(text, cap, "RTC not written: the date is outside what the RTC holds (2000..2099)"); return -1; }
    { uint32_t had = 0, ne = (uint32_t)(local - NTP_UNIX_2000); int hr = m_gps_rtc_read(&had);
      r = m_gps_rtc_write(ne, 0xAA);
      if (r) { snprintf_(text, cap, "RTC error: %s", m_gps_rtc_errtext(r)); return -1; }
      m_time_source_note(src, detail, !hr, (int32_t)(ne - had)); }
    n = snprintf_(text, cap, "RTC set to "); n += ntp_fmt_date(text + n, cap - n, local);
    snprintf_(text + n, cap - n, " (UTC %s%d min) from %s", tz < 0 ? "-" : "+", tz < 0 ? -tz : tz, src == TSRC_CHRONY ? "the disciplined clock" : "NTP");
    return 0;
}

/* ================= server names ================= */
int ntp_server_parse(const char *s, struct ntp_server *o)
{
    int n = 0;
    uint32_t port = NTP_PORT;
    for (; s[n] && s[n] != ':'; n++) {
        char c = s[n];
        if (n >= (int)sizeof o->name - 1 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return -1;
    }
    if (!n) return -1;
    if (s[n] == ':') {
        const char *p = s + n + 1;
        if (!*p) return -1;
        for (port = 0; *p; p++) { if (*p < '0' || *p > '9') return -1; port = port * 10 + (uint32_t)(*p - '0'); if (port > 65535) return -1; }
        if (!port) return -1;
    }
    memcpy(o->name, s, (size_t)n); o->name[n] = 0; o->port = (uint16_t)port;
    return 0;
}
static int srv_text(const struct ntp_server *sv, char *b, int cap)
{
    return sv->port == NTP_PORT ? snprintf_(b, cap, "%s", sv->name) : snprintf_(b, cap, "%s:%u", sv->name, sv->port);
}
static const char *store_note = "";
void ntp_servers_store(void)
{
    char v[NTP_MAX_SERVERS * 72];
    int n = 0, r;
    for (int i = 0; i < ntp_n_srv; i++) { if (i) v[n++] = ','; n += srv_text(&ntp_srv[i], v + n, (int)sizeof v - n); }
    v[n] = 0;
    r = wlan_profile_put("ntp_server", v);
    store_note = r == 0 ? "stored in \\OPEN705\\WLAN.TXT" : r == 1 ? "not stored: no card" : r == 4 ? "not stored: \\OPEN705\\WLAN.TXT would exceed 1023 bytes" : "not stored: the card cannot be written now";
}
static void servers_from(const char *v)                 /* "a,b:port,c" */
{
    char one[72];
    int n = 0;
    while (*v && n < NTP_MAX_SERVERS) {
        int l = 0;
        while (*v == ',' || *v == ' ') v++;
        while (*v && *v != ',' && *v != ' ' && l < (int)sizeof one - 1) one[l++] = *v++;
        one[l] = 0;
        while (*v && *v != ',' && *v != ' ') v++;
        if (l && !ntp_server_parse(one, &ntp_srv[n])) n++;
    }
    if (n) ntp_n_srv = n;
}

static int dns_err;
int ntp_resolve(const struct ntp_server *sv, uint32_t *ip)
{
    uint32_t a = 0;
    int lit = wlan_parse_ip(sv->name, &a), r;
    if (!wlan_active()) return NTP_E_OFF;
    if (!wl.ip_ok) return NTP_E_NOLINK;
    if (wl.role == WL_ROLE_AP) {                        /* our own network: no upstream, no name service */
        if (!lit || !wl.mask || ((a ^ wl.ip) & wl.mask)) return NTP_E_AP;
        if (a == wl.ip) return NTP_E_SELF;
        *ip = a;
        return 0;
    }
    if (lit) { *ip = a; return 0; }
    r = wlan_dns(sv->name, ip, 5000);
    if (r == WL_E_ABORT) return r;
    if (r < 0) { dns_err = r; return NTP_E_DNS; }
    return 0;
}

/* ================= one request / answer ================= */
static uint32_t nz[2];
static void nonce(uint8_t x[8])          /* a number for this one request; no random source in the image (M_NTP.md) */
{
    nz[0] = nz[0] * 1664525u + 1013904223u + ccnt_read();
    nz[1] ^= nz[0] ^ (ms_now() * 2654435761u) ^ ((uint32_t)wl.mac[5] << 24 | (uint32_t)wl.mac[4] << 16 | (uint32_t)wl.mac[3] << 8 | wl.n_msg);
    nz[1] ^= nz[1] << 13; nz[1] ^= nz[1] >> 17; nz[1] ^= nz[1] << 5;
    nz[0] ^= nz[1] >> 7;
    if (!nz[0] && !nz[1]) nz[0] = 0x705;
    memcpy(x, nz, 8);
}
int ntp_exchange(uint32_t ip, uint16_t port, uint32_t timeout_ms, struct ntp_sample *o)
{
    static uint8_t rb[128];
    uint8_t pkt[48], x[8];
    uint32_t fip = 0, t0;
    uint16_t fport = 0;
    int64_t t1m, t4m;
    int sd, r, e = NTP_E_TIMEOUT;
    memset(o, 0, sizeof *o);
    o->ip = ip; o->port = port;
    if ((sd = wsock_open(WL_UDP)) < 0) return sd;
    nonce(x);
    ntp_request(pkt, x);
    t1m = tk_mono_ms(); t0 = ms_now();
    if ((r = wsock_sendto(sd, pkt, 48, ip, port)) < 0) { wsock_close(sd); return r; }
    for (;;) {
        uint32_t el = ms_now() - t0;
        if (el >= timeout_ms) break;
        r = wsock_recvfrom(sd, rb, sizeof rb, &fip, &fport, timeout_ms - el);
        t4m = tk_mono_ms();
        if (r == WL_E_AGAIN) break;
        if (r < 0) { e = r; break; }
        if (fip != ip || fport != port) r = NTP_E_SOURCE;
        else r = ntp_check(rb, r, x, &o->r);
        if (NTP_IGNORED(r)) { o->ignored++; o->last_ignored = r; continue; }    /* not the answer: keep waiting */
        if (r) { e = r; break; }
        ntp_offset_delay(tk_raw_us(t1m) + tk_corr_us(t1m), o->r.rx_us, o->r.tx_us, tk_raw_us(t4m) + tk_corr_us(t4m), &o->offset_us, &o->delay_us);
        o->t4_mono_ms = t4m;
        o->raw_off_us = o->offset_us + tk_corr_us(t4m);
        e = 0;
        break;
    }
    wsock_close(sd);
    return e;
}

static const char *ignored_why(int e)
{
    return e == NTP_E_SHORT ? "too short" : e == NTP_E_MODE ? "not a server answer (mode)" : e == NTP_E_VERSION ? "version 0"
         : e == NTP_E_ORIGIN ? "wrong origin timestamp" : e == NTP_E_ZERO ? "transmit timestamp zero" : "wrong source address";
}
const char *ntp_errtext(int e, const struct ntp_server *sv, uint32_t ip, const struct ntp_sample *sm, char *b, int cap)
{
    char kiss[5];
    int n;
    switch (e) {
    case NTP_E_OFF:    snprintf_(b, cap, "the WLAN driver is off (wlan on, then wlan connect or wlan mode)"); break;
    case NTP_E_NOLINK: snprintf_(b, cap, "no WLAN link with an address (wlan connect first)"); break;
    case NTP_E_AP:     snprintf_(b, cap, "access point mode has no upstream network: the server must be an address inside " IPF " mask " IPF " (ntp server <ip>), not '%s'",
                                 IPA(wl.ip & wl.mask), IPA(wl.mask), sv->name); break;
    case NTP_E_SELF:   snprintf_(b, cap, "%s is the radio's own address", sv->name); break;
    case NTP_E_DNS:    snprintf_(b, cap, "name lookup of %s failed: %s (%d)", sv->name, wlan_errstr(dns_err), dns_err); break;
    case NTP_E_TIMEOUT:
        n = snprintf_(b, cap, "no answer from " IPF ":%u", IPA(ip), sv->port);
        if (sm && sm->ignored) snprintf_(b + n, cap - n, " (%u answer%s ignored: %s)", sm->ignored, sm->ignored == 1 ? "" : "s", ignored_why(sm->last_ignored));
        break;
    case NTP_E_KOD:
        for (int i = 0; i < 4; i++) kiss[i] = sm && sm->r.refid[i] >= 0x20 && sm->r.refid[i] < 0x7F ? (char)sm->r.refid[i] : 0;
        kiss[4] = 0;
        if (kiss[0]) snprintf_(b, cap, "kiss-o'-death %s from " IPF " (stratum 0): the server refuses, no retry", kiss, IPA(ip));
        else snprintf_(b, cap, "kiss-o'-death from " IPF " (stratum 0, no code): the server refuses, no retry", IPA(ip));
        break;
    case NTP_E_UNSYNC:  snprintf_(b, cap, "server " IPF " is not synchronised (leap indicator 3)", IPA(ip)); break;
    case NTP_E_STRATUM: snprintf_(b, cap, "stratum %u from " IPF ": not a usable server", sm ? sm->r.stratum : 0, IPA(ip)); break;
    case NTP_E_DATE:    n = snprintf_(b, cap, "the server's date "); n += ntp_fmt_date(b + n, cap - n, sm ? sm->r.tx_us / 1000000 : 0);
                        snprintf_(b + n, cap - n, " is outside 2024..2099: not used"); break;
    case NTP_E_MODEBUSY: snprintf_(b, cap, "the chrony-style mode owns the clock (time sources, time makestep; `time source ntp` to go back)"); break;
    case WL_E_ABORT:    snprintf_(b, cap, "aborted"); break;
    default:            snprintf_(b, cap, "WLAN socket: %s (%d)", wlan_errstr(e), e); break;
    }
    return b;
}

/* ================= SNTP client ================= */
static struct { uint8_t have, ok, rtc; int64_t when_ms; char text[230]; } last;    /* rtc: 0 query only, 1 set, 2 left to GPS, 3 RTC error */
static struct { uint8_t was_link, stopped; uint16_t every_min; uint32_t n_q, fails; int64_t due_ms, last_q_ms; char why[40]; } au = { .every_min = 60 };

/* ================= the selector: who sets the RTC by itself ================= */
static int auto_on(void) { return !au.stopped && (time_sel == TSEL_NTP || (time_sel == TSEL_AUTO && !time_net_chrony)); }
void m_time_select(int sel, int net_chrony)
{
    int was = time_chrony_on();
    if (net_chrony >= 0) time_net_chrony = (uint8_t)net_chrony;
    if (sel == TSEL_NTP) time_net_chrony = 0;
    if (sel == TSEL_CHRONY) time_net_chrony = 1;
    time_sel = (uint8_t)sel;
    gps_rtc_auto = sel == TSEL_GPS || (sel == TSEL_AUTO && !time_net_chrony);      /* the GPS module's own once-a-minute writer */
    au.stopped = 0; au.fails = 0; au.was_link = 0; au.why[0] = 0;
    au.due_ms = tk_mono_ms() + AUTO_FIRST_MS;
    if (time_chrony_on() && !was) chr_start();
    if (!time_chrony_on() && was) chr_stop();
    m_time_lf_selected();
}
void m_time_alias(int who, int on)       /* the older per-module switches, kept: they move the one selector */
{
    if (who == TSRC_GPS) {
        if (on) m_time_select(TSEL_GPS, -1);
        else if (time_sel == TSEL_GPS) m_time_select(TSEL_OFF, -1);
        else if (time_sel == TSEL_AUTO) m_time_select(time_net_chrony ? TSEL_CHRONY : TSEL_NTP, -1);
    } else {
        if (on) m_time_select(TSEL_NTP, -1);
        else if (time_sel == TSEL_NTP) m_time_select(TSEL_OFF, -1);
        else if (time_sel == TSEL_AUTO && !time_net_chrony) m_time_select(TSEL_GPS, -1);
        else au.stopped = 0;
    }
}
static const char *sel_word(void)
{
    return time_sel == TSEL_GPS ? "gps" : time_sel == TSEL_NTP ? "ntp" : time_sel == TSEL_CHRONY ? "chrony" : time_sel == TSEL_AUTO ? (time_net_chrony ? "auto chrony" : "auto") :
           time_sel == TSEL_DCF77 ? "dcf77" : time_sel == TSEL_ECZAS ? "eczas" : "off";
}
const char *m_time_sel_text(char *b, int cap)
{
    static const char *const what[] = {
        "nothing sets the RTC by itself (typed commands only)", "only the GPS module sets the RTC", "only the NTP client sets the RTC",
        "only the chrony-style client sets the RTC (network servers, GPS as one more reference)" };
    int n;
    if (time_sel == TSEL_AUTO) n = snprintf_(b, cap, "time source %s (GPS while its time is valid, otherwise %s)", sel_word(),
                                             time_net_chrony ? "the network servers; one writer: the chrony-style client" : "the NTP client");
    else if (time_sel == TSEL_DCF77 || time_sel == TSEL_ECZAS)
        n = snprintf_(b, cap, "time source %s (only the long-wave time signal %s sets the RTC: a run of the receiver when it is idle)", sel_word(),
                      time_sel == TSEL_DCF77 ? "DCF77" : "e-CzasPL");
    else n = snprintf_(b, cap, "time source %s (%s)", sel_word(), what[time_sel]);
    if (n < cap) m_time_lf_sel_text(b + n, cap - n);
    return b;
}
const char *m_time_store(void)
{
    int r = wlan_profile_put("time_source", time_sel == TSEL_AUTO && time_net_chrony ? "auto-chrony" : sel_word());
    return r == 0 ? "stored in \\OPEN705\\WLAN.TXT" : r == 1 ? "not stored: no card" : r == 4 ? "not stored: \\OPEN705\\WLAN.TXT would exceed 1023 bytes" : "not stored: the card cannot be written now";
}
/* who would write at this moment: 0 nobody, else TSRC_* */
static int writer_now(void)
{
    int gv = ntp_gps_valid(), link = wl.up && wl.ip_ok, lf = m_time_lf_src();
    switch (time_sel) {
    case TSEL_GPS:    return gv ? TSRC_GPS : 0;
    case TSEL_NTP:    return link && !au.stopped ? TSRC_NTP : 0;
    case TSEL_CHRONY: return TSRC_CHRONY;
    case TSEL_AUTO:   return time_net_chrony ? TSRC_CHRONY : gv ? TSRC_GPS : link && !au.stopped ? TSRC_NTP : lf == 1 ? TSRC_DCF77 : lf == 2 ? TSRC_ECZAS : 0;
    case TSEL_DCF77:  return TSRC_DCF77;
    case TSEL_ECZAS:  return TSRC_ECZAS;
    }
    return 0;
}
int m_time_writer_now(void) { return writer_now(); }
void m_time_status(void)
{
    char a[150], b[24], c[24];
    uint32_t e = 0;
    int tz = m_gps_tz(), r, w = writer_now();
    dprintf("time: %s", m_time_sel_text(a, sizeof a));
    if (w) dprintf("time: active now: %s%s", src_nm[w], w == TSRC_CHRONY ? (ntp_gps_valid() ? " (GPS time valid: preferred reference)" : " (GPS time not valid: network servers / hold-over)") :
                   w >= TSRC_DCF77 ? (time_sel == TSEL_AUTO ? " (long-wave fallback: GPS time not valid, no WLAN link; on demand, see its line below)" : " (on demand, see its line below)") : "");
    else dprintf("time: active now: none (%s); the RTC keeps the time", time_sel == TSEL_OFF ? "source off" : time_sel == TSEL_GPS ? "GPS time not valid" :
                 au.stopped ? au.why : time_sel == TSEL_NTP ? "no WLAN link" : "GPS time not valid, no WLAN link");
    if (tsrc.src == TSRC_NONE) dprintf("time: RTC last set by: nobody since start");
    else if (tsrc.corr_known) dprintf("time: RTC last set by %s (%s) %u s ago, offset at that moment %s%d s (new - old RTC)", src_nm[tsrc.src], tsrc.detail,
                 (uint32_t)((tk_mono_ms() - tsrc.when_ms) / 1000), tsrc.corr_s < 0 ? "-" : "+", tsrc.corr_s < 0 ? -tsrc.corr_s : tsrc.corr_s);
    else dprintf("time: RTC last set by %s (%s) %u s ago, offset at that moment unknown (the RTC held no valid time)", src_nm[tsrc.src], tsrc.detail,
                 (uint32_t)((tk_mono_ms() - tsrc.when_ms) / 1000));
    dprintf("time: RTC written %u times by GPS, %u by NTP, %u by chrony, %u by DCF77, %u by e-CzasPL", tsrc.n[TSRC_GPS], tsrc.n[TSRC_NTP], tsrc.n[TSRC_CHRONY],
            tsrc.n[TSRC_DCF77], tsrc.n[TSRC_ECZAS]);
    /* every source with its last result */
    {
        char l[230]; const char *why = gpsd_state == GPSD_RUN ? gps_time_invalid(ms_now()) : "receiver off"; uint32_t ago; const char *det; int n;
        n = snprintf_(l, sizeof l, "%s", why ? "time not valid: " : "time valid"); if (why) n += snprintf_(l + n, sizeof l - n, "%s", why);
        if (m_time_last(TSRC_GPS, &ago, &det)) snprintf_(l + n, sizeof l - n, "; last: RTC set %u s ago (%s)", ago, det); else snprintf_(l + n, sizeof l - n, "; last: none");
        dprintf("time: source GPS: %s", l);
        n = snprintf_(l, sizeof l, "%s", !(wl.up && wl.ip_ok) ? "no WLAN link" : "WLAN link up");
        if (last.have) n += snprintf_(l + n, sizeof l - n, "; last: %s %u s ago", last.ok ? (last.rtc == 1 ? "RTC set" : last.rtc == 2 ? "ok, RTC left to GPS" : last.rtc == 3 ? "ok, RTC error" : "query ok") : "FAILED",
                                      (uint32_t)((tk_mono_ms() - last.when_ms) / 1000));
        else n += snprintf_(l + n, sizeof l - n, "; last: none");
        if (m_time_last(TSRC_NTP, &ago, &det)) snprintf_(l + n, sizeof l - n, "; RTC set %u s ago (%s)", ago, det);
        dprintf("time: source NTP: %s", l);
        n = snprintf_(l, sizeof l, "%s", chr_state_text());
        if (m_time_last(TSRC_CHRONY, &ago, &det)) snprintf_(l + n, sizeof l - n, "; last: RTC set %u s ago (%s)", ago, det); else snprintf_(l + n, sizeof l - n, "; last: none");
        dprintf("time: source chrony: %s", l);
        m_time_lf_status(1, l, sizeof l); dprintf("time: source DCF77: %s", l);
        m_time_lf_status(2, l, sizeof l); dprintf("time: source e-CzasPL: %s", l);
    }
    r = m_gps_rtc_read(&e);
    if (r) snprintf_(c, sizeof c, "%s", m_gps_rtc_errtext(r)); else ntp_fmt_date(c, sizeof c, (int64_t)e + NTP_UNIX_2000);
    ntp_fmt_date(b, sizeof b, tk_now_us() / 1000000);
    dprintf("time: rtc %s (UTC %s%d min), clock %s UTC", c, tz < 0 ? "-" : "+", tz < 0 ? -tz : tz, b);
}

/* up to `attempts` requests to the first server; 0 = sm filled. text = what happened (one line) */
static int sntp_query(int attempts, struct ntp_sample *sm, char *text, int cap)
{
    const struct ntp_server *sv = &ntp_srv[0];
    uint32_t ip = 0;
    char a[24];
    int e, i, n;
    if ((e = ntp_resolve(sv, &ip)) != 0) { ntp_errtext(e, sv, ip, 0, text, cap); return e; }
    for (i = 1; i <= attempts; i++) {
        e = ntp_exchange(ip, sv->port, QUERY_TIMEOUT_MS, sm);
        if (e != NTP_E_TIMEOUT) break;
    }
    if (!e && (sm->r.tx_us < Y2024 * 1000000 || sm->r.tx_us >= Y2100 * 1000000)) e = NTP_E_DATE;
    if (e) {
        n = (int)strlen(ntp_errtext(e, sv, ip, sm, text, cap));
        if (e == NTP_E_TIMEOUT && attempts > 1) snprintf_(text + n, cap - n, "; %d attempts, %u s each", attempts, QUERY_TIMEOUT_MS / 1000u);
        return e;
    }
    ntp_fmt_s(a, sizeof a, sm->offset_us);
    n = wlan_parse_ip(sv->name, &ip) ? 0 : snprintf_(text, cap, "%s ", sv->name);
    snprintf_(text + n, cap - n, IPF ":%u stratum %u, offset %s, delay %u ms, attempt %d", IPA(sm->ip), sm->port, sm->r.stratum, a,
              (uint32_t)((sm->delay_us + 500) / 1000), i);
    return 0;
}
static void last_set(int ok, int rtc, const char *text, const char *more)
{
    last.have = 1; last.ok = (uint8_t)ok; last.rtc = (uint8_t)rtc; last.when_ms = tk_mono_ms();
    snprintf_(last.text, sizeof last.text, "%s%s%s", text, more && *more ? "; " : "", more ? more : "");
}
static void cmd_query(int write)
{
    static struct ntp_sample sm;
    char text[200], rt[110], det[72];
    int e;
    if (write && time_chrony_on()) { dprintf("ntp: FAILED: %s", ntp_errtext(NTP_E_MODEBUSY, &ntp_srv[0], 0, 0, text, sizeof text)); return; }
    e = sntp_query(QUERY_ATTEMPTS, &sm, text, sizeof text);
    if (e) { dprintf("ntp: FAILED: %s", text); last_set(0, 0, text, ""); return; }
    dprintf("ntp: %s", text);
    if (!write) { dprintf("ntp: RTC not written (query only; ntp sync sets it)"); last_set(1, 0, text, "RTC not written (query)"); return; }
    tk_step(sm.offset_us);
    { char o[24]; ntp_fmt_s(o, sizeof o, sm.offset_us); snprintf_(det, sizeof det, IPF " stratum %u, measured %s", IPA(sm.ip), sm.r.stratum, o); }
    e = ntp_rtc_write(TSRC_NTP, det, rt, sizeof rt);
    dprintf("ntp: %s", rt);
    last_set(1, e ? 3 : 1, text, rt);
    if (ntp_gps_valid()) {
        int32_t d = (int32_t)(tk_now_us() / 1000000 - gps_now_unix());
        dprintf("ntp: note: GPS time is valid too and NTP is %d s ahead of it; with `time source gps` or `auto` GPS keeps the RTC", d);
    }
}

/* automatic queries, from the main loop: one attempt per query */
static void auto_step(void)
{
    static struct ntp_sample sm;
    char text[200], rt[110], det[72];
    int64_t now = tk_mono_ms();
    int e, link = wl.up && wl.ip_ok;
    if (!auto_on()) return;
    if (!link) { au.was_link = 0; return; }
    if (!au.was_link) { au.was_link = 1; if (au.due_ms < now + AUTO_FIRST_MS || au.fails) au.due_ms = now + AUTO_FIRST_MS; }
    if (now < au.due_ms || (au.n_q && now - au.last_q_ms < AUTO_MIN_GAP_MS)) return;
    wlan_toplevel();
    au.n_q++; au.last_q_ms = now;
    e = sntp_query(1, &sm, text, sizeof text);
    now = tk_mono_ms();
    if (e == NTP_E_KOD && !memcmp(sm.r.refid, "RATE", 4)) {           /* asked to slow down: twice the interval from now on */
        au.every_min = au.every_min >= 720 ? 1440 : (uint16_t)(au.every_min * 2);
        au.fails = 0; au.due_ms = now + (int64_t)au.every_min * 60000;
        last_set(0, 0, text, "interval doubled");
    } else if (e == NTP_E_KOD) {                                      /* DENY, RSTR, ...: this server does not want us */
        au.stopped = 1;
        snprintf_(au.why, sizeof au.why, "stopped by kiss-o'-death %c%c%c%c", sm.r.refid[0] >= 0x20 ? sm.r.refid[0] : '?', sm.r.refid[1] >= 0x20 ? sm.r.refid[1] : '?',
                  sm.r.refid[2] >= 0x20 ? sm.r.refid[2] : '?', sm.r.refid[3] >= 0x20 ? sm.r.refid[3] : '?');
        last_set(0, 0, text, "automatic queries stopped");
    } else if (e) {                                                   /* 1, 2, 4 ... 64 minutes */
        au.fails++;
        au.due_ms = now + (60000ll << (au.fails > 7 ? 6 : au.fails - 1));
        last_set(0, 0, text, "");
    } else {
        au.fails = 0; au.due_ms = au.last_q_ms + (int64_t)au.every_min * 60000;
        tk_step(sm.offset_us);
        if (time_sel == TSEL_AUTO && ntp_gps_valid()) last_set(1, 2, text, "RTC left to GPS (time source auto: its time is valid)");
        else {
            { char o[24]; ntp_fmt_s(o, sizeof o, sm.offset_us); snprintf_(det, sizeof det, IPF " stratum %u, measured %s", IPA(sm.ip), sm.r.stratum, o); }
            e = ntp_rtc_write(TSRC_NTP, det, rt, sizeof rt);
            last_set(1, e ? 3 : 1, text, rt);
        }
    }
    log_printf("ntp: auto: %s%s", last.ok ? "" : "FAILED: ", last.text);
}

/* ---- settings from \OPEN705\WLAN.TXT: time_source=, ntp_server= ---- */
static uint8_t cfg_done, cfg_tries;
static void cfg_load(int force)
{
    char v[NTP_MAX_SERVERS * 72];
    int r;
    if (cfg_done) return;
    if (!force && (!sd_mounted || cfg_tries >= 5)) return;          /* at start only a card that is mounted already; else at the first command */
    cfg_tries++;
    r = wlan_profile_get("ntp_server", v, sizeof v);
    if (r == 3 && !force) return;                                   /* switched rails on: later */
    cfg_done = 1;
    if (r == 0) servers_from(v);
    if (wlan_profile_get("time_lf", v, sizeof v) == 0) m_time_lf_cfg(v);
    if (wlan_profile_get("time_source", v, sizeof v) == 0) {
        int sel = streq(v, "gps") ? TSEL_GPS : streq(v, "ntp") ? TSEL_NTP : streq(v, "chrony") ? TSEL_CHRONY : streq(v, "auto") || streq(v, "auto-chrony") ? TSEL_AUTO : streq(v, "off") ? TSEL_OFF :
                  streq(v, "dcf77") ? TSEL_DCF77 : streq(v, "eczas") ? TSEL_ECZAS : -1;
        if (sel >= 0) { m_time_select(sel, streq(v, "auto-chrony") ? 1 : streq(v, "auto") ? 0 : -1); log_printf("time: %s (from the profile file)", m_time_sel_text(v, sizeof v)); }
    }
}

void m_ntp_settings(void) { cfg_load(1); }
static uint8_t in_poll;
void m_ntp_poll(void)
{
    if (in_poll) return;
    in_poll = 1;
    cfg_load(0);
    if (time_chrony_on()) chr_poll(); else auto_step();
    m_time_lf_poll();
    in_poll = 0;
}

/* ================= console ================= */
static char *tok(char **p)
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
static void usage(void)
{
    dprintf("usage: ntp status | ntp server <name|ip>[:port] | ntp offset <minutes the RTC is ahead of UTC>");
    dprintf("       ntp sync             one query (3 attempts, 2 s each): offset / delay / stratum, sets the clock and the RTC");
    dprintf("       ntp query            the same without touching the clock or the RTC");
    dprintf("       ntp auto on [<1..1440 min>] | ntp auto off     periodic while the WLAN link is up (default 60 min; failure: 1, 2, 4 .. 64 min)");
    dprintf("       who sets the RTC by itself: time source gps|ntp|chrony|auto (type time). Access point mode: server = an address in the AP's subnet");
}
static void status(void)
{
    char a[110], b[24], c[24];
    uint32_t e = 0;
    int tz = m_gps_tz(), r;
    int64_t now = tk_mono_ms();
    srv_text(&ntp_srv[0], a, sizeof a);
    dprintf("ntp: source %s, server %s port %u%s", sel_word(),
            ntp_srv[0].name, ntp_srv[0].port, ntp_n_srv > 1 ? " (+ more for the chrony-style client: time server list)" : "");
    if (!wlan_active()) dprintf("ntp: wlan off");
    else if (wl.role == WL_ROLE_AP) dprintf("ntp: wlan access point " IPF " mask " IPF ": no upstream network, the server must be an address inside it", IPA(wl.ip), IPA(wl.mask));
    else if (wl.ip_ok) dprintf("ntp: wlan station, ip " IPF " dns " IPF, IPA(wl.ip), IPA(wl.dns));
    else dprintf("ntp: wlan on, no link");
    if (!last.have) dprintf("ntp: last: none");
    else dprintf("ntp: last: %s %u s ago: %s", last.ok ? (last.rtc == 0 ? "query ok" : "sync ok") : "FAILED", (uint32_t)((now - last.when_ms) / 1000), last.text);
    if (time_chrony_on()) dprintf("ntp: auto: not used, the chrony-style client runs (time sources / time tracking)");
    else if (!auto_on()) dprintf("ntp: auto off%s%s%s", au.stopped ? " (" : "", au.stopped ? au.why : "", au.stopped ? ")" : "");
    else if (!(wl.up && wl.ip_ok)) dprintf("ntp: auto on, every %u min, waiting for the WLAN link, %u queries, %u failed in a row", au.every_min, au.n_q, au.fails);
    else dprintf("ntp: auto on, every %u min, next query in %u s, %u queries, %u failed in a row", au.every_min, au.due_ms > now ? (uint32_t)((au.due_ms - now) / 1000) : 0, au.n_q, au.fails);
    dprintf("ntp: time source: %s; rule: typed commands always write; by itself only what `time source` selects", m_time_source_text(a, sizeof a));
    ntp_fmt_date(b, sizeof b, tk_now_us() / 1000000);
    r = m_gps_rtc_read(&e);
    if (r) snprintf_(c, sizeof c, "%s", m_gps_rtc_errtext(r)); else ntp_fmt_date(c, sizeof c, (int64_t)e + NTP_UNIX_2000);
    dprintf("ntp: clock %s UTC%s, rtc %s (UTC %s%d min)", b, last.have && last.ok && last.rtc ? "" : tk_seeded_from_rtc() ? " (from the RTC, not synchronised here)" : " (not set)", c,
            tz < 0 ? "-" : "+", tz < 0 ? -tz : tz);
}

void m_ntp_cmd(char *arg)
{
    char *sub = tok(&arg), *x, tx[150];
    uint32_t v;
    abort_clear();
    wlan_toplevel();
    in_poll = 0;
    cfg_load(1);
    if (!sub) { usage(); return; }
    if (streq(sub, "status")) status();
    else if (streq(sub, "server")) {
        struct ntp_server sv;
        if (!(x = tok(&arg)) || tok(&arg) || ntp_server_parse(x, &sv)) { dprintf("ntp: usage: ntp server <name|ip>[:port]   (letters, digits, '.', '-'; now %s port %u)", ntp_srv[0].name, ntp_srv[0].port); return; }
        ntp_srv[0] = sv;
        ntp_servers_store();
        if (time_chrony_on()) chr_start();
        dprintf("ntp: server %s port %u (%s)", sv.name, sv.port, store_note);
    }
    else if (streq(sub, "sync")) cmd_query(1);
    else if (streq(sub, "query")) cmd_query(0);
    else if (streq(sub, "auto")) {
        x = tok(&arg);
        if (x && streq(x, "off")) { m_time_alias(TSRC_NTP, 0); dprintf("ntp: auto off; %s", m_time_sel_text(tx, sizeof tx)); }
        else if (x && streq(x, "on")) {
            char *m = tok(&arg);
            v = au.every_min;
            if (m && (!num(m, 1440, &v) || v < 1)) { dprintf("ntp: usage: ntp auto on [<1..1440 minutes>] (range)"); return; }
            au.every_min = (uint16_t)v;
            m_time_alias(TSRC_NTP, 1);
            dprintf("ntp: auto on, every %u min while the WLAN link is up (first query %u s after the link, never two within %u s; failure: 1, 2, 4 .. 64 min); %s", v,
                    AUTO_FIRST_MS / 1000u, AUTO_MIN_GAP_MS / 1000u, m_time_sel_text(tx, sizeof tx));
        } else usage();
    }
    else if (streq(sub, "offset")) {
        int neg;
        x = tok(&arg);
        if (!x) { int tz = m_gps_tz(); dprintf("ntp: RTC = UTC %s%d min (one setting with `gps tz`)", tz < 0 ? "-" : "+", tz < 0 ? -tz : tz); return; }
        neg = x[0] == '-';
        if (!num(x + (neg || x[0] == '+'), 840, &v)) { dprintf("ntp: usage: ntp offset <-840..840 minutes the RTC is ahead of UTC> (range)"); return; }
        m_gps_tz_set(neg ? -(int)v : (int)v);
        dprintf("ntp: RTC = UTC %s%u min (one setting with `gps tz`; RAM only)", neg ? "-" : "+", v);
    }
    else usage();
    abort_clear();
}

/* ================= firmware tests, group m_ntp ================= */
int t_ntpself(struct tctx *c)
{
    char m[96];
    return ntp_selftest(m, sizeof m) ? t_fail(c, "%s", m) : t_pass(c, "%s", m);
}
int t_ntpsync(struct tctx *c)            /* TF_NOAUTO: one query to the configured server, nothing written */
{
    static struct ntp_sample sm;
    char text[200];
    int e;
    wlan_toplevel();
    cfg_load(1);
    if (!wlan_active() || !wl.ip_ok) return t_skip(c, "no WLAN link (wlan on, wlan connect), server %s", ntp_srv[0].name);
    e = sntp_query(QUERY_ATTEMPTS, &sm, text, sizeof text);
    if (e == NTP_E_AP) return t_skip(c, "access point mode: no server inside the AP's subnet configured");
    return e ? t_fail(c, "%s", text) : t_pass(c, "%s", text);
}
