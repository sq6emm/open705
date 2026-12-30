/* open705 product firmware - external API ports (milestone M4, docs/M4_PLAN.md, docs/API.md 14): the frozen interface between
 * the transports (USB CDC function 1 / the console fallback `civ on`: usbcdc.c + usbcon.c; WLAN TCP: wlansvc.c; BT later) and the
 * session engine (extport.c: sessions, LEASE, TX ownership, the framed API) + the CI-V engine (civ.c).
 *
 * A transport describes its byte pipe with a struct ext_link and asks for a session ONCE at start (ext_open). From then on the
 * RT-core polls every session from rtcore_poll() (ext_poll): while link->up() is 1 the bytes are read; the FIRST byte of every
 * session picks the protocol (0xFE = CI-V, 0x7E = framed API; anything else: the session is refused and the bytes dropped until
 * the link goes down - the console fallback gives the port back to the console then). The session ends when up() returns 0
 * (DTR dropped, USB unconfigured / VBUS gone, TCP closed, WLAN lost) or when the transport calls ext_close(): the lease is gone
 * and, when this session keyed the transmitter, TX_ABORT is sent at once (the 1 kHz interrupt drops TX by the PTT heartbeat
 * anyway when the main loop stalls: PTT(on) from outside carries heartbeat_ms <= 1000).
 *
 * Rules (docs/M4_PLAN.md WP-B, docs/API.md 14), enforced here for every external session:
 *   - without the lease only HELLO, CAPS_GET, PING, SETTINGS_GET, LEASE, PTT(on = 0) and TX_ABORT are taken (else ENOLEASE);
 *   - LEASE(ctrl = 1, ttl_ms 500..10000) gives control to ONE session (another one gets EBUSY); every command of the holder renews
 *     it for ttl_ms; LEASE(ctrl = 0) gives it back; the policy bit EXT_POL_CTRL clear = read only (LEASE ctrl 1 -> EDENIED);
 *   - EDENIED always from outside: SETTINGS_PUT / EXPORT / IMPORT, POWER_OFF, REBOOT_BL, SUB_UPDATE, LCD_FLIP, BACKLIGHT, LED, BEEP,
 *     STREAM_OPEN / CLOSE, SCOPE_CFG, SET_CW (the application's own things: no EEPROM, QSPI, SD or charger path from outside);
 *   - TX ownership (every port; the two in-chip ports, application + aux, count as ONE local owner): the port whose PTT(on) was accepted owns the transmission while it
 *     is ON; TX_HEARTBEAT, PTT(on) and TX_ARM from any other port get ESTATE (detail O705_TXR_STATE). PTT(off) and TX_ABORT are
 *     never refused - an operator key or the mic PTT always stops TX.
 * The header includes no rt.h (wlan_inc.c includes main/diag/m_wlan.c, whose static power_off() clashes with rt.h). */
#ifndef EXT_H
#define EXT_H
#include <stdint.h>

/* ---- a transport's byte pipe (all four functions non-blocking, called from the main loop only) */
struct ext_link {
    const char *name;                           /* "usb1", "con", "tcp", "bt": the console's `ext status`, the log */
    int (*up)(void);                            /* 1 = a session may run (DTR high / TCP connected); 0 = none / it ends now */
    int (*read)(void *buf, int max);            /* bytes received (0 = none) */
    int (*write)(const void *buf, int n);       /* bytes queued (may be fewer than n: the rest is the caller's to keep or drop) */
    int (*space)(void);                         /* bytes write() takes now */
};

/* ---- session policy (ext_open / ext_policy) */
#define EXT_POL_CTRL    0x01u                   /* LEASE(ctrl = 1) allowed: control and transmit (WLAN tcp_ctrl=1; USB: always) */
#define EXT_POL_CIVPTT  0x02u                   /* CI-V 1C 00 01 may key (WLAN civ_ptt=1; USB: always); needs EXT_POL_CTRL too */
#define EXT_POL_USB     (EXT_POL_CTRL | EXT_POL_CIVPTT)

/* ---- session protocol (picked by the first byte) */
enum { EXT_P_NONE = 0, EXT_P_CIV, EXT_P_API, EXT_P_REFUSED };

