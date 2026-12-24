/* open705 product firmware - WLAN station / access point + TCP port (milestone M4 WP-C, docs/M4_PLAN.md): the declarations shared by
 *   wlancfg.c   the WLAN settings (MENU > WLAN, settings-store keys wlan / wlanssid / wlanpass / wlansec / wlanport / wlanctrl /
 *               wlanptt, 20261216v04 also wlanapssid / wlanappass / wlanapsec / wlanapch; owner decision D1: no file on the card):
 *               loaded after eepcfg_init and again after every SETTINGS_PUT of one of them (applied at once by wlansvc_apply). The
 *               passphrases stay in the store (re-join after a loss); SETTINGS_GET shows them as "***", never logged or printed
 *   wlan_inc.c  the CC3120 driver (main/diag/m_wlan.c by inclusion, no rt.h) + its non-blocking layer (wli_*)
 *   wlansvc.c   the state machine (power, join with back-off 10/30/60 s, DHCP, listen, one TCP client = one ext.h session;
 *               20261216v04: mode off / station / access point, the network scan)
 * Only <stdint.h> here: wlan_inc.c includes it next to main/diag/m_wlan.c, whose static power_off() clashes with rt.h. */
#ifndef WLAN_H
#define WLAN_H
#include <stdint.h>

/* ---- wlancfg.c */
#define WLAN_TCP_PORT_DEFAULT 50705u
#define WLAN_SSID_MAX 32
#define WLAN_PASS_MAX 63
#define WLAN_AP_SSID_DEFAULT "IC-705"           /* wlanapssid not set */
#define WLAN_AP_CH_DEFAULT 6
enum { WLAN_OFF = 0, WLAN_STA = 1, WLAN_AP = 2 };     /* wlan=0|1|2 (1 = the station of 20261216v03 and before) */
struct wlan_cfg {
    uint8_t  loaded;            /* 1 = wlancfg_load() ran (after eepcfg_init) */
    uint8_t  net_on;            /* wlan=1 or 2 (MENU > WLAN > Mode not off): without it the module is never powered */
    uint8_t  mode;              /* WLAN_OFF / WLAN_STA / WLAN_AP */
    uint8_t  usable;            /* 1 = net_on and the profile of the mode is complete (station: an SSID, a passphrase unless open;
                                 * access point: open, or a WPA2 password of 8..63) */
    uint8_t  sec;               /* 0 open, 1 WEP, 2 WPA/WPA2 (main/diag/m_wlan.h WL_SEC_*) - wlansec=open|wep|wpa2, default wpa2 */
    uint8_t  tcp_ctrl;          /* wlanctrl=1: the TCP session may take the control lease (default 0: read only) */
    uint8_t  civ_ptt;           /* wlanptt=1: CI-V 1C 00 01 may key (needs wlanctrl=1; default 0) */
    uint8_t  has_pass;          /* 1 = a passphrase is set */
    uint16_t tcp_port;          /* wlanport, default 50705 */
    const char *why;            /* net_on but not usable: why (a fixed text) */
    uint32_t gen;               /* +1 per load (wlansvc_apply: what changed) */
    char     ssid[WLAN_SSID_MAX + 1];
    char     pass[WLAN_PASS_MAX + 1];   /* NEVER logged or printed */
    /* the access point (20261216v04; its own keys, apart from the station's: a mode switch loses nothing) */
    uint8_t  ap_sec;            /* 0 open, 2 WPA2 (wlanapsec=open|wpa2, default wpa2; the CC3120's access point has no WPA3) */
    uint8_t  ap_ch;             /* wlanapch 1..13, default 6 */
    uint8_t  ap_has_pass;
    char     ap_ssid[WLAN_SSID_MAX + 1];    /* wlanapssid, default "IC-705" */
    char     ap_pass[WLAN_PASS_MAX + 1];    /* wlanappass, 8..63 - NEVER logged or printed */
};
extern struct wlan_cfg wlan_cfg;
void wlancfg_load(void);        /* the keys from the settings store into wlan_cfg (start, and after a SETTINGS_PUT of one) */
int  wlancfg_check(const char *kv);                         /* SETTINGS_PUT "key=value": 0 not a WLAN key, 1 a valid WLAN
                                                             * key (store it, then wlancfg_load + wlansvc_apply), 2 = wlanscan=1
                                                             * (an action, not stored: wlansvc_scan_start), < 0 -O705_E* */
