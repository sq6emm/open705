/* open705 product firmware - the CI-V engine of the external sessions (milestone M4 WP-A, docs/M4_PLAN.md; interface rtcore/ext.h;
 * the complete command inventory against the stock IC-705: docs/CIV.md).
 *
 * ONE engine for every interface that carries CI-V (the stock radio: USB (A) virtual COM, Bluetooth SPP data device; open705 adds the
 * console fallback `civ on` and the WLAN TCP port): every transport is an ext.h session (extport.c), the first byte FE picks this
 * engine, each session has its own receive / transceive state (struct civ_st), the control lease and the TX ownership are the
 * extport.c rules for all of them. Frames FE FE <to> <from> <cmd> [sub] [data] FD; frames to another address than ours (civ_cfg.addr,
 * key civaddr, default A4) or 00 are ignored. Every command reaches the RT-core through ext_cmd() - the same path, checks and rules as
 * the framed API (lease, ownership, the transmitter's interlocks). Reads are answered from the RT-core's last EV_STATE / EV_METER
 * (extport.c cache); a control command takes the session's lease implicitly (15 s, renewed by every frame to us) and answers FA when
 * another session holds it, the policy is read only, or the RT-core refused. A refused value is FA, never clamped.
 *
 * Settings (20261223v04, keys of the settings store, all in MENU): civaddr (CI-V address), civtrv (transceive, stock default ON),
 * civecho (USB echo back: usb1 + the console fallback), btecho (Bluetooth SPP echo back), civxvrf (the frequency on a TRV band).
 * Transceive: every pass each CI-V session compares the RT-core's frequency / mode with what it last reported; a change sends
 * FE FE 00 <addr> 00 <freq> FD / FE FE 00 <addr> 01 <mode> <filter> FD - except for 400 ms after the session's own accepted command
 * (its own change is not echoed back; another port's change inside that window is not reported either).
 *
 *   00 / 01          (from the controller) set the frequency / mode, no reply (the stock transceive frames)
 *   03 / 05          read / set the frequency (5 BCD bytes, 1 Hz, little-endian pairs; 05 takes 4 and 6 bytes too; 6 bytes are sent from
 *                    10 GHz on, the IC-905 convention - only with civxvrf = RF on a TRV band)
 *   04 / 06          read / set the mode (00 LSB 01 USB 02 AM 03 CW 04 RTTY 05 FM 06 WFM 07 CW-R 08 RTTY-R 17 DV; filter 1..3); 06
 *                    clears the data mode as the radio does
 *   07               07 alone (VFO mode) FB; 07 00 / 01 select VFO A / B, 07 B0 exchange A and B, 07 A0 equalize
 *   0F               split: read 00 / 01; set 00 / 01 (rtcore/vfo.c); 20261225: 10 / 11 / 12 simplex / DUP- / DUP+, read 11 / 12 with a duplex
 *   0C / 0D          20261225: read / send the duplex offset (3 bytes, 100 Hz units, kHz steps)
 *   08 .. 0B, 1A 00  20261225: the memory channels 00..99 (rtcore/memch.c, fm_cmd below)
 *   10               tuning step 00..13 (10 Hz .. 100 kHz; the application's MENU > Receiver > Tuning step)
 *   11               attenuator: read 00 / 20; set 00 / 20; FA above 74.8 MHz (no attenuator there, as stock)
 *   14 01 / 02 / 03  AF level / RF gain / SQL 0000..0255; 14 09 CW pitch (300..900 Hz, 5 Hz steps); 14 0A RF power 0000..0255 (RAM,
 *                    default 0026 = 10 %); 14 0B MIC gain of the current slot; 14 0C keying speed (6..48 WPM); 14 19 backlight (1..100 %)
 *   15 01 / 05       squelch status (00 closed, 01 open) / with the tone squelch; 15 02 S-meter 0000..0241 (IARU R1); 15 11 / 12 / 15
 *                    PO / SWR / Vd
 *   16 02 / 12 / 22 / 40 / 47   preamp, AGC (00 = AGC OFF, an open705 extension), NB, NR, BK-IN (00 off, 01 semi)
 *   19 00            ID: our address
 *   1A 05 xxxx       the SET items open705 has (table set05 below), 1A 06 data mode, 1A 0B power supply (00 external, 01 the pack)
 *   1C 00            PTT (read 00 / 01; 01 = TX_ARM + PTT with the heartbeat; needs EXT_POL_CIVPTT); 1C 02 XFC; 1C 03 the transmit
 *                    frequency (read)
 *   21 00 / 01 / 02  the RIT / dTX shift, RIT on, dTX on
 *   25 00 / 01       the selected / unselected VFO's frequency; 26 00 / 01 its mode, data mode, filter
 *   7F ..            the open705 extension (api/civhook.h: identify, transverter bands and profiles, decodes 7F 10..13 + civdgpush)
 *   anything else    FA (docs/CIV.md: why, per command) */
#include "rt.h"
#include "api.h"
#include "ext.h"
#include "civhook.h"
#include "dg.h"                                  /* 20261223v04: the decodes extension (7F 10..13) */
#include "tx.h"

#define CIV_LEASE_MS 15000u
#define CIV_HB_MS    150u
#define CIV_PTT_HB   500u
#define CIV_SILENT   15000u
#define CIV_QUIET_MS 400u
extern uint8_t tx_dbg_state;
int tx_micgain_civ(int set, unsigned v);      /* 20261219v15 (tx.h): 14 0B */
static uint32_t civ_seq = 0x40000000u;
struct civ_cfg civ_cfg = { CIV_ADDR, 1, 0, 0, 1, 0 };

/* ---- the application's hooks (api/civhook.h): without an application every one says "no" */
__attribute__((weak)) int app_civ_key(const char *key, int put, int *v) { (void)key; (void)put; (void)v; return -1; }
__attribute__((weak)) int app_civ_xv_get(int p, struct civ_xv *o) { (void)p; (void)o; return -1; }
__attribute__((weak)) int app_civ_xv_set(int p, int field, const struct civ_xv *v) { (void)p; (void)field; (void)v; return -1; }
__attribute__((weak)) int app_civ_xv_active(void) { return -1; }
__attribute__((weak)) int app_civ_xv_activate(int p) { (void)p; return -1; }
__attribute__((weak)) int64_t app_civ_xv_offset(void) { return 0; }
__attribute__((weak)) int app_civ_xv_rf_to_if(uint64_t rf, uint32_t *if_hz) { (void)rf; (void)if_hz; return -1; }
__attribute__((weak)) int app_civ_xv_resolve(uint64_t rf, int region, int *profile, uint32_t *if_hz)
{ (void)region; if (rf > 0x7fffffffu || !o705_rx_ok((uint32_t)rf)) return -1; *profile = -1; *if_hz = (uint32_t)rf; return 0; }
__attribute__((weak)) int app_civ_xv_ready(void) { return 0; }
__attribute__((weak)) void app_civ_xv_commit(int profile, uint32_t hz) { (void)profile; (void)hz; }

/* ---- the CI-V keys (settings store) */
static int keyval(const char *kv, const char *k, const char **v)
{
    int n = 0;
    while (k[n] && kv[n] == k[n]) n++;
    if (k[n] || kv[n] != '=') return 0;
    *v = kv + n + 1; return 1;
}
static int dec(const char *v, int lo, int hi)                 /* a decimal lo..hi, -1 = not */
{
    int x = 0, n = 0;
    for (; *v; v++, n++) { if (*v < '0' || *v > '9' || n > 5) return -1; x = x * 10 + (*v - '0'); }
    return n && x >= lo && x <= hi ? x : -1;
}
static const char *const ck[6] = { "civaddr", "civtrv", "civecho", "btecho", "civxvrf", "civdgpush" };
int civ_cfg_check(const char *kv)
{
    const char *v;
    if (keyval(kv, ck[0], &v)) return dec(v, 1, 0xDF) >= 0 ? 1 : -O705_ERANGE;      /* (stock: 01h..DFh) */
    for (int i = 1; i < 6; i++) if (keyval(kv, ck[i], &v)) return dec(v, 0, 1) >= 0 ? 1 : -O705_ERANGE;
    return 0;
}
static int stored(const char *k, int lo, int hi, int def)
{
    struct o705_setting s; int n = 0;
    memset(&s, 0, sizeof s);
    while (k[n]) { s.kv[n] = k[n]; n++; }
    if (eepcfg_get(&s) != O705_OK || s.kv[n] != '=') return def;
    { int x = dec(s.kv + n + 1, lo, hi); return x < 0 ? def : x; }
}
void civ_cfg_load(void)
{
    civ_cfg.addr = (uint8_t)stored(ck[0], 1, 0xDF, CIV_ADDR);
    civ_cfg.trv = (uint8_t)stored(ck[1], 0, 1, 1);
    civ_cfg.echo = (uint8_t)stored(ck[2], 0, 1, 0);
    civ_cfg.btecho = (uint8_t)stored(ck[3], 0, 1, 0);
    civ_cfg.xvrf = (uint8_t)stored(ck[4], 0, 1, 1);
    civ_cfg.dgpush = (uint8_t)stored(ck[5], 0, 1, 0);
    log_printf("civ: settings: address %02X, transceive %u, USB echo %u, BT echo %u, TRV frequency %s", civ_cfg.addr, civ_cfg.trv, civ_cfg.echo,
               civ_cfg.btecho, civ_cfg.xvrf ? "RF" : "IF");
    if (civ_cfg.dgpush) log_printf("civ: decode lines pushed (civdgpush=1)");
}
int civ_cfg_get(char *kv, int cap)
{
    const uint8_t v[6] = { civ_cfg.addr, civ_cfg.trv, civ_cfg.echo, civ_cfg.btecho, civ_cfg.xvrf, civ_cfg.dgpush };
    for (int i = 0; i < 6; i++) if (streq(kv, ck[i])) { snprintf_(kv, cap, "%s=%u", ck[i], v[i]); return 1; }
    return 0;
}

