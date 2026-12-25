/* open705 product firmware - the CC3120 WLAN driver (M4 WP-C, docs/M4_PLAN.md): main/diag/m_wlan.c compiled into this image by
 * inclusion (not copied, not changed; as usbcon.c does with main/diag/lib/usb0.c), plus the non-blocking layer the main loop needs
 * (wlan.h wli_*). diag's driver waits for the network in its public calls (wlan_start ~1.5 s for InitComplete, wlan_connect
 * until DHCP is done); here the same static steps of the driver are taken one at a time:
 *   - power-up: supply / reset / nHIB as the stock sequence (x_start), but every wait is a state the next pass looks at;
 *   - join: sl_WlanConnect sent, its 4-byte response taken (one command round trip); "connected" / "IPv4 acquired" /
 *     "disconnected" arrive later as events (wl_event), read by wli_pump() from the main loop;
 *   - sockets: accept / recv requests stay pending in the module (answered by events), a send goes only while the module has
 *     transmit buffers (no tx_room() wait).
 * Every buffer that held the passphrase (the command's descriptor on the stack, txm) is wiped before wli_join() returns.
 * No rt.h here (m_wlan.c's static power_off() clashes with it): the product's driver header rtcore/drvenv/diag.h comes first and
 * its include guard (DIAG_H, the same as main/diag/diag.h) keeps diag's own header out. Emulator-verified only (cc3120_net); on the
 * radio only power-up and the version read have run (docs/M4_PLAN.md facts). */
#include "drvenv/diag.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#define BF_QUICK 2u                         /* (diag.h's: r0 bit 1, only shortens the power-down wait) */
extern uint32_t boot_flags;
#include "../../diag/m_wlan.c"
#include "wlan.h"

/* v26: commands whose answer is awaited by later passes (the join, the address read: 295 / 168 ms in one pass on the owner's radio).
 * One at a time; while one waits every other driver call is refused (WL_E_BUSY): the module answers one command at a time and
 * the driver has one answer slot (exp_*). */
static uint8_t ac_busy;
void wli_async_abort(void);
#undef API
#define API(call) do { int r_; if (in_drv || ac_busy) return WL_E_BUSY; in_drv = 1; power_check(); r_ = (call); in_drv = 0; return r_; } while (0)

/* diag's application layer (m_wlan_app.c: TCP console service) is not part of the product */
void wlan_con_reset(void) { }
void wlan_con_step(void) { }

static void wipe(void *p, int n) { volatile uint8_t *v = p; while (n-- > 0) *v++ = 0; }

/* ---- power-up in steps. 20261216v04: the role follows MENU > WLAN > Mode (wli_want): after InitComplete, when the module's role
 * is not the wanted one (its flash keeps the last role) or the access point is wanted (its settings are written at every start:
 * SSID, security, password, channel, DHCP pool, address - as stock's FUN_2024f34c and diag's x_ap_start), the commands go one per
 * step (PW_CFG), then the restart that makes them effective, in steps too (sl_Stop, its event, hibernate 50 ms, InitComplete).
 * diag's x_sta_role / x_restart / x_ap_start wait (up to ~3 s): never called here. */
