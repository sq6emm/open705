/* open705 product firmware - the UTC sources of the RT-core (20261218, docs/API.md 19): the selector (utc.c), the GPS receiver
 * (gps_inc.c = main/diag/m_gps_nmea.c by inclusion + a non-blocking driver), the NTP client over the WLAN station (ntp.c). The long-wave
 * sources (DCF77, e-CzasPL) are decoded by the application (main/firmware/dg/dg_lf.c) and arrive as TIME_OFFER.
 * Only <stdint.h> here: gps_inc.c includes it next to main/diag/m_gps_nmea.c (no rt.h there). */
#ifndef TIMESRC_H
#define TIMESRC_H
#include <stdint.h>

/* ---- utc.c: the selector and the settings */
enum { TS_AUTO = 0, TS_GPS, TS_NTP, TS_DCF77, TS_ECZAS, TS_RTC, TS_NMODE };    /* timesrc=auto|gps|ntp|dcf77|eczas|rtc */
#define NTP_SERVER_DEFAULT "pool.ntp.org"
#define NTP_SERVER_MAX 48
struct utc_cfg {
    uint8_t loaded, mode, gps_on;           /* mode TS_*; gps_on: gpson=1 powers the receiver (default 0: off) */
    uint8_t gns;                            /* 20261220: gpssys = gps (default) / gps+glo / gps+glo+sbas -> the @GNS mask 0x09 / 0x0B / 0x0F */
    uint32_t gen;                           /* +1 per load */
    char ntp_server[NTP_SERVER_MAX + 1];    /* ntpsrv, default pool.ntp.org */
};
extern struct utc_cfg utc_cfg;
/* a measured UTC: "unix_s.ms held at the ms clock at_ms" from source src (O705_UTC_*), quality 1..100. The selector records it
 * (status keys) and makes it the base when the mode and the qualities allow it. 1 = it became the base, 0 = recorded only */
int  utc_offer(int src, uint32_t unix_s, uint16_t ms, uint32_t at_ms, int quality, const char *note);
int  utc_cfg_check(const char *kv);         /* SETTINGS_PUT: 0 not a time key, 1 valid stored key (store, then utc_cfg_load), 2 = an
                                             * action (ntpsync=1), < 0 = -O705_E* */
int  utc_cfg_action(const char *kv);        /* the action of a 2 from utc_cfg_check: an O705_* status */
int  utc_cfg_get(char *kv, int cap);        /* SETTINGS_GET of a live key (timestat, timegps, timentp, timedcf, timeecz): 1 = answered */
void utc_cfg_load(void);                    /* the keys from the settings store (start, and after a SETTINGS_PUT of one) */
const char *utc_src_name(int src);

/* ---- gps_inc.c: the GPS receiver IC181 on SCIF2 (SM p.85: GPS_TXD P4_14, GPS_RXD P4_15, GPS_RST P11_2, GPSPWS P11_1, PSC P11_0) */
void gps_irq(void);                         /* the 1 kHz interrupt: SCIF2's receive FIFO into a RAM ring (115200 Bd, 16-byte FIFO) */
void gps_poll(void);                        /* main loop: power on / off as utc_cfg.gps_on says, the start-up commands, sentences, the time */
int  gps_stat(char *o, int cap);            /* one short line: off / starting / searching, n sats / fix 3D, n sats */
int  gps_describe(char *o, int cap);        /* console lines */
int  gps_console(const char *a, char *o, int cap);   /* 20261220: console `gps [sats]` */
int  gps_fix_locator(char loc[7]);          /* 20261218: 1 = a valid fix, loc = its 6-character locator AA00aa (spot.c, mygrid=auto) */
void gps_ev_poll(void);                     /* 20261218 (API 0.9 addition): EV_GPS once a second (APRS) */
extern uint32_t gps_lat_ms;                /* receiver delay from the UTC second to the first byte of its sentence burst (0: not measured) */

/* ---- ntp.c: SNTP client over the WLAN station */
void ntp_poll(void);                        /* main loop: DNS, one request, the answer; every NTP_POLL_S while the station is up */
void ntp_kick(void);                        /* ntpsync=1 / the server changed: a request at the next pass */
int  ntp_stat(char *o, int cap);            /* one short line */
int  ntp_describe(char *o, int cap);        /* console lines */
#endif
