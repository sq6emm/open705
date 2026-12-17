/* open705 - time module (m_ntp*.c): SNTP client over the WLAN module's UDP sockets (`ntp ...`), a chrony-style
 * client on the same transport with the GPS receiver as a reference clock (`time ...`), one software clock over
 * the firmware's millisecond tick, RTC setting through the GPS module's RTC path. Documentation: M_NTP.md.
 * Both modes are clients only: nothing listens on UDP 123. Emulation-level evidence only; never run on a radio. */
#ifndef M_NTP_H
#define M_NTP_H
#include <stdint.h>

/* ---- results. WLAN driver / module codes (m_wlan.h, > -31000) pass through unchanged ---- */
#define NTP_E_SHORT   (-31001)  /* fewer than 48 bytes                                   } not our answer:   */
#define NTP_E_MODE    (-31002)  /* mode is not 4 (server)                                } dropped, the wait */
#define NTP_E_VERSION (-31003)  /* version 0                                             } goes on           */
#define NTP_E_ORIGIN  (-31004)  /* origin timestamp is not the request's transmit stamp  }                   */
#define NTP_E_ZERO    (-31005)  /* transmit timestamp zero                               }                   */
#define NTP_E_SOURCE  (-31006)  /* came from another address / port                      }                   */
#define NTP_E_KOD     (-31010)  /* stratum 0: kiss-o'-death, code in refid   } the server's answer: final     */
#define NTP_E_UNSYNC  (-31011)  /* leap indicator 3: server not synchronised }                               */
#define NTP_E_STRATUM (-31012)  /* stratum above 15                          }                               */
#define NTP_E_TIMEOUT (-31020)  /* no usable answer in time */
#define NTP_E_DATE    (-31021)  /* server date outside 2024..2099 (what the RTC and this firmware accept) */
#define NTP_E_OFF     (-31030)  /* WLAN driver off */
#define NTP_E_NOLINK  (-31031)  /* no address */
#define NTP_E_AP      (-31032)  /* access-point role: the server is not an address inside the AP's subnet */
#define NTP_E_SELF    (-31033)  /* the server address is the radio's own */
#define NTP_E_DNS     (-31034)  /* name lookup failed */
#define NTP_E_MODEBUSY (-31035) /* refused: the other time mode owns the clock */
#define NTP_IGNORED(e) ((e) <= NTP_E_SHORT && (e) >= NTP_E_SOURCE)

#define NTP_PORT      123
#define NTP_UNIX_2000 946684800     /* unix seconds of 2000-01-01, the epoch of gps_epoch() / the RTC helpers */

/* ---- packet layer (m_ntp_pkt.c; no hardware access) ---- */
struct ntp_reply {
    uint8_t  li, vn, mode, stratum;
    int8_t   poll, precision;
    uint32_t root_delay_us, root_disp_us;
    uint8_t  refid[4];
    int64_t  rx_us, tx_us;              /* T2, T3: microseconds since 1970-01-01 UTC */
};
void    ntp_request(uint8_t pkt[48], const uint8_t xmt[8]);             /* client request: LI 0, VN 4, mode 3, transmit stamp = xmt */
int     ntp_check(const uint8_t *p, int n, const uint8_t xmt[8], struct ntp_reply *r);   /* 0 or NTP_E_* */
int64_t ntp_ts_us(const uint8_t *p);                                    /* 8 wire bytes -> us since 1970; era by the top bit (RFC 4330 s.3) */
void    ntp_offset_delay(int64_t t1, int64_t t2, int64_t t3, int64_t t4, int64_t *offset, int64_t *delay);
int     ntp_selftest(char *msg, int cap);                               /* built-in vectors; 0 ok */
int     ntp_fmt_s(char *b, int cap, int64_t us);                        /* "+1.234 s" */
int     ntp_fmt_date(char *b, int cap, int64_t unix_s);                 /* "2026-06-15 12:00:14" */
uint32_t ntp_isqrt(uint64_t v);

/* ---- software clock (m_ntp.c): UTC = raw + correction; raw = seed + the millisecond tick ---- */
int64_t tk_mono_ms(void);                       /* ms_now() extended to 64 bits */
int64_t tk_raw_us(int64_t mono_ms);             /* the undisciplined clock: RTC at first use + tick */
int64_t tk_corr_us(int64_t mono_ms);            /* correction in force at that moment (steps, slew, frequency) */
int64_t tk_now_us(void);                        /* raw + correction */
void    tk_step(int64_t d_us);                  /* add at once */
void    tk_slew(int64_t d_us, int32_t rate_ppb);/* add gradually at that rate (replaces a slew in progress) */
void    tk_set_freq(int32_t ppb);               /* frequency correction of the tick (positive: the tick is slow) */
int32_t tk_freq(void);
int64_t tk_slew_left_us(void);
int     tk_seeded_from_rtc(void);