enum { PW_OFF, PW_RESET, PW_NHIB, PW_IRQ, PW_CFG, PW_STOP, PW_STOPW, PW_HIB, PW_UP, PW_DSTOP, PW_DHOLD };   /* (20261216v07: PW_DSTOP / PW_DHOLD = the power-down in steps, wli_power_down) */
static uint8_t pw_st, pw_cfg_i, pw_restarted, want_role, pw_tries, pw_cfgd;
static uint32_t pw_t;
static const char *want_ssid, *want_pass;
static int want_ch;
int wli_pw_step(void) { return pw_st; }    /* (v25) the power-up step (wlansvc's stall report) */
void wli_want(int role, const char *ap_ssid, const char *ap_pass, int ap_ch)
{
    want_role = (uint8_t)(role == WL_ROLE_AP ? WL_ROLE_AP : WL_ROLE_STA);
    want_ssid = ap_ssid; want_pass = ap_pass && ap_pass[0] ? ap_pass : 0; want_ch = ap_ch;
}
static int pw_fail(int r)
{
    in_drv = 0;
    power_off();                            /* nHIB / nRESET low, 200 ms, supply off, pins released (stock FUN_2024eec8) */
    wl.fatal = 0; pw_st = PW_OFF;
    return r < 0 ? r : WL_E_DEVICE;
}
/* the role / access-point commands, one per call: 0 = more, 1 = all sent, < 0 = error */
static int cfg_step(int i)
{
    uint8_t v[4] = { 0, 0, 0, 0 }, b[16];
    int r, kl;
    if (want_role != WL_ROLE_AP) {                      /* station: sl_WlanSetMode only */
        v[0] = WL_ROLE_STA;
        r = wl_basic(0x8CB4, v, 4, 0, 0);
        return r < 0 ? r : 1;
    }
    kl = want_pass ? (int)strlen(want_pass) : 0;
    switch (i) {
    case 0: v[0] = WL_ROLE_AP; r = wl_basic(0x8CB4, v, 4, 0, 0); break;                     /* sl_WlanSetMode AP */
    case 1: r = wl_set(0x8CB5, 0, 0, want_ssid, (int)strlen(want_ssid)); break;            /* AP SSID */
    case 2: v[0] = kl ? WL_SEC_WPA2 : WL_SEC_OPEN; r = wl_set(0x8CB5, 0, 6, v, 1); break;  /* security */
    case 3: r = kl ? wl_set(0x8CB5, 0, 7, want_pass, kl) : 0; wipe(txm, sizeof txm); break;  /* password (the buffer wiped) */
    case 4: r = wl_set(0x8CB5, 0, 4, v, 1); break;                                          /* SSID not hidden */
    case 5: v[0] = (uint8_t)want_ch; r = wl_set(0x8CB5, 0, 3, v, 1); break;                 /* channel */
    case 6: p32(b, 4096); p32(b + 4, (WL_AP_IP & 0xFFFFFF00u) | 10u); p32(b + 8, (WL_AP_IP & 0xFFFFFF00u) | 0x13u);
            r = wl_set(0x9C0B, 2, 0, b, 12); break;                                         /* DHCP server: .10 - .19, 4096 s */
    case 7: p16(b, 60); r = wl_set(0x8CB5, 0, 0x1A, b, 2); break;                           /* station ageing 60 s */
    case 8: v[0] = (uint8_t)(wlan_ap_max_sta >= 1 && wlan_ap_max_sta <= WL_MAX_STA ? wlan_ap_max_sta : 1);
            r = wl_set(0x8CB5, 0, 0x13, v, 1); break;                                       /* maximum stations (stock 1) */
    case 9: r = wl_set(0x8CB5, 1, 0x0B, v, 1); break;                                       /* AP TX power 0 = full */
    default: p32(b, WL_AP_IP); p32(b + 4, 0xFFFFFF00u); p32(b + 8, WL_AP_IP); p32(b + 12, WL_AP_IP);
            r = wl_set(0x8432, 8, 4, b, 16);                                                /* 192.168.59.1 / 24, gateway + DNS itself */
            return r < 0 ? r : 1;
    }
    return r < 0 ? r : 0;
}
int wli_power_step(void)
{
    int r = 0, opt;
    if (in_drv) return 0;
    if (pw_st == PW_DSTOP || pw_st == PW_DHOLD) { (void)wli_down_step(); return 0; }     /* (20261216v07: a power-down in steps ends first) */
    if (pw_st == PW_UP && !wl.up) pw_st = PW_OFF;      /* power_check() saw the supply taken away */
    switch (pw_st) {
    case PW_OFF:
        memset(&wl, 0, sizeof wl);
        memset(socks, 0, sizeof socks);
        exp_op = 0; pw_restarted = 0; pw_tries = 0; pw_cfgd = 0;
        pin_in(2, 5);
        spi_open();
        pin_out(2, 4, 0); pin_out(2, 1, 0); pin_out(2, 0, 1);       /* reset low, hibernate, supply on */
        pw_st = PW_RESET; pw_t = ms_now();
        return 0;
    case PW_RESET:
        if (ms_now() - pw_t < 5u) return 0;
        pin_out(2, 4, 1);
        pw_st = PW_NHIB; pw_t = ms_now();
        return 0;
    case PW_NHIB:
        if (ms_now() - pw_t < 25u) return 0;
        pin_out(2, 1, 1);                                           /* nHIB high: the network processor boots */
        wl.up = 1; init_seen = 0;
        pw_st = PW_IRQ; pw_t = ms_now();
        return 0;
    case PW_IRQ:
        if (!irq_level()) return ms_now() - pw_t >= 3000u ? pw_fail(WL_E_NOIRQ) : 0;   /* (stock waits a fixed 1350 ms; the radio 2026-12-16: 1.45 s in the STA role, longer in the AP role) */
        in_drv = 1;
        r = wl_pump(&init_seen, 200, 0);                            /* the message is waiting: one read */
        if (!r) switch ((uint32_t)init_status) {
            case 0x11111111u: wl.role = WL_ROLE_STA; break;
            case 0x33333333u: wl.role = WL_ROLE_AP; break;
            case 0x55555555u: wl.role = WL_ROLE_P2P; break;
            default: log_printf("wlan: InitComplete status %08x", (uint32_t)init_status); r = WL_E_DEVICE;
        }
        if (!r && !pw_restarted) { opt = 12; r = wl_get(0x8466, 1, &opt, wl.ver, 20); if (r >= 0 && r < 16) r = WL_E_SYNC; }    /* sl_DeviceGet: version */
        if (r >= 0 && !pw_restarted) { opt = 0; r = wl_get(0x8433, 2, &opt, wl.mac, 6); }                                      /* sl_NetCfgGet: MAC */
        in_drv = 0;
        if (r < 0) return pw_fail(r);
        if (wl.role != want_role) {                     /* as stock FUN_2024f34c: SetMode, restart, until the role is the wanted one */
            uint8_t v[4] = { want_role, 0, 0, 0 };
            if (pw_tries >= 3) { log_printf("wlan: module role %u after %u restarts (wanted %u)", wl.role, pw_tries, want_role); return pw_fail(WL_E_DEVICE); }
            log_printf("wlan: module role %u: setting the %s role (restart)", wl.role, want_role == WL_ROLE_AP ? "access point" : "station");
            in_drv = 1; r = wl_basic(0x8CB4, v, 4, 0, 0); in_drv = 0;                   /* sl_WlanSetMode */
            if (r < 0) return pw_fail(r);
            pw_tries++; pw_st = PW_STOP;
            return 0;
        }
        if (want_role == WL_ROLE_AP && !pw_cfgd) {      /* the access point's settings, written in the AP role, then one more restart */
            pw_st = PW_CFG; pw_cfg_i = 1;
            return 0;
        }
        pw_st = PW_UP;
        return 1;
    case PW_CFG:                                        /* one command a step */
        in_drv = 1; r = cfg_step(pw_cfg_i++); in_drv = 0;
        if (r < 0) return pw_fail(r);
        if (r == 1) { pw_cfgd = 1; pw_st = PW_STOP; }
        return 0;
    case PW_STOP:                                       /* the restart as stock's sl_Stop(0) + sl_Start: NO stop command (on the radio a
                                                         * restart after it came back in the old role), nHIB low 20 ms, high, InitComplete */
    case PW_STOPW:
        pin_out(2, 1, 0);                               /* hibernate */
        wl.connected = wl.ip_ok = wl.n_sta = 0;
        memset(wl.sta, 0, sizeof wl.sta);
        memset(socks, 0, sizeof socks);
        exp_op = 0;
        pw_st = PW_HIB; pw_t = ms_now();
        return 0;
    case PW_HIB:
        if (ms_now() - pw_t < 20u) return 0;
        init_seen = 0; pw_restarted = 1;
        pin_out(2, 1, 1);
        pw_st = PW_IRQ; pw_t = ms_now();
        return 0;
    }
    return 1;
}
/* ---- 20261216v07: the power-down in steps (radio 20261216v06: `wlan status` poll max 294901 us - the scan's idle power-down took
 * sl_Stop's response, its "stopped" event and power_off()'s 200 ms reset hold in ONE main-loop pass). The same sequence as diag's x_stop
 * (stop_cmd + power_off), every wait a state with a timer: the stop command is sent (no wait), its response and the event are read by
 * later passes (wl_read, at most 8 messages a pass) for up to PD_STOP_MS, then nHIB / nRESET low, PD_HOLD_MS, supply off. wli_power_off()
 * (MENU > WLAN off, a mode change: measured apart as wlansvc_off_us_max) still does it at once; when a stepped one runs, it ends it. */
