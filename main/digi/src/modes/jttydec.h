/* SPDX-License-Identifier: GPL-3.0-or-later
 * jttydec.h - JTTY (WSJT-X 3.2 keyboard mode) receiver for the open705 digi library, receive only.
 *
 * Port of the JTTY receiver of WSJT-X v3.2.0-rc1 (lib/jtty: jtty_mdecode.f90, jtty_peakup.f90, subtract_jtty.f90,
 * jtty_payload_correlators.f90, jtty_tbcc_decoder.f90, jtty_tbcc_list_decoder.f90, tbcc.f90, jtty_source_codec.f90, jtty_mod.f90;
 * (C) Joe Taylor K1JT and the WSJT-X development group, GPL-3.0-or-later; main/digi/PROVENANCE.md).
 *
 * Air interface: a transmission is 1..16 frames of 59 symbols (13 sync symbols 0 2 2 3 0 0 3 2 1 3 1 2 0, then 46 data symbols)
 * of 4-GFSK (BT 2, h 1, tone spacing = the symbol rate 31.25 Bd: 256 samples at 8 kS/s), 1.888 s a frame, about 127 Hz wide.
 * A frame carries 34 source bits (32 grammar bits, a reserved zero bit, the end-of-message bit) + CRC-12 (poly 0x80F) = 46 bits,
 * tail-biting rate-1/2 K = 10 convolutional code (generators 1167 / 1545 octal), Gray-mapped tone = 2 b0 + (b0 ^ b1).
 *
 * Receiver (as WSJT-X): every quarter frame (0.472 s) a chunk of 1.25 frames is searched: channel 0 = f0 +- ftol (the operator's
 * RX frequency, WSJT-X default 1500 +- 20 Hz), channels 1 / 2 = 1200 .. 1500 / 1500 .. 1800 Hz (tone 0).  Coherent 13-symbol sync
 * correlation over time (2 ms) x frequency (0.98 Hz) -> candidates -> (channel 0) peak-up of time and frequency -> sync gate
 * (> 6 of 13 sync tones right, sync SNR above smin) -> the 46 per-symbol tone correlations -> list-Viterbi (WAVA, 2 wraps, 4 paths
 * a state, 4 hypotheses) with coherent blocks of 1, 2, 4 symbols, then half-symbol energies -> CRC + reserved bit + source grammar
 * -> the decoded frame is subtracted and the search repeated; decoded frames join into messages (frame period continuation);
 * "retro" sweeps of the three earlier quarter-frame windows after a subtraction.
 * Differences to WSJT-X (8 kS/s, an embedded CPU): the chunk is mixed down and decimated to 1 kS/s complex (WSJT-X: 6 kS/s analytic);
 * the sync search FFT is 1024 points at 1 kS/s (0.977 Hz bins; WSJT-X 0.732 Hz); one sync-search time step = 2 ms as WSJT-X.
 * Freestanding, no allocation (the caller's work area). */
#ifndef JTTYDEC_H
#define JTTYDEC_H
#include <stdint.h>

#define JTTY_NSPS8      256          /* samples per symbol at 8 kS/s */
#define JTTY_NSYM       59
#define JTTY_NSYNC      13
#define JTTY_NDATA      46
#define JTTY_FRAME8     (JTTY_NSYM * JTTY_NSPS8)      /* 15104 samples = 1.888 s */
#define JTTY_STEP8      (JTTY_FRAME8 / 4)             /* 3776 samples = 0.472 s: one search step */
#define JTTY_DEC        8                             /* decimation 8 kS/s -> 1 kS/s */
#define JTTY_NSS        (JTTY_NSPS8 / JTTY_DEC)       /* 32 samples a symbol at 1 kS/s */
#define JTTY_FRAMED     (JTTY_NSYM * JTTY_NSS)        /* 1888 */
#define JTTY_STEPD      (JTTY_FRAMED / 4)             /* 472 */
#define JTTY_CHUNKD     (JTTY_FRAMED + JTTY_STEPD)    /* 2360: one search chunk */
#define JTTY_RINGD      8192u                         /* decimated history (complex): chunk + 3 retro steps + the new data */
#define JTTY_MSG_MAX    80
#define JTTY_ACTIVE_MAX 30