int  wlancfg_get(char *kv, int cap);                        /* SETTINGS_GET: 1 = answered here (wlanpass / wlanappass masked
                                                             * "***", wlanstat / wlanscan* live), 0 = the store's */
int  wlansvc_stat(char *o, int cap);                        /* one short line: OFF / starting / joining / UP <ip> ... */
void wlansvc_apply(void);       /* the settings changed: off / (re)join / role change / new port / new policy, at the next poll */
int  wlansvc_scan_start(void);  /* wlanscan=1: O705_OK (started / already running) or O705_ESTATE (not in station mode) */
int  wlansvc_scan_get(const char *k, char *o, int cap);    /* wlanscan: "busy" / the count / "" (none yet) / why not;
                                                             * wlanscan<n>: "rssi,open|wep|wpa2,ssid" ("" past the end) */

/* ---- wlan_inc.c: the driver's non-blocking layer (main loop only; every call returns within a few ms of SPI / one
 * command response, never waits for the network) */
#define WLI_AGAIN 1
void wli_want(int role, const char *ap_ssid, const char *ap_pass, int ap_ch);   /* the role the next power-up sets (0 station,
                                 * 2 AP) and the AP's settings (the pointers are kept: wlan_cfg's strings; ap_pass 0 = open) */
int  wli_pw_step(void);         /* (v25) the power-up step now (PW_*: the stall report) */
int  wli_power_step(void);      /* power-up in steps (supply, reset, nHIB, InitComplete, version, MAC; then, when the module's role
                                 * is not the wanted one or the AP is wanted: the role / the AP's settings one command a step and
                                 * a restart in steps): 0 = in progress, 1 = up in the wanted role, < 0 = failed (powered down) */
void wli_power_off(void);       /* sl_Stop + power-down (the stock sequence; ~200 ms, watchdog fed) */
void wli_power_down(void);      /* 20261216v07: the same power-down in steps (sl_Stop sent, its answer / event awaited by later passes, nHIB / nRESET low, 200 ms, supply off) */
int  wli_down_step(void);       /* 20261216v07: the next step of it: 1 = off, 0 = still powering down (call every pass) */
int  wli_powering_down(void);   /* 20261216v07: 1 = a stepped power-down runs */
int  wli_up(void);              /* 1 = powered and started */
int  wli_role(void);            /* the running role (0 station, 2 access point) */
int  wli_n_sta(void);           /* access point: stations associated */
int  wli_pump(int max);         /* read up to `max` pending module messages (events): count, < 0 = transport error */
int  wli_join(const char *ssid, const char *pass, int sec);  /* sl_WlanConnect sent (no wait for the AP): 0 or error; the
                                 * command buffers holding the key are wiped before it returns */
int  wli_join_poll(void);        /* v26: wli_join sends the command only; its answer: WLI_AGAIN, else the module's status (< 0 refused) */
int  wli_ip_start(void);        /* v26: the address read sent (wli_ip_get's command), the answer by wli_ip_poll: WLI_AGAIN / 0 / < 0 */
int  wli_ip_poll(void);
void wli_async_abort(void);     /* v26: forget a command whose answer is awaited (the module powered down / restarts) */
int  wli_disconnect(void);
int  wli_connected(void);       /* associated */
int  wli_ip_ok(void);           /* DHCP done (station) / the access point's address reported (AP) */
int  wli_disc_seen(void);       /* the AP refused / dropped us since the last join */
int  wli_fatal(void);
int  wli_ip_get(void);          /* sl_NetCfgGet of the address of the running role (one command) */
uint32_t wli_ip(void), wli_gw(void), wli_mask(void);
int  wli_rssi(int *dbm);        /* one RX statistics read: 0 = *dbm valid */
struct wli_net { char ssid[33]; int8_t rssi; uint8_t sec; };   /* sec 0 open, 1 WEP, 2 WPA / WPA2 */
int  wli_scan_step(struct wli_net *list, int max);  /* the scan in steps (station role, module up): WLI_AGAIN = running, else
                                 * the networks found (the module's order, duplicates kept, hidden ones too) or < 0 */
