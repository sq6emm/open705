/* digi_lftime.h - long-wave time-signal decoders: DCF77 (77.5 kHz) and e-CzasPL (225 kHz).
 *
 * Input: complex baseband IQ from the IF-DSP, interleaved int16 (I, Q), 12 kS/s (8 kS/s also accepted),
 * positive frequency = above the IQ centre ("USB-like": IQ = I + jQ of a signal exp(+j 2 pi f t)).
 * The carrier is expected at cfg.offset_hz in that stream (-1500..+1500 Hz) and may be a few Hz off it
 * (DCF77: the search range is +-cfg.search_hz, default 8 Hz; e-CzasPL +-40 Hz).
 *
 * Stream decoders (DESIGN.md): feed() only mixes and boxcar-decimates into a small ring (DCF77 -> 2 kS/s,
 * e-CzasPL -> 500 S/s); step(budget) does the rest and calls the callbacks from the caller's stack.
 * step() budget: poll points of about 500 ring samples each (DCF77: 0.25 s of signal; e-CzasPL: 1 s of signal);
 * a once-per-second job counts as a few points.  Without a clock this is the only unit; the library clock is
 * not used.  step() returns DIGI_BUSY while ring samples are left.
 *
 * Time stamps: "sample" counts input IQ pairs fed since init (the first pair is 0).  A time fix says: the UTC
 * second utc_s began at input pair index  sample + frac  (frac -0.5..+0.5, fractional pair).  The filter delays
 * of this library (boxcar) are already removed; delays of the IF-DSP and of the transmitter are not.
 *
 * The library has no libm and no malloc; the instance structs are plain memory (alignment 8) that the caller
 * provides.  Licence: GPL-3.0-or-later (the library); digi_lft_ecz_*.[ch] are MIT (e-CzasPL core, see headers).
 */
#ifndef DIGI_LFTIME_H
#define DIGI_LFTIME_H
#include "digi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* fix flags */
#define DIGI_LF_DST        0x01u    /* summer time in force (DCF77 Z1; e-CzasPL: tz offset >= 2 h) */
#define DIGI_LF_LEAP_ANN   0x02u    /* leap second announced (DCF77 A2 / e-CzasPL LS) */
#define DIGI_LF_ZONE_ANN   0x04u    /* change of time zone / DST announced (DCF77 A1 / e-CzasPL TZC) */
#define DIGI_LF_PM_TIMING  0x08u    /* DCF77: the second boundary comes from the phase code (else from the AM marks) */
#define DIGI_LF_PREDICTED  0x10u    /* DCF77: minute accepted by the expected-frame test, not a stand-alone decode */
#define DIGI_LF_LEAP_NEG   0x20u    /* e-CzasPL: the announced leap second is a deletion */

typedef struct {
    uint32_t utc_s;          /* seconds since 2000-01-01 00:00:00 UTC (leap seconds not counted) of the second that began */
    uint64_t sample;         /* input pair index nearest to that second's start */
    float    frac;           /* start = sample + frac, input pairs (-0.5 .. +0.5) */
    float    accuracy_us;    /* estimated 1-sigma timing error of the start, microseconds (source: marks / phase code / frames) */
    int16_t  quality;        /* 0..100 */
    uint8_t  flags;          /* DIGI_LF_* */
    int8_t   tz_hours;       /* local time minus UTC, hours (DCF77 1 or 2; e-CzasPL 0..3) */
    float    freq_err_hz;    /* carrier minus cfg.offset_hz (Hz): the IF-DSP / oscillator error */
    float    cn0_dbhz;       /* carrier to noise density */
    uint8_t  am_ok, pm_ok;   /* DCF77: this minute decoded by the amplitude path alone / by the phase code alone (stand-alone) */
    uint8_t  agree;          /* DCF77: percent of the 59 hard bits on which AM and PM agree (255 = PM not usable) */
    uint8_t  confirmed;      /* 1 = confirmed by two agreeing minutes / three agreeing frames (the clock is declared set) */
} digi_lf_fix_t;
typedef void (*digi_lf_fix_fn)(void *user, const digi_lf_fix_t *fix);

#define DIGI_LF_NO_PM   0x1u    /* test: DCF77 amplitude path only (second marks and AM bits) */
#define DIGI_LF_NO_AM   0x2u    /* test: DCF77 phase code only (bits and second timing; AM only finds the second mark) */
#define DIGI_LF_FIX_UNCONFIRMED 0x4u  /* also report a single decoded minute / frame (confirmed = 0) */

