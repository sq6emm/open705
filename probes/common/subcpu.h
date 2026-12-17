/* open705 probes - link to the sub-CPU IC901 (STM32L051) on SCIF3, as the stock application drives it.
 *
 * Why a UI probe needs it: the backlight (BKLV = IC901 PA15, TIM2 PWM into IC21 CTRL) and the 16
 * front keys (resistor ladders KI0..KI3 on IC901 ADC pins + XFC) hang on the sub-CPU, not on the
 * main CPU (IC-705_SM.pdf p78, p86).
 *
 * What the sub-CPU firmware does with frames (its application image, the "aux2" part of the user's
 * 705E140.dat, was disassembled and run in an emulator; addresses are its flash addresses):
 *   - after reset it is in STANDBY (mode 1): TXS/VTXS/UTXS, LEDs, PLL and FPGA lines low, backlight
 *     PWM 0 %, CPU in STOP, woken by SCTRG. Data frames are stored but nothing is applied (0x0800220C).
 *   - FB A4 A4 FE -> mode 2: its main loop runs WITHOUT the transmit gate and without the PLL/FPGA
 *     handler (those run only in mode 0, check at 0x08004276). In mode 2 it applies the backlight
 *     level, scans keys, answers report requests. This is the only mode the probes use.
 *     HOW SURE: this is the result of ONE analysis of the firmware image; it has not been verified
 *     independently, and not on hardware.
 *   - FB A1 A1 FE -> mode 0 (full operate: transmit gate and PLL armed), FB A2 A2 FE in mode 0 ->
 *     firmware updater. NEVER sent by a probe.
 *   - What stock does: A4 only in its start-up / stand-by path (FUN_20120bdc from FUN_20121d5c,
 *     FUN_20078644, FUN_200788c4). In its operate path it sends A1 (FUN_20120960(0) through
 *     FUN_20120b50, called from FUN_2007b168 / FUN_2006c2bc) a few milliseconds after PWRS went high.
 *     "PWRS on with the sub-CPU in mode 2" - what panel step 2 produces - is therefore NOT a state
 *     the stock firmware stays in. Panel step 2 raises PWRS only after it has read the identity
 *     120E00101E00 from the sub-CPU in the same run (the firmware the analysis was made on).
 *   - FB A3 A3 FE -> back to standby: everything off, command struct cleared, STOP.
 *   - TXS/VTXS/UTXS can rise only with ALL of: mode 0, command byte 0x0D bit 0 (PLL init), a
 *     frequency in bytes 6..0x0A, byte 0x0B bit 0, and the line SCTXS (main CPU P4_9) high
 *     (0x0800361E, 0x080035AC). None of these is ever produced here.
 * Therefore sub_tx() transmits ONLY these frames and refuses everything else in code:
 *     FB A4 A4 FE                  wake into mode 2          FB A3 A3 FE   back to standby
 *     FC 00 00 LL FE               backlight level LL = 0..100 (command bytes 0-1 -> TIM2 CCR1; the stock
 *                                  table 0x202e057c never exceeds 100 = 24 % duty)
 *     FC 0B 0C FE                  request key bytes (bit 3) + status byte (bit 2); bits 0/1 (TX request) = 0
 *     FC 0C 3F FE                  request the six analog values (stock FUN_201214f8)
 *     FC 0D 02 FE                  request identity (bit 1). Stock asks for it with command byte 0x0D = 03 inside
 *                                  a whole-struct frame (FUN_201211b4: |= 3); bit 0 of that value is the PLL-init
 *                                  bit and is never sent by a probe, so only the identity bit of the stock value
 *                                  goes out. (Bit 3, raw key-ladder values, is never set by stock: not used.)
 *     FC 0E <8 threshold bytes> FE key-ladder thresholds (command bytes 0x0E..0x15), stock values only
 * SCRES (P10_7) and the sub-CPU jig pins are never touched; SCTXS (P4_9) is never driven high
 * (rails.c drives it LOW together with PWRS, otherwise it is an input with its pull-down).
 *
 * A TRANSMIT THAT BREAKS OFF MID-FRAME (SUB_E_TX after the first byte went out; a main-CPU side
 * fault, the main CPU is the clock master) leaves a partial frame in the sub-CPU's receive buffer.
 * Whether its parser drops that at the next request is not known, and a following frame could be
 * appended to it and land in other command bytes. Therefore nothing more is sent in that run - not
 * the exit frames either (sub_shutdown() says so on the console) - and the sub-CPU stays in mode 2
 * with the backlight level it had. MANDATORY afterwards: remove battery, DC and USB, wait for the
 * LED to go dark + 10 s (= the cold start of docs/INSTALL.md) before anything else is run.
 *
 * Link (stock FUN_20120ec4, FUN_2006b350, FUN_2006b4e8, FUN_20121d5c; SM p85/p86): SCIF3
 * clock-synchronous, the main CPU is the clock master: SCSMR 0x80, SCBRR 7 = P1/32 = 2 Mbit/s, LSB
 * first (sub side: SPI1 slave, CPOL 1, CPHA 1). SCSCK P5_2, SCRXD P5_4 (alternative 5), SCTXD P5_3
 * (alternative 5 only while sending, else GPIO high), SCTRG P7_11 (output, idle high), SCACK P7_9.
 *   send:    wait SCACK high, SCTRG low, wait SCACK low, TE, bytes, SCTRG high
 *   receive: the sub-CPU pulls SCRXD low when it has a report (only while SCTXD is high); SCTXD low
 *            (GPIO), 50 us, RE: the main clocks the whole frame in (the sub-CPU sends it by DMA
 *            while SCTXD is low, 0x08003F48 / ISR 0x08003A20), SCTXD high ends it. This is the
 *            application path (stock FUN_20120c20 + interrupt handler); the stock routine
 *            FUN_2006b4e8, which does one handshake per byte, belongs to the firmware updater. Frame
 *            FC <offset> <data> FE into a 0x36-byte report image, bytes >= FB escaped as FF 0x.
 */