#define PD_STOP_MS 1500u
static uint8_t pd_rs[4];
static uint32_t pd_t0;
static int pd_cmd_send(uint16_t op, const void *desc, int dlen, uint8_t *resp, int rmax)   /* wl_cmd's send half: the response is awaited by wl_read */
{
    int tot = (dlen + 3) & ~3, r;
    if (!wl.up) return WL_E_STATE;
    if (wl.fatal) return WL_E_DEVICE;
    txm[0] = 0x21; txm[1] = 0x43; txm[2] = 0x34; txm[3] = 0x12;
    p16(txm + 4, op); p16(txm + 6, (uint32_t)tot);
    memcpy(txm + 8, desc, (size_t)dlen);
    memset(txm + 8 + dlen, 0, (size_t)(tot - dlen));
    exp_op = op & 0x7FFF; exp_buf = resp; exp_max = rmax; exp_done = 0; exp_len = 0; memset(resp, 0, (size_t)rmax);
    if ((r = spi_x(txm, 0, tot + 8)) != 0) { exp_op = 0; return r; }
    wl.n_cmd++;
    return 0;
}
static void pd_hold(void) { pin_out(2, 1, 0); pin_out(2, 4, 0); exp_op = 0; pw_st = PW_DHOLD; pw_t = ms_now(); }   /* nHIB, nRESET low (stock FUN_2024eec8) */
void wli_power_down(void)
{
    wli_async_abort();                                  /* (v26: a join / address answer awaited: forgotten) */
    if (pw_st == PW_DSTOP || pw_st == PW_DHOLD) return;
    if (pw_st == PW_OFF && !wl.up) return;
    pd_t0 = ms_now();
    if (pw_st == PW_UP && wl.up && !wl.fatal && !in_drv) {
        uint8_t d[4] = { 100, 0, 0, 0 };                    /* sl_Stop {u16 Timeout ms, pad} */
        int r;
        stop_seen = 0;
        in_drv = 1; r = pd_cmd_send(0x8473, d, 4, pd_rs, 4); in_drv = 0;
        if (!r) { pw_st = PW_DSTOP; pw_t = ms_now(); return; }
        log_printf("wlan: sl_Stop not sent (%d): powered down without it", r);
    }
    pd_hold();
}
int wli_down_step(void)                                     /* 1 = the module is off (or never was on), 0 = powering down */
{
    int r = 0, k = 0;
    switch (pw_st) {
    case PW_DSTOP:
        while (k++ < 8 && wl.up && msg_waiting()) { in_drv = 1; r = wl_read(); in_drv = 0; if (r) break; }
        if ((!exp_op && stop_seen) || r || wl.fatal || ms_now() - pw_t >= PD_STOP_MS) {
            log_printf("wlan: sl_Stop: %s, status %d, stopped event %s after %u ms", r ? "transport error" : exp_op ? "no response" : "answered",
                       !exp_op && !r ? (int)st16(pd_rs) : 0, stop_seen ? "seen" : "NOT seen", (unsigned)(ms_now() - pd_t0));
            pd_hold();
        }
        return 0;
    case PW_DHOLD:
        if (ms_now() - pw_t < (quick() ? 5u : 200u)) return 0;
        pin_out(2, 0, 0);                                   /* then the supply */
        spi_close();
        pin_in(2, 0); pin_in(2, 1); pin_in(2, 4);
        state_down();
        wl.fatal = 0; pw_st = PW_OFF;
        log_printf("wlan: module off (powered down in steps, %u ms)", (unsigned)(ms_now() - pd_t0));
        return 1;
    }
    return pw_st == PW_OFF ? 1 : 0;
}
int wli_powering_down(void) { return pw_st == PW_DSTOP || pw_st == PW_DHOLD; }
int wli_role(void) { return wl.role; }
int wli_n_sta(void) { return wl.n_sta; }
int wli_up(void) { return pw_st == PW_UP && wl.up; }
void wli_power_off(void)
{
    if (pw_st == PW_DSTOP || pw_st == PW_DHOLD) { in_drv = 0; power_off(); wl.fatal = 0; pw_st = PW_OFF; return; }   /* (20261216v07: a stepped one ended at once) */
    if (pw_st == PW_OFF && !wl.up) return;
    if (pw_st == PW_UP && wl.up && !wl.fatal && !in_drv) { in_drv = 1; stop_cmd(); in_drv = 0; }
    in_drv = 0;
    power_off();
    wl.fatal = 0; pw_st = PW_OFF;
}
int wli_pump(int max)
{
    int n = 0, r;
    if (in_drv || pw_st != PW_UP) return 0;
    if (power_check()) { pw_st = PW_OFF; return WL_E_DEVICE; }
    while (n < max && wl.up && msg_waiting()) {
        in_drv = 1; r = wl_read(); in_drv = 0;
        if (r) return r;
        n++;
    }
    return n;
}

