/* open705 probes - audio link of the IC-705 main CPU (SSIF0/3/5 + DMAC), shared by audio_capture,
 * audio_tone and rx_tune. Register values are the stock firmware's (705E 1.40, audio driver
 * 0x200fed70-0x201002d8, traced in emu/audiomodel) unless a comment says "differs from stock".
 *
 * Wires (service manual p77 block diagram, p81 MAIN UNIT 2/8, p85 MAIN UNIT 6/8):
 *   P2_8  SSISCK0 <- BCLK      bit clock from the DSP/FPGA side (the CPU is slave)
 *   P2_9  SSIWS0  <- FRM       word select, 48 kHz
 *   P2_10 SSIRxD0 <- DCX_REC   IF-DSP -> CPU: L = receive audio before AF gain, R = second stream
 *   P2_11 SSITxD0 -> DCR_PLAY  CPU -> IF-DSP: L = playback to the speaker (8 kHz, zero-stuffed x6),
 *                              R = audio to the transmit modulator (always 0 in every probe)
 *   P2_6  SSIRxD3 <- DCX_LAN   IF-DSP -> CPU (audio for the network / data path)
 *   P7_10 SSIRxD5 <- DCX_FMT   IF-DSP -> CPU (per-mode demodulator output)
 * The speaker itself is NOT reachable from the main CPU: IF-DSP -> codec IC251 (AK4951, I2C from the
 * DSP) -> IC271 -> IC273 (TPA0211). */
#ifndef AUD_H
#define AUD_H
#include "probe.h"

#define AUD_FS 48000u

#define SSIF_BASE(n)   (0xE820B000u + 0x800u * (n))
#define SSICR(n)       REG32(SSIF_BASE(n) + 0x00)
#define SSISR(n)       REG32(SSIF_BASE(n) + 0x04)
#define SSIFCR(n)      REG32(SSIF_BASE(n) + 0x10)
#define SSIFSR(n)      REG32(SSIF_BASE(n) + 0x14)
#define SSIFTDR(n)     (SSIF_BASE(n) + 0x18)
#define SSIFRDR(n)     (SSIF_BASE(n) + 0x1C)
#define SSISR_IIRQ     0x02000000u
#define SSISR_ROIRQ    0x04000000u
#define SSISR_RUIRQ    0x08000000u
#define SSISR_TOIRQ    0x10000000u
#define SSISR_TUIRQ    0x20000000u

#define DMAC_CH(n)     ((n) < 8 ? 0xE8200000u + 0x40u * (n) : 0xE8200400u + 0x40u * ((n) - 8))
#define DM_N0SA 0x00
#define DM_N0DA 0x04
#define DM_N0TB 0x08
#define DM_N1SA 0x0C
#define DM_N1DA 0x10
#define DM_N1TB 0x14
#define DM_CRSA 0x18
#define DM_CRDA 0x1C
#define DM_CRTB 0x20
#define DM_CHSTAT 0x24
#define DM_CHCTRL 0x28
#define DM_CHCFG 0x2C
#define DM_CHITVL 0x30
#define DM_CHEXT 0x34
#define DMARS(n)       REG32(0xFCFE1000u + 4u * ((n) / 2))
#define CHSTAT_EN  0x01u
#define CHSTAT_ER  0x10u
#define CHSTAT_END 0x20u
#define CHSTAT_TC  0x40u

/* the stock channels (FUN_200fef94) */
#define AUD_CH_RX0 3    /* SSIF0 RX, DMARS 0xE2 */
#define AUD_CH_TX0 4    /* SSIF0 TX, DMARS 0xE1 */
#define AUD_CH_RX3 8    /* SSIF3 RX, DMARS 0xEE */
#define AUD_CH_RX5 12   /* SSIF5 RX, DMARS 0xF6 */

enum { AUD_SRC_REC = 0, AUD_SRC_LAN = 3, AUD_SRC_FMT = 5 };     /* = SSIF channel number */

struct aud_clk { uint32_t frm_edges, bclk_edges, data_edges, window_us, frm_hz; uint16_t ppr2_and, ppr2_or; };

/* Look at BCLK / FRM / DCX_REC as plain inputs for `ms` milliseconds (only the input buffers of
 * P2_8..P2_10 are switched on, and restored). Returns 1 when FRM toggles at 48 kHz +-2 %. */
int  aud_clock_check(struct aud_clk *c, uint32_t ms);
/* rails: 1 when P7_15 (PWRS) is an output driving high, i.e. somebody (main/probes/dsp_boot) switched the
 * DSP / FPGA / codec rails on. The audio probes never change that pin. */
int  aud_rails_on(void);

/* SSIF + pins. tx: also P2_11 / SSIF0 transmitter. Returns 0, or -1 when FRM does not toggle.
 * DMA channels armed before the call (aud_dma_rx_arm / aud_dma_tx_arm) are enabled by it directly
 * after the tenth word-select edge, in the stock order of FUN_200ff160 (ch 3 RX0, ch 4 TX0, ch 8 / 12). That
 * instant decides which slot of the frame the first word lands in: armed this way the first transmit
 * word goes out in the LEFT slot (the right slot of DCR_PLAY is the transmit modulator feed). */
int  aud_ssif_start(int src, int tx);
void aud_ssif_stop(int src, int tx);            /* stock stop sequence + pins back to plain inputs */

/* one-shot DMA: `bytes` (multiple of 8) of raw frames {L, R} (32-bit each) */
void aud_dma_rx_arm(int src, uint32_t dst, uint32_t bytes);     /* everything except SETEN; aud_ssif_start() enables it */
void aud_dma_tx_arm(uint32_t srcbuf, uint32_t bytes);
void aud_dma_rx_start(int src, uint32_t dst, uint32_t bytes);   /* receive only, SSIF already running: arm + enable now */
uint32_t aud_dma_left(int ch);                  /* bytes still to go (CRTB); 0 when finished */
uint32_t aud_dma_stat(int ch);
void aud_dma_stop(int ch);
int  aud_rx_channel(int src);

/* statistics over raw frames: slot 0 = L, 1 = R; samples are the top 16 bits (as the stock firmware uses them) */
struct aud_stat { int32_t min, max, mean; uint32_t rms, zero_cross, nonzero, n; uint32_t or_bits, and_bits; uint32_t est_hz; };
void aud_stats(const uint32_t *raw, uint32_t frames, int slot, struct aud_stat *s);
void aud_print_stat(const char *name, const struct aud_stat *s);
uint32_t aud_isqrt64(uint64_t v);
/* raw frames -> 16-bit stereo WAV in place: the file starts at `base` (44-byte header), raw data is at base + 64 */
uint32_t aud_make_wav(uint32_t base, uint32_t frames);

#define AUD_BUF_BASE 0x20200000u     /* scratch for audio data: above the probe image, below the shared scratch area */
#define AUD_BUF_END  0x20800000u
#define AUD_RAW(base) ((base) + 64u)
#endif