/* ---- the CI-V engine's state of one session (civ.c; here only so that struct ext_sess has a fixed size) */
struct civ_st {
    uint8_t  f[144];                            /* the frame being received (FE FE .. FD; 20261225: 64 -> 144, a 1A 00 memory write is 123 bytes) */
    uint8_t  n;                                 /* bytes in f */
    uint8_t  ptt_want;                          /* 1 = 1C 00 01 taken and not yet 1C 00 00 / dropped */
    uint8_t  rfpwr;                             /* 14 0A: 0..255 (RAM, default 26 = 10 %) */
    uint8_t  data;                              /* 1A 06: data mode wanted (USB-D / LSB-D) */
    uint32_t t_hb;                              /* last TX_HEARTBEAT sent (ms) */
    uint32_t t_abort;                           /* != 0: TX_ABORT due at this time (200 ms after 1C 00 00) */
    uint32_t frames, bad, fa;                   /* counters (`ext status`, tests) */
    /* 20261223v04: CI-V transceive (00 / 01 sent on a change, civ_cfg.trv): the last frequency / mode reported, a quiet window after
     * this session's own change (its own command is never echoed back as a transceive frame) */
    uint64_t tv_hz;
    uint8_t  tv_mode, tv_fil, tv_ok;
    int8_t   tv_act;                            /* the TRV band seen at the last pass (-1 none): a change holds the report until the dial moved (1 s at most) */
    uint32_t tv_hold_hz, t_hold;                /* the dial when the TRV band changed; the hold's end (0 = none) */
    uint32_t t_quiet;                           /* != 0: changes until this time are this session's own (no transceive frame) */
    uint32_t tv_sent;                           /* transceive frames sent (tests, `ext status`) */
    uint32_t dg_seq;                            /* 20261223v04 (civdgpush): the last decode line pushed to this session */
    uint8_t  dg_on;                             /* 1 = dg_seq is set (push on since then) */
};

/* ---- one session (extport.c owns the table; a transport keeps only the pointer ext_open gave) */
struct api_port;
struct ext_sess {
    const struct ext_link *link;                /* NULL = free slot */
    uint8_t  proto;                             /* EXT_P_* */
    uint8_t  policy;                            /* EXT_POL_* */
    uint8_t  keyed;                             /* bit 0 = this session's PTT(on) keyed the transmitter (it owns TX), bit 1 = it armed it */
    uint8_t  lease;                             /* 1 = this session holds the control lease */
    uint8_t  was_up;                            /* link->up() at the last poll */
    uint8_t  hello;                             /* 1 = HELLO with our major seen: events are sent (API sessions) */
    uint8_t  peer_major;                        /* the major of the peer's last HELLO */
    uint8_t  idx;                               /* slot number 0..EXT_NSESS-1 */
    struct api_port *port;                      /* its ring pair: ACKs + events (extport.c, section .rings) */
    uint32_t lease_until;                       /* ms: the lease ends here (renewed by every command of the holder) */
    uint32_t lease_ttl;                         /* ms (500..10000) */
    uint32_t last_rx;                           /* ms: the last byte received */
    uint32_t t_open;                            /* ms: the session began (first byte) */
    /* framed API receiver (7E | hdr | payload | CRC-16/CCITT-FALSE LE | 7E, 7D escapes) */
    uint8_t  rx[2 * 256 + 8];                   /* unescaped frame being received */
    uint16_t rn;
    uint8_t  esc, in_frame;
    /* transmit side: one framed message waiting for link space */
    uint8_t  tx[2 * 256 + 8];
    uint16_t tn, tpos;
    /* counters (`ext status`, tests) */
    uint32_t sessions, rx_bytes, tx_bytes, cmds, frames_bad, ev_drops, denied, nolease;
    const char *end_why;                        /* why the last session ended */
    struct civ_st civ;
};
#define EXT_NSESS 4                             /* usb1, con (fallback), tcp, bt */

/* ---- extport.c */
void ext_init(void);                                            /* rtcore_init: rings of every slot set up, no session */
struct ext_sess *ext_open(const struct ext_link *l, unsigned policy);   /* once at start: a slot (NULL = none left) */
void ext_policy(struct ext_sess *s, unsigned policy);           /* change the policy (e.g. after MENU > WLAN / Bluetooth changed the control / PTT choice) */
void ext_close(struct ext_sess *s, const char *why);            /* the transport saw its link end: lease off, TX_ABORT if keyed */
void ext_poll(void);                                            /* rtcore_poll: every session (link up / down, bytes in / out, lease) */
void ext_event(uint16_t type, const void *payload, uint16_t n); /* rt_event: a copy to every API session after its HELLO (+ the cache) */
int  ext_cmd(struct ext_sess *s, const uint8_t *msg, int n);    /* one API message (o705_hdr + payload) from a session: the rules
                                                                 * above, then the RT-core's dispatcher; its ACK is in the session's
                                                                 * event ring; returns the ACK status (-1 = no ACK) */