/* ---- v26: the asynchronous command (pd_cmd_send's send half; wl_read, called by wli_pump, takes the answer into ac_rs) */
static uint8_t ac_rs[8 + 16];
static uint32_t ac_t0;
static int ac_send(uint16_t op, const void *d, int dlen, int rmax)
{
    int r;
    if (ac_busy) return WL_E_BUSY;
    if ((r = pd_cmd_send(op, d, dlen, ac_rs, rmax)) != 0) return r;
    ac_busy = 1; ac_t0 = ms_now();
    return 0;
}
static int ac_poll(uint32_t ms)                         /* WLI_AGAIN = no answer yet; else the answer's length or an error */
{
    if (!ac_busy) return WL_E_STATE;
    if (!wl.up || wl.fatal) { ac_busy = 0; exp_op = 0; return wl.fatal ? WL_E_DEVICE : WL_E_STATE; }
    if (!exp_done) {
        if (ms_now() - ac_t0 < ms) return WLI_AGAIN;
        ac_busy = 0; exp_op = 0;
        wl.fatal = 1; wl.why_off = "the module stopped answering";   /* (as wl_cmd's time-out) */
        return WL_E_TIMEOUT;
    }
    ac_busy = 0;
    return exp_len > (int)sizeof ac_rs ? (int)sizeof ac_rs : exp_len;
}
void wli_async_abort(void) { if (ac_busy) { ac_busy = 0; exp_op = 0; } }
/* ---- join: the connect command only (diag's x_connect waits for DHCP) */
static int x_join(const char *ssid, const char *pass, int sec)
{
    uint8_t d[9 + 32 + 64];
    int sl = (int)strlen(ssid), kl = pass ? (int)strlen(pass) : 0, r;
    if (!wl.up || wl.role != WL_ROLE_STA) return WL_E_STATE;
    if (sl < 1 || sl > 32 || kl > 64 || (sec != WL_SEC_OPEN && kl < 1)) return WL_E_PARAM;
    if (sec == WL_SEC_OPEN) kl = 0;
    if (wl.connected && (r = x_disconnect()) < 0) return r;
    memset(d, 0, sizeof d);                             /* sl_WlanConnect {SecType, SsidLen, Bssid[6], PasswordLen} + ssid + key */
    d[0] = (uint8_t)sec; d[1] = (uint8_t)sl; d[8] = (uint8_t)kl;
    memcpy(d + 9, ssid, (size_t)sl);
    if (kl) memcpy(d + 9 + sl, pass, (size_t)kl);
    wl.disc_seen = 0; wl.ip_ok = 0; wl.disc_reason = 0;
    r = ac_send(0x8C80, d, 9 + sl + kl, 8);             /* (v26: the answer comes ~300 ms later: wli_join_poll) */
    wipe(d, sizeof d); wipe(txm, sizeof txm);           /* the key does not stay in RAM */
    return r;
}
int wli_join(const char *ssid, const char *pass, int sec) { API(x_join(ssid, pass, sec)); }
int wli_join_poll(void)
{
    int n = ac_poll(5000u);
    if (n == WLI_AGAIN || n < 0) return n;
    return n >= 2 ? (int)st16(ac_rs) : WL_E_SYNC;
}
int wli_disconnect(void) { API(x_disconnect()); }
int wli_connected(void) { return wl.up && wl.connected; }
int wli_ip_ok(void) { return wl.up && wl.ip_ok; }
int wli_disc_seen(void) { return wl.disc_seen ? (wl.disc_reason ? wl.disc_reason : 255) : 0; }
int wli_fatal(void) { return wl.fatal; }
int wli_ip_get(void) { API(wl.up ? x_ip_get() : WL_E_STATE); }
static int x_ip_start(void)                             /* v26: x_ip_get's Get (SL_NETCFG_IPV4_AP/STA_ADDR_MODE), the answer later */
{
    uint8_t d[8];
    p16(d, 0); p16(d + 2, (uint32_t)(wl.role == WL_ROLE_AP ? 8 : 7)); p16(d + 4, 0); p16(d + 6, 16);
    return ac_send(0x8433, d, 8, 8 + 16);
}
int wli_ip_start(void) { API(wl.up ? x_ip_start() : WL_E_STATE); }
int wli_ip_poll(void)
{
    int n = ac_poll(5000u), l;
    if (n == WLI_AGAIN || n < 0) return n;
    if (n < 8) return WL_E_SYNC;
    if (st16(ac_rs) < 0) return st16(ac_rs);
    l = g16(ac_rs + 6);
    if (l > n - 8 || l < 16) return WL_E_SYNC;
    wl.ip = g32(ac_rs + 8); wl.mask = g32(ac_rs + 12); wl.gw = g32(ac_rs + 16); wl.dns = g32(ac_rs + 20);
    wl.dhcp = wl.role == WL_ROLE_STA && g16(ac_rs + 4) != 0;
    return 0;
}
uint32_t wli_ip(void) { return wl.ip; }
uint32_t wli_gw(void) { return wl.gw; }
uint32_t wli_mask(void) { return wl.mask; }