/* ---- one request / answer (m_ntp.c) ---- */
struct ntp_sample {
    struct ntp_reply r;
    int64_t offset_us, delay_us;        /* server - local clock; round trip minus the server's processing time */
    int64_t t4_mono_ms, raw_off_us;     /* reception; server - raw clock (for the frequency regression) */
    uint32_t ip; uint16_t port;
    uint16_t ignored; int last_ignored; /* answers dropped while waiting, and why the last one was */
};
struct ntp_server { char name[64]; uint16_t port; };
#define NTP_MAX_SERVERS 4
extern struct ntp_server ntp_srv[NTP_MAX_SERVERS];
extern int ntp_n_srv;
int  ntp_server_parse(const char *s, struct ntp_server *o);             /* "name[:port]"; 0 ok */
int  ntp_resolve(const struct ntp_server *sv, uint32_t *ip);            /* WLAN state, access-point rule, DNS; 0 or error */
int  ntp_exchange(uint32_t ip, uint16_t port, uint32_t timeout_ms, struct ntp_sample *out);
const char *ntp_errtext(int e, const struct ntp_server *sv, uint32_t ip, const struct ntp_sample *sm, char *b, int cap);
void ntp_servers_store(void);                                           /* ntp_server= in \OPEN705\WLAN.TXT */

/* ---- RTC and time source (the priority rule is in M_NTP.md) ---- */
enum { TSRC_NONE, TSRC_GPS, TSRC_NTP, TSRC_CHRONY, TSRC_DCF77, TSRC_ECZAS, TSRC_N };
void m_time_source_note(int src, const char *detail, int corr_known, int32_t corr_s);   /* called by whoever wrote the RTC; corr = new - old RTC time */
const char *m_time_source_text(char *b, int cap);                       /* "GPS (RMC), 12 s ago" */
int  ntp_rtc_write(int src, const char *detail, char *text, int cap);   /* RTC := software clock + UTC offset, at a second boundary; 0 ok */
int  ntp_gps_valid(void);                                               /* 1 = the GPS receiver's time passes the GPS module's rule now */

/* ---- the one selector of who sets the RTC by itself (`time source ...`, time_source= in the profile file).
 * off: nobody (typed commands only). gps: the GPS module (`gps rtc auto`). ntp: the SNTP client (`ntp auto`).
 * chrony: the disciplined clock of the chrony-style client. auto: GPS while its time is valid, otherwise the
 * network - the SNTP client, or with `auto chrony` the chrony-style client (which then has GPS as its preferred
 * source and is the only writer). At any moment at most one of them writes. ---- */
enum { TSEL_OFF, TSEL_GPS, TSEL_NTP, TSEL_CHRONY, TSEL_AUTO, TSEL_DCF77, TSEL_ECZAS };
extern uint8_t time_sel, time_net_chrony;
int  time_chrony_on(void);              /* the chrony-style engine runs (chrony, or auto with the chrony network part) */
void m_time_select(int sel, int net_chrony);
void m_time_alias(int who, int on);     /* `gps rtc auto on|off` (TSRC_GPS), `ntp auto on|off` (TSRC_NTP) expressed in the selector */
const char *m_time_sel_text(char *b, int cap);
const char *m_time_store(void);         /* time_source= into the profile file -> note for the console */
void m_time_status(void);               /* `time status` */
int  m_time_writer_now(void);           /* who would write at this moment: 0 nobody, else TSRC_* */
int  m_time_last(int src, uint32_t *ago_s, const char **detail);        /* 1 = this source set the RTC since start: how long ago, with what */
const char *chr_state_text(void);       /* m_ntp_chrony.c: "not running" / "running: synchronised" ... */

/* ---- long-wave sources DCF77 / e-CzasPL in the selector (m_time_lf.c; M_NTP.md "Long-wave sources"). They are on-demand
 * sources: a run borrows the receiver (m_lftime), sets the RTC and gives the receiver back. `time source dcf77|eczas`: that
 * source alone sets the RTC, one run when selected and then every interval. `time lf dcf77|eczas|off [hours]`: in
 * `time source auto` (SNTP network part) a run every interval while neither GPS nor the network can set the RTC.
 * A run by itself starts only while the receiver is idle (deferred otherwise) and ends at any console command. ---- */
int  m_time_lf_src(void);               /* LFT_* the selector would run by itself now (0 = none) */
void m_time_lf_poll(void);              /* from m_ntp_poll */
void m_time_lf_selected(void);          /* m_time_select() was called: a run in progress ends, the next one is due soon */
int  m_time_lf_may_write(int src, char *why, int cap);                  /* a run confirmed the time: may it set the RTC now? */
void m_time_lf_done(int src, int result, const char *text);             /* a run ended: LFT_R_* of m_lftime.h */
void m_time_lf_cmd(char *arg);          /* `time lf ...` */
void m_time_lf_cfg(const char *v);      /* time_lf= of the profile file */
int  m_time_lf_sel_text(char *b, int cap);                              /* " + long-wave ..." for the selector text ("" = none) */
void m_time_lf_status(int src, char *b, int cap);                       /* one source's line of `time status` */

/* ---- console, main loop ---- */
void m_ntp_cmd(char *arg);              /* console: ntp <subcommand ...> */
void m_time_cmd(char *arg);             /* console: time <subcommand ...> (m_ntp_chrony.c) */
void m_ntp_poll(void);                  /* main loop: settings at start, automatic queries, the chrony-style engine */
void m_ntp_settings(void);              /* read time_source= / ntp_server= from the profile file now, if not done yet */
void m_time_shutdown(void);             /* before power-off / reboot: RTC from the disciplined clock, drift file */
void chr_poll(void); void chr_start(void); void chr_stop(void);          /* m_ntp_chrony.c */
#endif