typedef struct {
    float    offset_hz;      /* carrier offset in the IQ stream, default 0 */
    uint32_t fs_in;          /* input rate: 12000 (0 = default) or 8000 */
    digi_result_fn on_result; void *user;           /* digi_result_t per confirmed fix (text "2026-12-07 03:14:00Z CET") */
    digi_lf_fix_fn on_fix;    void *fix_user;       /* the rich fix (may be NULL) */
    uint32_t flags;          /* DIGI_LF_NO_PM ... */
    float    search_hz;      /* residual frequency search range +-Hz, 0 = default */
} digi_lf_cfg_t;

typedef struct {
    uint64_t in_pairs;       /* IQ pairs fed */
    uint32_t overruns;       /* ring overflows (step() not called often enough): the decoder restarts its tracking */
    uint32_t minutes, confirmed, failed;   /* DCF77: frames tested ok / confirmed / frames that failed the checks at a minute end
                                              e-CzasPL: frames decoded / accepted by the timekeeper / bad candidates */
    uint32_t wrong_time;     /* (test aid, always 0 in the library) */
    uint8_t  state;          /* 0 searching carrier, 1 carrier tracked, 2 second marks, 3 time known, 4 confirmed */
    float    cn0_dbhz, freq_err_hz;
    float    mark_sigma, pm_sigma;   /* DCF77 */
} digi_lf_stats_t;

/* instance memory */
#define DIGI_DCF77_BYTES   (80u * 1024u)       /* sizeof the private state: 76 944 bytes */
#define DIGI_ECZAS_BYTES   (20u * 1024u)       /* 18 352 bytes */
typedef struct { uint64_t m[DIGI_DCF77_BYTES / 8]; } digi_dcf77_t;
typedef struct { uint64_t m[DIGI_ECZAS_BYTES / 8]; } digi_eczas_t;

/* each: DIGI_ERR_ARG on bad cfg, 0 otherwise.  feed(): iq = npairs of I, Q; cheap. */
int  digi_dcf77_init(digi_dcf77_t *d, const digi_lf_cfg_t *cfg);
void digi_dcf77_feed(digi_dcf77_t *d, const int16_t *iq, uint32_t npairs);
int  digi_dcf77_step(digi_dcf77_t *d, uint32_t budget);
int  digi_dcf77_get_fix(const digi_dcf77_t *d, digi_lf_fix_t *fix);    /* last confirmed fix; 1 = valid */
void digi_dcf77_stats(const digi_dcf77_t *d, digi_lf_stats_t *s);

/* Missing input: npairs IQ pairs were lost before the next feed() (the IF-DSP stream reports a drop count).
 * The pair count goes on, so "sample" of later fixes still counts from init including the lost pairs.
 *   - up to 120 s: the decoder sees zeros for that span (cheap: O(npairs / decimation)) and coasts: carrier loop
 *     and second grid are held; a few seconds cost nothing but the bits / frames that fell into the gap
 *   - longer: the decoder restarts from the carrier search (a fix needs to be confirmed again)
 * Without this call a loss shifts every later time stamp by the lost amount until the decoder has re-synchronised
 * by itself (DCF77: the second grid follows within ~1 min, the pair index stays wrong for good). */
void digi_dcf77_drop(digi_dcf77_t *d, uint32_t npairs);
void digi_eczas_drop(digi_eczas_t *d, uint32_t npairs);

int  digi_eczas_init(digi_eczas_t *d, const digi_lf_cfg_t *cfg);
void digi_eczas_feed(digi_eczas_t *d, const int16_t *iq, uint32_t npairs);
int  digi_eczas_step(digi_eczas_t *d, uint32_t budget);
int  digi_eczas_get_fix(const digi_eczas_t *d, digi_lf_fix_t *fix);
void digi_eczas_stats(const digi_eczas_t *d, digi_lf_stats_t *s);

/* --- helpers (also used by the tests) --- */
/* seconds since 2000-01-01 <-> civil date; month 1..12 */
uint32_t digi_lf_days2000(int y, int mo, int d);
void     digi_lf_civil(uint32_t utc_s, int *y, int *mo, int *d, int *h, int *mi, int *s);
/* DCF77 pseudo-random phase code: chip 0..511 (0 or 1; the transmitted phase is inverted for chips 1) */
void     digi_dcf77_prn(uint8_t chips[512]);

#ifdef __cplusplus
}
#endif
#endif