/* RSSI: one RX statistics read (0x8CAF, {u32 valid packets, u32, u32, i16 avg data/ctrl RSSI, i16 avg management RSSI, ...}) */
static int x_rssi(int *dbm)
{
    uint8_t r[76];
    int n;
    if (!wl.up || !wl.connected) return WL_E_STATE;
    n = wl_cmd(0x8CAF, 0, 0, 0, 0, r, sizeof r, 2000);
    if (n < 0) return n;
    if (n < 16) return WL_E_SYNC;
    *dbm = st16(r + 12);
    if (*dbm == 0) *dbm = st16(r + 14);
    return *dbm < 0 && *dbm > -128 ? 0 : WL_E_STATE;    /* (zero: no statistics collected) */
}
int wli_rssi(int *dbm) { API(x_rssi(dbm)); }

/* ---- the network scan in steps (20261216v04, MENU > WLAN > Search networks): diag's x_scan waits up to its time limit; here
 * the scan policy on (one command), then sl_WlanGetNetworkList (one command, up to 20 entries) every 300 ms until the module
 * has a list or 6 s are over, then the policy off again. Station role only (the CC3120's access point does not scan). */
#define SCAN_ENTRIES 20
static struct { uint8_t st; uint32_t t0, t; } SC;
static uint8_t scan_buf[4 + 44 * SCAN_ENTRIES];
void wli_scan_abort(void) { SC.st = 0; }
static int x_scan_step(struct wli_net *list, int max)
{
    int e, n;
    if (!wl.up || wl.role != WL_ROLE_STA) { SC.st = 0; return WL_E_STATE; }
    if (SC.st == 0) {
        if ((e = scan_policy(1)) < 0) return e;
        SC.st = 1; SC.t0 = ms_now(); SC.t = SC.t0 - 300u;
        return WLI_AGAIN;
    }
    if (ms_now() - SC.t < 300u) return WLI_AGAIN;
    SC.t = ms_now();
    {
        uint8_t d[4] = { 0, SCAN_ENTRIES, 0, 0 };       /* sl_WlanGetNetworkList {Index, Count} */
        e = wl_cmd(0x8C8C, d, 4, 0, 0, scan_buf, sizeof scan_buf, 5000);
    }
    if (e < 0) { SC.st = 0; scan_policy(0); return e; }
    n = e >= 4 ? st16(scan_buf) : 0;                    /* (negative: "try again" while the module scans) */
    if (n > (e - 4) / 44) n = (e - 4) / 44;
    if (n > SCAN_ENTRIES) n = SCAN_ENTRIES;             /* the count is the module's word: never beyond the buffer */
    if (n <= 0 && ms_now() - SC.t0 < 6000u) return WLI_AGAIN;
    SC.st = 0;
    if ((e = scan_policy(0)) < 0) return e;
    if (n < 0) n = 0;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {                       /* {Ssid[32], Bssid[6], SsidLen, Rssi, SecurityInfo u16, Channel, pad} */
        const uint8_t *p = scan_buf + 4 + 44 * i;
        int l = p[38] > 32 ? 32 : p[38], s = (g16(p + 40) >> 8) & 7;   /* bitmap: 1 WEP, 2 WPA, 4 WPA2 */
        for (int j = 0; j < l; j++) list[i].ssid[j] = (p[j] >= 0x20 && p[j] < 0x7F) ? (char)p[j] : '?';
        list[i].ssid[l] = 0;
        list[i].rssi = (int8_t)p[39];
        list[i].sec = (uint8_t)(s & 6 ? 2 : s & 1 ? 1 : 0);
    }
    return n;
}
int wli_scan_step(struct wli_net *list, int max) { API(x_scan_step(list, max)); }

/* ---- sockets, non-blocking */
static int x_listen_on(uint16_t port)
{
    int sd = x_open(WL_TCP), r;
    if (sd < 0) return sd;
    if ((r = x_bind(sd, port)) < 0 || (r = x_listen(sd, 1)) < 0) { x_close(sd); return r; }
    return sd;
}
int wli_listen(uint16_t port) { API(wl.up && wl.ip_ok ? x_listen_on(port) : WL_E_STATE); }
int wli_accept(int lsd, uint32_t *ip, uint16_t *port) { API(x_accept(lsd, ip, port, 0)); }
int wli_recv(int sd, void *buf, int max) { API(x_recvfrom(sd, buf, max, 0, 0, 0, 0)); }
/* the module's free transmit buffers come in every message header; with one or none left a cheap Get (the MAC) brings a fresh
 * count, at most every 50 ms - never the driver's tx_room() loop (up to 2 s) */
static int x_room(void)
{
    static uint32_t t_ask;
    uint8_t m[6]; int opt = 0;
    if (!wl.up) return 0;
    if (wl.txpool > 1) return 1;
    if (ms_now() - t_ask >= 50u) { t_ask = ms_now(); wl_get(0x8433, 2, &opt, m, 6); }
    return wl.txpool > 1;
}
int wli_send_room(void) { if (in_drv) return 0; { int r; in_drv = 1; r = x_room(); in_drv = 0; return r; } }
int wli_send(int sd, const void *buf, int n)
{
    if (n > WL_RXMAX) n = WL_RXMAX;                     /* one module transmit (tx_room() finds the pool > 1: no wait) */
    API(wl.txpool > 1 ? x_sendto(sd, buf, n, 0, 0, 0) : WL_E_TXPOOL);
}
/* 20261218v24: close without waiting. diag's x_close pumps up to 500 ms for the module's "closed" event (not required; the module
 * frees the socket by itself): the main loop (UI, keys) stood still that long at every close - a WLAN console client leaving, every
 * WSPRnet spot. The close command is one round trip; the event, when it comes, only sets close_done of the (free) slot. */
