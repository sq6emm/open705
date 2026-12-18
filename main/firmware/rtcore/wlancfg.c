/* open705 product firmware - the WLAN settings (M4 WP-C, docs/M4_PLAN.md, docs/API.md 16). Owner decision D1: every setting lives
 * in the MENU, i.e. in the settings store (EEPROM block S, eepcfg.c) - there is no file on the card (\OPEN705\WLAN.TXT is gone).
 *
 *   wlan=0|1|2        MENU > WLAN > Mode: 0 (default) off = the module is never powered, 1 station (the value of 20261216v03 and
 *                     before: stored settings keep working), 2 access point (20261216v04)
 *   station (the network the radio joins):
 *   wlanssid=<text>   1..32 printable ASCII
 *   wlanpass=<text>   1..63 printable ASCII; kept in the store (a re-join after a loss needs it). NEVER logged or printed:
 *                     SETTINGS_GET answers "wlanpass=***" (or "wlanpass=" when none), the console shows "***"
 *   wlansec=open|wep|wpa2              default wpa2
 *   access point (20261216v04; the radio's own network - separate keys, so switching the mode loses nothing):
 *   wlanapssid=<text> 1..32 printable ASCII, default "IC-705"
 *   wlanappass=<text> 8..63 printable ASCII (WPA2), or empty = none; NEVER logged or printed ("wlanappass=***")
 *   wlanapsec=open|wpa2                default wpa2 (the CC3120's access point has no WPA3); wpa2 without a password = not usable
 *   wlanapch=<n>      channel 1..13, default 6
 *   both:
 *   wlanport=<n>      1..65535, default 50705
 *   wlanctrl=0|1      accepted, IGNORED since 2026-12-18 (owner: TCP control always on; the TCP session may always take the lease)
 *   wlanptt=0|1       1: CI-V 1C 00 01 may key the transmitter; default 0
 *   not stored:
 *   wlanstat          read only: the live state for MENU > WLAN > Status ("joined X, IP ...", "AP X, IP 192.168.59.1", "off", ...)
 *   wlanscan          PUT wlanscan=1 starts a network scan (station mode only, else ESTATE); GET: "busy", the count, "" (none
 *                     yet) or why not; wlanscan0..wlanscan11 = "rssi,open|wep|wpa2,ssid", strongest first, one entry per SSID
 * A SETTINGS_PUT of one of them is checked here (a bad value: ERANGE, nothing stored), stored by eepcfg_put, then loaded again
 * and applied at once by wlansvc_apply (off / join again / role change / listen on the new port / the new session policy). */
#include "rt.h"
#include "wlan.h"

struct wlan_cfg wlan_cfg;

static void wipe(void *p, int n) { volatile uint8_t *v = p; while (n-- > 0) *v++ = 0; }
static int keyis(const char *kv, const char *k, const char **v)
{
    int i = 0;
    while (k[i] && kv[i] == k[i]) i++;
    if (k[i] || kv[i] != '=') return 0;
    *v = kv + i + 1;
    return 1;
}
static int printable(const char *v, int lo, int hi)
{
    int n = 0;
    for (; v[n]; n++) if (v[n] < 0x20 || v[n] > 0x7E) return 0;
    return n >= lo && n <= hi;
}
static int bit(const char *v) { return (v[0] == '0' || v[0] == '1') && !v[1]; }
static int num_of(const char *v, int lo, int hi)
{
    uint32_t x = 0; int d = 0;
    for (; *v >= '0' && *v <= '9'; v++) { x = x * 10u + (uint32_t)(*v - '0'); if (++d > 5) return -1; }
    return !d || *v || (int)x < lo || (int)x > hi ? -1 : (int)x;
}
static int port_of(const char *v) { return num_of(v, 1, 65535); }
static int sec_of(const char *v) { return streq(v, "open") ? 0 : streq(v, "wep") ? 1 : streq(v, "wpa2") || streq(v, "wpa") ? 2 : -1; }
static int apsec_of(const char *v) { return streq(v, "open") ? 0 : streq(v, "wpa2") ? 2 : -1; }
static int scan_key(const char *kv) { return kv[0] == 'w' && kv[1] == 'l' && kv[2] == 'a' && kv[3] == 'n' && kv[4] == 's' && kv[5] == 'c' && kv[6] == 'a' && kv[7] == 'n'; }

int wlancfg_check(const char *kv)
{
    const char *v;
    if (kv[0] != 'w' || kv[1] != 'l' || kv[2] != 'a' || kv[3] != 'n') return 0;
    if (keyis(kv, "wlan", &v)) return (v[0] >= '0' && v[0] <= '2' && !v[1]) ? 1 : -O705_ERANGE;
    if (keyis(kv, "wlanctrl", &v) || keyis(kv, "wlanptt", &v)) return bit(v) ? 1 : -O705_ERANGE;
    if (keyis(kv, "wlanssid", &v) || keyis(kv, "wlanapssid", &v)) return printable(v, 0, WLAN_SSID_MAX) ? 1 : -O705_ERANGE;
    if (keyis(kv, "wlanpass", &v)) return printable(v, 0, WLAN_PASS_MAX) ? 1 : -O705_ERANGE;
    if (keyis(kv, "wlanappass", &v)) return !v[0] || printable(v, 8, WLAN_PASS_MAX) ? 1 : -O705_ERANGE;     /* WPA2: 8..63 */
    if (keyis(kv, "wlansec", &v)) return sec_of(v) >= 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "wlanapsec", &v)) return apsec_of(v) >= 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "wlanapch", &v)) return num_of(v, 1, 13) > 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "wlanport", &v)) return port_of(v) > 0 ? 1 : -O705_ERANGE;
    if (keyis(kv, "wlanscan", &v)) return streq(v, "1") ? 2 : -O705_ERANGE;
    if (keyis(kv, "wlanstat", &v) || scan_key(kv)) return -O705_EDENIED;          /* (wlanscan<n>: read only) */
    return 0;
}

