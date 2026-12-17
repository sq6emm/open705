/*
 * Co-simulation interface for the IC521 open FPGA design (fpga/rtl/ic705_core.v) -- DESIGN ONLY,
 * not implemented yet. See fpga/README.md "Co-simulation hook".
 *
 * Intended implementation: `verilator --cc ic705_core.v` wrapped by a C++ file that owns the
 * Vic705_core instance, drives adc_dco/adc_d with the AD9266 interleaving (odd bits around the
 * rising DCO edge, even bits around the falling edge), bit-bangs FP_* and DSP* from the word
 * queues, and decodes the three I2S lines DFR_RXIF/DFR_SCIF/DFR_WFM (BCLK/FRM, 2 x 32-bit slots
 * per 48 kHz frame, the format Icom's IF-DSP program reads: fpga_design_spec.md 4.2) and the DAC.
 * All times are in clk_sys cycles (64.512 MHz); one call to ic705_cosim_run() per FRM frame
 * (1344 cycles) is the natural block size.
 */
#ifndef IC705_COSIM_H
#define IC705_COSIM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ic705_cosim ic705_cosim;

/* hexdir: directory holding nco_lut.hex and coef_*.hex (fpga/rtl). */
ic705_cosim *ic705_cosim_new(const char *hexdir);
void ic705_cosim_free(ic705_cosim *c);

/* Advance n cycles; adc[i] is the ADC sample of cycle i, dac[i] receives the DAC word
 * (offset binary, 12 bit) present on the pins during cycle i. Either pointer may be NULL. */
void ic705_cosim_run(ic705_cosim *c, const int16_t *adc, uint16_t *dac, size_t n);

/* Sub CPU FP link frame (big-endian word as logged by RZA1H_DEBUG=fplink). */
void ic705_cosim_fplink_word(ic705_cosim *c, uint32_t word);
/* Main CPU RSPI3 word to the IF-DSP (the FPGA only listens). */
void ic705_cosim_dsp_word(ic705_cosim *c, uint32_t word);

/* The link words of every frame since the previous call, as the IF-DSP's SPORTs receive them:
 * w[k][0..5] = DFR_RXIF L (Q | status byte), RXIF R (I), DFR_SCIF L, SCIF R, DFR_WFM L (audio |
 * level), WFM R (scope). Feed them to the SHARC model's SPORT4 A / 3 A / 4 B hooks unchanged.
 * Returns the number of frames. */
size_t ic705_cosim_frames(ic705_cosim *c, uint32_t (*w)[6], size_t max);
/* DFX_TXIF words for the coming frames (L, R; data in bits 31..8), one pair per FRM frame. */
void ic705_cosim_txif(ic705_cosim *c, const uint32_t (*w)[2], size_t n);

/* Status: last FP word, current RX phase increment, TX flag, ADC over-range. */
uint32_t ic705_cosim_fp_word(const ic705_cosim *c);
uint32_t ic705_cosim_rx_inc(const ic705_cosim *c);
int ic705_cosim_tx(const ic705_cosim *c);

#ifdef __cplusplus
}
#endif
#endif
