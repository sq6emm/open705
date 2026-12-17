/* open705 - module m_lftime: long-wave time signals DCF77 (77.5 kHz) and e-CzasPL (225 kHz) as time sources.
 * Design, signal path, timing, tests: main/diag/M_LFTIME.md. Console: `lftime ...`.
 * The receiver is tuned 1000 Hz below the carrier in USB, the carrier is a 1 kHz tone in the audio stream of the
 * IF-DSP (module AUDIO's SSIF0 stream, 8 kHz tap), decoded on the main CPU with integer arithmetic. */
#ifndef M_LFTIME_H
#define M_LFTIME_H
#include <stdint.h>

enum { LFT_NONE = 0, LFT_DCF77 = 1, LFT_ECZAS = 2 };
#define LFT_F_DST        0x01       /* summer time in force (DCF77 Z1; e-CzasPL local offset 2 h) */
#define LFT_F_LEAP       0x02       /* a leap second is announced (DCF77 A2: at the end of this hour; e-CzasPL LS) */
#define LFT_F_LEAP_NEG   0x04       /* ... a negative one (e-CzasPL LSS) */
#define LFT_F_ZONE_SOON  0x08       /* a change of the legal time is announced (DCF77 A1, e-CzasPL TZC) */

/* a decoded time, for a time-source selector: UTC second `utc` began when ms_now() was `tick_ms`
 * (so UTC now = utc + (ms_now() - tick_ms) / 1000; the receive-path delay is already taken off) */
struct lftime_fix {
    uint32_t utc;                   /* seconds since 2000-01-01 00:00:00 UTC */
    uint32_t tick_ms;               /* ms_now() at the start of that second */
    uint16_t sub_ms_err;            /* what the module claims for it: +- ms (path delay not calibrated: see M_LFTIME.md 7) */
    uint8_t  quality;               /* 0..100: 50 = just confirmed, more with carrier-to-noise */
    uint8_t  flags;                 /* LFT_F_* */
    int8_t   tz_h;                  /* legal time ahead of UTC, hours, as the station says (1 CET, 2 CEST) */
    uint8_t  live;                  /* 1 = the source is being decoded now and its clock is confirmed (the fix is fresh) */
};
int  lftime_get(int src, struct lftime_fix *f);         /* 1 = this source gave a confirmed time since power-up */
int  lftime_running(void);                              /* LFT_* being decoded now */
int  lftime_start(int src, uint32_t seconds);           /* background decoding (0 = no limit); 0 ok, -1 refused (text printed) */
void lftime_stop(void);                                 /* decoding off, receiver as it was before */
int  lftime_sync(int src, uint32_t timeout_s);          /* tune, decode, set the RTC, receiver as before; 0 = RTC set */
/* for the time-source selector (m_time_lf.c, M_NTP.md "Long-wave sources"): one run in the background */
enum { LFT_R_SET = 0, LFT_R_LEFT = 1, LFT_R_TIMEOUT = 2, LFT_R_FAILED = 3, LFT_R_OPERATOR = 4 };
int  lftime_sync_bg(int src, uint32_t timeout_s, char *why, int cap);   /* 0 = started; ends with m_time_lf_done(src, LFT_R_*, text) */
int  lftime_sel_run(void);                              /* 1 = such a run is in progress */

void m_lftime_cmd(char *arg);                           /* console `lftime ...` */
void m_lftime_poll(void);                               /* main loop */
void m_lftime_before_cmd(const char *line);             /* a console line is about to run: any but `lftime ...` ends the decoding */
int  m_lftime_holds(const char *line);                  /* module AUDIO's hook: 1 = leave the audio session open for this line */
void m_lftime_abort(void);                              /* RE-RUN ALL: decoding off, receiver back, nothing printed */
void m_lftime_fault(void);                              /* fault path: state forgotten, no hardware access */
#endif
