/*
 * e-CzasPL 225 kHz time receiver - compile-time configuration of the decoder core as used in open705
 * (module m_lftime, main/diag/M_LFTIME.md).
 *
 * Taken over from eczas/Firmware/src/core/eczas_cfg.h of sq6emm/eCzasPL-TimeReceiver225kHz
 * (commit cf12b5d, 2026-10-08; MIT License, Copyright (c) 2024 e-CzasPL - full text in
 * main/diag/M_LFTIME.md section 11). Changed for open705:
 *   - sample rate 8 kHz (the main CPU's reduction of the IF-DSP's 48 kHz DCX_REC stream) instead of the
 *     10 kHz ADC of the dsPIC: DSP_BLOCK 16 instead of 20, so the DSP block rate stays 500 Hz and every
 *     constant counted in blocks (bit length, ramp, loop gains per block, detector) is unchanged;
 *   - FCY_HZ is not an instruction clock here: it only defines the timekeeper's tick, 1/8 us
 *     (1000 ticks per 8 kHz sample), counted on the AUDIO SAMPLE clock;
 *   - the receiver-hardware part (UART, SI4735 volume and antenna capacitor, NMEA position) is left out;
 *   - TK_SYNC_CONFIRMATIONS 2: the first synchronisation needs three agreeing frames, as the reference's
 *     NUCLEO receiver is built (firmware/nucleo-h723/Makefile);
 *   - the core's global names get the prefix ecz_ (macros below) so they cannot collide with other modules.
 */
#ifndef ECZAS_CFG_H
#define ECZAS_CFG_H

/* ---- names (open705): the sources keep the reference's identifiers, the linker sees ecz_* ---- */
#define dsp_init                 ecz_dsp_init
#define dsp_block                ecz_dsp_block
#define dsp_level_reset          ecz_dsp_level_reset
#define dsp_carrier_centihz      ecz_dsp_carrier_centihz
#define dsp_atan2                ecz_dsp_atan2
#define frame_decode             ecz_frame_decode
#define frame_confirm            ecz_frame_confirm
#define frame_crc8               ecz_frame_crc8
#define frame_rs_decode          ecz_frame_rs_decode
#define frame_rs_decode_erasures ecz_frame_rs_decode_erasures
#define frame_rs_encode          ecz_frame_rs_encode
#define frame_build              ecz_frame_build
#define frame_check_bits         ecz_frame_check_bits
#define tk_init                  ecz_tk_init
#define tk_frame                 ecz_tk_frame
#define tk_maintain              ecz_tk_maintain
#define tk_time                  ecz_tk_time
#define tk_second_tick           ecz_tk_second_tick
#define tk_valid                 ecz_tk_valid
#define tk_candidate_expected    ecz_tk_candidate_expected
#define tk_candidate_confirmed   ecz_tk_candidate_confirmed
#define tk_expected_n3           ecz_tk_expected_n3
#define tk_rate_ppb              ecz_tk_rate_ppb
#define tk_to_date               ecz_tk_to_date
#define tk_from_date             ecz_tk_from_date
#define SIN1024                  ecz_SIN1024

/* ---- Sampling ------------------------------------------------------------ */
#define FCY_HZ            8000000L    /* open705: tick rate of the timekeeper (8 ticks per us of the audio sample clock) */
#define ADC_FS_HZ         8000        /* open705: 8 kHz audio samples (mean of six 48 kHz frames of DCX_REC) */
#define TICKS_PER_SAMPLE  (FCY_HZ / ADC_FS_HZ)            /* 1000 */
#define DSP_BLOCK         16          /* samples per DSP block -> 500 Hz (reference: 20 at 10 kHz) */
#define DSP_RATE_HZ       (ADC_FS_HZ / DSP_BLOCK)         /* 500 */
#define TICKS_PER_BLOCK   (TICKS_PER_SAMPLE * DSP_BLOCK)  /* 16000 */

/* ---- Signal -------------------------------------------------------------- */
#define AUDIO_CARRIER_HZ  1000        /* USB at 224 kHz -> carrier at ~1 kHz */
#define BIT_RATE          50
#define SPB               (DSP_RATE_HZ / BIT_RATE)        /* 10 blocks per bit */
#define FRAME_BITS        96
#define PREAMBLE_BITS     27          /* 0x5555, 0x60, 101 */
#ifndef RAMP_BLOCKS
#define RAMP_BLOCKS       8           /* measured phase slew ~16 ms */
#endif

/* Frame detector: normalised correlation threshold against preamble (0..1),
 * expressed in 1/1024 units. Real frames score 0.35..0.95; everything that
 * passes is still subject to RS + CRC + time consistency checks. */
#ifndef DET_THRESHOLD_Q10
#define DET_THRESHOLD_Q10 300
#endif

/* Chase decoding: number of least-reliable bits tried when a frame fails
 * (2^n - 1 variants). 7 on the recordings: +9..+64 % frames over 5 (the most
 * at -3..-6 dB) with no wrong time reaching the clock; about 2.4x as many
 * miscorrected frames reach the timekeeper (which rejects them). */
#ifndef CHASE_BITS
#define CHASE_BITS        7
#endif

/* ---- Timekeeping --------------------------------------------------------- */
/* Delay between the moment encoded in a frame and the moment the frame start
 * is seen by the detector. open705: both stay 0 here - the receive-path delay is a run-time value of
 * m_lftime.c (`lftime delay`), applied when the audio sample clock is mapped to the CPU clock. */
#define TX_DELAY_US       0L
#define RX_DELAY_US       0L

#define HOLDOVER_VALID_S  (24L * 3600L)
#define SYNC_MAX_ERR_MS   100         /* frame accepted if within this of our clock */

#ifndef TK_SYNC_CONFIRMATIONS
#define TK_SYNC_CONFIRMATIONS 2       /* open705: three agreeing frames for the first sync (reference NUCLEO build) */
#endif

/* Last-resort decoding of frames that RS and Chase could not fix: erase up
 * to this many least reliable RS symbols (2, 4, 6; 0 = off). */
#ifndef GMD_MAX_ERASURES
#define GMD_MAX_ERASURES  4
#endif

/* Once synchronised, a frame that cannot be decoded is compared with the
 * frame the clock expects at that moment (number, time zone and flags from
 * the last good frame). If at least this share of its soft bits agrees
 * (1/1024), it counts as a timing update; it can never set a new time.
 * Undecodable true frames score ~0.85-0.95, a wrong frame number <= 0.69. */
#ifndef CONFIRM_MIN_Q10
#define CONFIRM_MIN_Q10   820
#endif

/* open705: called between the Chase / GMD retries of frame_decode() (a long decode must not starve the
 * firmware's polled audio pump) */
void ecz_yield(void);                  /* m_lftime.c: bg_poll(); the host harness: nothing */
#define ECZ_YIELD()       ecz_yield()

#endif
