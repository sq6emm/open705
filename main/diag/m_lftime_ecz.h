/* open705 module m_lftime - e-CzasPL (225 kHz) receiver: the owner's decoder core (m_lftime_ecz_dsp / _frame / _tk,
 * taken over from eczas/Firmware/src/core) with the candidate handling of its firmware (src/hw/main.c
 * handle_candidate, host/sim.c confirm) and the plausibility gate of the NUCLEO receiver (firmware/nucleo-h723
 * main.c). main/diag/M_LFTIME.md section 4. Portable C: the same file is built for the host harness. */
#ifndef M_LFTIME_ECZ_H
#define M_LFTIME_ECZ_H
#include "m_lftime_ecz_dsp.h"
#include "m_lftime_ecz_tk.h"

#define ECZ_N_MIN_S 789004800UL       /* 2025-01-01 in seconds since 2000-01-01 (e-CzasPL time = 3 N) */
#define ECZ_N_MAX_S 1451692800UL      /* 2046-01-01 */

enum { ECZ_EV_FRAME = 1, ECZ_EV_CONFIRMED, ECZ_EV_BAD, ECZ_EV_IMPLAUSIBLE, ECZ_EV_NOT_TIME };

struct ecz_event {
    uint8_t  kind;                  /* ECZ_EV_* */
    uint8_t  tk;                    /* tk_result_t of a FRAME / CONFIRMED */
    uint8_t  status;                /* frame_status_t */
    int16_t  corr_q10;
    int64_t  tick;                  /* start of the frame, 1/8 us of the sample clock */
    frame_info_t fi;
};

typedef struct {
    dsp_t dsp;
    tk_t  tk;
    frame_info_t last_fi;           /* content of the last frame the clock took */
    uint8_t have_last;
    int16_t blk[DSP_BLOCK];
    uint8_t nblk;
    uint32_t n_cand, n_ok, n_bad, n_not_time, n_conf, n_implausible, n_rejected;
    int16_t last_snr_db, last_corr_q10;
} ecz_rx_t;

void ecz_rx_init(ecz_rx_t *e);
void ecz_rx_samples(ecz_rx_t *e, const int16_t *x, uint32_t n);    /* 8 kHz samples: demodulator + preamble detector only (cheap) */
int  ecz_rx_work(ecz_rx_t *e, struct ecz_event *ev);               /* decode a detected frame, if one waits: 1 = *ev filled */
int64_t ecz_rx_now(const ecz_rx_t *e);                             /* tick after the last sample taken */
int  ecz_rx_cn0_db(const ecz_rx_t *e);                             /* carrier to noise density from the loop's phase noise, dB-Hz */
int  ecz_rx_level_db(const ecz_rx_t *e);                           /* carrier tone, dBFS */
#endif
