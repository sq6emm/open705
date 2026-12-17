/* open705 - WLAN module: host driver for the TI CC3120 network processor (IC1101 on RSPI1).
 * Own implementation of the SimpleLink host protocol (see M_WLAN.md for layouts, sequences, sources and
 * confidence). Polled, single-threaded, no interrupts: every call that waits services the module itself.
 * Emulation-level evidence only; never run on a radio. */
#ifndef M_WLAN_H
#define M_WLAN_H
#include <stdint.h>

/* Return values: >= 0 success; negative = error. Values -1 .. -29999 are the module's own status codes
 * (BSD errno style for sockets, SL_ERROR_* otherwise); the driver's own start at -30000. */
#define WL_E_TIMEOUT (-30001)   /* no answer from the module in time */
#define WL_E_SPI     (-30002)   /* RSPI1 did not complete a transfer */
#define WL_E_SYNC    (-30003)   /* HOST_INTR high but no sync word / bad length */
#define WL_E_STATE   (-30004)   /* driver not started, wrong role, no address */
#define WL_E_PARAM   (-30005)
#define WL_E_ABORT   (-30006)   /* Ctrl-C or the running test's time is over */
#define WL_E_DEVICE  (-30007)   /* init error / fatal error reported by the module / power lost */
#define WL_E_AGAIN   (-30008)   /* nothing yet (accept / recv with a time limit); the request stays pending */
#define WL_E_NOIRQ   (-30009)   /* no WI_IRQ after power-up: module silent */
#define WL_E_TXPOOL  (-30010)   /* module's transmit pool stayed empty */
#define WL_E_BUSY    (-30011)   /* driver called from inside itself */
#define WL_E_CLOSED  (-30012)   /* socket closed (by this side, by a link loss or by a module restart) */
#define WL_E_REFUSED (-30013)   /* the access point ended the connection attempt (wl.disc_reason) */

enum { WL_ROLE_STA = 0, WL_ROLE_AP = 2, WL_ROLE_P2P = 3 };
enum { WL_SEC_OPEN = 0, WL_SEC_WEP = 1, WL_SEC_WPA2 = 2 };      /* SL_WLAN_SEC_TYPE_OPEN / WEP / WPA_WPA2 */
enum { WL_TCP = 1, WL_UDP = 2 };
#define WL_NSOCK   16
#define WL_MAX_STA 4

struct wl_info {
    uint8_t up, role, connected, ip_ok, dhcp, txpool, fatal, n_sta;
    uint8_t ver[20];                    /* SlDeviceVersion_t: ChipId u32, FwVersion[4], PhyVersion[4], NwpVersion[4], RomVersion u16, pad */
    uint8_t mac[6], bssid[6];
    char ssid[33];
    uint8_t disc_reason, disc_seen;     /* last disconnect event */
    uint32_t ip, mask, gw, dns;         /* host order: 192.168.1.70 = 0xC0A80146 */
    struct { uint8_t used, mac[6]; uint32_t ip; } sta[WL_MAX_STA];     /* AP role: stations seen */
    uint32_t n_cmd, n_msg, n_unknown;   /* commands sent, messages read, messages nobody waited for */
    const char *why_off;                /* text for `status` after the driver went off by itself */
};
extern struct wl_info wl;

struct wl_net { char ssid[33]; uint8_t bssid[6]; int8_t rssi; uint8_t channel, sec; uint16_t secinfo; };

/* ---- device ---- */
int  wlan_start(void);                  /* power-up, InitComplete, version, MAC; 0 or error. Role in wl.role */
int  wlan_stop(void);                   /* sl_Stop, power-down (always ends powered down) */
int  wlan_restart(void);                /* sl_Stop + hibernate pulse + InitComplete: makes a role change effective */
int  wlan_active(void);                 /* 1 = the driver has the module powered */
void wlan_toplevel(void);               /* entry of a console command / test: clears what a fault left behind */
int  wlan_cfg_get(uint16_t op, int id, int *opt, uint8_t *data, int len);   /* sl_DeviceGet 0x8466 / NetCfgGet 0x8433 / WlanGet 0x8CB6 */
void wlan_bg(void);                     /* background service (from bg_poll): events, console service */
const char *wlan_errstr(int e);         /* text for the driver's own codes, "" for module codes */

/* ---- WLAN ---- */
int  wlan_scan(struct wl_net *list, int max, uint32_t wait_ms);         /* -> number of networks */
int  wlan_connect(const char *ssid, const char *pass, int sec, uint32_t wait_ms);  /* waits for the address */
int  wlan_disconnect(void);
int  wlan_ip_get(void);                 /* reads the address of the current role into wl.ip .. wl.dns, wl.dhcp */
int  wlan_ap_start(const char *ssid, const char *pass, int channel);    /* AP role (restart), waits for its address */
#define WL_AP_IP 0xC0A83B01u            /* 192.168.59.1: the access point address ICOM's firmware uses */
extern int wlan_ap_max_sta;             /* stations the access point admits, 1..WL_MAX_STA (stock 1) */
int  wlan_sta_role(void);               /* back to the station role (restart) */

/* ---- sockets (IPv4) ---- */
int  wsock_open(int type);              /* -> socket number */
int  wsock_close(int sd);
int  wsock_bind(int sd, uint16_t port);
int  wsock_connect(int sd, uint32_t ip, uint16_t port, uint32_t wait_ms);
int  wsock_listen(int sd, int backlog);
int  wsock_accept(int sd, uint32_t *ip, uint16_t *port, uint32_t wait_ms);     /* -> new socket; WL_E_AGAIN */
int  wsock_send(int sd, const void *p, int n);                                  /* -> n */
int  wsock_sendto(int sd, const void *p, int n, uint32_t ip, uint16_t port);
int  wsock_recv(int sd, void *p, int max, uint32_t wait_ms);                    /* -> bytes, 0 = closed by the peer; WL_E_AGAIN */
int  wsock_recvfrom(int sd, void *p, int max, uint32_t *ip, uint16_t *port, uint32_t wait_ms);
int  wsock_count(void);
int  wlan_dns(const char *name, uint32_t *ip, uint32_t wait_ms);
int  wlan_parse_ip(const char *s, uint32_t *ip);                                /* 1 = dotted quad */

/* ---- application layer (m_wlan_app.c) ---- */
struct wl_http { int status; uint32_t length, got, ip; uint16_t port; uint8_t known; uint8_t sha[32]; char err[96]; };
int  wlan_http_get(const char *url, const char *path, struct wl_http *res);     /* file on the SD card; 0 or error */
void wlan_cmd(char *arg);               /* console: `wlan <subcommand ...>` */
void wlan_con_tee(const char *s, uint32_t n);          /* console output -> network console (from out.c) */
int  wlan_con_merge(uint8_t *c, int n, int cap);       /* network console input -> console input (from plat.c) */
void wlan_con_step(void);               /* called by wlan_bg() */
void wlan_con_reset(void);              /* the module went down: forget the service's sockets */
#endif