void wli_scan_abort(void);      /* forget a running scan (the module went down) */
int  wli_listen(uint16_t port); /* socket + bind + listen: the listening socket or error */
int  wli_accept(int lsd, uint32_t *ip, uint16_t *port);     /* a new socket, WL_E_AGAIN (-30008) = none yet, other < 0 = error */
int  wli_recv(int sd, void *buf, int max);                  /* bytes, 0 = closed by the peer, WL_E_AGAIN = none yet, < 0 error */
int  wli_recv_n(int sd, void *buf, int max);                /* 20261224: the same, the module asked for at most max bytes (shorter SPI messages) */
int  wli_send_room(void);       /* 1 = the module has transmit buffers (a send does not wait) */
int  wli_send(int sd, const void *buf, int n);              /* n or error (call only after wli_send_room()) */
int  wli_close(int sd);
const char *wli_errstr(int e);
uint32_t wli_counts(uint32_t *msgs, uint32_t *unknown);     /* commands sent; messages read; messages nobody waited for */
/* 20261218: UDP + DNS for the NTP client (rtcore/ntp.c); every call returns within one command round trip */
int  wli_dns_start(const char *name, uint32_t *ip);         /* 1 = a dotted address (*ip set, no lookup), 0 = lookup sent, < 0 error */
int  wli_dns_poll(uint32_t *ip);                            /* WLI_AGAIN = no answer yet, 0 = *ip, < 0 = failed (-161: no address) */
int  wli_udp_open(void);                                    /* a UDP socket or error (station with an address only) */
int  wli_sendto(int sd, const void *buf, int n, uint32_t ip, uint16_t port);   /* n or error (call after wli_send_room()) */
int  wli_recvfrom(int sd, void *buf, int max, uint32_t *ip, uint16_t *port);   /* one datagram: bytes, WLI_E_AGAIN = none yet */
int  wlansvc_sta_up(void);      /* 20261218 (wlansvc.c): 1 = station mode, joined, address known (LISTEN / UP) */
/* 20261218: outbound TCP for the spot reporter (spot.c); wli_dns_start answers WLI_E_BUSY while another client's lookup is in flight */
int  wli_tcp_open(void);                                    /* a TCP socket or error (station with an address only) */
int  wli_connect_start(int sd, uint32_t ip, uint16_t port); /* sl_Connect sent: 0 or error (no wait for the peer) */
int  wli_connect_poll(int sd);                              /* WLI_AGAIN = not yet, 0 = connected, < 0 = refused / failed */
/* 20261224: the online update (rtcore/ota.c, docs/OTA.md) - TLS done by the module, the CA files on its serial flash, its date */
struct wli_tls { const char *ca, *host; uint32_t suites; int sd; uint8_t st, opt, no_store; };
int  wli_tls_step(struct wli_tls *t);   /* a TLS 1.2 socket in steps (one module command a call; st = 0 to start): WLI_AGAIN, 0 = ready in
                                         * t->sd (CA file + domain verification set, the certificate store off - refused by an older
                                         * service pack: no_store = 1), < 0 = failed (t->opt). Then wli_connect_start / _poll: 0 = verified,
                                         * anything else (also -453 / -461 / -468 "connected, but") = refused */
struct wli_fsw { const char *name; const uint8_t *data; int len, st, off, err; uint32_t h; };
int  wli_fs_step(struct wli_fsw *w);    /* create / overwrite a (non-secure) file on the module in steps (st = 0 to start): WLI_AGAIN, 0, < 0 */
int  wli_fs_size(const char *name);                        /* its length, < 0 = not there / error */
int  wli_fs_del(const char *name);                         /* 0 or the module's status */
int  wli_date_set(const uint32_t ymdhms[6]);               /* the module's clock (certificate dates): year, month, day, hour, min, sec */
#define WLI_E_TIMEOUT (-30001)          /* (main/diag/m_wlan.h WL_E_*) */
#define WLI_E_DEVICE (-30007)
#define WLI_E_AGAIN (-30008)
#define WLI_E_TXPOOL (-30010)
#define WLI_E_BUSY (-30011)
#define WLI_E_CLOSED (-30012)

/* ---- wlansvc.c */
void wlansvc_poll(void);        /* rtcore_poll: the state machine (non-blocking) */
int  wlansvc_describe(char *o, int cap);                    /* `wlan status` lines ('\n' separated): never a secret */
/* 20261218 (owner): the service console over WLAN, tcp port 50706 (wlansvc.c, one client; console.c reads / writes through these) */
int  wlancon_connected(void);
int  wlancon_read(void *buf, int max);
int  wlancon_space(void);
int  wlancon_write(const void *buf, int n);
void wlancon_pump(void);       /* sends what is queued (a long answer while it is written) */
int  wlansvc_console(const char *arg, char *o, int cap);    /* `wlan ...` */
extern uint32_t wlansvc_poll_us_max;                        /* longest wlansvc_poll() pass (us) since start (tests: the stall) */
#endif