int wlancfg_get(char *kv, int cap)
{
    if (streq(kv, "wlanpass")) { snprintf_(kv, cap, "wlanpass=%s", wlan_cfg.has_pass ? "***" : ""); return 1; }
    if (streq(kv, "wlanappass")) { snprintf_(kv, cap, "wlanappass=%s", wlan_cfg.ap_has_pass ? "***" : ""); return 1; }
    if (streq(kv, "wlanstat")) { int n = snprintf_(kv, cap, "wlanstat="); wlansvc_stat(kv + n, cap - n); return 1; }
    if (scan_key(kv)) {
        char k[16]; int n = 0;
        while (kv[n] && n < 15) { k[n] = kv[n]; n++; }
        k[n] = 0;
        n = snprintf_(kv, cap, "%s=", k);
        if (wlansvc_scan_get(k, kv + n, cap - n) < 0) return 0;
        return 1;
    }
    return 0;
}

static const char *value(struct o705_setting *s, const char *k)    /* the stored value of k ("" when none) */
{
    int n = 0;
    memset(s, 0, sizeof *s);
    while (k[n] && n < 31) { s->kv[n] = k[n]; n++; }
    eepcfg_get(s);
    return s->kv + n + 1;
}

void wlancfg_load(void)
{
    struct wlan_cfg *c = &wlan_cfg;
    struct o705_setting s;
    const char *v;
    int x;
    uint32_t gen = c->gen;
    wipe(c->pass, sizeof c->pass); wipe(c->ap_pass, sizeof c->ap_pass);
    memset(c, 0, sizeof *c);
    c->gen = gen + 1; c->loaded = 1; c->sec = 2; c->tcp_port = WLAN_TCP_PORT_DEFAULT;
    c->ap_sec = 2; c->ap_ch = WLAN_AP_CH_DEFAULT; memcpy(c->ap_ssid, WLAN_AP_SSID_DEFAULT, sizeof WLAN_AP_SSID_DEFAULT);
    v = value(&s, "wlan"); c->mode = streq(v, "1") ? WLAN_STA : streq(v, "2") ? WLAN_AP : WLAN_OFF; c->net_on = c->mode != WLAN_OFF;
    v = value(&s, "wlanssid"); if (printable(v, 1, WLAN_SSID_MAX)) memcpy(c->ssid, v, strlen(v) + 1);
    v = value(&s, "wlanpass"); if (printable(v, 1, WLAN_PASS_MAX)) { memcpy(c->pass, v, strlen(v) + 1); c->has_pass = 1; }
    wipe(&s, sizeof s);
    v = value(&s, "wlansec"); if ((x = sec_of(v)) >= 0) c->sec = (uint8_t)x;
    v = value(&s, "wlanapssid"); if (printable(v, 1, WLAN_SSID_MAX)) memcpy(c->ap_ssid, v, strlen(v) + 1);
    v = value(&s, "wlanappass"); if (printable(v, 8, WLAN_PASS_MAX)) { memcpy(c->ap_pass, v, strlen(v) + 1); c->ap_has_pass = 1; }
    wipe(&s, sizeof s);
    v = value(&s, "wlanapsec"); if ((x = apsec_of(v)) >= 0) c->ap_sec = (uint8_t)x;
    v = value(&s, "wlanapch"); if ((x = num_of(v, 1, 13)) > 0) c->ap_ch = (uint8_t)x;
    v = value(&s, "wlanport"); if ((x = port_of(v)) > 0) c->tcp_port = (uint16_t)x;
    c->tcp_ctrl = 1;                        /* (owner 2026-12-18: TCP control always on; a stored wlanctrl is accepted but ignored) */
    v = value(&s, "wlanptt"); c->civ_ptt = streq(v, "1");
    if (!c->net_on) c->why = 0;
    else if (c->mode == WLAN_AP) {
        if (c->ap_sec && !c->ap_has_pass) c->why = "AP password not set (8..63 characters, or AP security open)";
        else c->usable = 1;
    }
    else if (!c->ssid[0]) c->why = "no SSID set (MENU > WLAN > SSID)";
    else if (c->sec && !c->has_pass) c->why = "no password set (MENU > WLAN > Password)";
    else if (c->sec == 2 && strlen(c->pass) < 8) c->why = "WPA2 password shorter than 8 characters";
    else c->usable = 1;
    {   /* 20261216v07: each line says its OWN reason (radio v06: a short STATION password made the AP line read "not usable") */
        const char *sw = c->mode == WLAN_STA ? c->why : 0, *aw = c->mode == WLAN_AP ? c->why : 0;   /* (c->why is the reason of the mode in use) */
        log_printf("wlan: settings: wlan=%u (%s), ssid '%s', security %s, password %s, tcp port %u, control %u, CI-V PTT %u%s%s",
                   c->mode, c->mode == WLAN_AP ? "access point" : c->mode == WLAN_STA ? "station" : "off", c->ssid,
                   c->sec == 0 ? "open" : c->sec == 1 ? "wep" : "wpa2", c->has_pass ? "***" : "none", c->tcp_port, c->tcp_ctrl, c->civ_ptt,
                   sw ? ": not usable - " : "", sw ? sw : "");
        log_printf("wlan: settings: AP '%s', %s, password %s, channel %u%s%s", c->ap_ssid, c->ap_sec ? "wpa2" : "open",
                   c->ap_has_pass ? "***" : "none", c->ap_ch, aw ? ": not usable - " : "", aw ? aw : "");
    }
}