static int x_close_nowait(int sd)
{
    struct wsock *k = sk_get(sd);
    uint8_t d[4] = { (uint8_t)sd, 0, 0, 0 };
    int r;
    if (!k) return WL_E_CLOSED;
    k->close_done = 0;
    r = wl_basic(0x9402, d, 4, 0, 0);
    k->used = 0;
    return r == -9 ? 0 : r;                             /* the module had dropped it already (link loss) */
}
int wli_close(int sd) { API(x_close_nowait(sd)); }
const char *wli_errstr(int e) { const char *s = wlan_errstr(e); return *s ? s : "module status"; }
uint32_t wli_counts(uint32_t *msgs, uint32_t *unknown) { *msgs = wl.n_msg; *unknown = wl.n_unknown; return wl.n_cmd; }

/* ---- 20261218: UDP + DNS for the NTP client (ntp.c), non-blocking. The lookup: sl_NetAppDnsGetHostByName sent (one command
 * round trip), its answer arrives later as an event (wl_event: dns_done / dns_status / dns_ip), read by wli_pump() from the main loop
 * - diag's x_dns waits for it, never called here. A datagram goes only while the module has transmit buffers (wli_send_room). */
static uint32_t dns_t0;                                 /* 20261218: ms_now() | 1 of the lookup in flight, 0 = none */
static int x_dns_start(const char *name, uint32_t *ip)
{
    uint8_t d[4 + 128];
    int l = (int)strlen(name), r;
    if (wlan_parse_ip(name, ip)) return 1;              /* a dotted address: no lookup */
    if (!wl.up || !wl.ip_ok) return WL_E_STATE;
    if (l < 1 || l > 127) return WL_E_PARAM;
    if (dns_t0 && ms_now() - dns_t0 < 6000u) return WL_E_BUSY;     /* 20261218: one lookup at a time - NTP and the spot reporter share the
                                                         * one answer slot: busy until the asker took its answer (wli_dns_poll) or 6 s */
    p16(d, (uint32_t)l); d[2] = 2; d[3] = 0;            /* {u16 Len, Family, pad} + name */
    memcpy(d + 4, name, (size_t)l);
    dns_done = 0; dns_status = 0; dns_ip = 0;
    r = wl_basic(0x9C20, d, 4 + l, 0, 0);
    dns_t0 = r < 0 ? 0 : ms_stamp_of(ms_now());
    return r;
}
int wli_dns_start(const char *name, uint32_t *ip) { API(x_dns_start(name, ip)); }
int wli_dns_poll(uint32_t *ip)
{
    if (!wl.up) return WL_E_STATE;
    if (!dns_done) return WLI_AGAIN;
    dns_t0 = 0;                                         /* (taken: the next lookup may go) */
    if (dns_status < 0) return dns_status;
    if (!dns_ip) return -161;
    *ip = dns_ip;
    return 0;
}
int wli_udp_open(void) { API(wl.up && wl.ip_ok ? x_open(WL_UDP) : WL_E_STATE); }
int wli_sendto(int sd, const void *buf, int n, uint32_t ip, uint16_t port)
{
    if (n > WL_RXMAX) return WL_E_PARAM;
    API(wl.txpool > 1 ? x_sendto(sd, buf, n, ip, port, 1) : WL_E_TXPOOL);
}
int wli_recvfrom(int sd, void *buf, int max, uint32_t *ip, uint16_t *port) { API(x_recvfrom(sd, buf, max, ip, port, 0, 1)); }

/* ---- 20261218: outbound TCP for the spot reporter (spot.c: WSPRnet's HTTP POST), non-blocking. diag's x_tcp_connect waits for the
 * "connect finished" event (wl_pump); here sl_Connect is sent (one command round trip) and the event is looked for by later passes
 * (wli_pump from wlansvc_poll, or one message read here). Then wli_send_room + wli_send, wli_recv, wli_close as for the TCP port. */
int wli_tcp_open(void) { API(wl.up && wl.ip_ok ? x_open(WL_TCP) : WL_E_STATE); }
static int x_connect_start(int sd, uint32_t ip, uint16_t port)
{
    uint8_t d[12]; int e;
    struct wsock *k = sk_live(sd, &e);
    if (!k) return e;
    if (k->type != WL_TCP) return WL_E_PARAM;
    addr_put(d, sd, ip, port);
    k->conn_done = 0; k->conn_status = 0;
    return wl_basic(0x9406, d, 12, 0, 0);               /* sl_Connect: the response = started, the event 0x1006 = the outcome */
}
int wli_connect_start(int sd, uint32_t ip, uint16_t port) { API(x_connect_start(sd, ip, port)); }
static int x_connect_poll(int sd)
{
    int e;
    struct wsock *k = sk_live(sd, &e);
    if (!k) return e;
    if (!k->conn_done) {
        if (msg_waiting() && (e = wl_read()) < 0) return e;  /* (one message at most: the event may be the one waiting) */
        if (!k->conn_done) return WLI_AGAIN;
    }
    return k->conn_status;                              /* 0 = connected, < 0 = the module's error (-111 refused, ...) */
}
int wli_connect_poll(int sd) { API(x_connect_poll(sd)); }

