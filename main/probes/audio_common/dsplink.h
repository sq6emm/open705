/* open705 probes - command link main CPU -> IF-DSP (SHARC IC202; the FPGA IC521 listens on the same
 * wires) and the receive-only word set built on it. See docs/RX_CONTROL.md for every word.
 *
 * Wire level = stock FUN_20119304 (set-up), FUN_20118e68 / FUN_2011913c (state machine), polled:
 *   RSPI3: P3_0 RSPCK3 DSPCK, P3_1 SSL30 DSPCS, P3_2 MOSI3 DSPR, P3_3 MISO3 DSPX; SPI mode 0, MSB
 *   first, 4 x 8 bit = one word, opcode in the top byte.  HSK0 = P7_6: high = a reply word waits.
 * Safety: dl_send() is the only function that transmits a command word and it refuses
 *   - op 00 with any of the bits 23 (transmit), 16 / 15 / 3 (CW / FSK / tone keying), 4 (TX modulation),
 *     10 (modulation source routing), 19, 20 (never set by stock in receive; meaning not traced),
 *   - op 02 unless bits 7,5,4 are 1,1,0 (the FPGA's boot-select field: must stay at "run"),
 *   - op 22 unless byte 2 (the TRANSMIT mode code) equals byte 1 (receive mode) and is one of the
 *     receive modes used here (00, 01, 02, 03, 0A), with the low byte 00 or 13 as in the stock trace,
 *   - op 40 with any value but the stock default 4007BDEF (meaning not traced),
 *   - op 58 / 59 with a non-zero payload (TX audio levels, TX monitor),
 *   - every opcode that is not in the receive list below.
 * Nothing here touches SCIF3 (sub-CPU), P4_9 (SCTXS) or any strobe of the RF / PA units. */
#ifndef DSPLINK_H
#define DSPLINK_H
#include "probe.h"

enum { DL_OK = 0, DL_E_BUSY = -1, DL_E_SHIFT = -2, DL_E_REFUSED = -3, DL_E_NOREPLY = -4 };

void dl_init(void);                         /* RSPI3 clock, pins, registers (stock values) */
void dl_off(void);                          /* RSPI3 disabled, P3_0..P3_3 back to port inputs */
int  dl_hsk0(void);
int  dl_allowed(uint32_t w);                /* 1 = dl_send would transmit it */
int  dl_send(uint32_t w);                   /* waits for HSK0 low (<= 2 ms), sends, stock gap after it */
int  dl_poll(uint32_t *reply);              /* 80000000, wait HSK0 (<= 500 us), FFFFFFFF -> reply word */
int  dl_identity(unsigned rec, unsigned half, uint32_t *reply);   /* E000000x, class F answer within 18 polls */
extern uint32_t dl_sent, dl_refused;

/* receive set-up */
enum { RX_USB = 1, RX_LSB = 2, RX_CW = 3, RX_AM = 4 };
#define RX_F_MIN   30000u
#define RX_F_MAX   24999999u               /* direct-sampling range only: no local oscillator involved */
#define RX_AF_DEFAULT 0x10u                /* stock default is 0x33 of 0xFF */
#define RX_AF_MAX     0x40u
const char *rx_mode_name(int mode);
uint32_t rx_word_freq(uint32_t hz);         /* op 13 */
int  rx_start(int mode, uint32_t hz, uint32_t af, int dry);   /* default block + operate block + AF gate open; dry: print only */
int  rx_retune(uint32_t hz);
int  rx_volume(uint32_t af);
int  rx_mute(void);                         /* AF gate closed, volume 0 */
int  rx_unmute(uint32_t af);                /* volume, AF gate open again */
#endif
