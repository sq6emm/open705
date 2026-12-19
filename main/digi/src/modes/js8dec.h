/* SPDX-License-Identifier: GPL-3.0-or-later
 * js8dec.h - JS8 (JS8Call) decoder for the open705 digi library: Normal / Fast / Turbo / Slow, receive only.
 *
 * The air interface (JS8Call, GPL-3; lib/js8/genjs8.f90, JS8.cpp encode(), commons.h): 79 symbols of 8-FSK (tone spacing =
 * the symbol rate, no Gray code, continuous phase), three 7x7 Costas arrays at symbols 0, 36, 72 (Normal: 4 2 5 6 1 3 0 three
 * times; the other submodes 0 6 2 3 5 4 1 / 1 5 0 2 3 6 4 / 2 5 0 6 4 1 3), 58 data symbols = the (174,87) LDPC codeword (the
 * WSJT-X 1.9 code, js8_tab.h): 29 symbols of parity, then 29 of the message (72 bits = 12 characters of
 * 0-9 A-Z a-z - +, 3 frame-type bits, CRC-12 poly 0xc06 augmented, xor 42).
 *   submode  symbol (8 kS/s)  baud    period  start   duration
 *   Normal   1280             6.25    15 s    0.5 s   12.64 s
 *   Fast      800             10      10 s    0.2 s    7.90 s
 *   Turbo     400             20       6 s    0.1 s    3.95 s
 *   Slow     2560             3.125   30 s    0.5 s   25.28 s
 * Decoder: STFT (Hann over two symbols, half-symbol hop, half-tone bins: a 5^a 2^b mixed-radix FFT built on digi_fft), Costas
 * sync score over time x frequency, the best local maxima -> log-power metrics of the 58 data symbols -> bit LLRs -> sum-product
 * belief propagation (30 iterations) -> CRC-12 -> the frame text (js8msg.c).  Freestanding, no allocation. */
#ifndef JS8DEC_H
#define JS8DEC_H
#include <stdint.h>

enum { JS8_NORMAL = 0, JS8_FAST, JS8_TURBO, JS8_SLOW, JS8_NSUB };
typedef struct { uint16_t nsps; uint16_t start_ms; uint32_t period_ms; uint8_t costas; char name[8]; } js8_sub_t;
extern const js8_sub_t js8_subs[JS8_NSUB];
extern const uint8_t js8_costas[2][3][7];

typedef struct {
    char     frame[13];         /* the 12 characters of the frame (JS8Call's "data"), NUL terminated */
    uint8_t  bits3;             /* frame type bits: 1 first, 2 last, 4 data (Varicode::TransmissionType) */
    char     text[48];          /* the frame as JS8Call shows it (js8_unpack), NUL terminated */
    float    freq_hz;           /* tone 0 */
    float    dt_s;              /* start minus the submode's start delay */
    float    snr_db;            /* in 2500 Hz */
    int      score;             /* sync score (0.5 dB units) */
} js8_result_t;

/* the payload of one frame: 12 alphabet characters + frame bits -> 87 message bits (72 + 3 + CRC-12); -1 = a character outside
 * the alphabet */
int  js8_pack87(const char frame[12], int bits3, uint8_t m[87]);
/* 87 message bits -> the 79 tones of the submode's Costas set (the encoder: tests and the fixture generator; no transmitter) */
void js8_tones(const uint8_t m[87], int costas, uint8_t tones[79]);
/* CRC check + characters: 1 = valid (frame / bits3 set) */
int  js8_unpack87(const uint8_t m[87], char frame[13], uint8_t *bits3);
/* sum-product decoder of the (174,87) code: llr[174] in channel order (log P0/P1), m[87] out; returns the parity errors left
 * (0 = a codeword) */
int  js8_bp(const float llr[174], int maxit, uint8_t m[87]);

/* work area bytes for a capture of n samples at 8 kS/s over f_lo .. f_hi */
uint32_t js8_work_bytes(int sub, uint32_t n, float f_lo, float f_hi);
/* decode one capture (8 kS/s; sample 0 = the period start).  Returns the result count (<= maxout) or -1 (arguments / work). */
int  js8_decode(int sub, const int16_t *pcm, uint32_t n, float f_lo, float f_hi, js8_result_t *out, int maxout,
                void *work, uint32_t work_bytes, int (*should_abort)(void));

/* 20261219: the decoder core as a table - in the firmware it is the loadable module "JS8" (main/modules/js8, docs/MODULES.md); the
 * library's glue (digi_js8.c) calls it through digi_js8_core(). Built without DIGI_CORE_IN_MODULES (host tests) the glue uses the
 * linked core by itself. */
struct js8_core {
    uint32_t (*work_bytes)(int sub, uint32_t n, float f_lo, float f_hi);
    int      (*decode)(int sub, const int16_t *pcm, uint32_t n, float f_lo, float f_hi, js8_result_t *out, int maxout,
                       void *work, uint32_t work_bytes, int (*should_abort)(void));
};
/* js8msg.c: the frame text as JS8Call's DecodedText shows it (heartbeat / CQ, compound, directed, data, fast data) */
void js8_unpack_text(const char frame[12], int bits3, char *out, int cap);
#endif