/* ---- 20261224: TLS client sockets, the module's file system and its date - for the online update (rtcore/ota.c, docs/OTA.md).
 * Everything TLS is done by the CC3120 itself (its NWP has the TLS stack; the host only sends commands, as the stock firmware does):
 * the socket is opened with protocol 100 (SL_SEC_SOCKET), then before sl_Connect the socket options (TI host driver socket.h):
 *   SL_SO_SECMETHOD (25) = SL_SO_SEC_METHOD_TLSV1_2 (3)   TLS 1.2 only (GitHub refuses less; the NWP has no TLS 1.3)
 *   SL_SO_SECURE_MASK (26) = the cipher suites GitHub's hosts accept, RSA chains only (OTA_SUITES below; checked 2026-12-24)
 *   SL_SO_SECURE_FILES_CA_FILE_NAME (32) = the pinned root on the module's serial flash (wli_fs_write)
 *   SL_SO_SECURE_DISABLE_CERTIFICATE_STORE (38) = 1: the chain is checked against that one file, not the module's own root catalog
 *   SL_SO_SECURE_DOMAIN_NAME_VERIFICATION (42) = the host name: the server certificate must carry it
 * sl_Connect's outcome (the 0x1006 event) is then 0 = verified. -453 (connected WITHOUT verification), -461 (connected with a date
 * error), -467 (a certificate revoked), -468 (root unknown) all leave the socket connected on a real NWP: the caller treats every
 * status but 0 as a failure (ota.c). Wire layouts: setsockopt {u8 Sd, u8 Level, u8 OptionName, u8 OptionLen} + value (opcode 0x9408);
 * sl_FsOpen 0xA43C {u32 Mode, u32 Token} + name (NUL, padded to 4) -> {i32 Handle, u32 Token}; sl_FsWrite 0xA441 {u32 Handle,
 * u32 Offset, u16 Len, u16 pad} + data (<= 1456 a command) -> {i16 written}; sl_FsClose 0xA43D {u32 Handle, u32 0, u32 0} -> {i16};
 * sl_FsGetInfo 0xA442 {u32 Token} + name -> {i16 Status, u16 Flags, u32 Len, ...}; sl_FsDel 0xA443 {u32 Token} + name -> {i16};
 * sl_DeviceSet 0x84B7 {u16 0, u16 SetId 1 = GENERAL, u16 Option 11 = DATE_TIME, u16 Len 44} + SlDateTime_t {u32 sec, min, hour,
 * day 1-31, month 1-12, year, 5 x u32 0}. Each call is one command round trip (a few ms), never a wait for the network. */
#define SO_SECMETHOD 25
#define SO_SECURE_MASK 26
#define SO_CA_FILE 32
#define SO_NO_CERT_STORE 38
#define SO_DOMAIN 42
static int x_setsockopt(int sd, int opt, const void *v, int n)
{
    uint8_t d[4];
    int r, e;
    if (!sk_live(sd, &e)) return e;
    if (n < 1 || n > 128) return WL_E_PARAM;
    d[0] = (uint8_t)sd; d[1] = 1; d[2] = (uint8_t)opt; d[3] = (uint8_t)n;       /* SL_SOL_SOCKET */
    { uint8_t rs[8]; r = wl_cmd(0x9408, d, 4, v, n, rs, sizeof rs, 5000); if (r >= 0) r = r >= 2 ? st16(rs) : WL_E_SYNC; }
    return r;
}
/* the TLS socket in steps, ONE module command a call: sl_Socket(protocol 100), then the options SECMETHOD, SECURE_MASK, CA file,
 * DISABLE_CERTIFICATE_STORE (an older service pack refuses it: t->no_store = 1, carried on), DOMAIN_NAME_VERIFICATION. WLI_AGAIN =
 * call again, 0 = ready (the socket in t->sd: then wli_connect_start / _poll), < 0 = failed (t->opt = the option refused; closed). */
static int x_tls_step(struct wli_tls *t)
{
    uint8_t d[4] = { 2, WL_TCP, 100, 0 }, rs[4], v[4];
    int r;
    if (!wl.up || !wl.ip_ok) return WL_E_STATE;
    if (t->st == 0) {
        r = wl_basic(0x9401, d, 4, rs, 4);                      /* sl_Socket {Domain AF_INET, Type STREAM, Protocol SL_SEC_SOCKET} */
        if (r < 0) return r;
        t->sd = rs[2];
        if (!sk_new(t->sd, WL_TCP)) { struct wsock *o = &socks[SK_IX(t->sd)]; uint8_t s[4] = { o->used, o->dead, o->sdb, o->type }; tp_log("TLS socket byte not taken: index in use (answer; slot used, dead, byte, type)", t->sd, rs, 4, s, 4); return WL_E_SYNC; }
        t->st = 1; t->no_store = 0; t->opt = 0;
        return WLI_AGAIN;
    }
    switch (t->st) {
    case 1: v[0] = 3; r = x_setsockopt(t->sd, SO_SECMETHOD, v, 1); t->opt = SO_SECMETHOD; break;     /* SL_SO_SEC_METHOD_TLSV1_2 */
    case 2: p32(v, t->suites); r = x_setsockopt(t->sd, SO_SECURE_MASK, v, 4); t->opt = SO_SECURE_MASK; break;
    case 3: r = x_setsockopt(t->sd, SO_CA_FILE, t->ca, (int)strlen(t->ca)); t->opt = SO_CA_FILE; break;
    case 4: p32(v, 1); r = x_setsockopt(t->sd, SO_NO_CERT_STORE, v, 4); t->opt = SO_NO_CERT_STORE; if (r < 0) { t->no_store = 1; r = 0; } break;
    default: r = x_setsockopt(t->sd, SO_DOMAIN, t->host, (int)strlen(t->host)); t->opt = SO_DOMAIN; break;
    }
    if (r < 0) { x_close_nowait(t->sd); t->st = 0; return r; }
    if (t->st++ < 5) return WLI_AGAIN;
    t->st = 0;
    return 0;                                                   /* (the socket: t->sd) */
}
int wli_tls_step(struct wli_tls *t) { API(x_tls_step(t)); }
static int fs_name(uint8_t *b, int cap, const char *name)                       /* the name with its NUL, padded to 4: the length */
{
    int l = (int)strlen(name), n = (l + 4) & ~3;
    if (l < 1 || n > cap) return WL_E_PARAM;
    memset(b, 0, (size_t)n); memcpy(b, name, (size_t)l);
    return n;
}
static int x_fs_size(const char *name)
{
    uint8_t d[4] = { 0, 0, 0, 0 }, nm[128], rs[40];
    int n = fs_name(nm, sizeof nm, name), r;
    if (n < 0) return n;
    if (!wl.up) return WL_E_STATE;
    r = wl_cmd(0xA442, d, 4, nm, n, rs, sizeof rs, 5000);
    if (r < 0) return r;
    if (r < 8) return WL_E_SYNC;
    if (st16(rs) < 0) return st16(rs);
    return (int)g32(rs + 4);
}
int wli_fs_size(const char *name) { API(x_fs_size(name)); }
static int x_fs_del(const char *name)
{
    uint8_t d[4] = { 0, 0, 0, 0 }, nm[128], rs[8];
    int n = fs_name(nm, sizeof nm, name), r;
    if (n < 0) return n;
    if (!wl.up) return WL_E_STATE;
    r = wl_cmd(0xA443, d, 4, nm, n, rs, sizeof rs, 5000);
    if (r < 0) return r;
    return r >= 2 ? st16(rs) : WL_E_SYNC;
}
int wli_fs_del(const char *name) { API(x_fs_del(name)); }
/* the file written in steps, ONE module command a call (an sl_FsWrite of 1 kB to the serial flash may take long on the module): open
 * (create / overwrite, the maximum size = len), the data 1 kB a call, close. WLI_AGAIN = call again, 0 = written, < 0 = failed (the
 * handle is closed by the next call if it was open). */
