/* open705 module m_lftime - DCF77 (77.5 kHz) decoder on the receiver's audio (main/diag/M_LFTIME.md section 5).
 * Own integer code written after the owner's float receiver (firmware/common/dcf.c, dcfbits.c of the reference
 * repository): the same steps - envelope folded modulo one second against the "carrier drop" shape, the second
 * without a drop is the minute marker, per-second amplitude windows 10..90 / 110..190 / 300..900 ms, the checks of
 * the minute (bit 0, bit 20, one of CEST / CET, three parities, BCD ranges), a decoded minute counts only when it is
 * the previous decoded minute plus the minutes elapsed. Not taken over: the coherent carrier loop and the
 * phase-noise (PRN) bits - the envelope here is non-coherent (|I + jQ| of 10 ms), so nothing has to lock first.
 * Portable C (no firmware headers): the same file is built for the host harness emu/diag/m_lftime_ref. */
#ifndef M_LFTIME_DCF_H
#define M_LFTIME_DCF_H
#include <stdint.h>

#define DCF_FS      8000            /* samples per second */
#define DCF_BIN     80              /* samples per envelope value (10 ms) */
#define DCF_NSEC    128             /* seconds kept (ring) */
#define DCF_DOUBT   96              /* a bit with soft < this (of 255) is doubtful: only such a bit may be flipped by a parity */
#define DCF_Y_MIN   2025            /* years taken as plausible */
#define DCF_Y_MAX   2045

enum { DCF_OK = 0, DCF_E_START = -1, DCF_E_ZONE = -2, DCF_E_PARITY = -3, DCF_E_RANGE = -4, DCF_E_ERASED = -5, DCF_E_DATE = -6, DCF_E_FIXES = -7 };

struct dcf_time {
    uint32_t utc;                   /* start of the announced minute, seconds since 2000-01-01 00:00:00 UTC */
    uint8_t  cest, a1, a2, call;    /* Z1 (summer time), A1 (zone change announced), A2 (leap second announced), bit 15 */
    uint8_t  fixed;                 /* bits filled in (no second mark seen) or flipped (doubtful bit in a failing parity group) */
    uint8_t  min, hour, day, wday, mon, year;   /* local (legal) time as sent, year 0..99 */
};

/* one minute: v[k] = bit k of seconds 0..58 (0, 1, 2 = not received), soft[k] = 0..255 how sure. DCF_OK or DCF_E_*. */
int dcf_decode_minute(const uint8_t *v, const uint8_t *soft, struct dcf_time *out);    /* 59 each */
const char *dcf_errtext(int e);

typedef struct {
    /* mixer: 1 kHz to 0, sums of 10 ms */
    uint32_t nco_phase, nco_freq;
    int32_t  ai, aq;
    uint8_t  na;
    uint32_t nbin;                  /* envelope values so far; value k covers samples 80 k .. 80 k + 79 */
    uint32_t env[256];
    /* second mark: envelope folded modulo 1 s */
    uint32_t fold[100];             /* x16 */
    uint8_t  fb, fold_n;            /* position in the fold, seconds folded (saturates) */
    uint8_t  sec_ok, sec_good;      /* marks found; evaluations in a row that found them */
    uint8_t  p0;                    /* fold position of the second's start, rounded */
    int32_t  edge;                  /* the same in samples 0..7999 */
    uint32_t hi, lo;                /* carrier level / reduced level in the fold (x16) */
    uint32_t next_eval;             /* nbin at which the running second is evaluated */
    uint32_t sec_start;             /* its first envelope value */
    /* seconds */
    uint32_t nsec;
    uint8_t  v[DCF_NSEC], soft[DCF_NSEC];
    int64_t  ss[DCF_NSEC];          /* sample at which the second began */
    /* minute */
    uint8_t  min_lock, leap_wait, miss;
    uint32_t next_marker;           /* nsec index of the next minute marker */
    /* clock */
    uint8_t  synced, have_cand;
    struct dcf_time cand, anchor, last;
    int64_t  cand_s, anchor_s;      /* sample at which cand.utc / anchor.utc began */
    /* statistics */
    uint32_t n_nodip, n_ok, n_bad, n_confirmed, n_rejected, n_steps, n_leap;
    int8_t   last_err;
    uint32_t c_avg, var_avg;        /* carrier level (envelope units), its variance in the 300..900 ms window */
    uint8_t  ev;                    /* since dcf_rx_events(): 1 minute decoded, 2 minute failed, 4 clock set / stepped, 8 second marks found */
} dcf_rx_t;

void dcf_rx_init(dcf_rx_t *d);
void dcf_rx_samples(dcf_rx_t *d, const int16_t *x, uint32_t n);
int  dcf_rx_events(dcf_rx_t *d);
/* UTC at sample s (may lie ahead): 1 and the second + microseconds into it, 0 = no confirmed time yet */
int  dcf_rx_time(const dcf_rx_t *d, int64_t s, uint32_t *utc, uint32_t *usec);
int  dcf_rx_depth_pct(const dcf_rx_t *d);       /* depth of the second marks, 0..100 (85 = the transmitted 15 %) */
int  dcf_rx_level_db(const dcf_rx_t *d);        /* carrier tone, dB re full scale (dBFS) */
int  dcf_rx_cn0_db(const dcf_rx_t *d);          /* carrier to noise density, dB-Hz (from the scatter of the 10 ms envelope values) */
int  lft_db10(uint64_t num, uint64_t den);      /* 10 log10(num / den), truncated; -99 when num is 0 */
#endif