/* ---- helpers */
static void reply(struct ext_sess *s, uint8_t to, const uint8_t *d, int n)
{
    uint8_t f[144]; int k = 0;                                 /* (20261225: 96 -> 144, the 1A 00 memory contents: 117 bytes) */
    if (n > (int)sizeof f - 5) return;
    f[k++] = 0xFE; f[k++] = 0xFE; f[k++] = to; f[k++] = civ_cfg.addr;
    for (int i = 0; i < n; i++) f[k++] = d[i];
    f[k++] = 0xFD;
    if (s->link->space() >= k) s->link->write(f, k);
}
static void quiet(struct ext_sess *s) { s->civ.t_quiet = ms_now() + CIV_QUIET_MS; if (!s->civ.t_quiet) s->civ.t_quiet = 1; }
static void ok_(struct ext_sess *s, uint8_t to) { uint8_t b = 0xFB; quiet(s); reply(s, to, &b, 1); }
static void ok_loud(struct ext_sess *s, uint8_t to) { uint8_t b = 0xFB; s->civ.t_quiet = 0; reply(s, to, &b, 1); }   /* (7F 01: the band change IS broadcast, to this port too) */
static void fa(struct ext_sess *s, uint8_t to) { uint8_t b = 0xFA; s->civ.fa++; reply(s, to, &b, 1); }
static uint8_t bcd(unsigned v) { return (uint8_t)((v / 10u % 10u) << 4 | v % 10u); }
static int unbcd(uint8_t b) { return (b >> 4) > 9 || (b & 15) > 9 ? -1 : (b >> 4) * 10 + (b & 15); }
static void bcd4(uint8_t *o, unsigned v) { o[0] = bcd(v / 100u); o[1] = bcd(v % 100u); }      /* 0..9999 -> "0120" = 01 20 */
static int unbcd4(const uint8_t *p) { int a = unbcd(p[0]), b = unbcd(p[1]); return a < 0 || b < 0 ? -1 : a * 100 + b; }
static void bcdbe(uint8_t *o, unsigned v, int n) { for (int i = n - 1; i >= 0; i--) { o[i] = bcd(v % 100u); v /= 100u; } }   /* big-endian pairs */
static long unbcdbe(const uint8_t *p, int n) { long v = 0; for (int i = 0; i < n; i++) { int b = unbcd(p[i]); if (b < 0) return -1; v = v * 100 + b; } return v; }
static void bcdle(uint8_t *o, uint64_t v, int n) { for (int i = 0; i < n; i++) { o[i] = bcd((unsigned)(v % 100u)); v /= 100u; } }
static int64_t unbcdle(const uint8_t *p, int n)
{
    int64_t hz = 0, m = 1;
    for (int i = 0; i < n; i++) { int v = unbcd(p[i]); if (v < 0) return -1; hz += v * m; m *= 100; }
    return hz;
}
static int freq_out(uint8_t *o, uint64_t hz) { int n = hz >= 10000000000ull ? 6 : 5; bcdle(o, hz, n); return n; }   /* 6 bytes from 10 GHz (IC-905) */
static int cmd(struct ext_sess *s, uint16_t type, const void *pl, int n, uint16_t *detail)
{
    uint8_t m[8 + 16]; struct o705_hdr *h = (struct o705_hdr *)(void *)m; int st;
    h->len = (uint16_t)(8 + n); h->type = type; h->seq = ++civ_seq;
    memcpy(m + 8, pl, (unsigned)n);
    st = ext_cmd(s, m, 8 + n);
    if (detail) *detail = ext_last_detail();
    return st;
}
static int ctrl(struct ext_sess *s) { return s->lease || ext_lease(s, 1, CIV_LEASE_MS) == O705_OK; }
static int set_u8(struct ext_sess *s, uint16_t type, int v)                            /* 20261220v69: PRE / ATT / AGC / NB / NR / AF / RF / SQL */
{
    struct o705_set_u8 m = { (uint8_t)v, { 0, 0, 0 } };
    if (v < 0 || v > 255 || !ctrl(s)) return O705_EDENIED;
    return cmd(s, type, &m, sizeof m, 0);
}
/* CI-V shows the radio's dial in IF mode, or the transverter RF on an active TRV band in RF mode. */
static int trv_rf(void) { return civ_cfg.xvrf && app_civ_xv_active() >= 0; }
static uint64_t rep_hz(uint32_t hz) { return trv_rf() ? (uint64_t)((int64_t)hz + app_civ_xv_offset()) : hz; }
static long in_hz(int64_t v)                                                          /* a frequency received -> the radio's (IF), -1 refused */
{
    uint32_t i;
    if (v < 0) return -1;
    if (trv_rf()) return app_civ_xv_rf_to_if((uint64_t)v, &i) ? -1 : (long)i;
    return v > 0x7FFFFFFF ? -1 : (long)v;
}

/* ---- the settings of the RT-core and of the application as CI-V items */
static int rkey(const char *k, char *out, int cap)                                    /* the RT-core's value of key k ("" none): 0 ok */
{
    struct o705_setting s; int n = 0;
    memset(&s, 0, sizeof s);
    while (k[n] && n < 30) { s.kv[n] = k[n]; n++; }
    if (rt_setting_get(&s) != O705_OK || s.kv[n] != '=') return -1;
    snprintf_(out, cap, "%s", s.kv + n + 1);
    return 0;
}
static int rkey_int(const char *k) { char v[16]; return rkey(k, v, sizeof v) ? -1 : v[0] ? dec(v, 0, 99999) : 0; }   /* (not stored: 0, the default of these keys) */
static int rkey_put(struct ext_sess *s, const char *k, const char *v)                 /* stored like a MENU change; the application told (EV_SETTING) */
{
    struct o705_setting kv; int d = 0;
    if (!ctrl(s)) return -1;
    memset(&kv, 0, sizeof kv); snprintf_(kv.kv, sizeof kv.kv, "%s=%s", k, v);
    if (rt_setting_put(kv.kv, &d) != O705_OK) return -1;
    memset(&kv, 0, sizeof kv); snprintf_(kv.kv, sizeof kv.kv, "%s", k);
    if (rt_setting_get(&kv) == O705_OK) { int r = rt_app_event(O705_EV_SETTING, &kv, sizeof kv); (void)r; }   /* (MENU shows the new value) */
    return 0;
}
static int rkey_putn(struct ext_sess *s, const char *k, int v) { char b[12]; snprintf_(b, sizeof b, "%d", v); return rkey_put(s, k, b); }
static int akey(const char *k) { int v; return app_civ_key(k, 0, &v) ? -9999999 : v; }
static int akey_put(struct ext_sess *s, const char *k, int v) { return ctrl(s) ? app_civ_key(k, 1, &v) : -1; }
static int idx(const int *t, int n, int v) { for (int i = 0; i < n; i++) if (t[i] == v) return i; return -1; }
static int lvl_of(int pct) { return pct < 0 ? -1 : (pct * 255 + 50) / 100; }                 /* % -> 0..255 */
static int pct_of(int lv) { return (lv * 100 + 127) / 255; }                                  /* 0..255 -> % */

static const int t_step[14] = { 10, 100, 500, 1000, 5000, 6250, 8330, 9000, 10000, 12500, 20000, 25000, 50000, 100000 };   /* 10: 00..13 */
static const int t_apo[5] = { 0, 30, 60, 90, 120 };                                          /* 1A 05 0034 (min) */
static const int t_txd[6] = { 0, 10, 15, 20, 25, 30 };                                       /* 1A 05 0038 .. 0042 (ms) */
static const int t_tot[6] = { -1, 180, 300, 600, -1, -1 };                                   /* 1A 05 0043: OFF / 20 / 30 min: not open705's (1..600 s) */
static const char *const k_txd[4] = { "txdelayhf", "txdelay50", "txdelay144", "txdelay430" };