#ifndef SUBCPU_H
#define SUBCPU_H
#include "probe.h"

#define SUB_REPLY 0x36          /* size of the sub-CPU report image (offsets 0..0x35) */
/* report image (sub-CPU firmware 0x08003210): */
#define SUB_R_MATRIX 0x00       /* 3 bytes diode matrix (model / region straps) */
#define SUB_R_IDENT  0x03       /* 12 ASCII characters, "120E00101E00" in E 1.40 */
#define SUB_R_KI     0x1F       /* raw key ladders KI0..KI3: 4 x (high 3 bits, low 7 bits) of a 10-bit ADC value */
#define SUB_R_ANALOG 0x27       /* 6 x 2 bytes, same packing: ALC, VDL, THML, BTSENC, VIN, TEMP */
#define SUB_R_KEYS   0x33       /* 2 bytes: 16 front keys, 1 = pressed (needs the thresholds); 0x34 bit 7 = XFC */
#define SUB_R_STATUS 0x35       /* bit 0 = level of the sub-CPU's PC14 (EXTSPK) */
enum { SUB_OK = 0, SUB_E_ACK_HIGH = -1, SUB_E_ACK_LOW = -2, SUB_E_TX = -3, SUB_E_DENIED = -9,
       SUB_E_NOREQ = -10, SUB_E_NOFRAME = -11, SUB_E_OVERRUN = -12, SUB_E_CLOSED = -13 };

int  sub_open(void);                            /* pins + SCIF3 as stock; 0 ok */
void sub_close(void);                           /* SCIF3 off, every pin back to input */
int  sub_tx(const uint8_t *frame, int n);       /* one stock TX transaction of an allow-listed frame; SUB_OK or SUB_E_* */
/* wait up to wait_us for the sub-CPU's request, clock one frame in. Returns the number of report
 * bytes stored (report[offset..]), 0 = no request, <0 = SUB_E_*. raw/raw_n: the bytes as received. */
int  sub_rx(uint8_t report[SUB_REPLY], uint32_t wait_us, uint8_t *raw, int *raw_n, int raw_max);
int  sub_wake(void);                            /* FB A4 A4 FE, then 10 ms for the sub-CPU's re-init */
int  sub_standby(void);                         /* FB A3 A3 FE, then 10 ms */
int  sub_backlight(int level);                  /* 0..100 */
int  sub_request_keys(void);                    /* FC 0B 0C FE -> report 0x33..0x35 */
int  sub_request_analog(void);                  /* FC 0C 3F FE -> report 0x27..0x32 */
int  sub_request_ident(void);                   /* FC 0D 02 FE -> report 0x00..0x1E */
/* request the identity and read reports for up to `ms`: 1 = id[0..11] + NUL filled from THIS answer, 0 = no
 * identity report (or quit), <0 = the request was not sent (SUB_E_*) */
int  sub_read_ident(uint8_t report[SUB_REPLY], char id[13], uint32_t ms);
#define SUB_IDENT_E140 "120E00101E00"           /* the sub-CPU firmware that was analysed (every 705E release so far) */
int  sub_link_dead(void);                       /* 1 after a transmit that broke off mid-frame: power cycle required */
int  sub_shutdown(void);                        /* exit frames: backlight 0 + FB A3 A3 FE, results printed; nothing is sent on a dead link */
int  sub_key_thresholds(void);                  /* FC 0E .. FE with the stock values */
int  sub_ack(void);                             /* SCACK level */
int  sub_rxd(void);                             /* SCRXD level (0 = the sub-CPU wants to be read) */
extern int sub_last_offset;                     /* report offset of the last frame sub_rx() stored */
unsigned sub_val(const uint8_t *report, int off);   /* 10-bit value packed in two report bytes */
const char *sub_err(int e);
extern const char *const sub_key_names[16];     /* bit i of (report[0x33] | report[0x34] << 8), main-CPU table 0x202da0a6 */
extern const uint8_t sub_stock_thresholds[8];
#endif