int  ext_ack_take(struct ext_sess *s, uint32_t seq, uint16_t *detail);  /* CI-V: the status of the ACK of `seq` (-1 = none), other
                                                                 * messages in the ring dropped */
/* the RT-core's TX ownership (rtcore.c h_tx, every port): gate before tx_command (-1 = go on, else the status to answer),
 * note after it (owner set on an accepted PTT(on), cleared when TX is off) */
int  ext_tx_gate(const struct api_port *p, uint16_t type, const uint8_t *payload, int *detail);
void ext_tx_note(const struct api_port *p, uint16_t type, const uint8_t *payload, int status);
const struct api_port *ext_tx_owner(void);                      /* NULL = nobody (off, or keyed by the keyer / break-in) */
/* the latest RT-core state seen in rt_event (the CI-V engine answers from it) */
struct o705_state; struct o705_meter; struct o705_tx_state;
const struct o705_state *ext_last_state(void);                  /* NULL = no EV_STATE yet */
void ext_note_frequency(uint32_t hz);
const struct o705_meter *ext_last_meter(void);                  /* NULL = no EV_METER yet */
int  ext_lease(struct ext_sess *s, int ctrl, uint32_t ttl_ms);  /* take (ctrl 1) / give back (0) the control lease: an O705_* status
                                                                 * (EDENIED without EXT_POL_CTRL, EBUSY: another session holds it) */
uint16_t ext_last_detail(void);                                 /* detail of the last ACK the dispatcher put (after ext_cmd) */
int  ext_describe(char *o, int cap);                            /* `ext status` lines ('\n' separated) */
int  ext_console(const char *arg, char *o, int cap);            /* `ext ...` */

/* ---- civ.c: the CI-V engine (address civaddr, default A4; any controller address; echo back civecho / btecho; transceive civtrv;
 *      the open705 extension 7F: identify, TRV, decodes - docs/CIV.md) */
#define CIV_ADDR 0xA4u                          /* the default (stock SET > Connectors > CI-V > CI-V Address); the live one: civ_cfg.addr */
/* 20261223v04: the CI-V keys (settings store, MENU > System / Bluetooth / Transverters): civaddr 1..223 (default 164 = A4h), civtrv 0 / 1
 * (transceive, default 1 = stock ON), civecho 0 / 1 (USB echo back, default 0), btecho 0 / 1 (Bluetooth SPP echo back, default 0), civxvrf
 * 0 / 1 (the frequency CI-V reports on an active TRV band: 0 IF = the radio dial; 1 RF = the transverter frequency, default) */
struct civ_cfg { uint8_t addr, trv, echo, btecho, xvrf, dgpush; };   /* (dgpush: civdgpush 0 / 1, default 0 - new decode lines sent unsolicited) */
extern struct civ_cfg civ_cfg;
void civ_start(struct ext_sess *s);                             /* a CI-V session begins (defaults) */
void civ_rx(struct ext_sess *s, const uint8_t *b, int n);       /* bytes of the session */
void civ_poll(struct ext_sess *s);                              /* every pass: the PTT heartbeat (150 ms), the delayed TX_ABORT */
void civ_end(struct ext_sess *s);                               /* the session ended (ext_close / link down) */

/* ---- usbcdc.c: the composite device (2 x CDC ACM with IAD; function 0 = the service console, 1 = the data port) */
int  usbcdc_read(int fn, void *buf, int max);
int  usbcdc_write(int fn, const void *buf, int n);              /* never blocks: bytes queued */
int  usbcdc_space(int fn);
int  usbcdc_connected(int fn);                                  /* configured and DTR high (function 1: a session) */
int  usbcdc_dtr(int fn);
int  usbcdc_rts(int fn);                                        /* RTS as the host set it (no PTT by RTS: Linux raises it at open) */
int  usbcdc_configured(void);
/* usbcon.c: the links of the two functions and the console fallback (`civ on`) */
void usbcon_ext_init(void);                                     /* rtcore_init (after console_init): ext_open of usb1 + con */
int  usbcon_civ_on(void);                                       /* console `civ on`: function 0 goes to the CI-V / API engine (1 = done) */
extern volatile int usbcon_fallback;                            /* 1 = function 0 belongs to the engine (console.c reads nothing) */
#endif