/* 1A 05 xxxx: the answer's data (after 1A 05 hi lo) into o -> its length, -1 = FA; set = the data d[dn] */
static int set05(struct ext_sess *s, unsigned item, const uint8_t *d, int dn, uint8_t *o)
{
    int v, x;
    switch (item) {
    case 34:                                                                          /* Auto Power OFF: 00 OFF, 01 30 .. 04 120 min */
        if (!dn) { x = idx(t_apo, 5, akey("apo")); if (x < 0) return -1; o[0] = bcd((unsigned)x); return 1; }
        if (dn != 1 || (v = unbcd(d[0])) < 0 || v > 4) return -1;
        return akey_put(s, "apo", t_apo[v]) ? -1 : 0;
    case 38: case 39: case 41: case 42: {                                             /* TX delay HF / 50 / 144 / 430: 00 OFF, 01 10 .. 05 30 ms */
        const char *k = k_txd[item == 38 ? 0 : item == 39 ? 1 : item == 41 ? 2 : 3];
        if (!dn) { x = idx(t_txd, 6, rkey_int(k)); if (x < 0) return -1; o[0] = bcd((unsigned)x); return 1; }
        if (dn != 1 || (v = unbcd(d[0])) < 0 || v > 5) return -1;
        return rkey_putn(s, k, t_txd[v]) ? -1 : 0; }
    case 43:                                                                          /* Time-Out Timer: 01 3, 02 5, 03 10 min (OFF / 20 / 30: FA) */
        if (!dn) { v = rkey_int("txtimeout"); x = v > 0 ? idx(t_tot, 6, v) : -1; if (x < 0) return -1; o[0] = bcd((unsigned)x); return 1; }
        if (dn != 1 || (v = unbcd(d[0])) < 0 || v > 5 || t_tot[v] < 0) return -1;
        return rkey_putn(s, "txtimeout", t_tot[v]) ? -1 : 0;
    case 46: {                                                                        /* SPLIT offset: 1k|100(0), 100k|10k, 10M(0)|1M, direction */
        int k = akey("splitofs");
        if (!dn) { unsigned a; if (k == -9999999) return -1; a = (unsigned)(k < 0 ? -k : k);
                   o[0] = (uint8_t)((a % 10u) << 4); o[1] = bcd(a / 10u % 100u); o[2] = (uint8_t)(a / 1000u % 10u); o[3] = k < 0; return 4; }
        if (dn != 4 || (d[0] & 15) || (d[0] >> 4) > 9 || unbcd(d[1]) < 0 || d[2] > 9 || d[3] > 1) return -1;
        v = (d[0] >> 4) + unbcd(d[1]) * 10 + d[2] * 1000;
        return akey_put(s, "splitofs", d[3] ? -v : v) ? -1 : 0; }
    case 131: case 132:                                                               /* CI-V Transceive / CI-V USB Echo Back */
        if (!dn) { o[0] = item == 131 ? civ_cfg.trv : civ_cfg.echo; return 1; }
        if (dn != 1 || d[0] > 1) return -1;
        return rkey_putn(s, item == 131 ? "civtrv" : "civecho", d[0]) ? -1 : 0;
    case 136:                                                                         /* LCD Backlight 0000..0255 (open705: 1..100 %) */
        if (!dn) { x = lvl_of(akey("bl")); if (x < 0) return -1; bcd4(o, (unsigned)x); return 2; }
        if (dn != 2 || (v = unbcd4(d)) < 0 || v > 255 || pct_of(v) < 1) return -1;
        return akey_put(s, "bl", pct_of(v)) ? -1 : 0;
    case 142: case 254:                                                               /* Meter Peak Hold / Paddle Polarity 00 / 01 */
        if (!dn) { x = akey(item == 142 ? "meterpeak" : "cwrev"); if (x < 0 || x > 1) return -1; o[0] = (uint8_t)x; return 1; }
        if (dn != 1 || d[0] > 1) return -1;
        return akey_put(s, item == 142 ? "meterpeak" : "cwrev", d[0]) ? -1 : 0;
    case 165: case 166: {                                                             /* Date / Time (read only: open705 keeps UTC from its sources) */
        struct o705_utc u; uint32_t t, days, y = 1970, mo = 0; static const uint8_t ml[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        if (dn || !api_utc_get(&u)) return -1;
        t = u.unix_s; days = t / 86400u; t %= 86400u;
        if (item == 166) { o[0] = bcd(t / 3600u); o[1] = bcd(t / 60u % 60u); return 2; }
        for (;;) { uint32_t yl = (y % 4u == 0 && (y % 100u || y % 400u == 0)) ? 366u : 365u; if (days < yl) break; days -= yl; y++; }
        for (;; mo++) { uint32_t m = ml[mo] + (mo == 1 && y % 4u == 0 && (y % 100u || y % 400u == 0)); if (days < m) break; days -= m; }
        o[0] = bcd(y / 100u); o[1] = bcd(y % 100u); o[2] = bcd(mo + 1u); o[3] = bcd(days + 1u); return 4; }
    case 168: {                                                                       /* NTP Server Address (ASCII) */
        char v_[O705_SETTING_MAX]; int n = 0;
        if (!dn) { if (rkey("ntpsrv", v_, sizeof v_)) return -1; if (!v_[0]) snprintf_(v_, sizeof v_, "pool.ntp.org"); while (v_[n] && n < 64) { o[n] = (uint8_t)v_[n]; n++; } return n; }
        if (dn > 48) return -1;
        for (n = 0; n < dn; n++) { if (d[n] < 0x21 || d[n] > 0x7E) return -1; v_[n] = (char)d[n]; }
        v_[n] = 0;
        return rkey_put(s, "ntpsrv", v_) ? -1 : 0; }
    case 170:                                                                         /* UTC Offset: open705 runs on UTC: +00:00 only */
        if (!dn) { o[0] = 0; o[1] = 0; o[2] = 0; return 3; }
        return dn == 3 && !d[0] && !d[1] && d[2] <= 1 ? 0 : -1;
    case 249:                                                                         /* Side Tone Level 0000..0255 = CW level 0..100 % */
        if (!dn) { x = lvl_of(akey("cwlevel")); if (x < 0) return -1; bcd4(o, (unsigned)x); return 2; }
        if (dn != 2 || (v = unbcd4(d)) < 0 || v > 255) return -1;
        return akey_put(s, "cwlevel", pct_of(v)) ? -1 : 0;
    case 252:                                                                         /* Dot/Dash Ratio 28..45 */
        if (!dn) { x = akey("cwratio"); if (x < 28 || x > 45) return -1; o[0] = bcd((unsigned)x); return 1; }
        if (dn != 1 || (v = unbcd(d[0])) < 28 || v > 45) return -1;
        return akey_put(s, "cwratio", v) ? -1 : 0;
    case 255:                                                                         /* Key Type 00 Straight, 01 Bug, 02 Paddle (iambic A / B, ultimatic) */
        x = akey("cwmode");
        if (!dn) { if (x < 0 || x > 4) return -1; o[0] = (uint8_t)(x >= 2 ? 2 : x); return 1; }
        if (dn != 1 || d[0] > 2) return -1;
        if (d[0] == 2 && x >= 2 && x <= 4) return ctrl(s) ? 0 : -1;               /* (a paddle already: iambic A / B or ultimatic stays) */
        return akey_put(s, "cwmode", d[0] == 2 ? 3 : d[0]) ? -1 : 0;
    case 116:                                                                         /* MOD Input > USB MOD Level 0000..0255 = txusbmod 0..100 % (RAM in open705) */
        if (!dn) { x = lvl_of(rkey_int("txusbmod")); if (x < 0) return -1; bcd4(o, (unsigned)x); return 2; }
        if (dn != 2 || (v = unbcd4(d)) < 0 || v > 255) return -1;
        return rkey_putn(s, "txusbmod", pct_of(v)) ? -1 : 0;
    case 281:                                                                         /* GPS Select 00 OFF, 01 ON (02 Manual: not in open705) */
        if (!dn) { x = rkey_int("gpson"); if (x < 0 || x > 1) return -1; o[0] = (uint8_t)x; return 1; }
        if (dn != 1 || d[0] > 1) return -1;
        return rkey_putn(s, "gpson", d[0]) ? -1 : 0;
    }
    return -1;
}

/* ---- modes */
static const uint8_t api2civ[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x17, 0x00, 0x01, 0x02, 0x05 };
static int is_data(int m) { return m >= O705_MODE_LSBD && m <= O705_MODE_FMD; }
static int civ2api(int c, int data)
{
    int m;
    switch (c) {
    case 0x00: m = O705_MODE_LSB; break; case 0x01: m = O705_MODE_USB; break; case 0x02: m = O705_MODE_AM; break;
    case 0x03: m = O705_MODE_CW; break; case 0x04: m = O705_MODE_RTTY; break; case 0x05: m = O705_MODE_FM; break;
    case 0x06: m = O705_MODE_WFM; break; case 0x07: m = O705_MODE_CWR; break; case 0x08: m = O705_MODE_RTTYR; break;
    case 0x17: m = O705_MODE_DV; break;
    default: return -1;
    }
    if (data) {
        if (m == O705_MODE_LSB) return O705_MODE_LSBD;
        if (m == O705_MODE_USB) return O705_MODE_USBD;
        if (m == O705_MODE_AM) return O705_MODE_AMD;
        if (m == O705_MODE_FM) return O705_MODE_FMD;
        return -1;
    }
    return m;
}
static int set_mode_v(struct ext_sess *s, int api, int fil, int vfo)
{
    struct o705_set_mode m = { (uint8_t)api, (uint8_t)fil, { (uint8_t)vfo, 0 } };
    if (api < 0 || fil < 1 || fil > 3 || !ctrl(s)) return O705_EDENIED;
    return cmd(s, O705_MSG_SET_MODE, &m, sizeof m, 0);
}
static int set_mode(struct ext_sess *s, int api, int fil) { return set_mode_v(s, api, fil, 0); }
static int set_freq_v(struct ext_sess *s, long hz, int vfo)
{
    struct o705_set_freq f = { (uint8_t)vfo, { 0, 0, 0 }, 0 };
    int st;
    if (hz < 0 || !ctrl(s)) return O705_EDENIED;
    f.hz = (uint32_t)hz;
    st = cmd(s, O705_MSG_SET_FREQ, &f, sizeof f, 0);
    if (st == O705_OK && !vfo) ext_note_frequency(f.hz);
    return st;
}
static int set_freq(struct ext_sess *s, long hz) { return set_freq_v(s, hz, 0); }
static int set_wire_freq(struct ext_sess *s, int64_t hz, int vfo)
{
    uint32_t if_hz;
    int profile, region, st;
    struct civ_xv x;
    char cap[32], delay[32], result[8];
    if (!civ_cfg.xvrf || vfo) return set_freq_v(s, in_hz(hz), vfo);
    if (hz < 0 || !ctrl(s)) return O705_EDENIED;
    region = rkey_int("region");
    if (region < 1 || region > O705_REGION_MAX) return O705_EDENIED;
    if (app_civ_xv_resolve((uint64_t)hz, region, &profile, &if_hz)) return O705_ERANGE;
    if (profile == app_civ_xv_active()) return set_freq_v(s, (long)if_hz, 0);
    if (tx_dbg_state || !app_civ_xv_ready()) return O705_EBUSY;
    if (profile >= 0) {
        int pct;
        if (app_civ_xv_get(profile, &x)) return O705_EDENIED;
        pct = x.pwr_mw / 100;
        if (pct < 1) snprintf_(cap, sizeof cap, "txcapx=block");
        else snprintf_(cap, sizeof cap, "txcapx=%d", pct > 100 ? 100 : pct);
        snprintf_(delay, sizeof delay, "txdelayx=%u", x.txdelay_ms);
    } else {
        snprintf_(cap, sizeof cap, "txcapx=0");
        snprintf_(delay, sizeof delay, "txdelayx=0");
    }
    st = set_freq_v(s, (long)if_hz, 0);
    if (st != O705_OK) return st;
    if (tx_setting(cap, 1, result, sizeof result) != 1 || tx_setting(delay, 1, result, sizeof result) != 1) {
        (void)tx_setting("txcapx=block", 1, result, sizeof result);
        log_printf("civ: transverter TX settings refused; TX blocked");
        return O705_EDENIED;
    }
    app_civ_xv_commit(profile, if_hz);
    return O705_OK;
}
static int vfo_op(struct ext_sess *s, int op, int v, int32_t val)                      /* 0.9: VFO_OP (rtcore/vfo.c) */
{
    struct o705_vfo_op o;
    if (!ctrl(s)) return O705_EDENIED;
    memset(&o, 0, sizeof o); o.op = (uint8_t)op; o.v = (uint8_t)v; o.val = val;
    return cmd(s, O705_MSG_VFO_OP, &o, sizeof o, 0);
}

/* ---- meters (IC-705 CI-V scales) */
static unsigned smeter(const struct o705_meter *m, uint32_t hz)
{
    int s9 = hz >= 30000000u ? -930 : -730, d = m->dbm_x10, v;                     /* dBm x 10 */
    if (d <= s9 - 540) return 0;
    if (d <= s9) v = (d - (s9 - 540)) * 120 / 540;                                   /* S0..S9: 54 dB -> 0..120 */
    else v = 120 + (d - s9) * 121 / 600;                                             /* S9..S9+60 -> 120..241 */
    return v > 241 ? 241u : (unsigned)v;
}
static unsigned po_scale(unsigned po_x10w)                                           /* 10 W = 100 %: 0..50 % -> 0..143, 50..100 % -> 143..213 */
{
    unsigned pct10 = po_x10w * 10u;                                                  /* % x 10 (po in 0.1 W of 10 W) */
    if (pct10 <= 500u) return pct10 * 143u / 500u;
    if (pct10 >= 1000u) return 213u;
    return 143u + (pct10 - 500u) * 70u / 500u;
}
static unsigned swr_scale(unsigned x100)
{
    if (x100 <= 100u) return 0;
    if (x100 <= 150u) return (x100 - 100u) * 48u / 50u;
    if (x100 <= 200u) return 48u + (x100 - 150u) * 32u / 50u;
    if (x100 <= 300u) return 80u + (x100 - 200u) * 40u / 100u;
    { unsigned v = 120u + (x100 - 300u) * 121u / 300u; return v > 255u ? 255u : v; }
}
static unsigned vd_scale(unsigned mv)
{
    if (mv == O705_NA16) return 0;
    if (mv <= 10000u) return mv * 13u / 10000u;
    { unsigned v = 13u + (mv - 10000u) * 228u / 6000u; return v > 255u ? 255u : v; }
}

/* ---- PTT */
static int arm(struct ext_sess *s, const struct o705_state *st)
{
    struct o705_tx_arm a; uint16_t d = 0;
    memset(&a, 0, sizeof a);
    a.band_lo_hz = st->hz; a.band_hi_hz = st->hz; a.mode = st->mode;
    a.power_max_pct = (uint8_t)((s->civ.rfpwr * 100u + 127u) / 255u);              /* (on a TRV band the RT-core caps every key-up at txcapx) */
    return cmd(s, O705_MSG_TX_ARM, &a, sizeof a, &d);
}
static int ptt_on(struct ext_sess *s)
{
    const struct o705_state *st = ext_last_state();
    struct o705_ptt p = { 1, O705_PTT_SRC_SCREEN, CIV_PTT_HB };
    uint16_t d = 0; int r;
    if (!(s->policy & EXT_POL_CIVPTT) || !st || !ctrl(s)) return O705_EDENIED;
    if (s->civ.ptt_want && tx_dbg_state == 2) return O705_OK;
    if ((r = arm(s, st)) != O705_OK) { log_printf("civ: %s: PTT on refused: TX_ARM status %d detail %u", s->link->name, r, ext_last_detail()); return r; }
    r = cmd(s, O705_MSG_PTT, &p, sizeof p, &d);
    if (r != O705_OK) {
        log_printf("civ: %s: PTT on refused: status %d detail %u", s->link->name, r, d);
        { int a = cmd(s, O705_MSG_TX_ABORT, 0, 0, 0); (void)a; }                    /* (disarm) */
        return r;
    }
    s->civ.ptt_want = 1; s->civ.t_hb = ms_now(); s->civ.t_abort = 0;
    log_printf("civ: %s: PTT on (power %u/255)", s->link->name, s->civ.rfpwr);
    return O705_OK;
}
static void ptt_off(struct ext_sess *s)
{
    struct o705_ptt p = { 0, 0, 0 };
    int r = cmd(s, O705_MSG_PTT, &p, sizeof p, 0);
    (void)r;
    s->civ.ptt_want = 0;
    s->civ.t_abort = ms_now() + 200u; if (!s->civ.t_abort) s->civ.t_abort = 1;
    log_printf("civ: %s: PTT off", s->link->name);
}

/* ---- 7F: the open705 extension (api/civhook.h, docs/CIV.md) */
static int xv_field(const struct civ_xv *x, int f, uint8_t *o)                       /* one field's bytes -> the length */
{
    unsigned a;
    switch (f) {
    case CIV_XF_NAME: { int n = 0; while (n < CIV_XV_NAME && x->name[n]) { o[n] = (uint8_t)x->name[n]; n++; } while (n < CIV_XV_NAME) o[n++] = ' '; return CIV_XV_NAME; }
    case CIV_XF_IF: bcdle(o, (uint64_t)x->if_khz * 1000u, 6); return 6;
    case CIV_XF_RF: bcdle(o, (uint64_t)x->rf_khz * 1000u, 6); return 6;
    case CIV_XF_LOERR: a = (unsigned)(x->lo_err_hz < 0 ? -x->lo_err_hz : x->lo_err_hz); bcdle(o, a, 3); o[3] = x->lo_err_hz < 0; return 4;
    case CIV_XF_TXD: bcdbe(o, x->txdelay_ms, 2); return 2;
    case CIV_XF_PWR: bcdbe(o, x->pwr_mw, 3); return 3;
    case CIV_XF_VALID: o[0] = x->valid; return 1;
    }
    return 0;
}
static int xv_parse(struct civ_xv *x, int f, const uint8_t *d, int dn)              /* the field's new value into x: 0 ok, -1 malformed */
{
    static const int len[CIV_XF_N] = { CIV_XV_NAME, 6, 6, 4, 2, 3, 0 };
    int64_t v;
    if (f >= CIV_XF_VALID || dn != len[f]) return -1;
    switch (f) {
    case CIV_XF_NAME: {
        int n = CIV_XV_NAME;
        while (n > 0 && d[n - 1] == ' ') n--;
        memset(x->name, 0, sizeof x->name);
        for (int i = 0; i < n; i++) { if (d[i] < 0x20 || d[i] > 0x7E) return -1; x->name[i] = (char)d[i]; }
        return n ? 0 : -1; }
    case CIV_XF_IF: case CIV_XF_RF:
        if ((v = unbcdle(d, 6)) < 0 || v % 1000) return -1;
        if (f == CIV_XF_IF) x->if_khz = (uint32_t)(v / 1000); else x->rf_khz = (uint32_t)(v / 1000);
        return v / 1000 > 0x7FFFFFFF ? -1 : 0;
    case CIV_XF_LOERR:
        if ((v = unbcdle(d, 3)) < 0 || d[3] > 1) return -1;
        x->lo_err_hz = (int32_t)(d[3] ? -v : v); return 0;
    case CIV_XF_TXD: if ((v = unbcdbe(d, 2)) < 0) return -1; x->txdelay_ms = (uint16_t)v; return 0;
    case CIV_XF_PWR: if ((v = unbcdbe(d, 3)) < 0 || v > 65535) return -1; x->pwr_mw = (uint16_t)v; return 0;
    }
    return -1;
}
static int x_cmd(struct ext_sess *s, uint8_t from, const uint8_t *d, int dn, uint8_t *r)   /* d = after 7F: 1 = answered */
{
    struct civ_xv x; int p, a, n;
    const struct o705_state *st = ext_last_state();
    if (dn < 1) return 0;
    r[0] = CIV_X_CMD; r[1] = d[0];
    switch (d[0]) {
    case CIV_X_IDENT: {
        static const char id[] = "open705"; const char *v = FW_VERSION; int k = 2;
        if (dn != 1) return 0;
        for (int i = 0; id[i]; i++) r[k++] = (uint8_t)id[i];
        for (int i = 0; i < 11; i++) r[k++] = (uint8_t)(v[i] ? v[i] : ' ');
        r[k++] = CIV_X_PROTO; r[k++] = CIV_X_CAPS;
        reply(s, from, r, k); return 1; }
    case CIV_X_ACTIVE:
        a = app_civ_xv_active();
        if (dn == 1) { r[2] = bcd((unsigned)(a + 1)); reply(s, from, r, 3); return 1; }
        if (dn != 2 || (p = unbcd(d[1])) < 0 || p > CIV_XV_N || tx_dbg_state || !ctrl(s)) return 0;
        if (p == 0) { if (a >= 0 && app_civ_xv_activate(-1)) return 0; }
        else if (app_civ_xv_activate(p - 1)) return 0;
        ok_loud(s, from); return 1;
    case CIV_X_RF:
        if (app_civ_xv_active() < 0 || !st) return 0;
        if (dn == 1) { bcdle(r + 2, (uint64_t)((int64_t)st->hz + app_civ_xv_offset()), 6); reply(s, from, r, 8); return 1; }
        if (dn != 7) return 0;
        { int64_t v = unbcdle(d + 1, 6); uint32_t i;
          if (v < 0 || app_civ_xv_rf_to_if((uint64_t)v, &i) || set_freq(s, (long)i) != O705_OK) return 0; }
        ok_(s, from); return 1;
    case CIV_X_FREQMODE:
        if (dn == 1) { r[2] = civ_cfg.xvrf; reply(s, from, r, 3); return 1; }
        if (dn != 2 || d[1] > 1 || rkey_putn(s, "civxvrf", d[1])) return 0;
        ok_(s, from); return 1;
    case CIV_X_FIELD:
        if (dn < 3 || (p = unbcd(d[1])) < 1 || p > CIV_XV_N || d[2] >= CIV_XF_N || app_civ_xv_get(p - 1, &x)) return 0;
        r[2] = d[1]; r[3] = d[2];
        if (dn == 3) { n = xv_field(&x, d[2], r + 4); reply(s, from, r, 4 + n); return 1; }
        if (tx_dbg_state || xv_parse(&x, d[2], d + 3, dn - 3) || !ctrl(s) || app_civ_xv_set(p - 1, d[2], &x)) return 0;   /* (never while transmitting) */
        ok_(s, from); return 1;
    case CIV_X_PROFILE:
        if (dn != 2 || (p = unbcd(d[1])) < 1 || p > CIV_XV_N || app_civ_xv_get(p - 1, &x)) return 0;
        r[2] = d[1]; n = 3;
        n += xv_field(&x, CIV_XF_VALID, r + n);
        for (int f = CIV_XF_NAME; f < CIV_XF_VALID; f++) n += xv_field(&x, f, r + n);
        reply(s, from, r, n); return 1;
    }
    return 0;
}

/* ---- 7F 10..13: the decodes extension (docs/CIV.md 6.4; the decoders: dg/dg.h, read as rtcore/spot.c and rbn.c read them). Text is
 * printable ASCII 0x20..0x7E only: any other byte (CI-V framing FC / FD / FE included) is sent as '?'. Sequence numbers are 4 bytes BE BCD
 * (8 digits, modulo 100000000); a line frame is at most 4 + 25 + 40 + 1 = 70 bytes. */
const char *dg_mode_name(int mode);                                                   /* (dg.c) */
static struct dg_line dgl[16];
static struct dg_cwspot dgs[DG_CWSPOTS];
static void seq4(uint8_t *o, uint32_t v) { bcdbe(o, v % 100000000u, 4); }
static void text_out(uint8_t *o, const char *t, int n, int pad)                      /* n bytes of t (NUL ends it), then spaces up to pad */
{
    int i = 0;
    for (; i < n && t[i]; i++) o[i] = (uint8_t)(t[i] >= 0x20 && t[i] <= 0x7E ? t[i] : '?');
    for (; i < pad; i++) o[i] = ' ';
}
static void hms(uint8_t *o, uint32_t utc_s) { uint32_t t = utc_s % 86400u; o[0] = bcd(t / 3600u); o[1] = bcd(t / 60u % 60u); o[2] = bcd(t % 60u); }
static uint64_t dg_rf(uint64_t rf)                                                   /* a decode's RF (the DIGI dial = the RF on a TRV band) as CI-V shows it */
{
    if (!rf || app_civ_xv_active() < 0 || civ_cfg.xvrf) return rf;
    return (uint64_t)((int64_t)rf - app_civ_xv_offset());                           /* (IF mode: the radio's own frequency) */
}
static int dg_oldest(void) { return dg_lines(dgl, 1, 0) ? (int)dgl[0].seq : 0; }
static int line_frame(uint8_t *r, const struct dg_line *l)                           /* 7F 11 01 ...: the bytes after FE FE to from -> length */
{
    int n = 0, a;
    r[0] = CIV_X_CMD; r[1] = CIV_X_LINES; r[2] = 0x01;
    seq4(r + 3, l->seq);
    if (l->utc_s) hms(r + 7, l->utc_s); else { r[7] = r[8] = r[9] = 0x99; }        /* (time unknown: 99 99 99) */
    r[10] = bcd(l->mode);
    a = l->snr < 0 ? -l->snr : l->snr; r[11] = bcd((unsigned)(a > 99 ? 99 : a)); r[12] = l->snr < 0;
    a = l->dt_cs < 0 ? -l->dt_cs : l->dt_cs; bcdbe(r + 13, (unsigned)(a > 9999 ? 9999 : a), 2); r[15] = l->dt_cs < 0;
    bcdbe(r + 16, l->audio_hz > 9999 ? 9999u : l->audio_hz, 2);
    bcdle(r + 18, dg_rf(l->rf_hz), 6);
    while (n < (int)sizeof l->text - 1 && l->text[n]) n++;
    r[24] = bcd((unsigned)n);
    text_out(r + 25, l->text, n, n);
    return 25 + n;
}
static int spot_frame(uint8_t *r, const struct dg_cwspot *p)                         /* 7F 12 01 ... */
{
    int a = p->snr < 0 ? -p->snr : p->snr;
    r[0] = CIV_X_CMD; r[1] = CIV_X_SPOTS; r[2] = 0x01;
    seq4(r + 3, p->seq);
    if (p->utc_s) hms(r + 7, p->utc_s); else { r[7] = r[8] = r[9] = 0x99; }
    bcdle(r + 10, dg_rf(p->rf_hz), 6);
    r[16] = bcd((unsigned)(a > 99 ? 99 : a)); r[17] = p->snr < 0; r[18] = bcd(p->wpm > 99 ? 99u : p->wpm);
    text_out(r + 19, p->kw, (int)sizeof p->kw, 8); text_out(r + 27, p->call, (int)sizeof p->call, 12);
    return 39;
}
static int dg_cmd(struct ext_sess *s, uint8_t from, const uint8_t *d, int dn, uint8_t *r)   /* d = after 7F: 1 = answered */
{
    struct dg_status st; long since; int k, n, sent = 0;
    uint32_t newest, oldest;
    switch (d[0]) {
    case CIV_X_DGSTAT:
        if (dn != 1) return 0;
        dg_status(&st); oldest = (uint32_t)dg_oldest();
        r[0] = CIV_X_CMD; r[1] = CIV_X_DGSTAT; r[2] = st.state; r[3] = bcd(st.mode); r[4] = st.sub;
        seq4(r + 5, st.lines); seq4(r + 9, oldest); r[13] = bcd(st.lines ? st.lines - oldest + 1u : 0u);
        bcdbe(r + 14, st.iq_lost % 100000000u, 4);
        text_out(r + 18, st.mode ? dg_mode_name(st.mode) : "off", 8, 8);
        reply(s, from, r, 26); return 1;
    case CIV_X_LINES: case CIV_X_SPOTS:
        if (dn != 6 || (since = unbcdbe(d + 1, 4)) < 0 || (k = unbcd(d[5])) < 1 || k > 16) return 0;
        if (d[0] == CIV_X_LINES) {
            dg_status(&st); newest = st.lines; oldest = (uint32_t)dg_oldest();
            if (since && oldest && (uint32_t)since + 1u < oldest) return 0;          /* (overwritten: read 7F 10 for the oldest) */
            n = dg_lines(dgl, k, (uint32_t)since);
            for (int i = 0; i < n; i++) {
                int m = line_frame(r, &dgl[i]);
                if (s->link->space() < m + 5 + 20) break;                            /* (room for the end frame; the rest next time) */
                reply(s, from, r, m); sent++;
            }
        } else {
            n = dg_cw_spots(dgs, DG_CWSPOTS, 0);
            newest = n ? dgs[n - 1].seq : 0; oldest = n ? dgs[0].seq : 0;
            if (since && oldest && (uint32_t)since + 1u < oldest) return 0;
            for (int i = 0; i < n && sent < k; i++) {
                if (dgs[i].seq <= (uint32_t)since) continue;
                if (s->link->space() < 39 + 5 + 20) break;
                reply(s, from, r, spot_frame(r, &dgs[i])); sent++;
            }
        }
        r[0] = CIV_X_CMD; r[1] = d[0]; r[2] = 0x00; r[3] = bcd((unsigned)sent); seq4(r + 4, newest); seq4(r + 8, oldest);
        reply(s, from, r, 12); return 1;
    case CIV_X_RDS: {
        struct dg_rds_status rs; static const char hx[] = "0123456789ABCDEF";
        if (dn != 1) return 0;
        memset(&rs, 0, sizeof rs);
        k = dg_rds_status(&rs);
        r[0] = CIV_X_CMD; r[1] = CIV_X_RDS; r[2] = (uint8_t)(k ? 1 : 0); r[3] = rs.sync ? 1 : 0;
        if (rs.have_pi) for (int i = 0; i < 4; i++) r[4 + i] = (uint8_t)hx[(rs.pi >> (12 - 4 * i)) & 15]; else for (int i = 0; i < 4; i++) r[4 + i] = '-';
        text_out(r + 8, rs.ps, 8, 8); text_out(r + 16, rs.rt, 64, 64);
        reply(s, from, r, 80); return 1; }
    }
    return 0;
}
static void dg_push(struct ext_sess *s)                                              /* civdgpush: new lines to this session, to address 00 */
{
    struct civ_st *c = &s->civ; struct dg_status st; uint8_t r[80]; int n;
    if (!civ_cfg.dgpush) { c->dg_on = 0; return; }
    if (!c->dg_on) { dg_status(&st); c->dg_seq = st.lines; c->dg_on = 1; return; }  /* (from now on: no backlog) */
    n = dg_lines(dgl, 2, c->dg_seq);
    for (int i = 0; i < n; i++) {
        int m = line_frame(r, &dgl[i]);
        if (s->link->space() < m + 5) return;
        reply(s, 0x00, r, m); c->dg_seq = dgl[i].seq;
    }
}


/* ---- 20261225 (issue #8): the repeater duplex and the memory channels (rtcore/memch.c; docs/FM_REPEATERS.md)
 *   0F 10 / 11 / 12  simplex / DUP- / DUP+ (the application's key dupdir; split goes off, as stock); 0F read 11 / 12 while a duplex is set
 *   0C / 0D          read / send the duplex offset: 3 bytes, 100 Hz .. 9.9999 MHz, the RG's order (1 kHz | 100 Hz, 100 kHz | 10 kHz,
 *                    0 | 1 MHz); open705 keeps it in kHz: a 100 Hz digit != 0 is FA
 *   08               FB (open705 has no memory MODE: a channel is recalled into the VFO); 08 0000..0099 selects the channel and, when it
 *                    holds one, recalls it; 08 A0 0000 (memory group 00) FB, other groups FA
 *   09 / 0A / 0B     write the VFO into the selected channel (its name kept) / recall it into the VFO / clear it
 *   1A 00 gggg cccc  the memory contents (RG p. 17): group 0000 only, channel 0000..0099; read: the RG's 111 data bytes or FF (blank); write:
                    the same, FF = clear. open705 keeps no split / select memory, call signs or DV squelch (read: 0 / spaces; the
 *                    transmit block = the receive one); a write with split ON is FA, its transmit block is not kept */
static void dup_ofs_out(uint8_t *o, unsigned u) { bcdle(o, u, 3); }                  /* u = 100 Hz units, < 100000 */
static void tone3(uint8_t *o, unsigned dhz) { o[0] = 0; o[1] = bcd(dhz / 100u); o[2] = bcd(dhz % 100u); }
static int untone3(const uint8_t *p) { long v = p[0] ? -1 : unbcdbe(p + 1, 2); return (int)v; }
static void dcs3(uint8_t *o, const struct memch *m) { o[0] = (uint8_t)(m->pol << 4 | m->pol); o[1] = (uint8_t)((m->dcs >> 6) & 7); o[2] = (uint8_t)(((m->dcs >> 3) & 7) << 4 | (m->dcs & 7)); }
static int mem_body(uint8_t *o, const struct memch *m)                                /* bytes 6 .. 52 of the RG (47) */
{
    int mo = m->mode < sizeof api2civ ? api2civ[m->mode] : 0x05;
    bcdle(o, m->hz, 5); o[5] = (uint8_t)mo; o[6] = m->fil; o[7] = (uint8_t)is_data(m->mode); o[8] = (uint8_t)(m->dup << 4 | m->tmode); o[9] = 0;
    tone3(o + 10, m->rtone); tone3(o + 13, m->ctone); dcs3(o + 16, m); o[19] = 0;
    dup_ofs_out(o + 20, (unsigned)m->ofs / 100u);
    for (int i = 23; i < 47; i++) o[i] = ' ';
    return 47;
}
static int mem_parse(const uint8_t *d, struct memch *m)                               /* bytes 6 .. 52 -> m: 0 ok */
{
    int64_t hz = unbcdle(d, 5); int api = civ2api(d[5], d[7] == 1), rt = untone3(d + 10), ct = untone3(d + 13); long u = unbcdle(d + 20, 3);
    memset(m, 0, sizeof *m);
    if (hz < 0 || hz > 0x7FFFFFFF || !o705_rx_ok((uint32_t)hz) || api < 0 || api == O705_MODE_DV || d[6] < 1 || d[6] > 3 || d[7] > 1 || (d[8] >> 4) > 2 || (d[8] & 15) > 3) return -1;
    if (rt < 0 || ct < 0 || d[16] > 0x11 || (d[16] >> 4) != (d[16] & 15) || d[17] > 7 || (d[18] >> 4) > 7 || (d[18] & 15) > 7 || u < 0 || u >= 100000) return -1;
    m->hz = (uint32_t)hz; m->mode = (uint8_t)api; m->fil = d[6]; m->dup = d[8] >> 4; m->tmode = d[8] & 15; m->rtone = (uint16_t)rt; m->ctone = (uint16_t)ct;
    m->pol = d[16] & 1; m->dcs = (uint16_t)(d[17] << 6 | (d[18] >> 4) << 3 | (d[18] & 15)); m->ofs = (int32_t)(u * 100);
    m->used = 1;
    return 0;
}
static int dcs_bits(int digits) { return digits < 0 ? 0 : (digits / 100 % 10) << 6 | (digits / 10 % 10) << 3 | (digits % 10); }   /* 23 ("023") -> 9 bits */
static int vfo_mem(const struct o705_state *st, struct memch *m)                      /* 09: the VFO as a channel (the application's duplex / tones) */
{
    int t = akey("fmtmode"), ct = akey("fmtone"), dd = akey("fmdcs"), pl = akey("fmdcsp"), dir = akey("dupdir"), of = akey("dupofs");
    memset(m, 0, sizeof *m);
    if (!st || t < 0 || ct < 0 || dir < 0 || of < 0 || st->mode == O705_MODE_DV) return -1;
    m->hz = st->hz; m->mode = st->mode; m->fil = st->filter >= 1 && st->filter <= 3 ? st->filter : 1; m->dup = (uint8_t)dir; m->ofs = of * 1000;
    m->tmode = (uint8_t)t; m->rtone = m->ctone = (uint16_t)ct; m->dcs = (uint16_t)dcs_bits(dd); m->pol = pl == 1; m->used = 1;
    return 0;
}
static int bcd2ch(const uint8_t *p) { int a = unbcd(p[0]), b = unbcd(p[1]); return a < 0 || b < 0 ? -1 : a * 100 + b; }
static int fm_cmd(struct ext_sess *s, uint8_t from, uint8_t c, const uint8_t *d, int dn, const struct o705_state *st)   /* 1 = answered */
{
    uint8_t r[128]; int ch; struct memch m;
    switch (c) {
    case 0x0F:
        if (dn == 0) { int dir = akey("dupdir"); r[0] = 0x0F; r[1] = (vfo_state_bits() & O705_SV_SPLIT) ? 0x01 : dir == 1 ? 0x11 : dir == 2 ? 0x12 : 0x00; reply(s, from, r, 2); return 1; }
        if (dn == 1 && d[0] >= 0x10 && d[0] <= 0x12) {
            if (akey_put(s, "dupdir", d[0] - 0x10)) break;
            if ((vfo_state_bits() & O705_SV_SPLIT) && vfo_op(s, O705_VOP_SPLIT, 0, 0) != O705_OK) break;
            ok_(s, from); return 1;
        }
        return 0;
    case 0x0C: {
        int k = akey("dupofs");
        if (dn || k < 0 || k > 9999) break;
        r[0] = 0x0C; dup_ofs_out(r + 1, (unsigned)k * 10u); reply(s, from, r, 4); return 1; }
    case 0x0D: {
        long u = dn == 3 ? unbcdle(d, 3) : -1;
        if (u < 0 || u >= 100000 || u % 10 || akey_put(s, "dupofs", (int)(u / 10))) break;
        ok_(s, from); return 1; }
    case 0x08:
        if (dn == 0) { ok_(s, from); return 1; }
        if (dn == 3 && d[0] == 0xA0) { if (bcd2ch(d + 1) != 0 || !ctrl(s)) break; ok_(s, from); return 1; }   /* (memory group 00 only) */
        if (dn != 2 || (ch = bcd2ch(d)) < 0 || ch >= memch_n() || !ctrl(s)) break;
        memch_select(ch);
        if (memch_get(ch)->used && memch_recall(ch)) break;
        ok_(s, from); return 1;
    case 0x09:
        if (dn || !ctrl(s) || vfo_mem(st, &m)) break;
        memcpy(m.name, memch_get(memch_sel())->name, sizeof m.name);               /* (the channel's name stays) */
        memch_set(memch_sel(), &m); ok_(s, from); return 1;
    case 0x0A:
        if (dn || !ctrl(s) || memch_recall(memch_sel())) break;
        ok_(s, from); return 1;
    case 0x0B:
        if (dn || !ctrl(s)) break;
        memch_set(memch_sel(), 0); ok_(s, from); return 1;
    case 0x1A: {
        const struct memch *p;
        if (dn < 5 || d[0] != 0x00) return 0;
        if (bcd2ch(d + 1) != 0 || (ch = bcd2ch(d + 3)) < 0 || ch >= memch_n()) break;
        p = memch_get(ch);
        if (dn == 5) {                                                               /* read */
            int k = 0;
            r[k++] = 0x1A; r[k++] = 0x00; memcpy(r + k, d + 1, 4); k += 4;
            if (!p->used) { r[k++] = 0xFF; reply(s, from, r, k); return 1; }
            r[k++] = 0x00;                                                          /* (split OFF, no select memory) */
            k += mem_body(r + k, p); k += mem_body(r + k, p);
            for (int i = 0; i < 16; i++) r[k + i] = p->name[i] ? (uint8_t)p->name[i] : ' ';
            k += 16;
            reply(s, from, r, k); return 1;
        }
        if (dn == 6 && d[5] == 0xFF) { if (!ctrl(s)) break; memch_set(ch, 0); ok_(s, from); return 1; }   /* clear */
        if (dn != 5 + 1 + 47 + 47 + 16 || (d[5] & 0x0F) || mem_parse(d + 6, &m) || !ctrl(s)) break;
        {
            int L = 16;
            while (L > 0 && (d[5 + 1 + 94 + L - 1] == ' ' || !d[5 + 1 + 94 + L - 1])) L--;
            for (int i = 0; i < L; i++) { uint8_t x = d[5 + 1 + 94 + i]; if (x < 0x20 || x > 0x7E || x == ',' || x == '"') { fa(s, from); return 1; } m.name[i] = (char)x; }
        }
        memch_set(ch, &m); ok_(s, from); return 1; }
    }
    fa(s, from);
    return 1;
}
/* ---- one frame: f = FE FE to from cmd ... (FD stripped), n bytes */
static void frame(struct ext_sess *s, const uint8_t *f, int n)
{
    uint8_t to = f[2], from = f[3], c = f[4], r[96];
    const uint8_t *d = f + 5; int dn = n - 5;
    const struct o705_state *st = ext_last_state();
    const struct o705_meter *mt = ext_last_meter();
    if (to != civ_cfg.addr && to != 0x00) return;
    s->civ.frames++;
    if (s->lease) s->lease_until = ms_now() + s->lease_ttl;
    if ((c == 0x0F || c == 0x0C || c == 0x0D || (c >= 0x08 && c <= 0x0B) || c == 0x1A) && fm_cmd(s, from, c, d, dn, st)) return;   /* 20261225: duplex, memories */
    switch (c) {
    case 0x00:                                                                       /* 20261223v04: a transceive frame from the controller = set, no reply */
        if (dn >= 4 && dn <= 6 && set_wire_freq(s, unbcdle(d, dn), 0) == O705_OK) quiet(s);
        return;
    case 0x01:
        if ((dn == 1 || dn == 2) && st && set_mode(s, civ2api(d[0], 0), dn == 2 ? d[1] : 1) == O705_OK) quiet(s);
        return;
    case 0x03:                                                                       /* read frequency */
        if (dn || !st) break;
        r[0] = 0x03; reply(s, from, r, 1 + freq_out(r + 1, rep_hz(st->hz))); return;
    case 0x05:                                                                       /* set frequency */
        if (dn < 4 || dn > 6) break;
        if (set_wire_freq(s, unbcdle(d, dn), 0) != O705_OK) break;
        ok_(s, from); return;
    case 0x04:                                                                       /* read mode */
        if (dn || !st || st->mode >= sizeof api2civ) break;
        r[0] = 0x04; r[1] = api2civ[st->mode]; r[2] = st->filter ? st->filter : 1; reply(s, from, r, 3); return;
    case 0x06:                                                                       /* set mode [filter] */
        if ((dn != 1 && dn != 2) || !st) break;
        if (set_mode(s, civ2api(d[0], 0), dn == 2 ? d[1] : (st->filter ? st->filter : 1)) != O705_OK) break;
        ok_(s, from); return;
    case 0x10: {                                                                     /* 20261223v04: tuning step 00..13 */
        int x;
        if (dn == 0) { if ((x = idx(t_step, 14, akey("step"))) < 0) break; r[0] = 0x10; r[1] = bcd((unsigned)x); reply(s, from, r, 2); return; }
        if (dn == 1 && (x = unbcd(d[0])) >= 0 && x <= 13 && !akey_put(s, "step", t_step[x])) { ok_(s, from); return; }
        break; }
    case 0x1A:
        if (dn >= 1 && d[0] == 0x06) {                                               /* data mode */
            if (!st || st->mode >= sizeof api2civ) break;
            if (dn == 1) { r[0] = 0x1A; r[1] = 0x06; r[2] = (uint8_t)is_data(st->mode); r[3] = is_data(st->mode) ? (st->filter ? st->filter : 1) : 0; reply(s, from, r, 4); return; }
            if (dn == 2 || dn == 3) {
                int on = d[1], fil = dn == 3 && d[2] ? d[2] : (st->filter ? st->filter : 1);
                if (on > 1) break;
                if (set_mode(s, civ2api(api2civ[st->mode], on), fil) != O705_OK) break;
                ok_(s, from); return;
            }
        }
        if (dn >= 3 && d[0] == 0x05) {                                               /* 20261223v04: SET items (set05) */
            int a = unbcd(d[1]), b = unbcd(d[2]), k;
            if (a < 0 || b < 0) break;
            k = set05(s, (unsigned)(a * 100 + b), d + 3, dn - 3, r + 4);
            if (k < 0) break;
            if (dn > 3) { ok_(s, from); return; }
            r[0] = 0x1A; r[1] = 0x05; r[2] = d[1]; r[3] = d[2]; reply(s, from, r, 4 + k); return;
        }
        if (dn == 1 && d[0] == 0x0B) { r[0] = 0x1A; r[1] = 0x0B; r[2] = (uint8_t)pw_on_pack(); reply(s, from, r, 3); return; }   /* power supply */
        break;
    case 0x25: {                                                                     /* selected (00) / unselected (01) VFO frequency */
        struct o705_vfo v;
        if (dn < 1 || d[0] > 0x01 || !st) break;
        if (dn == 1) { vfo_get(&v); r[0] = 0x25; r[1] = d[0]; reply(s, from, r, 2 + freq_out(r + 2, rep_hz(d[0] ? v.uhz : st->hz))); return; }
        if ((dn == 6 || dn == 7) && set_wire_freq(s, unbcdle(d + 1, dn - 1), d[0]) == O705_OK) { ok_(s, from); return; }
        break; }
    case 0x26: {                                                                     /* selected (00) / unselected (01) VFO mode, data, filter */
        struct o705_vfo v; int m, fl;
        if (dn < 1 || d[0] > 0x01 || !st) break;
        vfo_get(&v);
        m = d[0] ? v.umode : st->mode; fl = d[0] ? v.ufilter : st->filter;
        if (fl < 1 || fl > 3) fl = 1;
        if (m >= (int)sizeof api2civ) break;
        if (dn == 1) { r[0] = 0x26; r[1] = d[0]; r[2] = api2civ[m]; r[3] = (uint8_t)is_data(m); r[4] = (uint8_t)fl; reply(s, from, r, 5); return; }
        if (dn >= 2 && dn <= 4 && (dn < 3 || d[2] <= 1)
            && set_mode_v(s, civ2api(d[1], dn >= 3 ? d[2] : 0), dn == 4 && d[3] ? d[3] : fl, d[0]) == O705_OK) { ok_(s, from); return; }
        break; }
    case 0x21: {                                                                     /* 0.9: RIT / dTX shift (00), RIT on (01), dTX on (02) */
        struct o705_vfo v;
        if (dn < 1 || d[0] > 0x02) break;
        vfo_get(&v);
        if (d[0] == 0x00) {
            unsigned a = (unsigned)(v.shift_hz < 0 ? -v.shift_hz : v.shift_hz);
            if (dn == 1) { r[0] = 0x21; r[1] = 0x00; r[2] = bcd(a % 100u); r[3] = bcd(a / 100u); r[4] = v.shift_hz < 0; reply(s, from, r, 5); return; }
            if (dn == 4 && d[3] <= 1) {
                int lo = unbcd(d[1]), hi = unbcd(d[2]);
                if (lo < 0 || hi < 0) break;
                if (vfo_op(s, O705_VOP_SHIFT, 0, (d[3] ? -1 : 1) * (hi * 100 + lo)) == O705_OK) { ok_(s, from); return; }
            }
            break;
        }
        if (dn == 1) { r[0] = 0x21; r[1] = d[0]; r[2] = (v.flags & (d[0] == 1 ? O705_SV_RIT : O705_SV_DTX)) ? 1 : 0; reply(s, from, r, 3); return; }
        if (dn == 2 && d[1] <= 1 && vfo_op(s, d[0] == 1 ? O705_VOP_RIT : O705_VOP_DTX, d[1], 0) == O705_OK) { ok_(s, from); return; }
        break; }
    case 0x1C:                                                                       /* PTT, XFC, the transmit frequency */
        if (dn == 1 && d[0] == 0x02) { r[0] = 0x1C; r[1] = 0x02; r[2] = (vfo_state_bits() & O705_SV_XFC) ? 1 : 0; reply(s, from, r, 3); return; }
        if (dn == 2 && d[0] == 0x02 && d[1] <= 1 && vfo_op(s, O705_VOP_XFC, d[1], 0) == O705_OK) { ok_(s, from); return; }
        if (dn == 1 && d[0] == 0x03) { r[0] = 0x1C; r[1] = 0x03; reply(s, from, r, 2 + freq_out(r + 2, rep_hz(vfo_tx_hz()))); return; }
        if (dn < 1 || d[0] != 0x00) break;
        if (dn == 1) { r[0] = 0x1C; r[1] = 0x00; r[2] = tx_dbg_state == 2 ? 1 : 0; reply(s, from, r, 3); return; }
        if (dn == 2 && d[1] == 1) { if (ptt_on(s) == O705_OK) { ok_(s, from); return; } break; }
        if (dn == 2 && d[1] == 0) { ptt_off(s); ok_(s, from); return; }
        break;
    case 0x15:                                                                       /* meters, squelch */
        if (dn != 1 || !st) break;
        r[0] = 0x15; r[1] = d[0];
        if (d[0] == 0x01) { r[2] = (st->flags & O705_ST_SQL_OPEN) ? 1 : 0; reply(s, from, r, 3); return; }
        if (d[0] == 0x05) { r[2] = (st->flags & O705_ST_SQL_OPEN) && (!(st->flags & O705_ST_TSQL) || (st->flags & O705_ST_TONE)) ? 1 : 0; reply(s, from, r, 3); return; }
        if (!mt) break;
        if (d[0] == 0x02) bcd4(r + 2, smeter(mt, st->hz));
        else if (d[0] == 0x11) bcd4(r + 2, tx_dbg_state == 2 ? po_scale(mt->po_x10w) : 0u);
        else if (d[0] == 0x12) bcd4(r + 2, tx_dbg_state == 2 ? swr_scale(mt->swr_x100) : 0u);
        else if (d[0] == 0x15) bcd4(r + 2, vd_scale(mt->vd_mv));
        else if (d[0] == 0x13) bcd4(r + 2, tx_dbg_state == 2 ? (mt->alc >= 1023u ? 120u : mt->alc * 120u / 1023u) : 0u);   /* 20261223v04: ALC 0000..0120 (the raw 0..1023 of EV_METER) */
        else if (d[0] == 0x16) bcd4(r + 2, mt->id_ma <= 2000u ? mt->id_ma * 121u / 2000u : mt->id_ma >= 4000u ? 241u : 121u + (mt->id_ma - 2000u) * 120u / 2000u);   /* Id: 0121 2 A, 0241 4 A */
        else break;
        reply(s, from, r, 4); return;
    case 0x14:                                                                       /* levels */
        if (dn >= 1 && d[0] == 0x0B) {                                               /* 20261219v15: MIC gain of the current slot */
            if (dn == 1 && tx_micgain_civ(0, 0) >= 0) { r[0] = 0x14; r[1] = 0x0B; bcd4(r + 2, (unsigned)tx_micgain_civ(0, 0)); reply(s, from, r, 4); return; }
            if (dn == 3) {
                int v = unbcd4(d + 1);
                if (v < 0 || v > 255 || !ctrl(s) || tx_micgain_civ(1, (unsigned)v)) break;
                ok_(s, from); return;
            }
            break;
        }
        if (dn >= 1 && d[0] >= 0x01 && d[0] <= 0x03) {                               /* 20261220v69: AF / RF gain / SQL 0000..0255 */
            static const uint16_t lt[3] = { O705_MSG_SET_AF, O705_MSG_SET_RF, O705_MSG_SET_SQL };
            if (dn == 1 && rx_level(d[0]) >= 0) { r[0] = 0x14; r[1] = d[0]; bcd4(r + 2, (unsigned)rx_level(d[0])); reply(s, from, r, 4); return; }
            if (dn == 3) {
                int v = unbcd4(d + 1);
                if (v < 0 || v > 255 || set_u8(s, lt[d[0] - 1], v) != O705_OK) break;
                ok_(s, from); return;
            }
            break;
        }
        if (dn >= 1 && (d[0] == 0x09 || d[0] == 0x0C || d[0] == 0x19)) {            /* 20261223v04: CW pitch, keying speed, backlight (application) */
            const char *k = d[0] == 0x09 ? "cwpitch" : d[0] == 0x0C ? "cwwpm" : "bl";
            int a = akey(k), v;
            r[0] = 0x14; r[1] = d[0];
            if (dn == 1) {
                if (a == -9999999) break;
                if (d[0] == 0x09) v = (((a - 300) / 5) * 255 + 60) / 120;          /* 300..900 Hz in 5 Hz steps: 0000 300, 0128 600, 0255 900 */
                else if (d[0] == 0x0C) v = a <= 6 ? 0 : a >= 48 ? 255 : ((a - 6) * 255 + 21) / 42;   /* 6..48 WPM (open705 5..50: shown at the ends) */
                else v = lvl_of(a);
                if (v < 0 || v > 255) break;
                bcd4(r + 2, (unsigned)v); reply(s, from, r, 4); return;
            }
            if (dn != 3 || (v = unbcd4(d + 1)) < 0 || v > 255) break;
            if (d[0] == 0x09) a = 300 + 5 * ((v * 120 + 127) / 255);
            else if (d[0] == 0x0C) a = 6 + (v * 42 + 127) / 255;
            else { a = pct_of(v); if (a < 1) break; }                                /* (open705's backlight: 1..100 %) */
            if (akey_put(s, k, a)) break;
            ok_(s, from); return;
        }
        if (dn < 1 || d[0] != 0x0A) break;
        if (dn == 1) { r[0] = 0x14; r[1] = 0x0A; bcd4(r + 2, s->civ.rfpwr); reply(s, from, r, 4); return; }
        if (dn == 3) {
            int v = unbcd4(d + 1);
            if (v < 0 || v > 255) break;                                             /* (20261223v04: refused, no longer clamped) */
            s->civ.rfpwr = (uint8_t)v;
            if (s->civ.ptt_want && tx_dbg_state == 2 && st && arm(s, st) != O705_OK) break;   /* keyed: the new power now (TX_ARM while ON) */
            ok_(s, from); return;
        }
        break;
    case 0x11:                                                                       /* 20261220v69: attenuator 00 off / 20 = 20 dB */
        if (!st) break;
        if (dn == 0) { r[0] = 0x11; r[1] = (st->flags & O705_ST_ATT) ? 0x20 : 0x00; reply(s, from, r, 2); return; }
        if (dn == 1 && (d[0] == 0x00 || d[0] == 0x20) && set_u8(s, O705_MSG_SET_ATT, d[0] ? 1 : 0) == O705_OK) { ok_(s, from); return; }
        break;
    case 0x16: {                                                                     /* 20261220v69: 02 preamp, 12 AGC, 22 NB, 40 NR; 47 BK-IN */
        int cur, v = -1; uint16_t t;
        if (dn < 1 || dn > 2 || !st) break;
        if (d[0] == 0x42 || d[0] == 0x43 || d[0] == 0x4B || d[0] == 0x5D) {        /* 20261223v04: FM tone modes (MENU > Receiver > FM tone mode) */
            int fm = akey("fmtmode"), want = d[0] == 0x42 ? 1 : d[0] == 0x43 ? 2 : 3;
            if (fm < 0 || fm > 3) break;
            r[0] = 0x16; r[1] = d[0];
            if (dn == 1) { r[2] = (uint8_t)(d[0] == 0x5D ? fm : fm == want); reply(s, from, r, 3); return; }
            if (d[0] == 0x5D) { if (d[1] > 3 || akey_put(s, "fmtmode", d[1])) break; ok_(s, from); return; }   /* (06..09 split TX / RX tones: not in open705) */
            if (d[1] > 1) break;
            if (d[1] ? akey_put(s, "fmtmode", want) : fm == want ? akey_put(s, "fmtmode", 0) : !ctrl(s)) break;
            ok_(s, from); return;
        }
        if (d[0] == 0x47) {                                                          /* 20261223v04: 00 off, 01 semi (02 full: not in open705) */
            int b = akey("cwbkin");
            if (b < 0) break;
            if (dn == 1) { r[0] = 0x16; r[1] = 0x47; r[2] = b > 0; reply(s, from, r, 3); return; }
            if (d[1] > 1) break;
            if (d[1] == (b > 0) ? !ctrl(s) : akey_put(s, "cwbkin", d[1] ? 30 : 0)) break;   /* (on: 300 ms, the delay MENU sets) */
            ok_(s, from); return;
        }
        switch (d[0]) {
        case 0x02: t = O705_MSG_SET_PREAMP; cur = (st->flags & O705_ST_PRE2) ? 2 : (st->flags & O705_ST_PRE1) ? 1 : 0; if (dn == 2 && d[1] <= 2) v = d[1]; break;
        case 0x12: t = O705_MSG_SET_AGC; cur = (st->flags & O705_ST_AGC_MASK) >> 8; if (dn == 2 && d[1] <= 3) v = d[1]; break;   /* (00 = AGC off: open705) */
        case 0x22: t = O705_MSG_SET_NB; cur = (st->flags & O705_ST_NB) != 0; if (dn == 2 && d[1] <= 1) v = d[1] ? 5 : 0; break;   /* (levels as the UI's key) */
        case 0x40: t = O705_MSG_SET_NR; cur = (st->flags & O705_ST_NR) != 0; if (dn == 2 && d[1] <= 1) v = d[1] ? 8 : 0; break;
        default: t = 0; cur = 0; break;
        }
        if (!t) break;
        if (dn == 1) { r[0] = 0x16; r[1] = d[0]; r[2] = (uint8_t)cur; reply(s, from, r, 3); return; }
        if (v >= 0 && set_u8(s, t, v) == O705_OK) { ok_(s, from); return; }
        break; }
    case 0x1B: {                                                                     /* 20261223v04: tone / TSQL frequency (one tone in open705), DTCS */
        int t;
        if (dn < 1) break;
        r[0] = 0x1B; r[1] = d[0];
        if (d[0] == 0x00 || d[0] == 0x01) {
            if (dn == 1) { if ((t = akey("fmtone")) < 0 || t > 9999) break; r[2] = 0; r[3] = bcd((unsigned)t / 100u); r[4] = bcd((unsigned)t % 100u); reply(s, from, r, 5); return; }
            if ((dn != 3 && dn != 4) || (dn == 4 && d[1])) break;
            if ((t = (int)unbcdbe(d + dn - 2, 2)) < 0 || akey_put(s, "fmtone", t)) break;   /* (refused unless one of the 50 tones) */
            ok_(s, from); return;
        }
        if (d[0] == 0x02) {
            int c_ = akey("fmdcs"), inv = akey("fmdcsp");
            if (c_ < 0 || inv < 0) break;
            if (dn == 1) { r[2] = (uint8_t)(inv << 4 | inv); r[3] = (uint8_t)(c_ / 100); r[4] = (uint8_t)((c_ / 10 % 10) << 4 | c_ % 10); reply(s, from, r, 5); return; }
            if (dn != 4 || (d[1] >> 4) > 1 || (d[1] >> 4) != (d[1] & 15) || d[2] > 7 || (d[3] >> 4) > 7 || (d[3] & 15) > 7) break;   /* (one polarity for TX and RX) */
            if (akey_put(s, "fmdcs", d[2] * 100 + (d[3] >> 4) * 10 + (d[3] & 15)) || akey_put(s, "fmdcsp", d[1] & 1)) break;
            ok_(s, from); return;
        }
        break; }
    case 0x23:                                                                       /* 20261223v04: 23 01 GPS select (= 1A 05 0281; 03 Manual: not in open705) */
        if (dn >= 1 && d[0] == 0x01) { int k = set05(s, 281, d + 1, dn - 1, r + 2); if (k < 0) break; if (dn > 1) { ok_(s, from); return; } r[0] = 0x23; r[1] = 0x01; reply(s, from, r, 2 + k); return; }
        break;
    case 0x19:                                                                       /* ID */
        if (dn != 1 || d[0] != 0x00) break;
        r[0] = 0x19; r[1] = 0x00; r[2] = civ_cfg.addr; reply(s, from, r, 3); return;
    case 0x0F:                                                                       /* split (0.9: rtcore/vfo.c) */
        if (dn == 0) { r[0] = 0x0F; r[1] = (vfo_state_bits() & O705_SV_SPLIT) ? 0x01 : 0x00; reply(s, from, r, 2); return; }
        if (dn == 1 && d[0] <= 0x01 && vfo_op(s, O705_VOP_SPLIT, d[0], 0) == O705_OK) { ok_(s, from); return; }
        break;
    case 0x07:                                                                       /* VFO mode / select / exchange / equalize (0.9) */
        if (dn == 0) { ok_(s, from); return; }
        if (dn != 1) break;
        if (d[0] <= 0x01 && vfo_op(s, O705_VOP_SELECT, d[0], 0) == O705_OK) { ok_(s, from); return; }
        if (d[0] == 0xB0 && vfo_op(s, O705_VOP_SWAP, 0, 0) == O705_OK) { ok_(s, from); return; }
        if (d[0] == 0xA0 && vfo_op(s, O705_VOP_EQUAL, 0, 0) == O705_OK) { ok_(s, from); return; }
        break;
    case CIV_X_CMD:                                                                  /* 20261223v04: the open705 extension */
        if (x_cmd(s, from, d, dn, r) || (dn >= 1 && dg_cmd(s, from, d, dn, r))) return;
        break;
    }
    fa(s, from);
}

void civ_start(struct ext_sess *s)
{
    memset(&s->civ, 0, sizeof s->civ);
    s->civ.rfpwr = 26;                                                               /* 10 % */
    s->civ.tv_act = (int8_t)app_civ_xv_active();
}
static int echo_on(const struct ext_sess *s)                                         /* 20261223v04: USB (usb1, the console fallback) / Bluetooth SPP */
{
    const char *n = s->link->name;
    return n[0] == 'b' ? civ_cfg.btecho : (n[0] == 'u' || n[0] == 'c') ? civ_cfg.echo : 0;
}
void civ_rx(struct ext_sess *s, const uint8_t *b, int n)
{
    struct civ_st *c = &s->civ;
    for (int i = 0; i < n; i++) {
        uint8_t x = b[i];
        if (c->n < 2) { if (x == 0xFE) c->f[c->n++] = x; else c->n = 0; continue; }
        if (c->n == 2 && x == 0xFE) continue;                                        /* a longer preamble */
        if (x == 0xFC) { c->n = 0; c->bad++; continue; }                             /* jam */
        if (x == 0xFD) {
            if (c->n >= 5) {
                if (echo_on(s) && s->link->space() > c->n) { s->link->write(c->f, c->n); s->link->write(&x, 1); }   /* echo back: the frame first */
                frame(s, c->f, c->n);
            } else c->bad++;
            c->n = 0; continue;
        }
        if (x == 0xFE) { c->n = 0; c->bad++; c->f[c->n++] = x; continue; }          /* a new frame inside an old one */
        if (c->n < sizeof c->f) c->f[c->n++] = x; else { c->n = 0; c->bad++; }
    }
}
static void transceive(struct ext_sess *s, uint32_t now)                             /* 20261223v04: 00 / 01 on a change */
{
    struct civ_st *c = &s->civ;
    const struct o705_state *st = ext_last_state();
    uint64_t hz; uint8_t m, fl, f[8]; int q;
    if (!st || st->mode >= sizeof api2civ) return;
    if (app_civ_xv_active() != c->tv_act) { c->tv_act = (int8_t)app_civ_xv_active(); c->tv_hold_hz = st->hz; c->t_hold = now + 1000u; if (!c->t_hold) c->t_hold = 1; }
    if (c->t_hold) {                                                                 /* (a TRV band changed: the offset is new, the dial not yet) */
        if ((int32_t)(now - c->t_hold) < 0 && st->hz == c->tv_hold_hz) return;
        c->t_hold = 0;
    }
    hz = rep_hz(st->hz); m = api2civ[st->mode]; fl = st->filter ? st->filter : 1;
    if (c->tv_ok && hz == c->tv_hz && m == c->tv_mode && fl == c->tv_fil) return;
    q = c->t_quiet && (int32_t)(now - c->t_quiet) < 0;
    if (c->tv_ok && civ_cfg.trv && !q) {
        uint8_t to = 0x00;
        if (hz != c->tv_hz) { f[0] = 0x00; reply(s, to, f, 1 + freq_out(f + 1, hz)); c->tv_sent++; }
        if (m != c->tv_mode || fl != c->tv_fil) { f[0] = 0x01; f[1] = m; f[2] = fl; reply(s, to, f, 3); c->tv_sent++; }
    }
    c->tv_hz = hz; c->tv_mode = m; c->tv_fil = fl; c->tv_ok = 1;
}
void civ_poll(struct ext_sess *s)
{
    struct civ_st *c = &s->civ;
    uint32_t now = ms_now();
    transceive(s, now);
    dg_push(s);
    if (c->ptt_want) {
        if (!s->lease || now - s->last_rx >= CIV_SILENT || tx_dbg_state != 2) {
            log_printf("civ: %s: PTT given up (%s)", s->link->name, !s->lease ? "lease gone" : tx_dbg_state != 2 ? "the transmitter went off" : "no CI-V byte for 15 s");
            c->ptt_want = 0;
            if (cmd(s, O705_MSG_TX_ABORT, 0, 0, 0) != O705_OK) { }
        } else if (now - c->t_hb >= CIV_HB_MS) {
            int r = cmd(s, O705_MSG_TX_HEARTBEAT, 0, 0, 0);
            c->t_hb = now;
            if (r != O705_OK) { log_printf("civ: %s: heartbeat refused (%d): PTT given up", s->link->name, r); c->ptt_want = 0; }
        }
    }
    if (c->t_abort && (int32_t)(now - c->t_abort) >= 0) {
        c->t_abort = 0;
        if (!c->ptt_want && tx_dbg_state) { int r = cmd(s, O705_MSG_TX_ABORT, 0, 0, 0); (void)r; }
    }
}
void civ_end(struct ext_sess *s) { (void)s; vfo_xfc_drop(); }
