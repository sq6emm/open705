/* open705 - module GPS/GNSS (m_gps*.c): receiver driver, NMEA parser, state, locator, RTC, LCD page, track log.
 * Documentation: M_GPS.md. Console: `gps <subcommand>`; tests: group m_gps; LCD page: GPS. */
#ifndef M_GPS_H
#define M_GPS_H
#include <stdint.h>

/* ---- satellite systems ---- */
enum { GSYS_GPS, GSYS_SBAS, GSYS_GLO, GSYS_GAL, GSYS_BDS, GSYS_QZS, GSYS_NAV, GSYS_N };
extern const char *const gps_sys_name[GSYS_N];      /* "GPS" "SBS" "GLO" "GAL" "BDS" "QZS" "NAV" */
extern const char gps_sys_letter[GSYS_N + 1];       /* "GSRECJI" */

#define GPS_MAX_SATS 64
#define GPS_MAX_USED 48
#define GPS_LINE_MAX 100                            /* longest accepted sentence, without CR LF (NMEA: 82) */
#define GPS_NONE16   0xFFFFu
struct gps_sat {
    uint16_t prn;           /* number as the receiver sends it (GLONASS 65.., QZSS 193..) */
    uint16_t az;            /* degrees, GPS_NONE16 = not given */
    int8_t   el;            /* degrees, -1 = not given */
    uint8_t  snr;           /* dB-Hz, 255 = not tracked */
    uint8_t  sys;           /* GSYS_* */
    uint8_t  group;         /* GSYS_* of the talker that listed it (the unit a GSV cycle replaces) */
};
struct gps_used { uint16_t prn; uint8_t sys, group; };

/* ---- everything the parser knows (one instance: gps) ---- */
struct gps_state {
    /* fix */
    uint8_t  quality;       /* GGA field 6: 0 none, 1 GPS, 2 DGPS ... */
    uint8_t  fix_mode;      /* GSA: 0 unknown, 1 none, 2 = 2D, 3 = 3D */
    uint8_t  rmc_status;    /* 'A', 'V' or 0 */
    uint8_t  pos_valid, alt_valid, sog_valid;
    uint8_t  used_gga;      /* satellites used, GGA field 7 */
    int32_t  lat_e7, lon_e7;            /* degrees * 1e7, north / east positive */
    int32_t  alt_dm, geoid_dm;          /* 0.1 m */
    uint32_t speed_ckn, speed_ckmh;     /* 0.01 kn, 0.01 km/h */
    uint32_t course_cdeg;               /* 0.01 degree, true */
    uint16_t pdop, hdop, vdop;          /* * 100, GPS_NONE16 = not given */
    /* time (UTC) */
    uint8_t  have_tod, have_date;
    uint8_t  hh, mm, ss, mon, day;
    uint16_t year;
    uint8_t  date_src;                  /* 'R' = RMC, 'Z' = ZDA */
    uint8_t  streak;                    /* consecutive RMC epochs with status A and a plausible date */
    uint32_t rmc_epoch;                 /* seconds since 2000-01-01 of the last such RMC */
    uint32_t rmc_seq;                   /* counts RMC sentences accepted */
    uint32_t t_tod_ms, t_rmc_ms, t_vtg_ms, t_any_ms;    /* ms_now() of reception */
    /* satellites */
    uint8_t  n_sat, n_used;
    struct gps_sat sat[GPS_MAX_SATS];
    struct gps_used used[GPS_MAX_USED];
    /* counters */
    uint32_t n_ok, n_cksum, n_malformed, n_overrun;
    uint32_t n_type[8];                 /* GGA RMC GSA GSV VTG ZDA GLL other */
};
extern struct gps_state gps;

/* ---- parser (m_gps_nmea.c; no hardware access) ---- */
enum { GPS_T_GGA, GPS_T_RMC, GPS_T_GSA, GPS_T_GSV, GPS_T_VTG, GPS_T_ZDA, GPS_T_GLL, GPS_T_OTHER,
       GPS_E_NOTNMEA = -1, GPS_E_CKSUM = -2, GPS_E_LONG = -3, GPS_E_MALFORMED = -4, GPS_E_FIELD = -5 };
int  gps_nmea_line(const char *line, uint32_t now_ms);    /* one sentence without CR LF -> GPS_T_* or GPS_E_* */
const char *gps_nmea_result(int r);                 /* "GGA" ... / "rejected (...)" text of a result */
void gps_nmea_reset(void);                          /* forget everything, counters too */
void gps_nmea_stale(void);                          /* the receiver went silent: fix, position, satellites gone */
int  gps_sat_used(const struct gps_sat *s);
const char *gps_time_invalid(uint32_t now_ms);      /* 0 = UTC is trustworthy (the RTC rule), else the reason */
const char *gps_fix_name(void);                     /* "none" "2D" "3D" "fix" */
void gps_locator(int32_t lat_e7, int32_t lon_e7, char out[9]);     /* Maidenhead, 8 characters */
int  gps_parse_deg(const char *s, int32_t *e7);     /* "-34.91" -> degrees * 1e7; 0 ok */
uint32_t gps_epoch(int y, int mo, int d, int h, int mi, int s);    /* seconds since 2000-01-01 00:00:00 */
void gps_civil(uint32_t epoch, int *y, int *mo, int *d, int *h, int *mi, int *s, int *wday);   /* wday 0 = Sunday */
int  gps_selftest_parse(char *msg, int cap);        /* 0 ok */
int  gps_selftest_loc(char *msg, int cap);

/* ---- driver (m_gps.c) ---- */
enum { GPSD_OFF, GPSD_RUN, GPSD_STOPPED, GPSD_SLEEP };
enum { GPS_START_HOT, GPS_START_COLD, GPS_START_WARM };
extern int gpsd_state;
extern char gpsd_version[12];
extern const char *gpsd_note;                       /* why the driver is off, "" if by command */
extern uint8_t gpsd_nodata, gpsd_user_off;
void m_gps_cmd(char *arg);                          /* console: gps <subcommand ...> */
void m_gps_poll(void);                              /* main loop */
void m_gps_rx_pump(void);                           /* bg_poll: SCIF2 receive FIFO -> ring */
void m_gps_yield(void);                             /* gps_on() of t_radio.c: a test takes the receiver */
int  m_gps_start(int kind, int verbose);            /* power up + stock sequence + start; 0 ok */
void m_gps_stop_off(int verbose);                   /* @GSTP, @BUP, supply off */
int  m_gps_log_active(void);
const char *m_gps_log_text(char *b, int cap);
const char *m_gps_psave_text(char *b, int cap);
extern uint8_t gps_rtc_auto;
/* RTC path and UTC offset shared with the time module (m_ntp*.c): epoch = seconds since 2000-01-01, RTC local time */
int  m_gps_rtc_read(uint32_t *e);                   /* 0 ok, -100 not a valid time, else an I2C error */
int  m_gps_rtc_write(uint32_t e, uint8_t tag);      /* registers 10h..16h + the tag in 20h */
const char *m_gps_rtc_errtext(int r);
int  m_gps_tz(void);                                /* minutes the RTC is ahead of UTC (`gps tz` = `ntp offset`) */
void m_gps_tz_set(int minutes);

/* ---- LCD page GPS (m_gps_page.c) ---- */
int  ui_gps_page(void);                             /* page index, after INPUTS */
void m_gps_page_draw(void);                         /* ui_redraw: whole page again at the next poll */
void m_gps_page_poll(void);
#endif