extern const uint8_t jtty_sync13[JTTY_NSYNC];

/* ---- codec (jttymsg.c): 34 source bits (bit 1 = the MSB of the 34-bit integer) -> text */
/* 1 = valid; text = the rendered atom (structured: with no trailing space; TEXT5: the 5 characters, spaces kept),
 * *is_text5, *eom set.  0 = an invalid source word (WSJT-X: discarded). */
int  jtty_unpack34(uint64_t w34, char *text, int cap, int *is_text5, int *eom);
/* the JTTY character of index 0..63 */
char jtty_char(int i);

/* ---- TBCC (jttytbcc.c) */
/* 34 payload bits (w34 as above) -> 46 information bits (payload + CRC-12) -> the 46 data tones */
void jtty_tbcc_encode(uint64_t w34, uint8_t tones[JTTY_NDATA]);
int  jtty_crc12_ok(const uint8_t bits[46]);
/* list decoding of the 46 data symbols: zc / zh = complex per-tone correlations (re, im) [46][4] (full symbol and half-symbol
 * energies, WSJT-X jtty_correlate_payload_symbols); returns 1 and *w34 for an accepted word (CRC, reserved bit, not all zero) */
typedef struct jtty_tbcc_ws jtty_tbcc_ws_t;
uint32_t jtty_tbcc_ws_bytes(void);
int  jtty_tbcc_decode(jtty_tbcc_ws_t *ws, const float zc[JTTY_NDATA][4][2], const float zh[JTTY_NDATA][4][2], uint64_t *w34, int *rung,
                      int (*poll)(void));      /* poll (may be 0): asked every few trellis blocks; nonzero = stop (returns -1) */

/* ---- the receiver (jttydec.c) */
typedef void (*jtty_line_fn)(void *user, const char *text, float freq_hz, float snr_db, float t_s, int nframes, int complete);
typedef struct {
    float f0, ftol;                  /* channel 0 (tone 0, Hz); 0 = 1500 / 20 */
    float smin;                      /* sync SNR gate, dB (0 = 4.6, WSJT-X rjtty_sub) */
    jtty_line_fn on_line; void *user;
} jtty_cfg_t;
typedef struct jtty_rx jtty_rx_t;
/* 20261219: the receiver core as a table - module "JTTY" in the firmware (main/modules/jtty); digi_jtty.c calls it through
 * digi_jtty_core(). Host builds (no DIGI_CORE_IN_MODULES): the linked core. */
struct jtty_core {
    uint32_t (*rx_bytes)(void);
    int      (*rx_init)(jtty_rx_t *rx, const jtty_cfg_t *cfg);
    void     (*rx_feed)(jtty_rx_t *rx, const int16_t *x, uint32_t n);
    uint32_t (*rx_pos)(const jtty_rx_t *rx);
    int      (*rx_step)(jtty_rx_t *rx, uint32_t end_d, int (*should_abort)(void));
};
uint32_t jtty_rx_bytes(void);
int  jtty_rx_init(jtty_rx_t *rx, const jtty_cfg_t *cfg);
/* 8 kS/s audio in (any block size): mixed down and decimated into the history ring */
void jtty_rx_feed(jtty_rx_t *rx, const int16_t *x, uint32_t n);
/* decimated samples received so far (the ring's write index, not wrapped) */
uint32_t jtty_rx_pos(const jtty_rx_t *rx);
/* one search step: the chunk that ends at decimated sample end_d (a multiple of JTTY_STEPD; the chunk and its three retro windows
 * must still be in the ring).  Lines go to cfg.on_line; returns the frames decoded or < 0.  should_abort: polled (may be 0). */
extern uint32_t jtty_stats[8];
int  jtty_rx_step(jtty_rx_t *rx, uint32_t end_d, int (*should_abort)(void));
/* messages still open (no EOM yet) are given out as they are (complete = 0) */
void jtty_rx_flush(jtty_rx_t *rx);
#endif
