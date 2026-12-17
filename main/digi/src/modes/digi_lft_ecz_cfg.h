/* digi_lft_ecz_cfg.h - configuration of the e-CzasPL decoder core (frame.c / timekeeper.c) as used in digi.
 *
 * The core (digi_lft_ecz_frame.[ch], digi_lft_ecz_tk.[ch]) is taken over from eczas/Firmware/src/core of
 * sq6emm/eCzasPL-TimeReceiver225kHz (commit cf12b5d, 2026-10-08) through main/diag/m_lftime_ecz_*.c of this project; the
 * demodulator (dsp.c) is NOT used, digi_eczas.c has an IQ version of it.
 *   MIT License, Copyright (c) 2024 e-CzasPL
 *   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
 *   documentation files (the "Software"), to deal in the Software without restriction, including without limitation
 *   the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and
 *   to permit persons to whom the Software is furnished to do so, subject to the following conditions: The above
 *   copyright notice and this permission notice shall be included in all copies or substantial portions of the
 *   Software.  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
 *   LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
 *   SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
 *   OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 *   DEALINGS IN THE SOFTWARE.
 * Changes for digi: block rate 500 Hz kept (an integrate-and-dump of the IQ samples); the timekeeper tick is 1/12 us of
 * the input sample clock (1000 ticks per 12 kS/s pair, 1500 per 8 kS/s pair); global names get the prefix lft_ecz_;
 * no file-scope variables; three agreeing frames for the first synchronisation.
 */
#ifndef DIGI_LFT_ECZ_CFG_H
#define DIGI_LFT_ECZ_CFG_H

#define frame_decode             lft_ecz_frame_decode
#define frame_confirm            lft_ecz_frame_confirm
#define frame_crc8               lft_ecz_frame_crc8
#define frame_rs_decode          lft_ecz_frame_rs_decode
#define frame_rs_decode_erasures lft_ecz_frame_rs_decode_erasures
#define frame_rs_encode          lft_ecz_frame_rs_encode
#define frame_build              lft_ecz_frame_build
#define frame_check_bits         lft_ecz_frame_check_bits
#define tk_init                  lft_ecz_tk_init
#define tk_frame                 lft_ecz_tk_frame
#define tk_maintain              lft_ecz_tk_maintain
#define tk_time                  lft_ecz_tk_time
#define tk_second_tick           lft_ecz_tk_second_tick
#define tk_valid                 lft_ecz_tk_valid
#define tk_candidate_expected    lft_ecz_tk_candidate_expected
#define tk_candidate_confirmed   lft_ecz_tk_candidate_confirmed
#define tk_expected_n3           lft_ecz_tk_expected_n3
#define tk_rate_ppb              lft_ecz_tk_rate_ppb
#define tk_to_date               lft_ecz_tk_to_date
#define tk_from_date             lft_ecz_tk_from_date
#define tk_point_t               lft_ecz_tk_point_t
#define tk_cand_t                lft_ecz_tk_cand_t
#define tk_t                     lft_ecz_tk_t
#define tk_date_t                lft_ecz_tk_date_t
#define tk_result_t              lft_ecz_tk_result_t
#define frame_info_t             lft_ecz_frame_info_t
#define frame_status_t           lft_ecz_frame_status_t

#define FCY_HZ            12000000L   /* timekeeper tick: 1/12 us of the input sample clock */
#define TICKS_PER_BLOCK   24000L      /* one 500 Hz block */
#define DSP_BLOCK         24
#define DSP_RATE_HZ       500
#define BIT_RATE          50
#define SPB               (DSP_RATE_HZ / BIT_RATE)        /* 10 blocks per bit */
#define FRAME_BITS        96
#define PREAMBLE_BITS     27
#ifndef RAMP_BLOCKS
#define RAMP_BLOCKS       8
#endif
#ifndef DET_THRESHOLD_Q10
#define DET_THRESHOLD_Q10 300
#endif
#ifndef CHASE_BITS
#define CHASE_BITS        7
#endif
#define TX_DELAY_US       0L
#define RX_DELAY_US       0L
#define HOLDOVER_VALID_S  (24L * 3600L)
#define SYNC_MAX_ERR_MS   100
#ifndef TK_SYNC_CONFIRMATIONS
#define TK_SYNC_CONFIRMATIONS 2       /* three agreeing frames for the first synchronisation */
#endif
#ifndef GMD_MAX_ERASURES
#define GMD_MAX_ERASURES  4
#endif
#ifndef CONFIRM_MIN_Q10
#define CONFIRM_MIN_Q10   820
#endif
#define ECZ_YIELD()       ((void)0)
#endif