static int x_fs_step(struct wli_fsw *w)
{
    uint8_t d[12], nm[128], rs[8];
    int n, r;
    if (!wl.up) return WL_E_STATE;
    switch (w->st) {
    case 0: {
        uint32_t gran = w->len <= 255 * 256 ? 0u : 1u, num;
        if (w->len < 1 || w->len > 255 * 1024) return WL_E_PARAM;
        if ((n = fs_name(nm, sizeof nm, w->name)) < 0) return n;
        num = ((uint32_t)w->len + (gran ? 1023u : 255u)) / (gran ? 1024u : 256u);
        p32(d, (3u << 12) | (gran << 8) | num); p32(d + 4, 0);     /* FS_MODE(OPEN_WRITE_CREATE_IF_NOT_EXIST, granularity, count, no flags) */
        r = wl_cmd(0xA43C, d, 8, nm, n, rs, sizeof rs, 5000);
        if (r < 0) return r;
        if (r < 4) return WL_E_SYNC;
        if ((int32_t)g32(rs) < 0) return (int32_t)g32(rs);
        w->h = g32(rs); w->off = 0; w->err = 0; w->st = 1;
        return WLI_AGAIN; }
    case 1: {
        int c = w->len - w->off > 512 ? 512 : w->len - w->off;    /* (TI: at most 1456 bytes a command; 512 keeps the SPI message short) */
        p32(d, w->h); p32(d + 4, (uint32_t)w->off); p16(d + 8, (uint32_t)c); p16(d + 10, 0);
        r = wl_cmd(0xA441, d, 12, w->data + w->off, c, rs, sizeof rs, 5000);
        if (r >= 0) r = r >= 2 ? st16(rs) : WL_E_SYNC;
        if (r != c) { w->err = r < 0 ? r : WL_E_SYNC; w->st = 2; return WLI_AGAIN; }
        w->off += c;
        if (w->off >= w->len) w->st = 2;
        return WLI_AGAIN; }
    default:
        p32(d, w->h); p32(d + 4, 0); p32(d + 8, 0);
        r = wl_cmd(0xA43D, d, 12, 0, 0, rs, sizeof rs, 5000);
        if (r >= 0) r = r >= 2 ? st16(rs) : WL_E_SYNC;
        w->st = 0;
        if (w->err) return w->err;
        return r < 0 ? r : 0;
    }
}
int wli_fs_step(struct wli_fsw *w) { API(x_fs_step(w)); }
static int x_date_set(const uint32_t ymdhms[6])
{
    uint8_t v[44];
    if (!wl.up) return WL_E_STATE;
    memset(v, 0, sizeof v);
    p32(v, ymdhms[5]); p32(v + 4, ymdhms[4]); p32(v + 8, ymdhms[3]);          /* sec, min, hour */
    p32(v + 12, ymdhms[2]); p32(v + 16, ymdhms[1]); p32(v + 20, ymdhms[0]);   /* day, month, year */
    return wl_set(0x84B7, 1, 11, v, 44);
}
int wli_date_set(const uint32_t ymdhms[6]) { API(x_date_set(ymdhms)); }
/* 20261224: a receive that asks the module for at most `max` bytes (diag's x_recvfrom always asks for WL_RXMAX = 1400): one SPI message of
 * ~1.4 kB takes ~15 ms on RSPI1, a smaller one keeps every main-loop pass of the download short (ota.c asks for 512). The answer lands in
 * the socket's buffer as before; then the same non-blocking read. */
static int x_recv_n(int sd, void *buf, int max)
{
    struct wsock *k = sk_get(sd);
    if (!wl.up) return WL_E_STATE;
    if (!k) return WL_E_CLOSED;
    if (max < 1) return WL_E_PARAM;
    if (max > WL_RXMAX) max = WL_RXMAX;
    if (!k->rx_have && !k->eof && !k->rx_err && !k->dead && !k->recv_pending) {
        uint8_t d[4] = { 0, 0, (uint8_t)sd, 0 };
        int e;
        p16(d, (uint32_t)max);                          /* sl_Recv {u16 max, Sd, FamilyAndFlags}: answered by the 0x100A event */
        k->rx_ready = 0;
        if ((e = wl_cmd(0x940A, d, 4, 0, 0, 0, 0, 0)) < 0) return e;
        k->recv_pending = 1;
    }
    return x_recvfrom(sd, buf, max, 0, 0, 0, 0);
}
int wli_recv_n(int sd, void *buf, int max) { API(x_recv_n(sd, buf, max)); }
