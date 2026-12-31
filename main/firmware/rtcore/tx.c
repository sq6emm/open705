/* open705 product firmware - the TRANSMITTER (milestone M2, docs/PRODUCT_FW_PLAN.md 2.4 / 7 M2, docs/API.md 9, API 0.4).
 *
 * State machine OFF -> ARMED -> ON (o705_tx_state.state 0 / 1 / 2). ARMED is logical (checks passed, nothing driven); the
 * hardware is set up at the key (PTT on) and given back at the un-key. Sequence, values and protections are ported from
 * main/diag/m_tx.c (own chain: FPGA OWN18T + IF-DSP 23K (23J until v11), the receiver taken over without a reload, main/diag/M_TX.md 2.3 / 2.4 / 9 /
 * 14) with the DSP words of the stock adjust-mode carrier (DIAG08S): set-up 020001A6 (A2 from 25 MHz), 13 | Hz/100,
 * 210DD20A, 22040413, 4221C222, 58000000, 01841650, 00400902; key 00800902, 00800912; refresh 00800912 every 200 ms (no
 * 22xxxx13 while keyed); un-key 00800902, 00400902. DIAG08S rules: the scope stream off (6C000000) before the take-over and
 * open again after; whole reply blocks drained before a word; every key word must be taken, else OFF with a reason; the
 * refresh sends the wanted key word; while keyed no word 00 without bit 23 unless un-keying.
 *
 * Interlocks (tx_irq, from the 1 kHz OSTM0 interrupt, tick.c - they act with the main loop stalled): time-out, PTT lease
 * (heartbeat), sub-CPU silent (no FD 31 answer for 350 ms), PA thermistor / temperature level 3, PA supply, IF-DSP TXERR or
 * silent (E0000012 not answered for 700 ms), PLL unlock >= 25 MHz for 3 ms, reflected power (rho >= 511 = SWR 3 or REFL >=
 * 900) and PA current (IDL >= 2340 = 3 A), three samples 2 ms apart. Any of them: SCTXS low at once (the sub-CPU drops TXS /
 * VTXS / UTXS within 1 ms) and the receive supplies on; the main loop then finishes the stock un-key and reports the reason.
 * Checked before every key (refused = SCTXS never high, no word 00 with bit 23): TX enabled (MENU, RAM only, default off),
 * TX_BUILD, receiver running on the built-in TX pair (v19: NO frequency check - outside the standard bands = a warning only), open
 * sub-CPU firmware >= 2.00, analog report (thermistor, temperature, supply), 7E 00 polled with bit 1 (transmit), PLL lock.
 * Also: the sub-CPU's own hold (FD 30 / FD 31, 250 ms) and the IF-DSP's own 1 s word-00 timeout stay as second nets.
 * v14: the sub-CPU closes its hold FOR GOOD when command byte 0B bit 0 (the TX bit) is cleared (sub/subfw/diag.c:109); every
 * frame writing byte 0B keeps it while we set it (tx_sub_txbit: panel.c key request FC 0B 0D FE). Its gate-drop reason is named
 * in the OFF line (FD 31 E3 <gate> <reason>), the PA limits it saw reported as ours (THML / VD), the whole text in one log line.
 * v15: voice: 7E 02 00 00 (transmit source = ICOM's mix, the IF-DSP's own default made explicit) before the mode words, word 58 byte 0
 * from MENU > Mic gain (txmicgain, 50 % = 0x80 = v14's fixed value); a microphone monitor from the class-0 flags (bit 5 voice detector,
 * bit 15 RF ramp) and the class-2 COMP meter the 200 ms refresh reads anyway (`tx status`, one log line after every voice TX). Mic PTT:
 * press 20 ms / release 50 ms debounce, the line not judged for 150 ms after the key-up / un-key switching, minimum key time 250 ms.
 * v17: console `tx key <s> tone` (the IF-DSP's 1 kHz test tone 7E 02 03 00 is the source from the first sample: sent in place of
 * 7E 02 00 00 before the mode words; 7E 02 00 00 again at the un-key, also after a failed key-up). Microphone monitor split: the 23O
 * peak word E000001C (|IN_MIC| maximum since the key, not resettable while keyed) is read once at key + 300 ms (= the peak of the
 * first 300 ms) and then at every 200 ms refresh: a later reading above it = a new maximum after 300 ms (value, time, count);
 * 23O had NO mean / RMS word; v18 (IF-DSP 23Q, codec mono + robust R-slot reader): E0000056 mean / E0000057 mean square -> RMS + dBFS.
 * v17 capped 630 m to 25 % and v18 and before refused TX outside the armed ham band. v19 (owner 2026-12-14): TX at ANY tunable frequency;
 * one table of standard bands (hamb, IARU Region 1 + Poland) only WARNS (EV_TX_STATE flags, log, `tx status`); below 1.8 MHz a "no LPF"
 * note (the radio has no low-pass there, docs/TX_OWN.md 5). Mic gain default 25 % (was 50 %); 23S limiter words E59..5C in the monitor.
 * v20 (IF-DSP 23U, owner decision 2026-12-14: SSB TX 2.1 - 2.4 kHz): every voice key-up sends 7E 06 mm bb after the source word - the
 * DSP's steep SSB low pass after its limiter (txbw 2400 default / 2100: console `tx bw`, MENU > TX bandwidth, stored by the application as
 * "ssbbw") and the start-of-key mic blank (txblank 50 ms default, console `tx blank`, RAM); a change while keyed is sent at once. The
 * monitor reads 23U's E5D (raw codec peak AFTER the blank: the v19 radio showed 1.000 in the first 300 ms of every key), E5E (blank /
 * edge echo) and E5F (lowest after-modulator ALC bound): `tx status` and the un-key log line "codec peak after the blank ...".
 * v21 (IF-DSP 23W): every voice key-up sends 7E 07 tt ff (mic noise gate: txgate on|off default on, txgthr 30..80 = -dBFS after the
 * DSP's make-up gain, default 50; console `tx gate`) and 7E 08 hh ll (TX equalizer: txeq "on,L,M,H", -10..+10 dB, default off; console
 * `tx eq`) after 7E 06; a change while keyed is sent at once. Mic-release mute: the mic PTT is read on the MIC audio conductor itself
 * (SM p81: J251 -> R263 / R265 -> Q251, C252 -> IC251 RIN1), so its release is a full-scale step on the audio that reached the DSP for
 * >= 50 ms (the release debounce) before the un-key word (radio v20: E5D 1.000, limiter -18 dB in every over). When the RAW line reads
 * released while keyed by the mic in a voice mode, the main loop sends 7E 07 with bit 1 (the DSP mutes the mic term in 2 ms); a bounce
 * back to pressed before the debounce sends it again without bit 1. Monitor: E60 (gate gain), E61 (gate detector), E62 (EQ words),
 * E63 (7E 07 in effect) in `tx status` and the un-key log ("gate: ..."). The receive equalizer (7E 09) lives in rx.c.
 * v22 (IF-DSP 23Y; radio v21: E5D 0.999 after the fixed 50 ms blank even on a console key with nobody at the mic, the limiter then
 * pumped: -22 dB, 0 Hz -35 dBc, opposite side band -56 dBc; `tx blank 200` gave E5D 0.366 and 6 dB more talk power):
 *  - MICBS held: SM p81 - MICBS (IC111 DA4) -> R268 -> IC261 NJM2831 CTRL; IC261 -> R269 / Q261 (current limit) -> D264 -> EP252 = the
 *    SUPPLY contact of J251 (with D263 from 3R3V through R266 470 R as its stand-by feed, D265 from the CTRL node, C262 22 uF). The bias of
 *    the MIC conductor (3R3V -> R261 100 R -> Q252 base-emitter -> R263 2.2 k) and the PTT detector (R261 -> R262 2.2 k -> Q251, base via
 *    R265 2.2 k from the MIC conductor -> MICPTT) are fed from 3R3V, NOT from MICBS: the PTT works with MICBS at 0 (it does in receive).
 *    Switching MICBS at the key steps the microphone's supply contact, and that step reaches IC251 RIN1 through the microphone and C252.
 *    So MICBS goes to 255 whenever TX is enabled with the receiver in a voice mode (micbs_poll; a short loan of the RF / PA bus in receive: channel 4 of IC111
 *    only, POCV / DRIV / ICCV stay 0) and stays there across the overs (key-up and give-back write 255, not 0, to channel 4); 0 again
 *    when TX is disabled, the receiver goes to CW / RTTY / ..., TUNE is armed or the receiver stops (stock: 0 in receive, 255 from the key).
 *  - 7E 06 mm with bit 7 = the IF-DSP's ADAPTIVE blank (until the codec input settled, 20..250 ms; the limiter and the DC block from
 *    rest at its end): txblank "auto" (default; minimum 20 ms) or a fixed 0..200 ms as before (console `tx blank auto|<ms>`). Monitor:
 *    E64 (blank actually used, adaptive / ended by the 250 ms maximum) and E65 (the key-up transient) in `tx status` / the un-key log.
 *  - Gate monitor: E60 (gain) and E61 (detector) are read back to back in the SAME poll (v21 read E61 on every 2nd poll only: a pause
 *    reading of the gain could stand beside a whistle reading of the detector - "-10.2 dB at -18 dBFS").
 *  - Transmit monitor on the scope: after a voice key-up with the panorama open on a narrow span (48 / 24 / 12 / 6 kHz) the scope word
 *    6C goes to the IF-DSP again and its frames (23Y: the transmit output while keyed, frame flag bit 3, the same bin axis: USB right of
 *    the carrier = the dial) are forwarded to the scope ring as in receive (rx_scope_tx); closed again before the un-key words, then the
 *    receiver's scope is opened as before. CW / TUNE and the wide spans (FPGA-fed scope link): closed while transmitting as before.
 * 20261225 (GitHub issue 12, IF-DSP 27E): CESSB (Controlled Envelope SSB) - every voice key-up sends 7E 0E mm dd after 7E 08 (mm bit 0 =
 *    on, dd = level 1..12 dB, default ON (20261227) / 6 dB: settings txcessb / txcessbl, console `tx cessb on|off|<1..12>`, MENU > Receiver > CESSB /
 *    CESSB level, stored by the application as "cessb" / "cessblvl"). Voice USB / LSB only: in AM / FM, the data modes (USB-D / LSB-D),
 *    with the test tone or the CPU's transmit stream the word goes out with bit 0 clear. A change while keyed is sent at once (the IF-DSP
 *    applies on / off from the next key, the level at once, slewed). `tx status` reads E7F (gain now), E80 (lowest since the key), E81
 *    (80000000 | running << 9 | on << 8 | level) on demand (not in the keyed monitor batch).
 */
#include "rt.h"
#include "rails.h"
#include "rf_bus.h"
#include "subcpu.h"
#include "sub_diag.h"
#include "dsplink.h"
#include "dspfpga.h"
#include "ifdsp.h"
#include "drvenv/diag.h"
#include "rfpath.h"
#include "ota.h"                            /* 20261224: no transmit while a firmware update runs */
#include "images.h"
#include "tx.h"
#include "ext.h"
#include "../../../sub/subfw/ifplan.h"      /* 20261219v13: the first-LO plan (TRAPV follows the IF) */

#if TX_BUILD
/* v21: the debug-word reads of the main loop (TXERR poll, monitor) run with tx_link_main set: the 1 kHz interrupt sends no CW key
 * word inside one of their transfers (cw_pump; it also waits while HSK0 is high, i.e. while a reply block is being read) */
static int ifd_dbg_raw_l(uint32_t w, uint32_t *v) { int r; tx_link_main++; r = ifd_dbg_raw(w, v); tx_link_main--; return r; }
static int ifd_poll_raw_l(uint32_t *v) { int r; tx_link_main++; r = ifd_poll_raw(v); tx_link_main--; return r; }
#define ifd_dbg_raw ifd_dbg_raw_l
#define ifd_poll_raw ifd_poll_raw_l
#define B_SCTXS 0x0200u                 /* P4_9 */
#define B_RXS   0x2000u                 /* P3_13 */
#define B_VRXS  0x4000u
#define B_URXS  0x8000u
#define B_RX    0xE000u
#define B_DMSTB 0x0008u
#define B_DPSTB 0x0040u
#define B_RFSTB 0x0004u
#define B_PASTB 0x0020u
enum { DM = 0, DP = 1 };
enum { CH_POCV = 1, CH_DRIV = 2, CH_ICCV = 3, CH_MICBS = 4 };
enum { CH_FIDV = 1, CH_DIDV = 2, CH_VUT1V = 3, CH_VUT2V = 4, CH_TRAPV = 5 };
#define PA1_HTX_R 0x01u
#define PA1_HTX_S 0x02u
#define THML_LO 7u
#define THML_HI 982u
static const uint16_t thml_level[5] = { 0, 371, 531, 598, 1023 };
#define RHO_CUT  511u
#define REFL_CUT 900u
#define IDL_CUT  2340u
#define CUT_N    3
#define ANA_MS   45u                    /* v25: was 100: FD 31 keep-alive due every 45 ms, serviced also between debug reads, panorama frames and the UI's draw steps (gap < 100 ms; sub-CPU trip 250 ms) */
#define ANA_DEAD 350u
#define DSP_MS   200u
#define DSP_DEAD 700u
/* v05: on the radio (v04) every 200 ms a ~16 ms broadband burst (-30 dBc re PEP at +7 kHz, zero span) in the voice modes only: the
 * 21-word monitor batch started by the word-00 refresh. TUNE (no batch) shows none of them. The batch is diagnostics only: off while
 * keyed unless `tx mon on`; `tx refresh <ms>` moves the word-00 refresh (RAM, for the bench) */
uint8_t tx_mon_keyed;                       /* v05: 0 = no monitor batch while keyed (default; global: the tests turn it on) */
static uint32_t dsp_ms = DSP_MS;            /* v05: the word-00 refresh period (50 .. 600 ms; < DSP_DEAD) */
#define FPGA_T_CRC 0x9565D86Du              /* 20261219v07: FPGA OWN22AT (RDS + wide IQ + DV boot buffer); OWN19T de6d816b until 20261218v48; 20261218v33: FPGA OWN19T (OWN18T + RDS in WFM); OWN18T 1b367ea5 until v31 */
#define DSP_T_CRC  IMG_DSP_USBIF_CRC         /* IF-DSP 27M */
#define W_RX  0x00400902u
#define W_TX2 0x00800902u
#define W_TX3 0x00800912u
#define TXMODE_TUNE 0xFEu               /* o705_tx_arm.mode: the carrier (adjust-mode RTTY mark), API 0.4 */
#define TUNE_MAX_MS 10000u              /* v04: the hard limit of a TUNE carrier */
/* v12: the modes (main/diag/M_TXMOD.md 2 / 4 / 6, main/diag/m_txmod.c mtxm_block): from receive, the receiver's own block; word 00 state 2 =
 * 00800000 | (receive word 00 & 79E1) | mute (02 microphone in a voice mode, 06 otherwise), state 3 = state 2 | 410, CW key down
 * = state 3 | 00210000; word 58 = 58000000 | mic gain (voice, microphone) / 58000000 (CW); word 01 with the AF gate closed;
 * word 22 = 22 cc cc 13 (the mode's code, as the receive builder); MICBS (DM D/A channel 4) 255 with the microphone */
#define W00_KEEP  0x000079E1u
#define W00_MOD   0x00000410u
#define W00_KEY   0x00210000u
#define W00_MUTE_MIC 0x04u
#define W00_MUTE_USB 0x02u
#define W00_BTMOD 0x20u                 /* 20261216v05: word 00 bit 5 = BT MOD (the headset mic, IC301 LIN1) replaces MIC1 as the TX audio / VOX source (docs/BT_HEADSET_PLAN.md 2) */
#define W01_BTMUTE 0x00000400u          /* 20261216v05: word 01 bit 10 = BT MOD muted (set in receive: stock base 01841650) */
#define W01_BTAF   0x00200000u          /* 20261216v05: word 01 bit 21 = the receive AF gate into the headset (rx.c gate()) */
#define BT_DEB      20u                 /* 20261216v05: BTPTT debounce (as the mic press) */
#define BT_KEY_WAIT 1500u               /* 20261216v05: one-touch: an ON not keyed within this (refused: TX disabled, not ready) is dropped */
#define MICGAIN_DEF 25u                 /* v19: MENU > Mic gain in % (default 25 % = word 58 byte 0 = 0x40 = 2 x; v15..v18 50 % = 0x80 = 4 x, ICOM's default:
                                         * the owner's whistle at -7.5 dBFS (codec) drove the modulator 13 dB over the SSB PEP, docs/TX_OWN.md 6) */
#define W7E_SRC   0x7E020000u           /* v15: IF-DSP transmit source 7E 02 00 00 = ICOM's mix (microphone x word 58 byte 0), dsp/CONTRACT.md 7 */
#define W7E_TONE  0x7E020300u           /* v16: source 3 = the IF-DSP's internal 1 kHz test tone (23O) */
#define W7E_ATT   0x7E050000u           /* v25: IF-DSP 7E 05 00 LL: attenuation of every transmit output after the modulators (23G+) */
#define TX_ATT_ALL_DB 2u                /* v25: every mode but AM: carrier 0.2645 FS -> -4.1 dBFS on the 12-bit DAC (P_DAC_SH 21) */
#define TX_ATT_AM_DB 10u                /* v25: AM (peaks 0.70 FS): -3.7 dBFS */
#define TX_ATT_HF_DB 12u                /* v02: from 1.6 MHz up (above the LF / 630 m cal row) another 12 dB: the v24 DAC level there (radio v01: speech -40 dBc
                                         * at +3..+6 kHz, steady tone floor 5 dB worse than v23 - the analog chain before the APC driven 12 dB
                                         * harder; the IF-DSP output itself is <= -64 dBc beyond 3 kHz on hot speech, txcheck v02). The APC sets
                                         * the power on HF either way; only 630 m / LF needs the +12 dB */
#define TX_ATT_HF_HZ 1600000u
static unsigned att_dbg, att_last = 0xFFFFFFFFu;  /* v03: `tx att <0..30>` - debug transmit attenuation on top of everything (RAM; the coordinator's IMD test:
                                         * power 100 % with att 0 / 6 / 12 / 18 dB); att_last = the 7E 05 LL of the last key */
#define W7E_TWO   0x7E020304u           /* v23: source 3, xx bit 2 = the IF-DSP's two-tone 700 + 1900 Hz, -6 dB each (25A): PEP = the 1 kHz tone's */
#define MIC_DEB_ON  20u                 /* mic PTT: a press counts once stable 20 ms */
#define MIC_DEB_OFF 50u                 /* v15: a release only once stable 50 ms (radio 2026-12-13: keyed, un-keyed after 55 ms, keyed again) */
#define MIC_BLANK   150u                /* v15: the line is not judged for 150 ms after the key-up / un-key switching (MICBS = IC261 on / off,
                                         * supplies), a change must then be stable for its debounce time after that */
#define MIC_MIN_KEY 250u                /* v15: a mic-keyed transmission lasts at least 250 ms (a release before that is acted on then) */
#define MON_FLAGS 0x02008030u           /* v15: class-0 flag bits of the IF-DSP (tx.inc head: 25 side tone, 15 RF ramp > 0, 5 voice, 4 anti-VOX) */
#define BKIN_LEASE 1000u                /* CW semi break-in: the armed lease (TX_HEARTBEAT while ARMED renews it) */
#define MON_EARLY_MS 300u               /* v17: the microphone monitor's "first 300 ms after the key" window */
#define W7E_BW    0x7E060000u           /* v20: IF-DSP 23U extension word 7E 06 mm bb: start-of-key mic blank mm x 10 ms (0..20), SSB low pass after the
                                         * limiter bb = 0x15 (21) 2100 Hz / 0x18 (24) 2400 Hz (0 = off; not sent by the product), dsp/CONTRACT.md 7 */
#define TXBW_DEF    2400u               /* v20: owner decision 2026-12-14: SSB TX audio 2.1 - 2.4 kHz wide (MENU > TX bandwidth, setting txbw; stored as "ssbbw") */
#define TXBLANK_DEF 20u                 /* v22: the MINIMUM of the IF-DSP's adaptive blank (txblank "auto", 7E 06 mm bit 7); v20 / v21: a fixed 50 ms */
#define W7E_BW_AUTO 0x80u               /* v22: 7E 06 mm bit 7 = adaptive (IF-DSP 23Y: until the codec input settled, max 250 ms) */
#define W7E_GATE  0x7E070000u           /* v21: IF-DSP 23W 7E 07 tt ff: mic noise gate threshold tt (-dBFS after make-up, 30..80), ff bit 0 gate on,
                                         * bit 1 mic-release mute (dsp/CONTRACT.md 7) */
#define W7E_TXEQ  0x7E080000u           /* v21: IF-DSP 23W 7E 08 hh ll: TX EQ, bit 15 on, 14..10 low 200 Hz, 9..5 peak 1 kHz, 4..0 high 2 kHz (index = dB + 10) */
#define W7E_BTG   0x7E0A0000u           /* 20261216v07: IF-DSP 25Q 7E 0A 00 gg: the BT MOD (headset mic) gain gg dB 0..30 (CONTRACT.md 7.1; rx.c sends it while a headset is on) */
#define W7E_CESSB 0x7E0E0000u           /* 20261225 (issue 12): IF-DSP 27E 7E 0E mm dd: CESSB, mm bit 0 on, dd level 1..12 dB (dsp/CONTRACT.md 7.3; voice USB / LSB only) */
#define CESSB_LVL_DEF 6u                /* 20261225 (issue 12): the default CESSB level (dB of drive over the 23U limiter target; the IF-DSP's own default) */
#define GTHR_DEF  40u                   /* v21: gate threshold after the make-up gain (v02: -40 dBFS, was -50: radio v01 silent mic detector -45.4 dBFS = the gate stood open on hum) */
#define TXLPF_HZ_MIN 1800000u           /* v19: below 1.8 MHz the radio has no low-pass for transmit (L1 = "1.9M (0.03~2 MHz)", SM p.95): a note */
enum { KB_PTT = 0, KB_MIC = 1, KB_BKIN = 2, KB_EXT = 3, KB_BT = 4, KB_SEND = 5 };   /* (20261218v29: KB_SEND = the SEND jack input) */   /* (M4: KB_EXT = an external session, USB / WLAN; 20261216v05: KB_BT = the Bluetooth headset PTT) */   /* what keyed the transmission */

/* v19 (owner decision 2026-12-14): transmit is unlocked at ANY frequency the radio tunes. This is the ONE table of the standard
 * amateur bands (IARU Region 1 + Poland); outside it a transmission is only WARNED about (EV_TX_STATE flags O705_TXF_OUTBAND, the
 * log, `tx status`, the application's "TX outside the IARU R<n> amateur bands"), never refused. (v17 and before: TX only inside, the armed band, 630 m capped
 * to 25 % - all gone.) */
/* 20261218v29 (owner 2026-12-18): ONE exception - the aviation band 108..137 MHz is blocked (ready(): O705_TXR_BAND, every source)
 * unless the stored key txair=1 (MENU > Receiver > Airband TX). */
/* 20261222v93 (owner): the band plan is the stored key region (1 = IARU R1 + Poland, the default and the table of v19, 2, 3; docs/BANDPLANS.md) */
static uint8_t tx_reg = 1;                   /* the key region, loaded by tx_send_load (an absent key = tx_reg_def()) */
/* 2026-12-22 (owner): region 4 = Japan. The default (no stored key) is Japan when the bootloader that started us is J-keyed (boot.c
 * bl_family: only the JA packages install one), else IARU R1 as before. A stored key - every value the operator chose, also 1 - wins. */
static uint8_t tx_reg_def(void) { return bl_family == 'J' ? 4u : 1u; }
static int ham_of(uint32_t hz) { return o705_ham_of_r(hz, tx_reg); }
static const struct o705_hband *ham_tab(void) { unsigned n; return o705_hamtab(tx_reg, &n); }   /* (ham_of's index is in it) */
/* 20261218 (PMR446, docs/PMR.md; the coordinator's legal rule): PMR446 (16 channels 446.00625 .. 446.19375 MHz, 12.5 kHz) is licence-free
 * in the EU only for type-approved handhelds with an integral antenna and <= 0.5 W ERP - this radio is neither. So 446.000 .. 446.200 MHz
 * is the ONE frequency range the RT-core refuses (O705_TXR_BAND, every source: ARM and every key-up through ready() - PTT of the screen /
 * mic / headset / CI-V, TUNE, CW break-in, the console - at the TX frequency of split / dTX), unless the operator unlocked it (txpmr=1,
 * RAM; the application stores it: MENU > Receiver > PMR446 TX). Unlocked: the power capped at PMR_PCT (0.5 W of 10 W) and EV_TX_STATE
 * flags O705_TXF_PMR at every key-up (the application warns). Kept apart in these few lines (pmr_*), like the airband block of the
 * SEND-jack work (txair), so that both merge as two separate checks. */
#define PMR_LO_HZ 446000000u
#define PMR_HI_HZ 446200000u
#define PMR_PCT   5u
static uint8_t tx_pmr;                      /* txpmr: 0 = blocked (default, every power-on), 1 = unlocked by the operator */
static int pmr_hz(uint32_t hz) { return hz >= PMR_LO_HZ && hz <= PMR_HI_HZ; }
static int pmr_gate(uint32_t hz, char *why, int cap)    /* 0 = may key; O705_TXR_BAND = PMR446 blocked (why = the reason) */
{
    if (!pmr_hz(hz) || tx_pmr) return 0;
    snprintf_(why, cap, "TX blocked: PMR446 - MENU > Receiver > PMR446 TX to unlock (not legal with this radio in the EU)");
    return O705_TXR_BAND;
}
static unsigned pmr_pct(uint32_t hz, unsigned pct) { return pmr_hz(hz) && pct > PMR_PCT ? PMR_PCT : pct; }
/* 20261218: the tone of an FM key-up (txtone, tone.c tokens; RAM; the application sends it: the PMR screen, MENU > FM tones): CTCSS =
 * word 61 bits 23..16 the table index + word 00 bit 20, DCS = word 61 bits 8..0 the code (bit 9 inverted) + word 00 bit 19 - the
 * IF-DSP's own encoders (dsp/src/tx.inc tx_recalc / tx_dtcs). Other modes: no tone */
static int8_t txt_kind; static int16_t txt_val;
static uint32_t txt_w61(void) { return 0x61000000u | (txt_kind == 1 ? (uint32_t)txt_val << 16 : txt_kind >= 2 ? (uint32_t)txt_val | (txt_kind == 3 ? 0x200u : 0u) : 0u); }
static uint32_t txt_w00(void) { return txt_kind == 1 ? 0x00100000u : txt_kind >= 2 ? 0x00080000u : 0u; }
static unsigned txflags(uint32_t hz) { return (pmr_hz(hz) ? O705_TXF_PMR : 0u) | (ham_of(hz) < 0 ? O705_TXF_OUTBAND : 0u) | (hz < TXLPF_HZ_MIN ? O705_TXF_NOLPF : 0u); }
static const char *txwarn(unsigned f)   /* the warning text of txflags() ("" inside a standard band) */
{ static char b[200];
  if (f & O705_TXF_PMR) return "PMR446 (txpmr=1): power capped at 0.5 W - NOT legal with this radio in the EU";
  if (!(f & O705_TXF_OUTBAND)) return (f & O705_TXF_NOLPF) ? "below 1.8 MHz: no LPF, 2nd harmonic about -9 dBc (630 m, measured): dummy load or an external LPF only" : "";
  snprintf_(b, (int)sizeof b, "outside the %s amateur bands%s", o705_region_name(tx_reg), (f & O705_TXF_NOLPF) ? ", below 1.8 MHz: no LPF, 2nd harmonic about -9 dBc: dummy load or an external LPF only" : "");
  return b; }   /* (English only, owner 2026-12-22; v19 .. v92 had a Polish suffix and said "standard bands" for region 1) */

enum { HW_IDLE = 0, HW_SETUP, HW_KEYED, HW_DROPPED };
static struct {
    /* shared with the interrupt */
    volatile uint8_t st, hw, drop, n_refl, n_idl, unlk_low, ana_ok, keyok, unkeying, level, txerr;
    volatile uint32_t t_on, hb_dead, hb_ms, timeout_ms, t_ana, t_dsp, t_unlk, t_fast, hz;
    volatile uint16_t thml, vd_f, vd_cut, forl, refl, idl, alc, vdl;
    /* main loop */
    uint8_t enable, pct, mode, band, bkin, reason, sent_st, sent_reason, sent_ban, rx_mode, dirty;
    uint8_t flags, sent_flags;              /* v19: EV_TX_STATE flags (O705_TXF_OUTBAND / NOLPF) of the TX frequency (X.hz while ON, else X.rx_hz) */
    uint32_t oob_keys, oob_hz;              /* v19: transmissions keyed outside the standard bands, the last such frequency */
    uint32_t arm_lo, arm_hi, rx_hz, timeout_s, t_w00, t_meter, keys, refused, drops;
    uint32_t w00key, saved[IFD_NWORDS];
    uint8_t dac[2][9], rf[5], pa0, scope_rate, have_scope, sub0, hold;
    char why[160];                          /* v14: 160 (80 cut the sub-CPU's reason off: radio 2026-12-13 "status e3 reas...") */
    char dwhy[120];                         /* v14: the detail of a drop the MAIN LOOP found (sub-CPU gate closed, word not taken); "" = timer IRQ */
    uint8_t txbit;                          /* v14: the sub-CPU's TX bit (command byte 0B bit 0) is set by us (tx_sub_txbit) */
    /* v12: modes, CW keying, break-in, mic PTT */
    uint8_t code, voice, cw, keyed_by, bk_due, mic_sent, mic_note;
    volatile uint8_t cwdown, in_pump, cw_irq;   /* v21: shared with the 1 kHz interrupt, which sends the CW key words itself (cw_pump_irq) */
    uint32_t w_rx, w_tx2, w_tx3, w58, w01, w22, bkin_ms, arm_dead, cw_delay_us, t_up_us, cw_keys, bk_keys, mic_keys;
    uint32_t cw_irq_keys;                   /* v21: CW key words sent by the 1 kHz interrupt (the rest: by the main loop's pump) */
    /* v15: mic gain, PTT hold, the microphone monitor (the IF-DSP's class-0 flags / class-2 COMP meter seen by the 200 ms refresh) */
    uint8_t micg, mic_held, mon_vox, mon_ramp, mon_comp, mon_comp_max, tone, mon_dbg;
    uint8_t data, usb_src, usbmod;          /* data processing, selected source, USB MOD level 0..100 */
    uint32_t mon_peak, mon_sp3b;            /* v16: 23O debug words E000001C (mic peak since the key, float bits) / E000001E (SPORT3 B words) */
    uint32_t mon_mean, mon_ms;              /* v18: 23Q E0000056 (IN_MIC mean) / E0000057 (mean square, ~0.5 s exponential), float bits */
    uint32_t mon_hpm, mon_mms, mon_agg, mon_aggmin;   /* v19: 23S E0000059 (mean after the DC block), 5A (modulator input mean square re the mode's
                                             * full scale), 5B (limiter gain now), 5C (lowest limiter gain since the key), float bits; X.mon_dbg bits 16 / 32 / 64 / 128 */
    uint32_t mic_short, mon_cl0, mon_cl0_n, mon_cl2_n, mon_vox_n, mon_polls, mic_edges0;
    uint8_t mon_step, mon_late, mon_odd;        /* v25 (20261215v01): the debug-word batch, spread over main-loop passes (MON_PER_PASS a pass) */
    /* v17: tone from the key-up (`tx key <s> tone`), the monitor's split at key + 300 ms */
    uint8_t tone_req, tone_arm, pk300_ok;
    uint32_t pk300, pk300_t, pklate, pklate_t, pklate_n, late_polls, late_vox;
    /* v20: SSB TX low pass and mic blank (IF-DSP 23U 7E 06), the 23U monitor words E5D (raw mic peak after the blank), E5E (blank frames << 16 |
     * low-pass edge Hz), E5F (lowest after-modulator ALC bound since the key, float); read = X.mon_dbg2 bits 1 / 2 / 4 */
    uint16_t txbw, mon_dbg2;
    uint8_t blank_ms;
    uint32_t mon_pkb, mon_bwz, mon_rmin;
    /* v21: 23W mic gate / TX EQ / mic-release mute; monitor words E60 (gate gain), E61 (gate detector), E62 (RX << 16 | TX EQ word), E63 (7E 07
     * low 16 bits) = X.mon_dbg2 bits 8 / 16 / 32 / 64 */
    uint8_t gate, gthr, relmute, relmute_said, relmute_log, relmute_irq;   /* (v02: relmute_log = the interrupt muted: the main loop logs; relmute_irq = mutes sent by the interrupt) */
    int8_t eq[3];
    uint8_t eq_on;
    uint32_t relmute_n, relmute_lat, mon_gg, mon_genv, mon_eqw, mon_gw;
    /* v22: 23Y adaptive blank (txblank "auto" = blank_auto), its monitor words E64 (blank used) / E65 (key-up transient) = X.mon_dbg2
     * bits 128 / 256; MICBS held in receive while TX is enabled in a voice mode (micbs_poll); the transmit monitor on the scope (scope_tx) */
    uint8_t blank_auto, micbs_rx, scope_tx;
    uint32_t mon_blu, mon_blpk, micbs_writes, scope_tx_n;
    /* v23: IF-DSP 25A E67 = the largest gap between two transmit frames' DFX_TXIF words in this key (core cycles, 5120 = a frame; bit 31 =
     * SPORT2 A underflow seen) = X.mon_dbg2 bit 512; `tx scope on|off|nodraw` (RAM): the transmit monitor on the scope, off, or read and
     * dropped (radio A/B for the v22 -42 dBc floor with the monitor on) */
    uint32_t mon_gap, mon_psw; uint8_t scope_mode;
    uint32_t mon_slk[5]; uint8_t mon_slkm;     /* v04: IF-DSP 25G SPORT2 A slack watch E69..E6D (bit k of mon_slkm: read) */
    /* v24: E0000014 = SPCTL2 read back 1 ms after the key (25A TQSP2): its DERR_A (bit 29, sticky) tells whether E67's underflow bit came
     * in the key's first 1 ms (the SPORT2 A start, the RF still at 0: benign) or later (a real glitch on the air) = X.mon_dbg2 bit 1024 */
    uint32_t mon_sp1ms, micbs_setups;
    uint32_t mon_sp0;                       /* v25: E0000013 = SPCTL2 right after the key's enable write (23K TQSP2K), X.mon_dbg2 bit 2048 */
    uint32_t t_micbs; uint8_t micbs_kick;     /* v23: when MICBS went on in receive; set at TX enable: micbs_poll acts at once */
    uint8_t bt_key;                         /* 20261216v05: the key being made is the headset PTT's (key_up: word 00 bits 5 + 2, word 01 bit 10 clear) */
    volatile uint8_t bt_keyed;              /* 20261216v05: keyed by the headset PTT (the interrupt: un-keyed at once when the headset link goes) */
    uint8_t btg_sent;                       /* 20261216v07: the 7E 0A gain sent with this headset key (0xFF none): a change while keyed goes at once */
    uint8_t pocorr;                         /* 20261228 (issue 16): the Po meter bench correction (txpocorr, default OFF: the table was measured on one radio) */
    uint8_t pocv_rx, pocv_row, iccv_rx;              /* 20261228: POCV (IC111 DA1) held in receive, as stock (pocv_poll), and the band row it was computed for (0xFF: none) */
    uint8_t cessb, cessb_lvl;               /* 20261225 (issue 12): CESSB on (txcessb, default ON since 20261227) and its level in dB (txcessbl 1..12, default 6): 7E 0E with every voice key-up */
} X = { .btg_sent = 0xFFu, .timeout_s = 180, .rx_hz = 7074000u, .rx_mode = O705_MODE_USB, .scope_rate = 0, .w_rx = W_RX, .w_tx2 = W_TX2, .w_tx3 = W_TX3, .micg = MICGAIN_DEF, .usbmod = 50,
        .txbw = TXBW_DEF, .blank_ms = TXBLANK_DEF, .gate = 1, .gthr = GTHR_DEF, .blank_auto = 1, .cessb = 1, .cessb_lvl = CESSB_LVL_DEF, .pocv_row = 0xFFu };   /* (20261227: CESSB on by default, owner + radio measurements) */
static void tx_con_poll(void);
/* 20261216v05: the Bluetooth headset PTT. BTPTT = IC1131 HRM1016 pin 6 PIO[6] with R1138 100 k to ground (SM p87), to the CPU ball A9 =
 * P5_6 (SM p85); high = pressed (stock FUN_20010a0c reads PPR5 bit 6 only while a headset is connected). Sampled every millisecond in the
 * interrupt like the mic PTT, 20 ms debounce, only while btsvc.c says a headset is connected (tx_bt_set), and ignored until seen low
 * after the connect. Two modes: level (held = transmit) and one-touch (each press toggles - a third-party headset's button reaches
 * BTPTT as a pulse with no release, docs/BT_HEADSET_PLAN.md 4). The RT-core turns it into EV_KEY BTPTT PRESS / RELEASE for the
 * application, which keys with PTT(source BT) through every interlock of the mic path (TX enable, ARM checks, key_up()'s checks, the
 * 1 kHz interrupt's guard, the sub-CPU hold); PTT(source BT) is refused unless the headset PTT asks; the RT-core un-keys when it
 * stops asking, when the headset goes (at once, also from the interrupt) and at the hard time-out min(bthstot, txtimeout). */
volatile uint8_t tx_bt_link;                /* 1 = a headset is connected (btsvc.c) */
static uint8_t bt_mode;                     /* 0 off, 1 level, 2 one-touch toggle */
static uint32_t bt_tot_s = 180u;
static volatile uint8_t bt_raw, bt_st, bt_ok;
static volatile uint32_t bt_t, bt_edges;
static uint8_t bt_lat, bt_prev, bt_sent, bt_kept;
static uint32_t bt_t_lat, bt_keys_n;
uint8_t tx_dbg_bt;                          /* (tests) bt_st | bt_ok << 1 | bt_lat << 2 | tx_bt_link << 3 */
static volatile uint8_t mic_raw, mic_st, mic_ok, mic_blank_on;   /* the mic PTT line (interrupt): raw, debounced (1 = pressed), seen released once */
static volatile uint32_t mic_t, mic_blank_end, mic_edges, mic_rel_t;   /* v03: mic_rel_t = the last raw RELEASE edge (ms) */
/* 20261218v29: the [ALC/SEND] jack (tip = net TXIO; SM p77 jack, p80 / p88 circuit, p85 balls A11 / B11; docs/HW_INVENTORY.md 53).
 * TRAS = P5_0 output, HIGH = SEND closed to ground (R32 1 k -> Q31 + Q32 LN2306 -> TXIO to GND): keys an external amplifier. It goes high
 * at every key-up from any source (PTT / mic / CI-V / Bluetooth / TUNE / CW break-in) BEFORE the TX request, the T/R switch and the drive,
 * and low only after the drive is 0 and SCTXS is low at the un-key; never high otherwise (power-up, idle, faults, time-out, abort; the
 * 1 kHz interrupt drops a TRAS left high with the transmitter idle, and 20 ms after an interlock drop). TX delay (stock "TX DELAY"):
 * the time from SEND closed to the key-up (amplifier relays), per band group HF / 50 MHz / 144 MHz / 430 MHz (OFF, 10 .. 30 ms) or the
 * transverter's (txdelayx, 10 .. 500 ms, RAM: the application sets it with the active transverter profile). With a delay SEND closes at
 * the start of key_up() and its set-up (nothing that transmits) runs inside the delay; what is left of it is a state (S.pend), not a
 * wait: key_fin() (TX request, T/R switch, drive) runs from tx_poll / tx_send_hook once it is over; PTT off / TX_ABORT / TX disabled /
 * the lease lost before = cancelled (the receiver given back as after a failed key-up, TRAS low, nothing transmitted).
 * SENI = P5_1 input, HIGH = TXIO pulled to ground (R172 2.2 k pull-up, D171, Q172, R176 100 k): an external switch keys the transmitter
 * (PTT input, as stock). Sampled in the 1 kHz interrupt like the mic PTT (20 ms press, 50 ms release), ignored until seen open after
 * power-up, and NOT judged while our own TRAS pulls TXIO low (SENI reads high then) nor SEND_BLANK ms after it. A debounced press =
 * EV_KEY SEND to the application, which keys PTT(source SEND) through every gate of the mic path; the RT-core un-keys when it opens.
 * While SEND keys, TRAS is not driven (the switch holds the line; driving it would hide the release). Keys sendout / sendin /
 * txdelayhf / txdelay50 / txdelay144 / txdelay430 are stored (tx_send_check / tx_send_load), txdelayx is RAM only. */
#define P5_TRAS    0x0001u
#define P5_SENI    0x0002u
#define SEND_BLANK 30u                      /* ms after our TRAS went low before SENI is judged again (TXIO back up through R172) */
#define TXD_X_MAX  500u
#define KEY_PEND   (-1)                     /* key_up(): set up, the TX delay not over: key_fin() later (S.pend) */
static volatile uint8_t tras_on, send_raw, send_last, send_st, send_ok;
static volatile uint32_t send_t, send_blank_end, send_edges;
static struct {
    uint8_t out, in, d[4], note, sent, pend, pend_kb, pend_rsv, key, grp, x_used, air;   /* (air: txair, the aviation band unlocked) */
    volatile uint8_t in_key;                /* key_up / key_fin run (TRAS may be high with the transmitter still idle: the interrupt's guard keeps out) */
    uint16_t dx, dly;                       /* txdelayx (0 = none); the delay of the last key-up (ms) */
    uint8_t capx, capblk;                   /* 20261219 txcapx (RAM): the transverter's power cap 1..100 % for EVERY key-up (0 = none); capblk: TX refused (profile limit 0) */
    uint32_t t_pend, pend_dly, t_up, t_drop, keys, cancels, t_edge;
} S = { .out = 1, .in = 1 };
static const char *const send_gname[4] = { "HF", "50 MHz", "144 MHz", "430 MHz" };
static uint8_t cap_pct(unsigned p) { return (uint8_t)(S.capx && S.capx < p ? S.capx : p); }   /* 20261219: min(power, txcapx) */
static unsigned send_grp(uint32_t hz) { return hz < 45000000u ? 0u : hz < 100000000u ? 1u : hz < 300000000u ? 2u : 3u; }
static unsigned send_delay(uint32_t hz) { S.grp = (uint8_t)send_grp(hz); S.x_used = S.dx != 0; return S.dx ? S.dx : S.d[S.grp]; }
static void tras_set(int on)
{
    if (on) {
        if (!S.out || (REG16(GPIO_PM(5)) & P5_TRAS)) return;        /* (sendout 0, or the pin not an output: PWRS off) */
        REG32(GPIO_PSR(5)) = ((uint32_t)P5_TRAS << 16) | P5_TRAS;
        if (!tras_on) { tras_on = 1; S.t_up = tick_ms; }
    } else {
        REG32(GPIO_PSR(5)) = (uint32_t)P5_TRAS << 16;
        if (tras_on) { send_blank_end = tick_ms + SEND_BLANK; tras_on = 0; }
    }
}
static int send_asks(void) { return S.in && send_ok && send_st; }
/* v15: blanking window end, raw edges seen (diagnostics) */
static unsigned mic_byte(unsigned pct) { return pct >= 100u ? 255u : (pct * 255u + 50u) / 100u; }   /* 50 % -> 0x80 */
/* 20261219v15 (owner): MIC gain per mode and per source. Six slots, source 0 = the radio's mic (MIC1: the hand mic / the built-in one),
 * 1 = the Bluetooth headset (BT MOD - summed before the same word 58 byte 0 gain, docs/BT_HEADSET_PLAN.md 3), x mode SSB (USB / LSB),
 * AM, FM. Stored keys (block S, checked by tx_mic_check, loaded by tx_mic_load): micssb micam micfm micbtssb micbtam micbtfm = 0..100 %.
 * Migration: a slot not stored takes the old single value (the application's stored key "micgain", v15..20261219v14), else 25 %.
 * The key-up takes the slot of the mode it keys (X.code) and of the audio source it really uses (keyed by the headset PTT = BT MOD,
 * any other key = MIC1, also with a headset connected). The CURRENT slot (txmicgain, CI-V 14 0B, MENU / chip): keyed = the keyed one,
 * else the receiver's mode (AM / AM-D = AM, FM / FM-D = FM, every other mode = SSB) and the headset (connected = BT). txmicslot (read
 * only) = "src,mode,value" (mic|bt, ssb|am|fm); a change of it goes to the application as an EV_SETTING by itself (mic_poll_slot). */
enum { MS_SSB = 0, MS_AM, MS_FM, MS_N };
static const char *const mic_keys[2][MS_N] = { { "micssb", "micam", "micfm" }, { "micbtssb", "micbtam", "micbtfm" } };
static const char *const mic_mname[MS_N] = { "ssb", "am", "fm" };
static uint8_t micg_t[2][MS_N] = { { MICGAIN_DEF, MICGAIN_DEF, MICGAIN_DEF }, { MICGAIN_DEF, MICGAIN_DEF, MICGAIN_DEF } };
static uint8_t mic_sent[3] = { 0xFFu, 0xFFu, 0xFFu };     /* the txmicslot last given to the application (src, mode, value) */
static int mic_grp_code(unsigned code) { return code == 0x0Au ? MS_AM : code == 0x0Bu || code == 0x0Cu ? MS_FM : MS_SSB; }
static int mic_grp_mode(unsigned m) { return m == O705_MODE_AM || m == O705_MODE_AMD ? MS_AM : m == O705_MODE_FM || m == O705_MODE_FMD ? MS_FM : MS_SSB; }
static void mic_cur(int *src, int *m)
{
    if (X.hw == HW_KEYED) { *src = X.keyed_by == KB_BT && !X.data && !X.usb_src; *m = mic_grp_code(X.code); }
    else { *src = tx_bt_link != 0; *m = mic_grp_mode(X.rx_mode); }
}
static int mic_val(const char *v)           /* "0".."100" -> the value, -1 = not valid */
{
    int x = 0, n = 0;
    for (; *v; v++, n++) { if (*v < '0' || *v > '9' || n > 2) return -1; x = x * 10 + (*v - '0'); }
    return n && x <= 100 ? x : -1;
}
static int mic_key(const char *kv, const char **v, int *src)    /* the mode of slot key kv (src set), -1 = none */
{
    for (int s = 0; s < 2; s++) for (int m = 0; m < MS_N; m++) {
        int n = (int)strlen(mic_keys[s][m]);
        if (!strncmp(kv, mic_keys[s][m], (size_t)n) && (kv[n] == '=' || !kv[n])) { *v = kv[n] ? kv + n + 1 : kv + n; *src = s; return m; }
    }
    return -1;
}
int tx_mic_check(const char *kv)
{
    const char *v; int s, m = mic_key(kv, &v, &s);
    if (m < 0) return 0;
    return mic_val(v) >= 0 ? 1 : -O705_ERANGE;
}
static int mic_stored(const char *k)        /* the stored value of key k (0..100), -1 = none / not valid */
{
    struct o705_setting q; int n = (int)strlen(k);
    memset(&q, 0, sizeof q); memcpy(q.kv, k, (size_t)n);
    return eepcfg_get(&q) == O705_OK && q.kv[n] == '=' ? mic_val(q.kv + n + 1) : -1;
}
static void mic_apply_cur(void)             /* X.micg = the current slot's value (not while keyed: the key-up chose it) */
{
    int s, m;
    if (X.hw == HW_KEYED) return;
    mic_cur(&s, &m); X.micg = micg_t[s][m];
}
void tx_mic_load(void)
{
    int old = mic_stored("micgain"), migrated = 0;
    for (int s = 0; s < 2; s++) for (int m = 0; m < MS_N; m++) {
        int x = mic_stored(mic_keys[s][m]);
        if (x < 0) { x = old >= 0 ? old : (int)MICGAIN_DEF; migrated += old >= 0; }
        micg_t[s][m] = (uint8_t)x;
    }
    mic_apply_cur();
    log_printf("tx: MIC gain mic SSB %u AM %u FM %u, headset SSB %u AM %u FM %u %%%s", micg_t[0][0], micg_t[0][1], micg_t[0][2], micg_t[1][0], micg_t[1][1], micg_t[1][2],
               migrated ? " (slots not stored: the old single value micgain)" : "");
}
static void mic_set_cur(unsigned pct)       /* txmicgain / CI-V 14 0B: the current slot = pct, stored */
{
    char kv[24]; int s, m, d = 0;
    mic_cur(&s, &m);
    micg_t[s][m] = (uint8_t)pct; X.micg = (uint8_t)pct;
    snprintf_(kv, sizeof kv, "%s=%u", mic_keys[s][m], pct);
    (void)eepcfg_put(kv, &d);               /* (EBUSY / no store: kept in RAM, as every stored key) */
}
static void mic_poll_slot(void)             /* the current slot changed (mode, headset, value): tell the application */
{
    int s, m;
    mic_apply_cur();
    mic_cur(&s, &m);
    if (mic_sent[0] == s && mic_sent[1] == m && mic_sent[2] == X.micg) return;
    struct o705_setting q;
    memset(&q, 0, sizeof q);
    snprintf_(q.kv, sizeof q.kv, "txmicslot=%s,%s,%u", s ? "bt" : "mic", mic_mname[m], X.micg);
    if (rt_app_event(O705_EV_SETTING, &q, sizeof q)) { mic_sent[0] = (uint8_t)s; mic_sent[1] = (uint8_t)m; mic_sent[2] = X.micg; }
}
int tx_micgain_civ(int set, unsigned v)     /* CI-V 14 0B: read = the current slot as 0..255 (= word 58 byte 0); set 0..255 -> % */
{
    if (!set) return (int)mic_byte(X.micg);
    char kv[16];
    snprintf_(kv, sizeof kv, "txmicgain=%u", (v * 100u + 127u) / 255u);
    return tx_setting(kv, 1, kv, sizeof kv) > 0 ? 0 : -1;
}
static uint32_t w7e06(void)                 /* v20: 7E 06 mm bb of the settings (blank 0..200 ms in 10 ms steps, low pass 2100 / 2400 Hz) */
{ return W7E_BW | (uint32_t)((X.blank_auto ? W7E_BW_AUTO : 0u) | X.blank_ms / 10u) << 8 | (X.txbw == 2100u ? 0x15u : 0x18u); }
static uint32_t w7e07(void)                 /* v21: 7E 07 tt ff: gate threshold, gate on (bit 0), mic-release mute (bit 1) */
{ return W7E_GATE | (uint32_t)X.gthr << 8 | (X.gate ? 1u : 0u) | (X.relmute ? 2u : 0u); }
static uint32_t w7e08(void) { return W7E_TXEQ | eq_word(X.eq_on, X.eq); }
/* Data modes: what a key-up / a change while keyed sends. In a data mode the operator's voice
 * processing stays out whatever MENU says: 7E 06 bb = 00 (no 2100 / 2400 Hz SSB low pass: the modulator's band pass of word 22 alone,
 * 100 - 2900 Hz, so WSJT-X tones up to ~2.9 kHz pass), 7E 07 gate bit clear (mic noise gate off), 7E 08 equalizer off. The settings
 * themselves are kept: the next voice key sends them again. (The gate / EQ act on the microphone term only - dsp/CONTRACT.md 7 - so
 * this is belt and braces there; the low pass is the one that would cut USB MOD.) The speech compressor is off in every mode (word 40
 * = 4007BDEF); the 23S peak limiter of the mix cannot be bypassed in source 00 (it only bounds the level). */
static uint32_t k7e06(void) { return X.data ? w7e06() & ~0xFFu : w7e06(); }
static uint32_t k7e07(void) { return X.data ? w7e07() & ~1u : w7e07(); }
static uint32_t k7e08(void) { return X.data ? W7E_TXEQ | eq_word(0, X.eq) : w7e08(); }
static void mic_blank(void) { mic_blank_end = tick_ms + MIC_BLANK; mic_blank_on = 1; }
uint8_t tx_dbg_mic;                         /* = mic_st | mic_ok << 1 (tests) */
uint32_t tx_w00_last, tx_words_refused;
uint8_t tx_dbg_drop;                        /* reason of the last interlock drop (tests) */
uint8_t tx_dbg_state;                       /* = X.st (tests) */
uint8_t tx_bl_level = 60;
static const uint8_t *C;
static uint8_t rep[SUB_REPLY];

/* ------------------------------------------------------------------ stock formulas (main/diag/m_tx.c sections 4-8, data D2) */
#define BT(i, off) (tx_band[i].b[(off) - 4])
static int band_of(uint32_t hz) { int i = 0; for (int k = 0; k < TX_NBAND; k++) if (hz >= tx_band[k].lo) i = k; return i; }
static unsigned c16(const uint8_t *c, int o) { return (unsigned)c[o] | (unsigned)c[o + 1] << 8; }
static unsigned itp(unsigned x, const uint16_t *xs, const uint16_t *ys, int n, int lo, int hi)
{
    int i = 0, x0, dx, y0, dy, v; unsigned d;
    while (i < n && x >= xs[i]) i++;
    if (i == n) { if (hi) return ys[n - 1]; i = n - 1; }
    else if (i == 0) { if (lo) return ys[0]; i = 1; }
    x0 = xs[i - 1]; dx = (xs[i] - xs[i - 1]) & 0xFFFF; y0 = ys[i - 1]; dy = ys[i] - ys[i - 1];
    if (dx == 0) return (unsigned)y0;
    while ((int)x < x0) { x0 -= dx; y0 -= dy; }
    d = (x - (unsigned)x0) & 0xFFFFu;
    v = dy < 0 ? y0 - (int)(((unsigned)(-dy) & 0xFFFFu) * d / (unsigned)dx) : y0 + (int)(((unsigned)dy & 0xFFFFu) * d / (unsigned)dx);
    return v < 0 ? 0u : v > 0xFFFF ? 0xFFFFu : (unsigned)v;
}
static unsigned itp8(unsigned x, const uint16_t *xs, const uint8_t *c, int first, int step, int n)
{ uint16_t ys[5]; for (int k = 0; k < n; k++) ys[k] = c[first + step * k]; return itp(x, xs, ys, n, 0, 0) & 0xFFu; }
static const uint16_t ax_power[7] = { 0, 3, 13, 26, 64, 128, 255 };
static const uint16_t ax_g1[3] = { 764, 793, 823 }, ax_g3[3] = { 2197, 2227, 2258 }, ax_g4[4] = { 6561, 6637, 6713, 6866 };
static const uint16_t ax_vut_v[5] = { 1147, 1376, 1651, 2230, 3048 }, ax_vut_u[3] = { 6106, 6637, 7168 }, ax_trap[3] = { 0, 31250, 62500 };
static const uint32_t sub_hi[11] = { 1599999, 1999999, 3999999, 5799999, 7999999, 11999999, 14999999, 18999999, 21999999, 24999999, 29999999 };
static const uint8_t sub_i[11] = { 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
static uint8_t frames(int i, int tx, uint8_t rf[5])
{
    rf[0] = BT(i, 4) ? 0x10u : 0u;
    rf[1] = BT(i, 0x11) | 0x01u;
    rf[3] = (uint8_t)((BT(i, 0xE) & 0x3Fu) | (BT(i, 0xC) & 1u) << 7 | (BT(i, 0xD) & 1u) << 6);
    if (tx) { rf[2] = (uint8_t)((BT(i, 0x10) & 0x3Fu) | (BT(i, 0xF) & 0xC0u)); rf[4] = (uint8_t)(BT(i, 0xA) | (BT(i, 0xB) & 0x39u)); }
    else { rf[2] = BT(i, 0x10); rf[4] = BT(i, 0xB); }
    return tx ? (uint8_t)(BT(i, 0x12) | (BT(i, 0x13) & 0x1Fu)) : BT(i, 0x13);
}
/* 20261220v68: 4 m (band row 24, 60..74.8 MHz = cal group 2). Radio 2026-12-20, v66, TUNE `tx power 10`, Siglent: 50.1 MHz 0.73 W,
 * 70.2 MHz 0.02 W (-16 dB). The frames / LO / TRAPV / POCV for 70.2 MHz equal ICOM's own (test_m_tx STOCK_TRACE; fw-tx/4m_drive: the
 * same LO filter as 50 MHz - LOF1S..3S low = IC221 / IC271 port P3, the "fc=113.85MHz" low pass, SM p.90 / p.76 - a centred LO
 * 109.05 MHz, TRAPV 163). The difference is the calibration: ICOM's factory alignment offers "Touch [v] to skip" for every 70M item
 * (SM p.23: 70M FINAL ID SET / FINAL IDV / DRIVER IDV; p.27: 70M TX POWER SET, Total Gain, Power, ALC, Drive) and skips them on a
 * version without 4 m, so on a EUR radio group 2 keeps ICOM's ROM default - FIDV = DIDV = 0 (cal +0x126 / +0x12B): the PA final
 * Q945 and the driver Q931 (bias IC916, SM p.76) get NO gate bias at 60..74.8 MHz, while every aligned group has its idling current
 * (DRIVER IDV "EA", FINAL IDV +60 mA, SM p.23). Both stages then run class C: little gain at a low drive, the deficit largest at the
 * lowest power (70.2 MHz: -12 dB at 25 % on 2026-12-13, -16 dB at 10 % now). bias4m (default on): with group 2's FIDV / DIDV still
 * the ROM default and group 1's aligned, row 24 takes group 1's (50 MHz: the same two transistors, the idling current this radio was
 * aligned for at 50 MHz). `tx bias4m on|off` (RAM) for the A / B measurement; `tx drv4m <0..100>` (RAM, default 0) adds DRIV counts
 * in row 24 if the drive (group 2's drive bytes, also never aligned) is still short after that. Every other band keeps its words. */
static uint8_t bias4m = 1;
static unsigned drv4m_fix;                  /* `tx drv4m`: DRIV counts added in band row 24 (RAM, 0 at power-on) */
static int row24(uint32_t hz) { return hz >= tx_band[24].lo && hz < tx_band[25].lo; }
static unsigned drv4m_add(uint32_t hz) { return row24(hz) ? drv4m_fix : 0u; }
static int bias4m_on(void) { return bias4m && cal_bias_default(2) && !cal_bias_default(1); }    /* group 1's bias used for group 2 */
/* 20261220v80 (radio 2026-12-20, Siglent, 10 %: 50.1 MHz 0.73 W, 60 0.15, 65 0.04, 70.2 0.02, 74 0.03 W; `tx cal`: group 2's Po points,
 * power curve and drive bytes all ICOM's ROM default while its bias is aligned 189 / 234; `tx drv4m` at 70.2 MHz +20 / +40 / +60 = 0.27 /
 * 0.33 / 0.35 W - saturated: the APC target of group 2's power curve caps it). tbl4m (default on): with group 2's Po points, power curve
 * AND drive bytes still the ROM default and group 1's all aligned, rows of group 2 (60..74.8 MHz) take group 1's Po points (the meter),
 * power curve + POCV correction (the APC target) and drive bytes - the same PA (Q931 / Q945) aligned at 50 MHz; group 1's frequency
 * points are interpolated as on 6 m (above its top point: its top point). Bias (bias4m), ICCV, TRAPV, filters unchanged; `tx drv4m`
 * stays a RAM-only extra on top. `tx tbl4m on|off` (RAM) for the A / B measurement. */
static uint8_t tbl4m = 1;
static int tbl4m_on(void) { return tbl4m && cal_po_default(2) && cal_curve_default(2) && cal_drive_default(2) && !cal_po_default(1) && !cal_curve_default(1) && !cal_drive_default(1); }
static int tgrp(int i) { int g = BT(i, 5); return g == 2 && tbl4m_on() ? 1 : g; }   /* the group whose Po points / power curve / drive bytes band row i uses */
static unsigned bias4m_val(unsigned base) { return cal_get()[base + (bias4m_on() ? 1u : 2u)]; } /* FIDV (+0x124) / DIDV (+0x129) of row 24 */
/* 20261221: PA protection. Radio 2026-12-20, fw v80, 13.0 V, TUNE 100 %, Siglent via 50 dB pad (out/txtable_v80_100.txt): the PA drain
 * current Id (FORL / IDL of the 1 kHz interrupt) is 1783 mA at 50.1 MHz for 7.91 W, but in band row 24 (60..74.8 MHz) it rises while the
 * output falls - 60 MHz >= 3003 mA (the 3 A cut, IDL 2343) for 7.55 W, 62 MHz >= 3003 mA for 4.97 W, 64 MHz 2605 mA for 3.33 W, 66 MHz
 * 2473 mA for 2.21 W, 68 MHz 1765 mA for 1.48 W, 70 MHz 1388 mA for 0.90 W: the PA works into the 4 m low pass L7 "50M/70M (33~75MHz)"
 * (PA-A UNIT p.92) off its design point (reactive load). (1) A power cap per frequency in row 24 so that Id stays at about the 50 MHz value
 * (~1.9 A): Id ~ 310 mA (idle, 40 MHz) + k(f) * sqrt(P) fitted to the 100 % point, P(1.9 A) = 2.6 W at 60 MHz, 1.7 W at 62, 1.6 W at 64, 1.2 W
 * at 66; with the power per % at 60 / 65 MHz (out/tx4m_v80_a.txt: 25 % = 1.82 / 1.27 W, 50 % = 3.80 / 1.94 W) that is 30 % at 60 MHz, 25 %
 * at 62..66 MHz, none from 68 MHz (Id 1765 mA at 100 %); linear between the points. The 4 m band itself (70.0..70.3 MHz) is not capped.
 * (2) The drain current guard, every band: Id >= 2.6 A (IDL 2028) for 200 ms without a break (100 samples of the interrupt, 2 ms apart) -
 * the main loop lowers the power to 3/4 (not below 10 %) and logs it, EV_TX_STATE flag O705_TXF_PAPROT; at 10 % already: un-keyed with
 * reason O705_TXR_ID. The fold stays for the next transmissions until the TX frequency moves by more than 1 MHz. The 3 A cut (IDL_CUT,
 * three samples 6 ms) stays as it was. */
#define IDW_CUT   2028u                     /* 2.6 A (IDL x 1000 / 780 = mA) */
#define IDW_N     100u                      /* x 2 ms = 200 ms */
#define FOLD_MIN  10u                       /* % */
#define FOLD_HZ   1000000u
static struct { volatile uint16_t n_idw; volatile uint8_t idw_req; volatile uint16_t idw_idl; uint8_t fold, cap_note; uint32_t fold_hz, folds, fold_offs;
                volatile uint8_t idle, n_idle; volatile uint32_t idle_sum, idle_n; volatile uint16_t idle_min, idle_max; } P;
/* 20261221 (owner): the PA / driver bias by hand, for the idling-current alignment of SM p.23 (5-3 IDLING ADJUSTMENT). RAM only - the
 * calibration block is never written. `tx bias <group> <fidv> <didv>` replaces FIDV (final gate bias, IC916 -> Q945) / DIDV (driver,
 * Q931) of cal group 0 HF / 1 50M / 2 70M / 3 VHF / 4 UHF for the next key-ups (and at once while keyed in that group); `tx bias <g> off`
 * back to the block. `tx idle <1..10 s>`: a TUNE key-up with NO drive - DRIV 0, POCV 0 (APC target 0) and the IF-DSP's transmit output
 * 60 dB down (7E 05) - so only the bias currents flow, as ICOM's "Automatically transmits" items; the drain current is averaged from
 * 300 ms after the key (1 kHz interrupt) and logged at the un-key; Id >= 1.5 A in idle = un-keyed (reason PA current), the 3 A cut stays. */
#define IDLE_CUT  1170u                     /* IDL: 1.5 A - an idling current never comes near it (ICOM: reference + 60 mA) */
static struct { uint8_t on, fidv, didv; } bias_ovr[5];
static void idle_end(void);
/* (v82, radio 2026-12-21 on c472a1d / v79, 100 %: 68 MHz tripped the drain current guard - 2850 mA for 200 ms, folded to 75 %; and v80's
 * tbl4m raises the 4 m drive: 68 MHz capped to 50 % too, held to just below 70.0 MHz; the 4 m band 70.0..70.3 MHz stays uncapped, the
 * guard watches it) */
static const struct { uint32_t hz; uint8_t pct; } cap4m[5] = { { 60000000u, 30 }, { 62000000u, 25 }, { 66000000u, 25 }, { 68000000u, 50 }, { 69999999u, 50 } };
static unsigned cap4m_pct(uint32_t hz)      /* the 4 m cap at hz (100 = none): row 24 only */
{
    if (!row24(hz)) return 100u;
    if (hz <= cap4m[0].hz) return cap4m[0].pct;
    for (int k = 1; k < 5; k++)
        if (hz < cap4m[k].hz) { uint32_t x0 = cap4m[k - 1].hz, dx = cap4m[k].hz - x0; int y0 = cap4m[k - 1].pct, dy = cap4m[k].pct - y0;
                                return (unsigned)(y0 + (int)((int64_t)dy * (int32_t)(hz - x0) / (int32_t)dx)); }
    return 100u;
}
static unsigned pa_pct(uint32_t hz, unsigned pct)   /* the power after the PA protection (4 m cap, current fold) */
{
    unsigned c = cap4m_pct(hz);
    if (pct > c) pct = c;
    if (P.fold && pct > P.fold) pct = P.fold;
    return pct;
}
/* 20261222v98: the Po meter per band row, measured on this radio 2026-12-22 (fw v97; radio ANT -> 50 dB pad -> Siglent SVA1032X, path loss
 * 50.1..50.8 dB of out/pad_path_hp_2026-12-20.txt, lab supply 13.0 V, TUNE 3 s, cold PA; raw data out/po_v98_siglent.txt, docs/TX_OWN.md 11.3).
 * The radio's raw Po = po_mw(FORL) over the Po points of the calibration block (read only, untouched). It read 33-55 % LOW on most HF / 2 m
 * rows (14.2 MHz 5.1 W for 9.06 W, 24.9 MHz 4.3 for 9.40), about right on the rows between the bands (6.5 / 12.5 / 25.5 / 32 MHz) and far low at
 * 630 m (0.34 W for 7.65 W), 36 MHz and in 4 m (70.2 MHz 0.22 W for 0.87 W). The error depends on the power, so every point carries TWO
 * anchors: the factor at 10 % (k_lo at raw r_lo mW) and at 100 % (k_hi at raw r_hi mW), linear in the raw power between them, held outside;
 * factor = Siglent W / raw W with raw recomputed from the logged FORL (the exact po_mw, not the 0.1 W display), x 1000. Between the points of
 * a row linear in frequency, the end points held to the row's edges. 4 m points are at the capped power (60 MHz 30 %, 62-66 MHz 25 %, 68 MHz
 * 50 %). Rows 21 / 22 (40 / 45 MHz: TX refused), 25 (74.8-108 MHz) and 26 (airband, TX blocked by default) have no data: x1.000.
 * The v94 table (from the 12-20 / 12-21 runs, whose `tx status` was read after the un-key: "last values") is replaced: today 28.5 MHz showed
 * 6.4 W for 9.10 W, 70.2 MHz 0.2 W for 0.87 W with it.
 * DISPLAY ONLY: the drive words, the APC target, the 4 m cap, the Id guard, the SWR and every other PA limit keep the raw FORL - a factor
 * cannot raise the output.
 * 20261228 (GitHub issue 16, KC3PZD: 2 m 100 % shown 15.6 W = raw 9.5 W x 1.646; an external meter read 3.24 W at 50 % where the screen said 7.2 W):
 * the table is this radio's alone and wrong on any other, so it is OFF by default (setting txpocorr, MENU > Meters > Po bench correction,
 * `tx pocorr on|off`): the meter shows the raw Po of the radio's own calibration table, as ICOM's firmware does. */
struct pok { uint32_t hz; uint16_t rlo, klo, rhi, khi; };   /* raw mW / factor x 1000 at 10 % and at 100 % */
static const struct { uint8_t row, n; struct pok p[6]; } pocorr[] = {
    {  0, 1, { { 475000u, 37, 23865, 343, 22303 } } },      /* 630 m: no LPF below 1.8 MHz - the carrier only (2f -8 dBc, docs/TX_OWN.md 5.2) */
    {  1, 1, { { 1850000u, 564, 1273, 4290, 2063 } } },
    {  2, 1, { { 2500000u, 702, 769, 6326, 1049 } } },
    {  3, 1, { { 3700000u, 660, 1165, 5822, 1493 } } },
    {  4, 1, { { 5360000u, 681, 1181, 5738, 1560 } } },
    {  5, 1, { { 6500000u, 936, 922, 9748, 946 } } },
    {  6, 1, { { 7100000u, 622, 1331, 5140, 1766 } } },
    {  7, 1, { { 7600000u, 803, 747, 6594, 1111 } } },
    {  8, 1, { { 10100000u, 644, 1262, 5207, 1723 } } },
    {  9, 1, { { 12500000u, 947, 926, 8742, 1055 } } },
    { 10, 1, { { 14200000u, 713, 1194, 5117, 1771 } } },
    { 11, 1, { { 14600000u, 803, 1072, 6225, 1472 } } },
    { 12, 1, { { 18100000u, 660, 1286, 4976, 1850 } } },
    { 13, 1, { { 20500000u, 697, 1284, 5688, 1679 } } },
    { 14, 1, { { 21200000u, 617, 1399, 4785, 1937 } } },
    { 15, 1, { { 21700000u, 654, 1341, 5386, 1745 } } },
    { 16, 1, { { 24900000u, 559, 1547, 4358, 2156 } } },
    { 17, 1, { { 25500000u, 936, 948, 8758, 1080 } } },
    { 18, 3, { { 28000000u, 676, 1265, 5847, 1589 }, { 28500000u, 590, 1417, 4908, 1854 }, { 29600000u, 553, 1524, 4545, 2030 } } },
    { 19, 1, { { 32000000u, 963, 927, 9916, 933 } } },      /* (100 %: Id 2441 mA, one key only) */
    { 20, 1, { { 36000000u, 208, 3106, 676, 4700 } } },
    { 23, 3, { { 50200000u, 889, 900, 6527, 1338 }, { 54000000u, 839, 956, 6669, 1321 }, { 57000000u, 617, 1287, 5017, 1760 } } },
    { 24, 6, { { 60000000u, 401, 1910, 986, 2449 }, { 62000000u, 288, 2611, 564, 3562 }, { 64000000u, 178, 3994, 348, 5075 },
               { 66000000u, 104, 4067, 212, 4283 }, { 68000000u, 67, 3851, 226, 4013 }, { 70200000u, 53, 3245, 225, 3858 } } },
    { 27, 1, { { 144200000u, 485, 1427, 5352, 1646 } } },
    { 28, 1, { { 432200000u, 801, 978, 7885, 1125 } } },
};
#define POCORR_N (sizeof pocorr / sizeof pocorr[0])
static int pok_at(const struct pok *p, unsigned mw)   /* a point's factor x 1000 at raw mw: linear between its 10 % and 100 % anchors, held outside */
{
    if (mw <= p->rlo || p->rhi <= p->rlo) return p->klo;
    if (mw >= p->rhi) return p->khi;
    return p->klo + (int)((int64_t)((int)p->khi - (int)p->klo) * (int32_t)(mw - p->rlo) / (int32_t)(p->rhi - p->rlo));
}
static uint32_t row_top(int row) { return row + 1 < TX_NBAND ? tx_band[row + 1].lo : 0xFFFFFFFFu; }   /* v98: the top of a band row (the last row, 28 = 400 MHz up, has none: tx_band[29] does not exist) */
static unsigned po_k(uint32_t hz, unsigned mw)   /* the Po correction x 1000 at hz for a raw Po of mw */
{
    for (unsigned r = 0; r < POCORR_N; r++) {
        int row = pocorr[r].row, n = pocorr[r].n;
        const struct pok *p = pocorr[r].p;
        if (hz < tx_band[row].lo || hz >= row_top(row)) continue;
        if (hz <= p[0].hz) return (unsigned)pok_at(&p[0], mw);
        for (int k = 1; k < n; k++)
            if (hz < p[k].hz) { uint32_t x0 = p[k - 1].hz, dx = p[k].hz - x0; int y0 = pok_at(&p[k - 1], mw), dy = pok_at(&p[k], mw) - y0;
                                return (unsigned)(y0 + (int)((int64_t)dy * (int32_t)(hz - x0) / (int32_t)dx)); }
        return (unsigned)pok_at(&p[n - 1], mw);
    }
    return 1000u;
}
static int pocorr_describe(char *o, int cap)   /* 20261222v94 `tx pocorr`: which band rows have Po factors (measured) and which do not (x1.000); v98: two anchors a point */
{
    int n = snprintf_(o, cap, "tx: Po meter correction %s\n", X.pocorr ? "ON (one radio's table)"
                      : "OFF (default: raw Po)");
    if (n < cap) n += snprintf_(o + n, cap - n, "tx: Po meter correction (display only: drive, APC, 4 m cap, PA guards and SWR use the raw power); factor = Siglent / raw Po (2026-12-22, 13.0 V, 50 dB pad, TUNE 3 s), x<at 10 %%>/<at 100 %%> a point, linear in raw power and in frequency\n");
    uint32_t have = 0; int run0 = -1;
    for (unsigned r = 0; r < POCORR_N && n < cap; r++) {
        int row = pocorr[r].row, k = pocorr[r].n; uint32_t lo = tx_band[row].lo, hi = row_top(row) == 0xFFFFFFFFu ? 470000000u : row_top(row);   /* (the last row: printed to the top of the tuning range) */
        have |= 1u << row;
        n += snprintf_(o + n, cap - n, "tx: row %d %u.%03u-%u.%03u MHz: %d point%s", row, lo / 1000000u, lo / 1000u % 1000u, hi / 1000000u, hi / 1000u % 1000u, k, k == 1 ? "" : "s");
        for (int j = 0; j < k && n < cap; j++)
            n += snprintf_(o + n, cap - n, "%s %u.%03u MHz x%u.%03u/%u.%03u", j ? "," : "", pocorr[r].p[j].hz / 1000000u, pocorr[r].p[j].hz / 1000u % 1000u,
                            pocorr[r].p[j].klo / 1000u, pocorr[r].p[j].klo % 1000u, pocorr[r].p[j].khi / 1000u, pocorr[r].p[j].khi % 1000u);
        if (n < cap) n += snprintf_(o + n, cap - n, "\n");
    }
    if (n < cap) n += snprintf_(o + n, cap - n, "tx: no data (x1.000):");
    for (int row = 0; row <= TX_NBAND && n < cap; row++) {          /* (row == TX_NBAND closes the last run) */
        int miss = row < TX_NBAND && !(have & (1u << row));
        if (miss && run0 < 0) run0 = row;
        if (!miss && run0 >= 0) {
            int last = row - 1;
            if (last - run0 >= 2) n += snprintf_(o + n, cap - n, " %d-%d", run0, last);
            else for (int q = run0; q <= last; q++) n += snprintf_(o + n, cap - n, " %d", q);
            run0 = -1;
        }
    }
    if (n < cap) n += snprintf_(o + n, cap - n, " (rows 21 / 22 = 40 / 45 MHz: TX refused; 25 = 74.8-108 MHz and 26 = airband: not measured)\n");
    return n;
}
static int tx_am(void) { return X.mode == O705_MODE_AM || X.mode == O705_MODE_AMD; }   /* 20261228: the key is AM / AM-D (the AM ratio of values()) */
struct vals { uint8_t pocv, driv, iccv, fidv, didv, vut1, vut2, trapv, p; };
static unsigned vd_thr(unsigned b) { return ((b - 4u) * 0x6ADu / 100u) * 0x3FFu / 0xCE4u; }
static void values(uint32_t hz, unsigned pct, unsigned vd, unsigned cap, int tx, struct vals *o)
{
    int i = band_of(hz), g = BT(i, 5), gt = tgrp(i), k;   /* (gt: 20261220v80 tbl4m - the power curve / drive bytes; g: bias, ICCV) */
    const uint8_t *c = C, *d = c + 0x5E + 8 * gt;
    unsigned f16 = hz >> 16, p, lim, corr, cs[3], d6 = d[6] ? d[6] : 1u;
    uint16_t ys[7], xs[2], y2[2];
    pct = pa_pct(hz, pmr_pct(hz, pct));     /* 20261218: PMR446 unlocked = at most 0.5 W; 20261221: PA protection (4 m cap, current fold) */
    for (k = 0; k < 7; k++) ys[k] = d[k];
    p = itp(pct * 255u / 100u, ax_power, ys, 7, 1, 1);
    if (cap && p > cap) p = cap;
    {
        unsigned t133 = vd_thr(c[0x133]), t134 = vd_thr(c[0x134]), t18d = vd_thr(c[0x18D]), t18e = vd_thr(c[0x18E]);
        if (vd > t18e) {
            if (vd > t134) { xs[0] = (uint16_t)t134; xs[1] = (uint16_t)t133; y2[0] = (uint16_t)(p * (((unsigned)d[5] + d[6]) >> 1) / d6); y2[1] = (uint16_t)p;
                             lim = itp(vd, xs, y2, 2, 0, 1) & 0xFFu; if (lim < d[5]) lim = d[5]; }
            else { xs[0] = (uint16_t)t18e; xs[1] = (uint16_t)t18d; y2[0] = d[4]; y2[1] = d[5]; lim = itp(vd, xs, y2, 2, 0, 1) & 0xFFu; }
        } else lim = 0;
        if (p > lim) p = lim;
    }
    if (gt == 0) { for (k = 0; k < 10 && hz > sub_hi[k]; k++) { } corr = c[0x13E + sub_i[k]]; for (int j = 0; j < 3; j++) cs[j] = c[0xCD + 3 * sub_i[k] + j]; }
    else if (gt == 2) { corr = d[6]; for (int j = 0; j < 3; j++) cs[j] = c[0xF4 + j]; }
    else {
        const uint16_t *ax = gt == 1 ? ax_g1 : gt == 3 ? ax_g3 : ax_g4;
        int n = gt == 4 ? 4 : 3, cb = gt == 1 ? 0x148 : gt == 3 ? 0x14B : 0x14E, sb = gt == 1 ? 0xEB : gt == 3 ? 0xF7 : 0x100;
        corr = itp8(f16, ax, c, cb, 1, n);
        for (int j = 0; j < 3; j++) cs[j] = itp8(f16, ax, c, sb + j, 3, n);
    }
    o->p = (uint8_t)p; o->pocv = (uint8_t)(p * corr / d6);
    if (tx_am()) o->pocv = (uint8_t)((unsigned)o->pocv * c[0x135 + gt] / 255u);   /* 20261228: AM - the APC target x the group's AM ratio (stock FUN_200626f4; SM "AM Ratio" = 2.5 W carrier) */
    if (p < d[6]) {
        if (p < d[5]) { unsigned q = (d[5] - d[0]) & 0xFFu; o->driv = (uint8_t)(((cs[1] - cs[0]) & 0xFFu) * ((p - d[0]) & 0xFFu) / (q ? q : 1u) + cs[0]); }
        else { unsigned q = (d[6] - d[5]) & 0xFFu; o->driv = (uint8_t)(((cs[2] - cs[1]) & 0xFFu) * ((p - d[5]) & 0xFFu) / (q ? q : 1u) + cs[1]); }
    } else o->driv = (uint8_t)cs[2];
    if (p) { unsigned a = drv4m_add(hz) + o->driv; o->driv = (uint8_t)(a > 255u ? 255u : a); }   /* 20261220v68: 4 m (row 24) only, power > 0 */
    o->iccv = c[0x12E + g]; o->fidv = c[0x124 + g]; o->didv = c[0x129 + g];
    if (g == 2 && bias4m_on()) { o->fidv = c[0x124 + 1]; o->didv = c[0x129 + 1]; }        /* 20261220v68: 4 m with group 2's bias never aligned */
    if (g >= 0 && g < 5 && bias_ovr[g].on) { o->fidv = bias_ovr[g].fidv; o->didv = bias_ovr[g].didv; }   /* 20261221: `tx bias` (RAM) */
    if (P.idle) { o->pocv = 0; o->driv = 0; }                                                  /* 20261221: `tx idle`: no drive, APC target 0 */
    o->vut1 = o->vut2 = 255;
    if (!tx && BT(i, 4) == 1) { o->vut1 = (uint8_t)itp8(f16, ax_vut_v, c, 0x17A, 2, 5); if (hz >= 0x066FF300u) o->vut2 = (uint8_t)itp8(f16, ax_vut_v + 2, c, 0x17F, 2, 3); }
    if (!tx && BT(i, 4) == 2) { o->vut1 = (uint8_t)itp8(f16, ax_vut_u, c, 0x184, 2, 3); o->vut2 = (uint8_t)itp8(f16, ax_vut_u, c, 0x185, 2, 3); }
    o->trapv = 255;
    if ((hz >= tx_band[17].lo && hz < tx_band[19].lo) || (hz >= tx_band[23].lo && hz < tx_band[25].lo)) {
        ys[0] = c[0x18C]; ys[1] = c[0x18B]; ys[2] = c[0x18A];
        o->trapv = (uint8_t)itp(((ifp_if(hz, rx_if_plan()) - IFP_IF_LOW) & 0xFFFFFu) >> 4, ax_trap, ys, 3, 0, 0);   /* 20261219v13: IF - 38.35 MHz of the plan the sub-CPU keeps for the stock frames */
    }
}
/* 20261228 (GitHub issues 16 / 5; owner's radio, Siglent steady state: FORL ~0.75 x the Po points at the real 10 W on every band): the
 * POWER BALANCE value of the frequency = the FORL at 100 % stored by the alignment's balance steps (SM p.24 steps 13-22 "HF 1.91M .. 28.5M
 * Power 100 %", the 50M1 / 50M3, VHF, UHF balance steps): HF u16 at +0x152 + 2 x the sub-band of the +0x13E balance bytes (the same
 * sub_hi / sub_i), 50M +0x166 x3, 144M +0x16C x3, 430M +0x172 x4 over the +0x148 / +0x14B / +0x14E frequency axes; 70M has none (0).
 * ICOM's ROM default is point 6 everywhere (factor 1). Stock (decompiled main 1.40: the Po routine with FUN_200b57e8 / the 11-entry HF
 * table at 0x202e097c, the group table at 0x20302e50) - RE facts, not code. */
static unsigned po_ref(int g, uint32_t hz)
{
    uint16_t ys[4]; const uint16_t *ax; int n, b;
    if (g == 0) { int k; for (k = 0; k < 10 && hz > sub_hi[k]; k++) { } return c16(C, 0x152 + 2 * sub_i[k]); }
    if (g == 1) { ax = ax_g1; n = 3; b = 0x166; } else if (g == 3) { ax = ax_g3; n = 3; b = 0x16C; } else if (g == 4) { ax = ax_g4; n = 4; b = 0x172; } else return 0;
    for (int k = 0; k < n; k++) ys[k] = (uint16_t)c16(C, b + 2 * k);
    return itp(hz >> 16, ax, ys, n, 0, 0);
}
static unsigned po_mw(unsigned forl, int g)  /* the Po of FORL at the current frequency, as ICOM's meter: FORL x point 6 / balance(f), point 6 taken x19/20, capped 17.293 W */
{
    static const uint16_t mw[7] = { 0, 100, 500, 1000, 2500, 5000, 10000 };
    uint16_t xs[7]; unsigned p6 = c16(C, 0x18 + 14 * g + 12), ref = g == BT(X.band, 5) ? po_ref(g, X.hz) : 0u, v;   /* (tbl4m: group 1's points on 4 m - no balance) */
    xs[0] = 0;
    for (int k = 1; k < 7; k++) xs[k] = (uint16_t)c16(C, 0x18 + 14 * g + 2 * k);
    xs[6] = (uint16_t)(p6 * 19u / 20u);
    if (ref >= 16u && p6) forl = forl * p6 / ref;
    v = itp(forl, xs, mw, 7, 1, 0);
    return v > 17293u ? 17293u : v;
}
static unsigned po_disp_mw(unsigned forl, int g, uint32_t hz) { unsigned mw = po_mw(forl, g); if (!X.pocorr) return mw; return (unsigned)((uint64_t)mw * po_k(hz, mw) / 1000u); }   /* 20261221: the meter's Po (po_k above; v98: the factor depends on the raw power too) */
static unsigned rho10(unsigned f, unsigned r, int g)
{
    unsigned c0 = c16(C, 0xA5 + 8 * g), c1 = c16(C, 0xA7 + 8 * g), c2 = c16(C, 0xA9 + 8 * g), c3 = c16(C, 0xAB + 8 * g), thr, k256, v;
    if (!c0 || c3 * c0 <= c2 * c1 || f <= 20u) return 0;
    thr = f * c1 / c0;
    if (r <= thr) return 0;
    k256 = (unsigned)((uint64_t)85u * c2 * 256u * c0 / (c3 * c0 - c2 * c1));
    v = (((r - thr) * k256 / 256u) >> 2) * 1023u / (64u * f);
    return v > 1023u ? 1023u : v;
}
static unsigned swr100(unsigned rho)
{
    static const uint16_t xs[10] = { 0, 204, 341, 438, 511, 613, 682, 837, 925, 1023 }, ys[10] = { 100, 150, 200, 250, 300, 400, 500, 1000, 2000, 9999 };
    return itp(rho, xs, ys, 10, 1, 1);
}

/* ------------------------------------------------------------------ the interrupt: interlocks */
#define ADC    0xE8005800u
#define ADCSR  (ADC + 0x60)
static int adc_irq(int ch)                 /* one conversion, bounded without the time base (interrupt context) */
{
    REG16(ADCSR) = (uint16_t)(0x2000u | (2u << 6) | (unsigned)ch);
    for (int n = 0; n < 4000; n++) if (REG16(ADCSR) & 0x8000u) { REG16(ADCSR) = REG16(ADCSR) & 0x7FFFu; return REG16(ADC + 2u * (unsigned)ch); }
    REG16(ADCSR) = 0;
    return -1;
}
static void adc_on(void)                    /* the A/D converter (as cw.c): clock, AN0..7 pins */
{
    REG8(0xFCFE0420u) = REG8(0xFCFE0420u) & (uint8_t)~0x02u; (void)REG8(0xFCFE0420u);
    REG8(0xFCFE042Cu) = REG8(0xFCFE042Cu) & (uint8_t)~0x80u; (void)REG8(0xFCFE042Cu);
    REG16(GPIO_PFC(1)) = REG16(GPIO_PFC(1)) & 0x00FFu; REG16(GPIO_PFCE(1)) = REG16(GPIO_PFCE(1)) & 0x00FFu;
    REG16(GPIO_PFCAE(1)) = REG16(GPIO_PFCAE(1)) & 0x00FFu; REG16(GPIO_PMC(1)) = REG16(GPIO_PMC(1)) | 0xFF00u;
}
static int pll_ok_irq(void) { return (REG16(GPIO_PPR(0)) >> 4) & 1; }      /* PIBC0 bit 4 kept on while keyed */
static void drop_irq(int why)
{
    REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;                         /* first: the sub-CPU drops the gates */
    REG32(GPIO_PSR(3)) = ((uint32_t)B_RX << 16) | B_RXS;                  /* receive supply (the main loop sets V/UHF) */
    X.drop = (uint8_t)why; X.hw = HW_DROPPED; tx_dbg_drop = (uint8_t)why;
    S.t_drop = tick_ms;                                                   /* 20261218v29: TRAS low 20 ms later at the latest (tx_irq) */
}
static void send_irq(uint32_t now)          /* 20261218v29: SENI P5_1, high = TXIO pulled to ground (SM p80 / p88 Q172, R172 2.2 k) */
{
    uint8_t v = (uint8_t)((REG16(GPIO_PPR(5)) >> 1) & 1u);
    send_raw = v;
    if (tras_on || (int32_t)(now - send_blank_end) < 0) { send_last = 0; send_t = now; return; }   /* our own TRAS pulls TXIO: not judged */
    if (v != send_last) { send_last = v; send_t = now; send_edges++; return; }
    if (now - send_t >= (v ? MIC_DEB_ON : MIC_DEB_OFF)) { send_st = v; if (!v) send_ok = 1; }    /* (closed at power-on: ignored until seen open) */
}
static void mic_irq(uint32_t now)          /* MICPTT P5_5, high = pressed (SM p81: Q251 2SA1832, collector -> MICPTT, R264 47k to ground) */
{
    uint8_t v = (uint8_t)((REG16(GPIO_PPR(5)) >> 5) & 1u);
    if (v != mic_raw) { mic_raw = v; mic_t = now; mic_edges++; if (!v) mic_rel_t = now; return; }
    if (mic_blank_on) { if ((int32_t)(now - mic_blank_end) < 0) { mic_t = now; return; } mic_blank_on = 0; }   /* v15: switching transient */
    if (now - mic_t >= (v ? MIC_DEB_ON : MIC_DEB_OFF)) { mic_st = v; if (!v) mic_ok = 1; }    /* (pressed at power-on: ignored until seen released) */
}
static void btptt_irq(uint32_t now)         /* 20261216v05: BTPTT P5_6 (SM p85 ball A9; p87 IC1131 PIO[6], R1138 100 k pull-down), high = pressed */
{
    uint8_t v;
    if (!tx_bt_link) { bt_raw = bt_st = 0; bt_ok = 0; bt_t = now; return; }   /* (no headset: the line is not looked at; PIBC5 bit 6 set by bt_inc.c's power-up) */
    v = (uint8_t)((REG16(GPIO_PPR(5)) >> 6) & 1u);
    if (v != bt_raw) { bt_raw = v; bt_t = now; bt_edges++; return; }
    if (now - bt_t >= BT_DEB) { bt_st = v; if (!v) bt_ok = 1; }          /* (high at the connect: ignored until seen low) */
}
static void cw_pump_irq(void);
static void relmute_do(int irq);
void tx_irq(uint32_t now)
{
    int why = 0;
    mic_irq(now);
    btptt_irq(now);                         /* 20261216v05 */
    relmute_do(1);                          /* v02: the mic-release mute from the 1 kHz interrupt (the release click reached the codec before the main loop saw the line) */
    send_irq(now);                          /* 20261218v29: the SEND jack input */
    if (tras_on && ((X.hw == HW_IDLE && !S.pend && !S.in_key && !X.unkeying) || (X.hw == HW_DROPPED && now - S.t_drop >= 20u))) tras_set(0);   /* 20261218v29: never left high */
    if (X.hw != HW_KEYED) return;
    if (!X.unkeying && now - X.t_ana > ANA_MS + 5u) rt_prof_ka_late[rt_prof_cur % RT_P_N]++;     /* 20261216v01: who keeps the keep-alive (tx.h profile) */
    if (now - X.t_on >= X.timeout_ms) why = O705_TXR_TIMEOUT;
    else if (X.bt_keyed && !tx_bt_link) why = O705_TXR_ABORT;      /* 20261216v05: keyed by the headset, the headset gone: off at once */
    else if ((int32_t)(now - X.hb_dead) > 0) why = O705_TXR_NOLEASE;
    else if (now - X.t_ana > ANA_DEAD) why = O705_TXR_SUBCPU;
    else if (X.thml < THML_LO || X.thml > THML_HI || X.level >= 3) why = O705_TXR_THML;
    else if (X.vd_f <= X.vd_cut) why = O705_TXR_VD;
    else if (X.txerr || now - X.t_dsp > DSP_DEAD) why = O705_TXR_DSP;
    else if (X.hz >= 25000000u) {
        if (pll_ok_irq()) X.unlk_low = 0;
        else if (!X.unlk_low) { X.unlk_low = 1; X.t_unlk = now; }
        else if (now - X.t_unlk >= 3u) why = O705_TXR_UNLOCK;
    }
    if (!why && now - X.t_fast >= 2u) {
        int f = adc_irq(2), r = adc_irq(3), id;
        (void)adc_irq(1); id = REG16(ADC + 2u) >> 4;
        X.t_fast = now;
        if (f >= 0 && r >= 0) {
            unsigned rho;
            X.forl = (uint16_t)((unsigned)f >> 6); X.refl = (uint16_t)((unsigned)r >> 6); X.idl = (uint16_t)id;
            rho = rho10(X.forl, X.refl, BT(X.band, 5));
            X.n_refl = (rho >= RHO_CUT || X.refl >= REFL_CUT) ? (uint8_t)(X.n_refl + 1) : 0;
            X.n_idl = X.idl >= IDL_CUT ? (uint8_t)(X.n_idl + 1) : 0;
            if (X.idl < IDW_CUT) P.n_idw = 0;                 /* 20261221: the drain current guard (the main loop acts on idw_req) */
            else if (++P.n_idw >= IDW_N) { P.n_idw = 0; P.idw_req = 1; P.idw_idl = X.idl; }
            if (P.idle) {                                     /* 20261221: `tx idle` - the idling current, its own cut */
                P.n_idle = X.idl >= IDLE_CUT ? (uint8_t)(P.n_idle + 1) : 0;
                if (now - X.t_on >= 300u) { P.idle_sum += X.idl; P.idle_n++; if (X.idl < P.idle_min) P.idle_min = X.idl; if (X.idl > P.idle_max) P.idle_max = X.idl; }
            }
            if (X.n_refl >= CUT_N) why = O705_TXR_SWR;
            else if (X.n_idl >= CUT_N || (P.idle && P.n_idle >= CUT_N)) why = O705_TXR_ID;
        }
    }
    if (why) drop_irq(why);
    else cw_pump_irq();                     /* v21: the due CW key word, timed by this interrupt (cw_pump) */
}
static void unkey(int reason, const char *why);
static void send_cancel(const char *why);
void tx_power_key(void) { if (X.st == 2 || X.hw == HW_KEYED) unkey(O705_TXR_ABORT, "POWER key"); }   /* (20261218v29: unkey also cancels a key-up in its TX delay) */
void tx_safe(void)
{
    REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;
    S.pend = 0; tras_set(0);                /* 20261218v29: the SEND jack open */
    if (X.hw == HW_KEYED || X.hw == HW_SETUP) { X.drop = O705_TXR_FAULT; X.hw = HW_IDLE; }
    X.st = 0;
}

/* ------------------------------------------------------------------ the IF-DSP words of a transmission */
static int slot_of(uint32_t w)
{
    static const uint8_t op[IFD_NWORDS] = { 0x00, 0x01, 0x02, 0x11, 0x13, 0x20, 0x22, 0x23, 0x24, 0x25, 0x27, 0x40, 0x41, 0x42, 0x43, 0x44,
                                           0x45, 0x46, 0x50, 0x51, 0x52, 0x57, 0x58, 0x59, 0x61, 0x62, 0x71 };
    unsigned o = w >> 24;
    if (o == 0x21) o = 0x20;
    for (int i = 0; i < IFD_NWORDS; i++) if (op[i] == o) return i;
    return -1;
}
extern int rx_allowed(uint32_t w);
extern uint32_t rx_refused_n;
/* 20261218 (API 0.9 + 20261218, rtcore/txa.c): the transmit sample stream - while it is open a voice key-up takes the CPU's samples */
int  txa_is_open(void); uint32_t txa_src_word(int fm); void txa_key(int on); int txa_done(void); void txa_pump(void); void txa_key_cap(void);
int  txa_mix(void);                         /* 20261227: `tx play` - the stream into the microphone mix (DCR_PLAY R, word 58 byte 1; source 7E 02 00) */
static uint8_t txa_src;                     /* 1 = this key-up's source is the stream (7E 02 01 / 02): back to 7E 02 00 at the un-key */
/* 20261225 (issue 12): 7E 0E mm dd, CESSB (IF-DSP 27E src/cessb.inc): mm bit 0 on, dd the level. Voice USB / LSB with the microphone only -
 * never AM / FM, a data mode, the test tone or the CPU's transmit stream (the IF-DSP checks the same itself: dsp/CONTRACT.md 7.3) */
static uint32_t w7e0e(void) { return W7E_CESSB | (X.cessb ? 0x100u : 0u) | X.cessb_lvl; }
static uint32_t k7e0e(void) { return (X.code == 0x00 || X.code == 0x01) && !X.data && !X.tone && !X.tone_arm && !txa_src ? w7e0e() : w7e0e() & ~0x100u; }
static int guard(uint32_t w)                /* the receive guard + exactly what a transmission needs, while it needs it */
{
    if (X.hw != HW_IDLE && (w == 0x7E020100u || w == 0x7E020200u)) return txa_src;   /* (20261218) the stream source, only for its key-up */
    uint32_t op = w >> 24;
    if (op == 0x00) {
        if (w & 0x00800000u) return X.keyok && (X.hw == HW_KEYED || X.hw == HW_SETUP || X.unkeying) && !(w & 0x00400000u);
        if (X.hw == HW_KEYED && !X.unkeying) return 0;          /* DIAG08S: while keyed, word 00 only with bit 23 */
    }
    if (X.hw != HW_IDLE && (op == 0x58 || op == 0x59 || op == 0x61)) return 1;
    if (X.hw != HW_IDLE && (w & 0xFFFF0000u) == W7E_ATT) return 1;   /* v25: 7E 05 DAC headroom attenuation (every key-up) */
    if (X.hw != HW_IDLE && w == W7E_SRC) return 1;                /* v15: the transmit source = ICOM's mix (the DSP's default, sent explicitly) */
    if (X.hw != HW_IDLE && (w & 0xFFFF0000u) == W7E_BW) return 1; /* v20: 23U SSB low pass + mic blank (with every voice key-up, and a change while keyed) */
    if (X.hw != HW_IDLE && ((w & 0xFFFF0000u) == W7E_GATE || (w & 0xFFFF0000u) == W7E_TXEQ)) return 1;   /* v21: 23W mic gate / release mute, TX EQ */
    if (X.hw != HW_IDLE && (w & 0xFFFF0000u) == W7E_CESSB) return 1;  /* 20261225 (issue 12): 27E CESSB (with every voice key-up, and a change while keyed) */
    if (w == W7E_TONE || w == W7E_TWO) return X.voice && !X.unkeying && (X.hw == HW_KEYED || (X.hw == HW_SETUP && X.tone_arm));   /* v16: the internal 1 kHz test
                                                                    * tone only while keyed in a voice mode; v17: or as the key-up's source (`tx key <s> tone`) */
    return rx_allowed(w);
}
static void refused(uint32_t w) { tx_words_refused++; rx_refused_n++; log_printf("tx: word %08x refused by the guard: not sent", w); }
static void rx_refused(uint32_t w) { rx_refused_n++; log_printf("rx: word %08x refused by the receive guard: not sent", w); }
static uint32_t w00_log[16], w00_t[16], w00_n;
static int put(uint32_t w)                  /* 0 = taken by the link; whole reply blocks drained first (DIAG08S) */
{
    int s, r;
    tx_link_main++;                         /* v21: no CW key word from the interrupt inside this transfer (the interrupt's own put nests) */
    for (int i = 0; i < 8 && dl_hsk0(); i++) ifd_drain();
    r = ifd_put(w);
    tx_link_main--;
    if (r != IFD_OK) return -1;
    if ((s = slot_of(w)) >= 0) ifd.w[s] = w;
    if (!(w >> 24)) { tx_w00_last = w; w00_log[w00_n & 15u] = w; w00_t[w00_n & 15u] = ms_now(); w00_n++; }     /* (v13: console `tx status`) */
    return 0;
}

/* v21: the 200 ms refresh of the wanted key word: X.w00key is read with tx_link_main already set - the interrupt sends CW key words
 * (cw_pump) and must not change it between the read and the transfer (else a stale key-DOWN word could follow its key-up) */
static int put_w00key(void) { int r; tx_link_main++; r = put(X.w00key); tx_link_main--; return r; }

/* v12: the stock mode code of word 22 (byte 2 = byte 1) for an API mode; -1 = no transmit in that mode here (RTTY, WFM, DV, data) */
static int mode_code(unsigned m, uint32_t w22)
{
    switch (m) {
    case O705_MODE_USB: return 0x00;
    case O705_MODE_LSB: return 0x01;
    case O705_MODE_USBD: return 0x00;          /* M4: data modes = the SSB modulator, source USB MOD only (key_up) */
    case O705_MODE_LSBD: return 0x01;
    case O705_MODE_CW:  return 0x02;
    case O705_MODE_CWR: return 0x03;
    case O705_MODE_AM: case O705_MODE_AMD: return 0x0A;
    case O705_MODE_FM: case O705_MODE_FMD: { unsigned c = (w22 >> 16) & 0xFFu; return c == 0x0Bu || c == 0x0Cu ? (int)c : 0x0C; }     /* FIL1 0C, FIL2 / 3 0B */
    }
    return -1;
}

/* ------------------------------------------------------------------ RF / PA bus and D/A (main/diag/m_tx.c section 3) */
static void pause_us(uint32_t us) { while (us > 1000u) { delay_us(1000); bg_poll(); us -= 1000u; } delay_us(us); }
static void strobe(uint16_t m) { REG32(GPIO_PSR(6)) = ((uint32_t)m << 16) | m; delay_us(2); REG32(GPIO_PSR(6)) = (uint32_t)m << 16; delay_us(2); }
static int rf_frame(const uint8_t f[5]) { if (rfb_bits(f, 40) != RFB_OK) return -1; strobe(B_RFSTB); memcpy(X.rf, f, 5); return 0; }
static int pa_frame(uint8_t b0, uint8_t b1, uint8_t b2) { uint8_t f[3] = { b0, b1, b2 }; if (rfb_bits(f, 24) != RFB_OK) return -1; strobe(B_PASTB); X.pa0 = b0; return 0; }
static int dac_word(int chip, unsigned addr, unsigned val)
{
    uint16_t cs = chip == DM ? B_DMSTB : B_DPSTB;
    uint8_t w[2] = { (uint8_t)(addr & 0x0Fu), 0 }; int r;
    for (int i = 0; i < 8; i++) if (val >> (7 - i) & 1u) w[(4 + i) >> 3] |= (uint8_t)(1u << ((4 + i) & 7));
    REG32(GPIO_PSR(6)) = (uint32_t)cs << 16; delay_us(2);
    r = rfb_bits(w, 12);
    REG32(GPIO_PSR(6)) = ((uint32_t)cs << 16) | cs; delay_us(2);
    return r == RFB_OK ? 0 : -1;
}
static void dac_set(int chip, int ch, unsigned val) { if (X.dac[chip][ch] == val) return; X.dac[chip][ch] = (uint8_t)val; dac_word(chip, (unsigned)ch, val); }
static void rx_pins(int rx)
{
    uint16_t v = 0;
    if (rx) v = (uint16_t)(B_RXS | ((BT(X.band, 9) & 2u) ? B_VRXS : 0u) | ((BT(X.band, 9) & 1u) ? B_URXS : 0u));
    REG32(GPIO_PSR(3)) = ((uint32_t)B_RX << 16) | v;
}

/* ------------------------------------------------------------------ sub-CPU (main/diag/M_TX.md 5, sub/subfw/PROTOCOL.md 7) */
static void f_freq(uint8_t f[13], uint32_t hz, int tx)
{
    uint32_t v = hz;
    f[0] = 0xFC; f[1] = 0x02; f[2] = 0x04; f[3] = f[4] = f[5] = 0; f[11] = tx ? 1 : 0; f[12] = 0xFE;
    for (int k = 10; k >= 6; k--) { f[k] = (uint8_t)((v % 10u) | ((v / 10u) % 10u) << 4); v /= 100u; }
}
static const uint8_t F_A1[] = { 0xFB, 0xA1, 0xA1, 0xFE }, F_LED[] = { 0xFC, 0x02, 0x06, 0xFE }, F_ZERO[] = { 0xFC, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFE };
int tx_sub_txbit(void) { return X.sub0 && X.txbit; }
int tx_frame_ok(const uint8_t *f, int n)
{
    if (!X.sub0) return 0;
    if (n == 4 && f[0] == 0xFB) return f[1] == 0xA1 && f[2] == 0xA1 && f[3] == 0xFE;
    if (n == 4 && f[0] == 0xFC && f[1] == 0x0B && f[2] == 0x0D && f[3] == 0xFE) return X.txbit;    /* v14: panel key request, TX bit kept */
    if (f[0] == 0xFD) return n >= 3 && (f[1] == SD_TX_OFF || f[1] == SD_TX_HOLD || f[1] == SD_TX_ALIVE);
    if (f[0] != 0xFC || f[n - 1] != 0xFE) return 0;
    if (n == 4 && f[1] == 0x0D) return f[2] == 0x00 || f[2] == 0x03 || f[2] == 0x07;
    if (n == 4 && f[1] == 0x02) return f[2] == 0x06;
    if (n == 13 && f[1] == 0x02) {
        if ((f[2] != 0x04 && f[2] != 0x00) || f[3] || f[4] || f[5] || f[11] > 1) return 0;
        for (int k = 6; k <= 10; k++) if ((f[k] & 0x0Fu) > 9u || (f[k] >> 4) > 9u) return 0;
        return 1;
    }
    return 0;
}
static void take(unsigned alc, unsigned vdl, unsigned thml)
{
    unsigned lv;
    X.alc = (uint16_t)alc; X.vdl = (uint16_t)vdl; X.thml = (uint16_t)thml;
    if (vdl < X.vd_f) X.vd_f = (uint16_t)vdl; else if (X.vd_f + 0x14u < vdl) X.vd_f = (uint16_t)(vdl - 0x14u);   /* stock FUN_20062574 */
    for (lv = 0; lv < 4 && thml >= thml_level[lv + 1]; lv++) { }
    X.level = (uint8_t)lv;
}
static int ana_read(uint32_t ms)
{
    uint32_t t0 = ms_now(); int n;
    for (int i = 0; i < 4; i++) if (sub_rx(rep, 500, 0, 0, 0) == 0) break;
    if (sub_request_analog() != SUB_OK) return 0;
    while (ms_now() - t0 < ms) {
        n = sub_rx(rep, 2000, 0, 0, 0);
        if (n > 0 && sub_last_offset <= SUB_R_ANALOG && sub_last_offset + n >= SUB_R_ANALOG + 6) { take(sub_val(rep, 0x27), sub_val(rep, 0x29), sub_val(rep, 0x2B)); return 1; }
        bg_poll();
    }
    return 0;
}
static int hold_enable(void)
{
    unsigned lim = X.timeout_s + 5u > 660u ? 660u : X.timeout_s + 5u;
    uint8_t a[6] = { 'T', 'X', 'H', 'D', (uint8_t)(lim >> 8), (uint8_t)lim }, d[4], st = 0xFF;
    static const char *const cause[8] = { "?", "PLL not started", "no frequency", "TX bit not set", "thermistor fault", "PA temperature", "PA supply", "a gate is in use" };
    int k = sub_diag(SD_TX_HOLD, a, 6, d, sizeof d, &st, 100);
    if (k < 0 || st) { snprintf_(X.why, sizeof X.why, "sub-CPU hold FD 30 %s (%d, status %02x cause %u: %s)", k < 0 ? "not answered" : "refused", k, st, k >= 1 ? d[0] : 0,
                                 k >= 1 && st == 0xE3 ? cause[d[0] < 8u ? d[0] : 0] : "-"); return -1; }
    X.hold = 1;
    return 0;
}
/* v14: the reasons of the open sub firmware's gate drop (sub/subfw/diag.c:56 R_*, its own texts diag.c:128) */
static const char *const gate_why[11] = { "-", "off command", "keep-alive lost", "SCTXS low", "mode change", "TX bit / frequency changed",
                                          "thermistor", "PA temperature", "PA supply", "time limit", "test gate time" };
static int hold_alive(int *reason)          /* 1 values taken, 0 no answer, -1 the sub-CPU closed the gate (*reason, X.dwhy) */
{
    uint8_t d[16], st = 0xFF;
    int k = sub_diag(SD_TX_ALIVE, 0, 0, d, sizeof d, &st, 30);
    if (k < 0) return 0;
    if (st || k < 16) {
        unsigned r = k >= 2 ? d[1] : 0u;
        if (st == 0xE3) snprintf_(X.dwhy, sizeof X.dwhy, "the sub-CPU closed the TX gate: FD 31 status e3, reason %u (%s)", r, gate_why[r <= 10u ? r : 0u]);
        else snprintf_(X.dwhy, sizeof X.dwhy, "the sub-CPU closed the TX gate: FD 31 status %02x, %d bytes", st, k);
        /* its PA limits are the same as ours (thermistor 7..982, level 3 at 598, supply): said as those */
        *reason = st == 0xE3 && (r == 6u || r == 7u) ? O705_TXR_THML : st == 0xE3 && r == 8u ? O705_TXR_VD : O705_TXR_SUBCPU;
        X.hold = 0; return -1;
    }
    if (!(d[0] & 1u)) {                     /* (as main/diag/m_tx.c hold_alive: SCTXS is high here, so its gate must be open) */
        snprintf_(X.dwhy, sizeof X.dwhy, "the sub-CPU holds TXS low although SCTXS is high (FD 31 gate bits %02x)", d[0]);
        *reason = O705_TXR_SUBCPU; return -1;
    }
    take((unsigned)d[2] << 8 | d[3], (unsigned)d[4] << 8 | d[5], (unsigned)d[6] << 8 | d[7]);
    return 1;
}
static void sub_clear(void)
{
    static const uint8_t pll0[] = { 0xFC, 0x0D, 0x00, 0xFE };
    uint8_t d[4], st;
    if (X.hold) { (void)sub_diag(SD_TX_OFF, 0, 0, d, sizeof d, &st, 60); X.hold = 0; }
    (void)sub_tx(F_ZERO, sizeof F_ZERO);
    (void)sub_tx(pll0, sizeof pll0);
    if (sub_wake() == SUB_OK) sub_backlight(tx_bl_level ? tx_bl_level : 1);
    X.sub0 = 0; X.txbit = 0;
    (void)hmi_rx_led(1);
}

/* ------------------------------------------------------------------ events */
static void state_ev(void)
{
    struct o705_tx_state s;
    if (X.hw != HW_KEYED) X.flags = (uint8_t)txflags(vfo_tx_hz()); /* v19: the tuned frequency's warning flags (while ON: those of the key-up); 0.9: the TX frequency */
    s.state = X.st; s.reason = X.reason; s.ban = (uint8_t)!X.enable; s.flags = X.flags;
    if (rt_event(O705_EV_TX_STATE, &s, sizeof s)) { X.sent_st = X.st; X.sent_reason = X.reason; X.sent_ban = s.ban; X.sent_flags = s.flags; X.dirty = 0; }
}
/* v22: MICBS (IC111 DA4 = the microphone's supply contact, SM p81; NOT the MIC bias, NOT the PTT detector) held at 255 whenever the
 * radio can transmit in a voice mode - TX enabled, the receiver running in USB / LSB / AM / FM, not armed for TUNE - so no supply step
 * reaches the codec at the key (radio v21: E5D 0.999 after a 50 ms blank on a silent console key). micbs_poll (main loop) decides; in
 * receive the write is a short loan of the RF / PA bus, channel 4 of IC111 only (POCV / DRIV / ICCV stay 0), then the receive selection
 * sent again (rfp_resume). While the transmitter holds the bus (key-up .. give-back) only the flag counts: key_up and give_back write
 * channel 4 from it (a CW / TUNE key-up clears it: MICBS 0 as stock). Receiver stopped: the RF path is down (RESL low resets IC111). */
static int voice_mode(uint8_t m)            /* the codes key_up() treats as voice (X.voice): USB, LSB, AM, FM-N, FM */
{ int c = m == TXMODE_TUNE ? -1 : mode_code(m, 0); return c == 0x00 || c == 0x01 || c == 0x0A || c == 0x0B || c == 0x0C; }
static void micbs_rx(int on)
{
    on = on != 0;
    if (on == X.micbs_rx || X.hw != HW_IDLE) return;
    X.micbs_rx = (uint8_t)on;
    if (on) X.t_micbs = tick_ms;            /* v23: a key-up within 300 ms of this waits for the supply step to settle (key_up) */
    if (rx_running()) {
        rfp_lend();
        mic_blank();                        /* (the supply step may reach the MIC conductor: the PTT line is not judged for 150 ms) */
        if (rfb_reopen() == RFB_OK) {
            /* v24: IC111 (BH2226) gets its set-up words (address 9 = 0, 12 = 255, 15 = 255, as stock once after power-up and as key_up
             * at every key) BEFORE the channel word: the receive path never selects IC111 (DMSTB held high), so after power-up / RESL the
             * chip had no set-up until the first key-up wrote it - MICBS really came on only then (radio v22 / v23: the FIRST key after
             * power-up / TX enable showed a 0.96 FS key-up transient and a 112 ms adaptive blank, later keys 0.002..0.011 FS / 20 ms) */
            if (on) { dac_word(DM, 9, 0); dac_word(DM, 12, 0xFF); dac_word(DM, 15, 0xFF); X.micbs_setups++; }
            dac_word(DM, CH_MICBS, on ? 255u : 0u); rfb_close(); X.micbs_writes++;
        }
        (void)rfp_resume();
    }
    X.dac[DM][CH_MICBS] = (uint8_t)(on ? 255u : 0u);
    log_printf("tx: MICBS %s in receive (%s)", on ? "255" : "0", on ? "voice mode, TX enabled" : "TX off / not voice / TUNE");
}
/* 20261228 (radio: every key - CW, voice, TUNE - rose over ~1.2 s to full power; zero span 14.2 MHz 100 %: 0.08 W at +0.12 s, 9.6 W at +1.2 s,
 * slower with `tx att 6` / 12; ALC 1023 at the key): POCV (IC111 DA1) is held in receive. SM p.86: the APC gain bus (C1008 2.2 uF, IC1001
 * -> Q1001 -> ALCV) is pre-charged through R1007 / D1004 / D1001 to ~1.5 V and pulled up only by R1009 4.7 M (+ R1051 1 M with NASBS);
 * the loops can only pull it down: IC1051 pin 7 (FORP vs POCV through R1066) via D1052 / R1061 1.8 k, its AM half (POCV via R1059)
 * via D1051 / R1052 680 R, REFP via D1053, IDP via D1056. With POCV 0 in receive both IC1051 halves sat low and held the bus down;
 * after the key it climbed through 4.7 M (tau ~10 s) until the APC clamped it. Stock writes POCV at the band set-up already in
 * receive (main/diag/M_TX.md 2.2) and leaves it at the un-key (2.4: only DRIV / FIDV / DIDV go to 0): the bus rests high and the APC
 * pulls it down to the target within ms of the key (R1061 1.8 k x C1008 ~4 ms). Receive POCV = the 100 % value of the TX frequency's
 * band row (the key writes its own value first); written on a row change only (the RF / PA bus is lent, as micbs_rx); the receiver
 * stopped = the RF path down (RESL resets IC111): written again after the restart.
 * 20261229 (radio 20261229v01: POCV 204 held, still ~1.2 s): ICCV (IC111 DA3) is held as well. IC1052 pin 7 (IDP vs ICCV, R1077 270 k)
 * pulls the bus down via D1056 / R1076 470 R when ICCV < IDP: ICCV 0 in receive held it at ~0.6 V. Stock writes ICCV at the band set-up
 * too (M_TX.md 2.2). Radio 20261229v03 (Siglent, zero span): TUNE 1 / 10 / 100 % full power in 8 - 12 ms, overshoot <= 3 %; CW 100 %
 * 14.2 / 144.2 MHz +5 % for ~4 ms; AM 120 ms (the IF-DSP AM ramp); 50 / 432 MHz 12 ms; 630 m within 0.12 s. */
static unsigned pocv_rx_want(unsigned *iccv) { struct vals v; C = cal_get(); values(vfo_tx_hz(), 100u, 0xFFFFu, 0u, 0, &v); *iccv = v.iccv; return v.pocv; }   /* (vd 0xFFFF: no supply limit, as before the first key) */
static void pocv_poll(void)
{
    static uint32_t t_last;
    unsigned want, iccv; int row;
    if (!rx_running()) { X.pocv_rx = X.iccv_rx = 0; X.pocv_row = 0xFFu; return; }
    if (X.hw != HW_IDLE) return;
    row = band_of(vfo_tx_hz());
    if (row == X.pocv_row || tick_ms - t_last < 200u) return;
    t_last = tick_ms;
    want = pocv_rx_want(&iccv);
    rfp_lend();
    if (rfb_reopen() == RFB_OK) {
        dac_word(DM, 9, 0); dac_word(DM, 12, 0xFF); dac_word(DM, 15, 0xFF);   /* IC111's set-up words first (the receive path never selects it: micbs_rx v24) */
        dac_word(DM, CH_POCV, want); dac_word(DM, CH_ICCV, iccv); rfb_close();   /* 20261229: ICCV too (IC1052 pin 7 pulled the bus down via D1056 with ICCV 0) */
        X.pocv_rx = (uint8_t)want; X.pocv_row = (uint8_t)row; X.dac[DM][CH_POCV] = (uint8_t)want; X.iccv_rx = (uint8_t)iccv; X.dac[DM][CH_ICCV] = (uint8_t)iccv;
    }
    (void)rfp_resume();
}
static void micbs_poll(void)
{
    static uint32_t t_last;
    int want = X.enable && rx_running() && voice_mode(X.rx_mode) && !(X.st && X.mode == TXMODE_TUNE);
    if (X.hw != HW_IDLE || want == X.micbs_rx || (tick_ms - t_last < 200u && !X.micbs_kick)) return;   /* (at most every 200 ms: no flapping on mode steps; v23: at once after TX enable) */
    X.micbs_kick = 0;
    t_last = tick_ms;
    micbs_rx(want);
}
static void set_st(int st, int reason, const char *why)
{
    X.st = (uint8_t)st; X.reason = (uint8_t)reason; X.dirty = 1;
    tx_dbg_state = (uint8_t)st;
    if (st == 0) { cw_tx(0); X.arm_dead = 0; }
    if (why && why[0]) log_printf("tx: %s: %s", st == 2 ? "ON" : st == 1 ? "ARMED" : "OFF", why);
}

/* ------------------------------------------------------------------ give back (un-key and receive) */
static int gb_announce, gb_reason; static const char *gb_why;   /* v25: unkey()'s new state, announced by give_back once the RF is off */
static void announce_off(void)
{
    if (!gb_announce) return;
    gb_announce = 0;
    if (gb_reason) { snprintf_(X.why, sizeof X.why, "%s", gb_why ? gb_why : "interlock"); X.drops++; set_st(0, gb_reason, X.why); }
    else set_st(1, 0, "un-keyed");
    if (X.dirty) state_ev();
}
static void give_back(int fast)
{
    int i = X.band, htx = (BT(i, 9) & 0x08u) != 0;
    uint8_t rf[5], prx = frames(i, 0, rf), ptx = frames(i, 1, rf), f[13];
    uint32_t t; struct vals v;
    int keyed = X.hw == HW_KEYED || X.hw == HW_DROPPED;
    X.cw_irq = 0;                           /* v21: the interrupt sends no CW key word from here on */
    X.bt_keyed = 0;                         /* 20261216v05 */
    if (X.scope_tx && !fast) { X.scope_tx = 0; (void)rx_scope_tx(0); }   /* v22: the transmit monitor off before the un-key words (after an interlock: below) */
    X.unkeying = 1;                         /* (keyok stays until the un-key word 00800902 is out) */
    txa_key(0);                             /* 20261218: the CPU's transmit stream stops first (DCR_PLAY silent: the ramp falls on silence) */
    mic_blank();                            /* v15: MICBS / supplies switch back: the mic PTT line is not judged meanwhile */
    if (keyed) {
        if (X.cwdown && !fast) { if (put(X.w_tx3)) log_printf("tx: key-up word %08x NOT taken", X.w_tx3); }   /* v12: the CW key up first */
        X.cwdown = 0;
        /* v23 (radio v22: a "peak" at the un-key of `tx key <s> tone`): the RF ramp down FIRST (word 00 bit 4 off: IF-DSP 25A falls
         * S-shaped over 8 ms in a voice mode), its end awaited (10 ms; 3.5 ms as before in CW / data), THEN the test tone off and the T/R
         * switch. v16..v22 switched the source tone -> microphone at full RF (a step of the modulation) and cut the 3.5 ms linear ramp. */
        if (!fast) { if (put(X.w_tx2)) log_printf("tx: un-key word %08x NOT taken", X.w_tx2); pause_us(X.voice ? 10000u : 3500u); }
        if (X.tone && !fast) { if (put(W7E_SRC)) log_printf("tx: tone-off word %08x NOT taken", W7E_SRC); }   /* v16: the test tone off (v23: after the ramp) */
        if (txa_src && !fast) { if (put(W7E_SRC)) log_printf("tx: stream-off word %08x NOT taken", W7E_SRC); txa_src = 0; }   /* 20261218 */
        rx_pins(1);
        REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;
        if (fast && put(X.w_tx2)) log_printf("tx: un-key word %08x NOT taken", X.w_tx2);
        if (X.tone && fast) (void)put(W7E_SRC);                    /* v16: after an interlock: the source back to the microphone too */
        X.tone = 0;
        X.keyok = 0;
        X.hw = HW_SETUP;
        pause_us(300);
        if (rfb_reopen() == RFB_OK) {
            frames(i, 0, rf); rf_frame(rf);
            pause_us(800); t = ms_now();
            if (htx) pa_frame(prx, PA1_HTX_R, 0); else if (ptx != prx) pa_frame(prx, 0, 0);
            values(X.hz, X.pct, X.vd_f, 0, 0, &v);
            dac_set(DP, CH_VUT1V, v.vut1); dac_set(DP, CH_VUT2V, v.vut2);
            pause_us(3000);
            dac_set(DM, CH_DRIV, 0); dac_set(DP, CH_FIDV, 0); dac_set(DP, CH_DIDV, 0);
            if (htx) { while (ms_now() - t < 12u) pause_us(500); pa_frame(prx, 0, 0); }
        }
        if (put(X.w_rx)) log_printf("tx: receive word %08x NOT taken", X.w_rx);
        if (X.scope_tx) { X.scope_tx = 0; (void)rx_scope_tx(0); }     /* v22: (an interlock un-key: the transmit monitor off only now) */
        X.txbit = 0; f_freq(f, X.hz, 0); sub_tx(f, sizeof f);       /* (v14: the TX bit off: the panel asks for its keys as usual again) */
    }
    if (X.tone) { (void)put(W7E_SRC); X.tone = 0; }                 /* v17: a key-up that failed after `tx key <s> tone` set the tone source */
    if (txa_src) { (void)put(W7E_SRC); txa_src = 0; }               /* 20261218: (an interlock / a failed key-up) the source back to the microphone */
    X.tone_arm = 0;
    X.keyok = 0;
    REG32(GPIO_PSR(4)) = (uint32_t)B_SCTXS << 16;
    if (rfb_reopen() == RFB_OK) { for (int ch = 1; ch <= 8; ch++) { dac_word(DM, (unsigned)ch, ch == CH_MICBS && X.micbs_rx ? 255u : ch == CH_POCV ? X.pocv_rx : ch == CH_ICCV ? X.iccv_rx : 0u); dac_word(DP, (unsigned)ch, 0); } rfb_close(); }   /* (20261228: POCV back to the receive value, never 0: pocv_poll) */   /* v22: MICBS held (TX enabled, voice mode) */
    memset(X.dac, 0, sizeof X.dac); if (X.micbs_rx) X.dac[DM][CH_MICBS] = 255; X.dac[DM][CH_POCV] = X.pocv_rx; X.dac[DM][CH_ICCV] = X.iccv_rx;
    tras_set(0);                            /* 20261218v29: the SEND jack open only now: the drive at 0, SCTXS low, the T/R switch back */
    announce_off();                        /* v25: SCTXS low, PA / D/A back: the state now - the receiver's retune + lock wait below take ~300 ms */
    rfp_resume();                           /* receive frames, PA byte 0, tuned-filter D/A of the path (rfpath.c) */
    if (X.sub0) sub_clear();
    /* the receiver's block back (it did not change: receive commands wait while transmitting), word 01 with the hold first */
    { struct mif_meter mm = ifd.m; ifd_open(rx_allowed, rx_refused); ifd.m = mm; }
    X.unkeying = 0;
    if (ifd_alive()) {
        uint32_t rh = rx_tuned_hz();                                /* 0.9: the receiver's own frequency (RIT / split: not the TX one) */
        uint8_t a[5], d[12], st = 0xFF;
        int na = rx_sub_tune_args(rh, a);                          /* 20261219v13: with the IF plan (sub 2.12), as the receiver tunes */
        (void)put(X.saved[1] | 1u);
        for (int k = 0; k < IFD_NWORDS; k++) if (k != 1 && ifd.w[k] != X.saved[k]) (void)put(X.saved[k]);
        (void)sub_diag(SD_TUNE, a, na, d, sizeof d, &st, 100);   /* v25: 300 -> 100 ms (its answer is not used; in the emulator it never came
                                                    * and the TX key showed "off" 0.5 s after the touch; replies are matched by command, a late one is skipped) */
        ifd_lock_reset(); (void)ifd_lock_wait(rh);   /* (20261219: the transmitter's lock waits - here and at key-up - stay blocking: only around a transmission, never per tune; no RF before lock) */
        (void)put(X.saved[1]);
        if (X.have_scope) { struct o705_stream_open o = { O705_STREAM_SCOPE, O705_RING_SCOPE, O705_SCOPE_FMT_240, 0, X.scope_rate }; rx_scope_open(&o); }
    }
    { uint16_t pibc = REG16(GPIO_PIBC(0)); (void)pibc; }
    rx_after_tx();                          /* v05: the receiver's meter / squelch / PAVG wait out its settle window (rx.c RX_SETTLE_MS) */
    X.hw = HW_IDLE;
}

/* ------------------------------------------------------------------ key-up */
static int ready(char *why, int cap)        /* the checks before arming and before every key; an O705_TXR_* (0 = ok) */
{
    int caps;
    if (!X.enable) { snprintf_(why, cap, "TX not enabled (MENU > Transmit > TX enable)"); return O705_TXR_BAN; }
    if (o705_tx_freq_class_r(vfo_tx_hz(), S.air, tx_reg) == O705_TXC_NONE) {   /* 20261218v29 (owner): every source (ARM and every key-up) */
        uint32_t f = vfo_tx_hz();
        if (o705_air_of(f)) snprintf_(why, cap, "TX blocked: aviation band 108-137 MHz - MENU > Receiver > Airband TX to unlock");
        else if (o705_notxf_if_of(f)) snprintf_(why, cap, "TX blocked: no TX filter for %u.%03u MHz (37-50 MHz: the drive filters notch the 38.85 MHz IF, SM p.91; 0 W measured at 40 / 45 MHz)", f / 1000000u, f / 1000u % 1000u);   /* 20261221 */
        else if (o705_notxf_of(f)) snprintf_(why, cap, "TX blocked: no TX filter for %u.%03u MHz (the radio transmits 0.03-37, 50-200 and 390-470 MHz)", f / 1000000u, f / 1000u % 1000u);   /* 20261219 (owner) */
        else snprintf_(why, cap, "TX blocked: %u Hz is outside the radio's range", f);
        return O705_TXR_BAND;
    }
    if (S.capblk) { snprintf_(why, cap, "TX blocked: transverter profile power limit 0"); return O705_TXR_BAND; }   /* 20261219: txcapx=block, every source */
    if (!rx_running() || !ifd_alive()) { snprintf_(why, cap, "the receiver is not running"); return O705_TXR_STATE; }
    { int pg = pmr_gate(vfo_tx_hz(), why, cap); if (pg) return pg; }          /* 20261218: PMR446 blocked unless txpmr=1 (pmr_gate above) */
    if (img_fpga_crc_seen != FPGA_T_CRC || img_dsp_crc_seen != DSP_T_CRC) { snprintf_(why, cap, "the running FPGA %08x / IF-DSP %08x is not the TX pair OWN22AT + 27M", img_fpga_crc_seen, img_dsp_crc_seen); return O705_TXR_DSP; }
    if (!hmi_sub_ok || sub_link_dead() || sub_fw_open != 1 || rx_sub_version() < SUB_OPEN_V2) {     /* 20261218v13: cached (rx.c) */ snprintf_(why, cap, "the sub-CPU is not the open firmware 2.00 or later"); return O705_TXR_SUBCPU; }
    caps = rx_caps_bits();
    if (caps >= 0 && !(caps & 2)) { snprintf_(why, cap, "the IF-DSP reports no transmit (7E 00 caps %04x)", (unsigned)caps); return O705_TXR_DSP; }
    return 0;
}
static int key_fail(int reason, const char *why)
{
    snprintf_(X.why, sizeof X.why, "%s", why);
    log_printf("tx: key-up FAILED (%s): SCTXS low, given back", why);
    give_back(1);
    idle_end();
    X.refused++;
    set_st(0, reason, 0);
    return reason;
}
static int key_up_a(void);
static int key_fin_a(void);
static int key_up(void) { int r; X.pct = cap_pct(X.pct); S.in_key = 1; r = key_up_a(); S.in_key = 0; return r; }   /* (20261219: txcapx at every key-up) */      /* 20261218v29: (the interrupt's TRAS guard keeps out) */
static int key_fin(void) { int r; S.in_key = 1; r = key_fin_a(); S.in_key = 0; return r; }
static int key_up_a(void)
{
    static const uint8_t pa_hold = 0;
    int i, hf, htx, r, caps; uint32_t t, w[8];
    uint8_t rf[5], ptx, f[13], pll[4] = { 0xFC, 0x0D, 0, 0xFE };
    struct vals v; char why[160];
    int tone_req = X.tone_req;                                     /* v17: one key-up only (`tx key <s> tone`) */
    X.tone_req = 0;
    (void)pa_hold;
    if ((r = ready(why, sizeof why))) { snprintf_(X.why, sizeof X.why, "%s", why); X.refused++; return r; }
    if (X.micbs_rx && tick_ms - X.t_micbs < 300u) {                /* v23: the first key right after TX enable (radio v22: a 112 ms blank) */
        uint32_t w0 = tick_ms - X.t_micbs;                        /* the MICBS step of the pre-arm settles first (300 ms after it went on) */
        while (tick_ms - X.t_micbs < 300u) pause_us(1000);
        log_printf("tx: key-up waited %u ms for the MICBS step to settle (MICBS on %u ms before the key)", 300u - w0, w0);
    }
    if (X.mode != TXMODE_TUNE && X.mode != X.rx_mode) {
        snprintf_(X.why, sizeof X.why, "armed for mode %u, the receiver is in mode %u: arm again", X.mode, X.rx_mode); X.refused++; return O705_TXR_STATE;
    }
    if (!S.key && S.dly) tras_set(1);                              /* 20261218v29: with a TX delay SEND closes first: the set-up below counts into the delay */
    X.cwdown = 0; X.dwhy[0] = 0; X.txbit = 0;
    X.mic_edges0 = mic_edges;                                     /* v15: raw mic PTT edges from here on (`tx status`, the OFF summary) */
    C = cal_get();
    X.hz = vfo_tx_hz(); i = band_of(X.hz); X.band = (uint8_t)i;  /* 0.9 (vfo.c): split = the other VFO, dTX = + the shift (= X.rx_hz in simplex) */
    if (P.fold && (X.hz > P.fold_hz + FOLD_HZ || X.hz + FOLD_HZ < P.fold_hz)) {   /* 20261221: a current fold ends when the frequency moved > 1 MHz */
        log_printf("tx: PA protection: the power fold to %u %% (Id at %u Hz) ended - %u Hz is more than 1 MHz away", P.fold, P.fold_hz, X.hz);
        P.fold = 0; P.fold_offs++;
    }
    hf = (BT(i, 9) & 0x10u) != 0; htx = (BT(i, 9) & 0x08u) != 0; (void)hf;
    X.vd_f = 0xFFFFu; X.vd_cut = (uint16_t)vd_thr(C[0x18E]);
    if (!ana_read(300)) return key_fail(O705_TXR_SUBCPU, "no analog report from the sub-CPU");
    if (X.thml < THML_LO || X.thml > THML_HI || X.level >= 3) return key_fail(O705_TXR_THML, "PA thermistor / temperature");
    if (X.vd_f <= X.vd_cut) return key_fail(O705_TXR_VD, "PA supply too low");
    /* the receiver's IF-DSP: scope off (DIAG08S), its block saved, the guard of this transmission */
    if (X.have_scope) rx_scope_close();
    memcpy(X.saved, ifd.w, sizeof X.saved);
    X.hw = HW_SETUP; X.keyok = 0;
    { struct mif_meter mm = ifd.m; ifd_open(guard, refused); ifd.m = mm; }     /* (the meter and its reply count stay: rx.c health watch) */
    caps = ifd_caps_query();
    if (caps < 0) return key_fail(O705_TXR_DSP, "the IF-DSP does not answer 7E 00: NOT keyed");
    if (!(caps & 2)) return key_fail(O705_TXR_DSP, "the IF-DSP reports no transmit (7E 00 bit 1 clear)");
    /* sub-CPU mode 0, PLL, frequency (TX bit clear) */
    X.btg_sent = 0xFFu;                     /* (20261216v07: set again below for a headset key) */
    X.sub0 = 1;
    if (sub_tx(F_A1, sizeof F_A1) != SUB_OK) return key_fail(O705_TXR_SUBCPU, "FB A1 A1 FE not taken");
    sub_backlight(tx_bl_level ? tx_bl_level : 1);
    pause_us(10000);
    for (int k = 0; k < 6; k++) if (sub_rx(rep, 3000, 0, 0, 0) == 0) break;
    pll[2] = X.hz < 25000000u ? 0x07 : 0x03;
    f_freq(f, X.hz, 0);
    if (sub_tx(pll, 4) != SUB_OK || sub_tx(f, sizeof f) != SUB_OK) return key_fail(O705_TXR_SUBCPU, "PLL / frequency frame not taken");
    if (X.mode == TXMODE_TUNE) {
        /* IF-DSP set-up: the stock adjust-mode carrier block (DIAG08S) */
        w[0] = X.hz < 25000000u ? 0x020001A6u : 0x020001A2u; w[1] = 0x13000000u | (X.hz / 100u); w[2] = 0x210DD20Au; w[3] = 0x22040413u;
        w[4] = 0x4221C222u; w[5] = 0x58000000u; w[6] = 0x01841650u; w[7] = W_RX;
        X.w_rx = W_RX; X.w_tx2 = W_TX2; X.w_tx3 = W_TX3; X.w58 = 0x58000000u; X.voice = 0; X.cw = 0; X.data = 0; X.usb_src = 0;
        for (int k = 0; k < 8; k++) if (put(w[k])) return key_fail(O705_TXR_DSP, "a set-up word was not taken by the IF-DSP link");
    } else {
        /* v12: a mode from receive (main/diag/m_txmod.c, `auto`): the receiver's own block stays; word 22 = the mode's code, word 01 with
         * the AF gate closed; the transmit words 00 / 58 from the receive word 00 (M_TXMOD.md 4) */
        uint32_t keep = X.saved[0] & W00_KEEP;
        X.code = (uint8_t)mode_code(X.mode, X.saved[6]);
        X.voice = (uint8_t)(X.code == 0x00 || X.code == 0x01 || X.code == 0x0A || X.code == 0x0B || X.code == 0x0C);
        X.cw = (uint8_t)(X.code == 0x02 || X.code == 0x03);
        X.data = (uint8_t)(X.mode >= O705_MODE_LSBD && X.mode <= O705_MODE_FMD);
        X.usb_src = (uint8_t)(X.voice && !txa_mix() && (X.data ? civ_cfg.moddata : civ_cfg.modvoice));
        X.w22 = 0x22000013u | (uint32_t)X.code << 16 | (uint32_t)X.code << 8;
        X.w01 = X.saved[1] & ~(0x801u | W01_BTAF);                /* (20261216v05: + bit 21, the receive AF into the headset; bit 22 tones stay) */
        if (X.bt_key && X.voice && !X.data && !X.usb_src) X.w01 &= ~W01_BTMUTE;
        X.w_rx = X.saved[0];
        X.w_tx2 = 0x00800000u | keep | (X.usb_src ? W00_MUTE_MIC : X.voice ? W00_MUTE_USB : (W00_MUTE_MIC | W00_MUTE_USB));
        if (X.bt_key && X.voice && !X.data && !X.usb_src) X.w_tx2 |= W00_BTMOD | W00_MUTE_MIC;
        if ((X.code == 0x0Bu || X.code == 0x0Cu) && txt_kind) X.w_tx2 |= txt_w00();   /* 20261218: CTCSS (bit 20) / DCS (bit 19) encoder with the FM key (txtone) */
        X.w_tx3 = X.w_tx2 | W00_MOD;
        if ((X.code == 0x0Bu || X.code == 0x0Cu) && txt_kind && put(txt_w61())) return key_fail(O705_TXR_DSP, "word 61 (CTCSS / DCS) was not taken by the IF-DSP link");
        if (X.voice && !X.usb_src) X.micg = micg_t[X.bt_key && !X.data ? 1 : 0][mic_grp_code(X.code)];
        X.w58 = 0x58000000u | (X.usb_src ? (uint32_t)X.usbmod << 16 : X.voice ? mic_byte(X.micg) | (txa_mix() ? 0x8000u : 0u) : 0u);
        if (X.voice && tone_req) {                           /* v17: `tx key <s> tone`: the test tone is the source from the start */
            X.tone_arm = 1;
            if (put(tone_req == 2 ? W7E_TWO : W7E_TONE)) { X.tone_arm = 0; return key_fail(O705_TXR_DSP, "word 7E 02 03 (test tone source) was not taken by the IF-DSP link"); }
            X.tone_arm = 0; X.tone = 1;
        } else if (X.voice && txa_is_open() && !txa_mix()) {                     /* 20261218 (API 0.9 + 20261218): the CPU's transmit stream is the source */
            uint32_t sw = txa_src_word(X.code == 0x0B || X.code == 0x0C);
            if (sw == 0xFFFFFFFFu) return key_fail(O705_TXR_STATE, "the FM-frequency transmit stream needs FM");
            txa_src = 1;
            if (put(sw)) return key_fail(O705_TXR_DSP, "word 7E 02 01 / 02 (the transmit stream source) was not taken by the IF-DSP link");
        } else if (X.voice && put(W7E_SRC)) return key_fail(O705_TXR_DSP, "word 7E 02 00 00 (transmit source) was not taken by the IF-DSP link");
        if (X.voice && put(k7e06())) return key_fail(O705_TXR_DSP, "word 7E 06 (SSB low pass / mic blank) was not taken by the IF-DSP link");   /* v20: 23U, before the mode words */
        X.relmute = 0; X.relmute_said = 0; X.relmute_n = 0; X.relmute_lat = 0; X.relmute_log = 0; X.relmute_irq = 0;              /* (the count is per over: `tx status`, the un-key log) */
        if (X.voice && put(k7e07())) return key_fail(O705_TXR_DSP, "word 7E 07 (mic noise gate) was not taken by the IF-DSP link");          /* v21: 23W */
        if (X.voice && put(k7e08())) return key_fail(O705_TXR_DSP, "word 7E 08 (TX equalizer) was not taken by the IF-DSP link");            /* v21: 23W */
        if (X.voice && put(k7e0e())) return key_fail(O705_TXR_DSP, "word 7E 0E (CESSB) was not taken by the IF-DSP link");                   /* 20261225 (issue 12): 27E */
        if (X.voice && X.bt_key && !X.data && !X.usb_src) {         /* headset mic gain */
            if (put(W7E_BTG | rx_bt_mic_db())) return key_fail(O705_TXR_DSP, "word 7E 0A (headset mic gain) was not taken by the IF-DSP link");
            X.btg_sent = (uint8_t)rx_bt_mic_db();
        }
        if (X.w22 != X.saved[6] && put(X.w22)) return key_fail(O705_TXR_DSP, "word 22 (the mode) was not taken by the IF-DSP link");
        if (X.w01 != X.saved[1] && put(X.w01)) return key_fail(O705_TXR_DSP, "word 01 (AF gate closed) was not taken by the IF-DSP link");
        if (X.hz != rx_tuned_hz()) {                                /* 0.9: split / dTX / RIT: the receiver's block is at the receive frequency -
                                                                     * word 13 (dial / 100 Hz) and word 02's range bit (below 25 MHz) of the TX
                                                                     * frequency, as the TUNE block above; give_back restores both (X.saved) */
            uint32_t w13 = 0x13000000u | (X.hz / 100u), w02 = (X.saved[2] & ~4u) | (X.hz < 25000000u ? 4u : 0u);
            if (w02 != X.saved[2] && put(w02)) return key_fail(O705_TXR_DSP, "word 02 (TX frequency range) was not taken by the IF-DSP link");
            if (w13 != X.saved[4] && put(w13)) return key_fail(O705_TXR_DSP, "word 13 (TX frequency) was not taken by the IF-DSP link");
        }
    }
    /* v25 (20261215v01): FPGA DAC level +12.04 dB (P_DAC_SH 21; 630 m drive = ICOM level, docs/STATUS.md 2026-12-15). 7E 05 00 LL keeps
     * every mode under the 12-bit DAC full scale: carrier / SSB PEP / tone / two-tone PEP 4.1 dB below it (LL 2), AM peaks 3.7 dB (LL 10) */
    att_last = (tx_am() ? TX_ATT_AM_DB : TX_ATT_ALL_DB) + (X.hz >= TX_ATT_HF_HZ ? TX_ATT_HF_DB : 0u) + att_dbg;   /* v03: + `tx att` */
    if (P.idle) att_last = 60u;                                    /* 20261221: `tx idle`: the transmit output 60 dB down as well */
    if (att_last > 60u) att_last = 60u;                            /* (the IF-DSP's LL range 0..60 dB) */
    if (put(W7E_ATT | att_last)) return key_fail(O705_TXR_DSP, "word 7E 05 (DAC headroom attenuation) was not taken by the IF-DSP link");
    /* RF / PA bus from receive: D/A set-up + zeros, receive values (main/diag/M_TX.md 14) */
    rfp_lend();
    if (rfb_reopen() != RFB_OK) return key_fail(O705_TXR_FAULT, "RF / PA bus not available");
    if (!X.voice) X.micbs_rx = 0;                                  /* v22: CW / TUNE: MICBS 0 as stock (micbs_poll sets it again in receive) */
    memset(X.dac, 0, sizeof X.dac); if (X.micbs_rx) X.dac[DM][CH_MICBS] = 255; X.dac[DM][CH_POCV] = X.pocv_rx; X.dac[DM][CH_ICCV] = X.iccv_rx;     /* v22: MICBS held (TX enabled, voice mode): never 0 between the overs; 20261228: the shadow = the receive POCV written below (a 0 target, `tx idle`, is then written) */
    for (int c = DM; c <= DP; c++) { dac_word(c, 9, 0); dac_word(c, 12, 0xFF); dac_word(c, 15, 0xFF); }
    for (int ch = 1; ch <= 8; ch++) { dac_word(DM, (unsigned)ch, ch == CH_MICBS && X.micbs_rx ? 255u : ch == CH_POCV ? X.pocv_rx : ch == CH_ICCV ? X.iccv_rx : 0u); dac_word(DP, (unsigned)ch, 0); }   /* (20261228: POCV not dropped to 0 at the key: pocv_poll) */
    rx_pins(1);
    values(X.hz, X.pct, X.vd_f, X.level >= 2 ? C[0x5E + 8 * tgrp(i) + 5] : 0u, 0, &v);
    dac_set(DM, CH_ICCV, v.iccv); dac_set(DP, CH_VUT1V, v.vut1); dac_set(DP, CH_VUT2V, v.vut2); dac_set(DP, CH_TRAPV, v.trapv);
    dac_set(DM, CH_POCV, v.pocv);
    (void)ptx; (void)rf; (void)htx; (void)t; (void)f;
    if (!S.key && S.dly && tras_on && tick_ms - S.t_up < S.dly) return KEY_PEND;   /* 20261218v29: the TX delay is not over: key_fin() from tx_poll */
    return key_fin_a();
}
static int key_fin_a(void)                  /* 20261218v29: (from key_up, or once the TX delay is over) the TX request, the T/R switch, the drive */
{
    int i = X.band, htx = (BT(i, 9) & 0x08u) != 0; uint32_t t;
    uint8_t rf[5], ptx, f[13];
    struct vals v;
    /* key-up (2.3) */
    if (!S.key) tras_set(1);                                       /* 20261218v29: SEND closed before the TX request, the T/R switch and the drive */
    f_freq(f, X.hz, 1);
    if (sub_tx(f, sizeof f) != SUB_OK) return key_fail(O705_TXR_SUBCPU, "TX request frames not taken");
    X.txbit = 1;                                                   /* v14: from here every frame writing byte 0B keeps bit 0 (panel.c) */
    if (sub_tx(F_LED, sizeof F_LED) != SUB_OK) return key_fail(O705_TXR_SUBCPU, "TX request frames not taken");
    rx_pins(0);
    pause_us(3500);
    adc_on();
    REG16(GPIO_PIBC(0)) = REG16(GPIO_PIBC(0)) | 0x0010u;          /* UNLK readable from the interrupt */
    if (X.hz >= 25000000u) {
        for (t = ms_now(); !pll_locked() && ms_now() - t < 300u; ) pause_us(500);
        if (!pll_locked()) return key_fail(O705_TXR_UNLOCK, "PLL not locked (UNLK low for 300 ms): not keyed");
    }
    for (int k = 0; k < 8; k++) if (sub_rx(rep, 3000, 0, 0, 0) == 0) break;     /* reports the frames above asked for (identity) read first */
    if (hold_enable()) return key_fail(O705_TXR_SUBCPU, X.why);
    ptx = frames(i, 1, rf);
    values(X.hz, X.pct, X.vd_f, X.level >= 2 ? C[0x5E + 8 * tgrp(i) + 5] : 0u, 1, &v);
    if (rf_frame(rf)) return key_fail(O705_TXR_FAULT, "RF / PA bus: transmit frame");
    pause_us(800);
    t = ms_now();
    if (htx) pa_frame(ptx, PA1_HTX_S, 0); else if (ptx != X.pa0) pa_frame(ptx, 0, 0);
    pause_us(400);
    dac_set(DP, CH_VUT1V, v.vut1); dac_set(DP, CH_VUT2V, v.vut2);
    dac_set(DM, CH_DRIV, v.driv); dac_set(DP, CH_FIDV, v.fidv); dac_set(DP, CH_DIDV, v.didv);
    mic_blank();                                                   /* v15: the mic PTT line is not judged while the switching settles */
    if (X.voice) dac_set(DM, CH_MICBS, 255);                      /* v12: IC261 (mic power regulator, CTRL via R268) on in a voice mode (SM p81; stock FUN_2011b538) */
    pause_us(600);
    rx_pins(0);
    /* state 2: the interlocks take over from here */
    X.n_refl = X.n_idl = X.unlk_low = 0; X.txerr = 0;
    P.n_idw = 0; P.idw_req = 0;                                    /* 20261221 */
    P.idle_sum = P.idle_n = 0; P.idle_min = 0xFFFFu; P.idle_max = 0; P.n_idle = 0;
    X.mic_held = 0; X.mic_short = 0; X.mon_dbg = 0;                /* (v17: X.tone kept: set above by `tx key <s> tone`) */
    X.pk300_ok = 0; X.pk300 = X.pk300_t = X.pklate = X.pklate_t = X.pklate_n = X.late_polls = X.late_vox = 0; X.mon_peak = X.mon_sp3b = X.mon_mean = X.mon_ms = 0; X.mon_hpm = X.mon_mms = X.mon_agg = X.mon_aggmin = 0; X.mon_pkb = X.mon_bwz = X.mon_rmin = 0; X.mon_gg = X.mon_genv = X.mon_eqw = X.mon_gw = 0; X.mon_blu = X.mon_blpk = 0; X.mon_psw = 0; X.mon_dbg2 = 0; X.mon_vox =X.mon_ramp = X.mon_comp = X.mon_comp_max = 0; X.mon_cl0 = 0; X.mon_cl0_n = X.mon_cl2_n = X.mon_vox_n = X.mon_polls = 0; X.mon_step = 0xFFu; X.mon_late = X.mon_odd = 0; X.mon_slkm = 0;
    X.timeout_ms = X.timeout_s * 1000u;
    if (X.mode == TXMODE_TUNE && X.timeout_ms > TUNE_MAX_MS) X.timeout_ms = TUNE_MAX_MS;   /* v04 (owner): the carrier at most 10 s, whatever keyed it (touch / console / API) */
    X.t_on = X.t_ana = X.t_dsp = X.t_fast = tick_ms;
    X.keyok = 1; X.drop = 0;
    X.hw = HW_KEYED;
    REG32(GPIO_PSR(4)) = ((uint32_t)B_SCTXS << 16) | B_SCTXS;
    if (put(X.w_tx2)) return key_fail(O705_TXR_DSP, "key word (state 2) not taken");
    if (X.mode != TXMODE_TUNE && X.w58 != X.saved[22] && put(X.w58)) return key_fail(O705_TXR_DSP, "word 58 (mic gain) not taken");   /* (stock: after state 2) */
    pause_us(4000);
    if (X.hw != HW_KEYED) return 0;                                /* (an interlock already acted) */
    if (put(X.w_tx3)) return key_fail(O705_TXR_DSP, "key word (state 3) not taken");
    if (txa_src || txa_mix()) txa_key(1);                                       /* 20261218: the stream from the CPU, from the modulation-on word */
    else txa_key_cap();                                            /* 20261225 (issue 7): the recorder takes DCX_REC while keyed (SSIF0, zeros on DCR_PLAY) */
    X.w00key = X.w_tx3; X.t_w00 = ms_now();
    if (htx) { while (ms_now() - t < 11u) pause_us(500); pa_frame(ptx, 0, 0); }
    rfb_close();
    X.keys++;
    X.flags = (uint8_t)txflags(X.hz); X.dirty = 1;                 /* v19: the warning, never a refusal (EV_TX_STATE flags with the ON state) */
    if (X.flags & O705_TXF_OUTBAND) { X.oob_keys++; X.oob_hz = X.hz; }
    if (X.flags) log_printf("tx: WARNING %u Hz: %s - transmitting (no block)", X.hz, txwarn(X.flags));
    if (pa_pct(X.hz, pmr_pct(X.hz, X.pct)) < pmr_pct(X.hz, X.pct)) {  /* 20261221: the PA protection holds the power below the setting */
        X.flags |= O705_TXF_PAPROT;
        log_printf("tx: PA protection: power %u %% -> %u %% at %u Hz (%s)", pmr_pct(X.hz, X.pct), pa_pct(X.hz, pmr_pct(X.hz, X.pct)), X.hz,
                   P.fold && P.fold < cap4m_pct(X.hz) ? "drain current fold" : "4 m cap 60..69.99 MHz: Id stays near the 50 MHz value");
    }
    if (!P.idle && !X.dac[DP][CH_FIDV] && !X.dac[DP][CH_DIDV]) {   /* 20261228 (issue 16): no PA gate bias = no RF; keyed anyway, said */
        X.flags |= O705_TXF_NOBIAS;
        log_printf("tx: NO RF %u Hz: no PA bias (FIDV / DIDV 0 / 0, cal group %d: ICOM's ROM default) - no RF output; see `tx cal`",
                   X.hz, BT(band_of(X.hz), 5));
    }
    if (row24(X.hz) && (bias4m_on() || drv4m_fix || bias_ovr[2].on || tbl4m_on()))   /* 20261220v68 / v80 / v82 */
        log_printf("tx: 4 m: bias %s (FIDV %u DIDV %u), Po / power curve / drive bytes of group %d%s, drive +%u (DRIV %u)",
                   bias_ovr[2].on ? "of `tx bias 2` (RAM)" : bias4m_on() ? "of group 1 (group 2's = ICOM's ROM default, never aligned)" : "of group 2",
                   X.dac[DP][CH_FIDV], X.dac[DP][CH_DIDV],
                   tbl4m_on() ? 1 : 2, tbl4m_on() ? " (group 2's = ICOM's ROM default, never aligned)" : "", drv4m_add(X.hz), X.dac[DM][CH_DRIV]);
    log_printf("tx: ON %u Hz band row %d %s power %u %% POCV %u DRIV %u ICCV %u%s, time-out %u s, words %08x / %08x / %08x", X.hz, i, X.mode == TXMODE_TUNE ? "TUNE" : X.cw ? "CW" : "voice",
               pa_pct(X.hz, pmr_pct(X.hz, X.pct)), X.dac[DM][CH_POCV], X.dac[DM][CH_DRIV], X.dac[DM][CH_ICCV],
               X.voice ? (X.tone ? " MICBS 255 + 7E020300 (TEST TONE)" : " MICBS 255 + 7E020000") : "", X.timeout_s, X.w_tx2, X.w_tx3, X.w58);
    return 0;
}
static void retune_power(void)
{
    struct vals v;
    values(X.hz, X.pct, X.vd_f, X.level >= 2 ? C[0x5E + 8 * tgrp(X.band) + 5] : 0u, 1, &v);
    if (rfb_reopen() != RFB_OK) return;
    dac_set(DM, CH_POCV, v.pocv); dac_set(DM, CH_DRIV, v.driv);
    rfb_close();
}
static void retune_bias(void)               /* 20261221: `tx bias` while keyed in that group: FIDV / DIDV at once */
{
    struct vals v;
    values(X.hz, X.pct, X.vd_f, X.level >= 2 ? C[0x5E + 8 * tgrp(X.band) + 5] : 0u, 1, &v);
    if (rfb_reopen() != RFB_OK) return;
    dac_set(DP, CH_FIDV, v.fidv); dac_set(DP, CH_DIDV, v.didv);
    rfb_close();
}
static unsigned idl_ma(unsigned idl) { return idl * 1000u / 780u; }
static uint32_t idle_last_ma, idle_last_hz; static uint8_t idle_last_f, idle_last_d, idle_last_ok;
static void idle_end(void)                  /* 20261221: `tx idle` over: the idling current in the log */
{
    struct vals v;
    if (!P.idle) return;
    values(X.hz, X.pct, X.vd_f, 0, 1, &v);                         /* (the give-back has zeroed IC131: the bias of the key from the formulas) */
    P.idle = 0;
    idle_last_hz = X.hz; idle_last_f = v.fidv; idle_last_d = v.didv; idle_last_ok = P.idle_n > 0;
    idle_last_ma = P.idle_n ? idl_ma(P.idle_sum / P.idle_n) : 0;
    if (P.idle_n) log_printf("tx: idle: Id %u mA mean (min %u max %u, %u samples) at %u Hz group %u, FIDV %u DIDV %u, no drive (DRIV 0 POCV 0, 7E 05 60 dB)",
                             idle_last_ma, idl_ma(P.idle_min), idl_ma(P.idle_max), P.idle_n, X.hz, BT(X.band, 5), idle_last_f, idle_last_d);
    else log_printf("tx: idle: no current samples (keyed < 300 ms)");
}
static void pa_fold(void)                   /* 20261221: the drain current guard tripped (Id >= 2.6 A for 200 ms) */
{
    unsigned set = pmr_pct(X.hz, X.pct), eff = pa_pct(X.hz, set), ma = idl_ma(P.idw_idl), nw;
    char b[120];
    if (eff <= FOLD_MIN) {
        snprintf_(b, sizeof b, "PA current %u mA >= 2600 mA for 200 ms at %u %% (the lowest fold): un-keyed", ma, eff);
        log_printf("tx: PA protection: %s", b);
        unkey(O705_TXR_ID, b);
        return;
    }
    nw = eff * 3u / 4u; if (nw < FOLD_MIN) nw = FOLD_MIN;
    P.fold = (uint8_t)nw; P.fold_hz = X.hz; P.folds++;
    retune_power();
    X.flags |= O705_TXF_PAPROT; X.dirty = 1;
    log_printf("tx: PA protection: Id %u mA >= 2600 mA for 200 ms at %u Hz - power %u %% -> %u %% (held until the TX frequency moves > 1 MHz)", ma, X.hz, eff, nw);
}
static void ka_service(void);
static void ka_pre(void);
static int cl_take(uint32_t v);
/* 20261216v01: sections of tx_poll in the main-loop profile (tx.h rt_prof_*; nested: the caller's participant comes back) */
static uint32_t sect_in(int p, uint8_t *prev) { *prev = rt_prof_cur; rt_prof_cur = (uint8_t)p; return tick_ms; }
static void sect_out(int p, uint32_t c0, uint8_t prev)
{
    uint32_t ms = tick_ms - c0;
    if (ms > rt_prof_ms[p]) rt_prof_ms[p] = ms;
    rt_prof_cur = prev;
}
static int dbg_val(uint32_t w, uint32_t *d)    /* v16: a debug word of our IF-DSP: the first reply word that is not a class-0 flags /
                                                 * class-2 meter / class-F identity word (1 = read) */
{
    uint32_t v;
    if (!ifd_dbg_raw(w, &v)) return 0;
    for (int k = 0, fr = 0; k < 4; k++) {
        if (k && !ifd_poll_raw(&v)) return 0;
        while (ifd_is_scope_hdr(v) && fr++ < 2) { tx_link_main++; ifd_reply(v); tx_link_main--; ka_pre(); if (!ifd_poll_raw(&v)) return 0; }   /* v25: keep-alive between frames (20261216v01: early; never between a header and its words) */   /* v22: a panorama frame announced under the word (transmit monitor): read it, poll again */
        if (((v >> 28) == 2u && !(v & 0x0F00FFFFu)) || (v && (v >> 28) == 0u && !(v & ~MON_FLAGS))) { (void)cl_take(v); continue; }   /* 20261216v01: (taken as the refresh takes them, no longer dropped) */
        if ((v >> 28) == 0xFu || ((v & 0xEFFFFFFFu) == 0u && v)) continue;   /* v25: a bare class-1 receive status 1000_0000 too */   /* (v18: class 2 = 2000_0000 | COMP << 16 only: a tiny float 2xxxxxxx is a value) */
        *d = v; return 1;
    }
    return 0;
}
/* v25 (20261215v01): the monitor's debug words, spread over main-loop passes. v22..v24 read all ~15 words (each may carry up to two
 * transmit-monitor panorama frames) in ONE pass: about 200 ms with the TX scope on, which delayed the FD 31 keep-alive to 213 ms
 * (the sub-CPU trips at 250 ms; "sub-CPU silent" was seen on the radio with v23) and a TX off from the screen to 0.5-0.7 s.
 * Now at most MON_PER_PASS words a pass, the keep-alive serviced before each one. */
#define MON_PER_PASS 1u
#define MON_NSTEP    21u
uint32_t tx_dbg_pass_max_ms;                /* v25: the longest mon_batch() pass since boot (tests / `tx status`) */
uint32_t tx_dbg_ka_gap_max_ms;              /* v25: the longest time between two FD 31 keep-alives while keyed, since boot (sub-CPU trips at 250 ms) */
static uint32_t ka_ms_acc;                  /* v25: ms spent in keep-alives since boot */
/* 20261216v01 (M3/M4 integration: fw-iq/tx_with_stream keep-alive gap 124 ms, monitor pass 80 ms): the keep-alive is now also taken
 * EARLY (KA_PRE_MS after the last one) in front of anything that may read a transmit-monitor panorama frame (~30 ms each in the
 * emulator, ~7 ms on the radio): drv's ifd_drain() inside every put / debug read / scope poll read up to 16 reply words = several
 * frames in a row without one (rt_prof: tx-refresh 64 ms, tx-monitor 95 ms in one call). drain_ka() reads what waits one reply at a
 * time with the keep-alive in front of each. Gap bound: KA_PRE_MS + one frame + one keep-alive. Main loop only (a sub-CPU exchange:
 * never from the interrupt, never inside a sub-CPU wait). */
#define KA_PRE_MS 20u
static uint8_t ka_busy;
static void ka_after(uint32_t ms)           /* the FD 31 keep-alive if ms have passed since the last one (ANA_MS = due) */
{
    if (X.hw != HW_KEYED || X.unkeying || ka_busy || tick_ms - X.t_ana < ms) return;
    if (tick_ms - X.t_ana > tx_dbg_ka_gap_max_ms) tx_dbg_ka_gap_max_ms = tick_ms - X.t_ana;
    ka_busy = 1;
    unsigned vd0 = X.vd_f, lv0 = X.level; uint32_t t0 = tick_ms; uint8_t pv; uint32_t c0 = sect_in(RT_P_KA, &pv);
    int why = O705_TXR_SUBCPU, got = hold_alive(&why);
    if (got > 0) { X.t_ana = tick_ms; if (X.vd_f != vd0 || X.level != lv0) retune_power(); }
    else if (got < 0) drop_irq(why);
    ka_ms_acc += tick_ms - t0;              /* (mon_batch() reports its own time without these) */
    sect_out(RT_P_KA, c0, pv);
    ka_busy = 0;
}
static void ka_service(void) { ka_after(ANA_MS); }     /* v25: keep-alive (FD 31) due: also between the monitor's debug reads */
static void ka_pre(void) { ka_after(KA_PRE_MS); }      /* 20261216v01: early, in front of a possible panorama frame */
static int cl_take(uint32_t v)              /* 20261216v01: a class-0 / class-2 status word of the keyed DSP (refresh answer loop, drain_ka):
                                             * 2 = class 2 (COMP meter), 1 = a class-0 FLAGS change, 0 = another class-0 word (the answer) */
{
    if ((v >> 28) == 2u) { X.mon_comp = (uint8_t)(v >> 16); if (X.mon_comp > X.mon_comp_max) X.mon_comp_max = X.mon_comp; X.mon_cl2_n++; return 2; }
    if (v >> 24 & 1u) X.txerr = 1;                       /* (every class-0 word as before: TXERR bit 24, the DSP answers) */
    X.t_dsp = tick_ms;
    if (v && !(v & ~MON_FLAGS)) {                        /* v15: a class-0 FLAGS change (comes before the answer): the monitor */
        uint8_t vox = (uint8_t)(v >> 5 & 1u);
        if (vox && !X.mon_vox) X.mon_vox_n++;
        X.mon_vox = vox; if (v & 0x8000u) X.mon_ramp = 1;
        X.mon_cl0 = v; X.mon_cl0_n++;
        return 1;
    }
    return 0;
}
static void drain_ka(void)                  /* 20261216v01: read what waits on the link, one reply (a frame = one) at a time, keep-alive between */
{
    uint32_t v;
    for (int i = 0; i < 16 && dl_hsk0(); i++) {
        ka_pre();
        if (!ifd_poll_raw(&v)) break;
        if ((v >> 28) == 0u || (v >> 28) == 2u) cl_take(v);      /* (class 0 / 2: TXERR, the DSP answers, the monitor's flags / COMP - as the refresh reads them) */
        else { tx_link_main++; ifd_reply(v); tx_link_main--; }
    }
    ka_pre();
}
void tx_ka_hook(void) { ka_service(); txa_pump(); if (!tx_link_main) relmute_do(0); }   /* v03: + the mic-release mute: the interrupt cannot send while a reply waits (HSK0) and the main loop may be in a long UI draw */
/* 20261216v01: the transmit monitor's panorama frames (TX scope on) come periodically and take ~30 ms each on the emulated link
 * (~7 ms on the radio). A debug read started just after one was read (the window) finds none announced under its word; one started
 * anywhere else may wait behind up to two (fw-tx/txscope: monitor pass 64..96 ms, the keep-alive gap with it). With the TX scope on,
 * the 200 ms refresh exchange and the monitor's words run in that window - or FR_WAIT_MS late without one, so neither stops when the
 * frames do - and the monitor may take up to MON_PER_WIN words in one window (each ~1 ms without a frame). Only while frames flow
 * (one read within FR_FLOW_MS); TX scope off or no frames coming: as before (every pass, MON_PER_PASS words). */
#define FR_WIN_MS   8u
#define FR_WAIT_MS  150u
#define FR_FLOW_MS  250u
#define MON_PER_WIN 4u
static uint32_t fr_seen, t_fr, t_monw, fr_key;
static int fr_flowing(void)
{
    uint32_t c = ifd_scope_count();
    if (fr_key != X.keys) { fr_key = X.keys; fr_seen = c; t_fr = tick_ms - FR_FLOW_MS; }   /* (a new key: the receiver's frames before it do not count) */
    if (c != fr_seen) { fr_seen = c; t_fr = tick_ms; }
    return X.scope_tx && tick_ms - t_fr < FR_FLOW_MS;
}
static int fr_window(void) { return !fr_flowing() || tick_ms - t_fr <= FR_WIN_MS; }
static void mon_batch(void)
{
    uint32_t t0 = tick_ms, k0 = ka_ms_acc, fr0 = ifd_scope_count();
    unsigned lim = fr_flowing() ? MON_PER_WIN : MON_PER_PASS;
    t_monw = tick_ms;
    for (unsigned n = 0; n < lim && X.mon_step < MON_NSTEP && X.hw == HW_KEYED && ifd_scope_count() == fr0; n++, X.mon_step++) {   /* (a frame read: the window is over) */
        uint32_t d;
        ka_service();
        if (X.hw != HW_KEYED) break;
        switch (X.mon_step) {
        case 0: if (dbg_val(0xE000001Cu, &d)) {
                    X.mon_peak = d; X.mon_dbg |= 1;
                    if (X.mon_late && !(d >> 31) && d > X.pk300 && d > X.pklate) { X.pklate = d; X.pklate_t = tick_ms - X.t_on; X.pklate_n++; }   /* (floats >= 0: bits order = value order) */
                } break;
        case 1: if (dbg_val(0xE000001Eu, &d)) { X.mon_sp3b = d; X.mon_dbg |= 2; } break;
        case 2: if (dbg_val(0xE0000056u, &d)) { X.mon_mean = d; X.mon_dbg |= 4; } break;        /* v18: 23Q mic mean / mean square */
        case 3: if (dbg_val(0xE0000057u, &d) && !(d >> 31)) { X.mon_ms = d; X.mon_dbg |= 8; } break;
        case 4: if (dbg_val(0xE000005Cu, &d) && !(d >> 31)) { X.mon_aggmin = d; X.mon_dbg |= 128; } break;   /* v19: 23S limiter: lowest gain since the key */
        case 5: if (dbg_val(0xE000005Au, &d) && !(d >> 31)) { X.mon_mms = d; X.mon_dbg |= 32; } break;       /* the modulator input mean square */
        case 6: if (dbg_val(0xE000005Du, &d) && !(d >> 31)) { X.mon_pkb = d; X.mon_dbg2 |= 1; } break;      /* v20: 23U mic peak after the blank */
        case 7: if (dbg_val(0xE000005Fu, &d) && !(d >> 31)) { X.mon_rmin = d; X.mon_dbg2 |= 4; } break;     /* the lowest after-modulator ALC bound */
        case 8: if (dbg_val(0xE0000060u, &d) && !(d >> 31)) { X.mon_gg = d; X.mon_dbg2 |= 8; } break;       /* v21: 23W gate gain now */
        case 9: if (dbg_val(0xE0000061u, &d) && !(d >> 31)) { X.mon_genv = d; X.mon_dbg2 |= 16; } break;    /* v22: its detector */
        /* v25: every word in every batch (v21..v24 split them over odd / even polls; spread over passes a batch already takes ~10 passes) */
        case 10: if (dbg_val(0xE000005Bu, &d) && !(d >> 31)) { X.mon_agg = d; X.mon_dbg |= 64; } break;          /* gain now */
        case 11: if (dbg_val(0xE0000059u, &d)) { X.mon_hpm = d; X.mon_dbg |= 16; } break;                          /* DC-block mean */
        case 12: if (dbg_val(0xE000005Eu, &d)) { X.mon_bwz = d; X.mon_dbg2 |= 2; } break;                          /* v20: blank frames << 16 | low-pass edge */
        case 13: if (dbg_val(0xE0000064u, &d)) { X.mon_blu = d; X.mon_dbg2 |= 128; } break;                        /* v22: 23Y blank used */
        case 14: if (dbg_val(0xE0000062u, &d)) { X.mon_eqw = d; X.mon_dbg2 |= 32; } break;                         /* RX << 16 | TX EQ word */
        case 15: if (dbg_val(0xE0000063u, &d)) { X.mon_gw = d; X.mon_dbg2 |= 64; } break;                          /* 7E 07 in effect */
        case 16: if (dbg_val(0xE0000065u, &d) && !(d >> 31)) { X.mon_blpk = d; X.mon_dbg2 |= 256; } break;        /* v22: key-up transient */
        case 17: if (dbg_val(0xE0000067u, &d)) { X.mon_gap = d; X.mon_dbg2 |= 512; } break;                        /* v23: 25A slack watch */
        /* v25: SPCTL2 at the enable (E13) and 1 ms later (E14), once a key, in ANY batch (v24 read E14 only on even polls, behind the
         * mic words; on the radio it was never filled: "when: unknown") - E67 bit 31 is SPCTL2 DERR_A (sticky) seen after 1 ms */
        case 18: if (!(X.mon_dbg2 & 1024) && dbg_val(0xE0000014u, &d)) { X.mon_sp1ms = d; X.mon_dbg2 |= 1024; } break;
        case 19: if (!(X.mon_dbg2 & 2048) && dbg_val(0xE0000013u, &d)) { X.mon_sp0 = d; X.mon_dbg2 |= 2048; } break;
        case 20: if (dbg_val(0xE0000068u, &d)) { X.mon_psw = d; X.mon_dbg2 |= 4096; } break;                       /* v03: 25D PTT-step mute: count this key, peak */
        }
    }
    if (X.mon_step >= MON_NSTEP) X.mon_step = 0xFFu;
    { uint32_t own = tick_ms - t0 - (ka_ms_acc - k0); if (own > tx_dbg_pass_max_ms) tx_dbg_pass_max_ms = own; }   /* (without the keep-alives in it) */
}
static unsigned f_milli(uint32_t b)          /* float bits (>= 0) x 1000, integer only */
{
    int e = (int)(b >> 23 & 0xFFu) - 127; uint64_t m = (uint64_t)((b & 0x7FFFFFu) | 0x800000u) * 1000u;
    if (b >> 31 || !(b & 0x7FFFFFFFu) || e < -24) return 0;
    if (e > 8) return 999999u;
    return (unsigned)(e >= 23 ? m << (e - 23) : m >> (23 - e));
}
extern int rx_pavg_db100(uint32_t f);       /* rx.c: 10 log10 of a positive float, hundredths of a dB */
static uint32_t f_scale(uint32_t b, uint32_t k)   /* |float bits| x k (|value| <= 1 expected), integer only, saturated */
{
    int e = (int)(b >> 23 & 0xFFu) - 127; uint64_t m = (uint64_t)((b & 0x7FFFFFu) | 0x800000u) * k, r;
    if (!(b & 0x7FFFFFFFu) || e < -40) return 0;
    if (e > 8) return 0xFFFFFFFFu;
    r = e >= 23 ? m << (e - 23) : m >> (23 - e);
    return r > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)r;
}
static uint32_t isqrt32(uint32_t x) { uint32_t r = 0, b = 1u << 30; while (b > x) b >>= 2; while (b) { if (x >= r + b) { x -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; } return r; }
static int mon_level(char *o, int cap)      /* v18: 23Q IN_MIC mean and RMS (from the mean square) with dBFS (RMS re 1.0 = full scale) */
{
    uint32_t mu = f_scale(X.mon_mean, 100000u), q = f_scale(X.mon_ms, 100000000u), r4 = isqrt32(q);   /* mean x 1e5, RMS x 1e4 */
    if (q - r4 * r4 > r4) r4++;                                    /* (rounded) */
    int db = X.mon_ms ? rx_pavg_db100(X.mon_ms) : -0x7FFFFFFF;
    char m[24], d[24];
    if (X.mon_dbg & 4) snprintf_(m, sizeof m, "%s%u.%05u", X.mon_mean >> 31 ? "-" : "", mu / 100000u, mu % 100000u); else snprintf_(m, sizeof m, "none");
    if (!(X.mon_dbg & 8)) snprintf_(d, sizeof d, "none");
    else if (db == -0x7FFFFFFF) snprintf_(d, sizeof d, "-inf dBFS");
    else snprintf_(d, sizeof d, "%s%d.%02d dBFS", db < 0 ? "-" : "", (db < 0 ? -db : db) / 100, (db < 0 ? -db : db) % 100);
    return snprintf_(o, cap, "mic mean %s (E56), RMS %u.%04u = %s (E57, ~0.5 s)", m, r4 / 10000u, r4 % 10000u, d);
}
static int db100_txt(char *o, int cap, int db)  /* hundredths of a dB -> "-12.34" */
{ return snprintf_(o, cap, "%s%d.%02d", db < 0 ? "-" : "", (db < 0 ? -db : db) / 100, (db < 0 ? -db : db) % 100); }
static int mon_lim(char *o, int cap)        /* v19: 23S limiter / DC block words E5B / E5C / E5A / E59 (one line, < 200) */
{
    char g[16], gm[16], ms[16], hm[24];
    if (!(X.mon_dbg & 64)) snprintf_(g, sizeof g, "none"); else if (!(X.mon_agg & 0x7F800000u)) snprintf_(g, sizeof g, "-inf"); else db100_txt(g, sizeof g, 2 * rx_pavg_db100(X.mon_agg));
    if (!(X.mon_dbg & 128)) snprintf_(gm, sizeof gm, "none"); else if (!(X.mon_aggmin & 0x7F800000u)) snprintf_(gm, sizeof gm, "-inf"); else db100_txt(gm, sizeof gm, 2 * rx_pavg_db100(X.mon_aggmin));
    if (!(X.mon_dbg & 32)) snprintf_(ms, sizeof ms, "none"); else if (!(X.mon_mms & 0x7F800000u)) snprintf_(ms, sizeof ms, "-inf"); else db100_txt(ms, sizeof ms, rx_pavg_db100(X.mon_mms));
    if (!(X.mon_dbg & 16)) snprintf_(hm, sizeof hm, "none");
    else { uint32_t mu = f_scale(X.mon_hpm, 100000u); snprintf_(hm, sizeof hm, "%s%u.%05u", X.mon_hpm >> 31 ? "-" : "", mu / 100000u, mu % 100000u); }
    return snprintf_(o, cap, "limiter: gain %s dB (E5B), max reduction %s dB (E5C); mod. input RMS %s dBFS (E5A); mean after DC block %s (E59)", g, gm, ms, hm);
}
static int mon_bw(char *o, int cap)         /* v20: 23U words E5D / E5E / E5F (one line, < 200) */
{
    char p[24], r[16], f[40];
    if (!(X.mon_dbg2 & 1)) snprintf_(p, sizeof p, "none"); else snprintf_(p, sizeof p, "%u.%03u", f_milli(X.mon_pkb) / 1000u, f_milli(X.mon_pkb) % 1000u);
    if (!(X.mon_dbg2 & 4)) snprintf_(r, sizeof r, "none"); else if (!(X.mon_rmin & 0x7F800000u)) snprintf_(r, sizeof r, "-inf"); else db100_txt(r, sizeof r, 2 * rx_pavg_db100(X.mon_rmin));
    if (!(X.mon_dbg2 & 2)) snprintf_(f, sizeof f, "none");
    else if (!(X.mon_bwz & 0xFFFFu)) snprintf_(f, sizeof f, "off, blank %u ms", (X.mon_bwz >> 16) / 48u);
    else snprintf_(f, sizeof f, "100-%u Hz, blank %u ms", X.mon_bwz & 0xFFFFu, (X.mon_bwz >> 16) / 48u);
    return snprintf_(o, cap, "codec peak after the blank %s (E5D); SSB TX filter %s (E5E); ALC ceiling min %s dB (E5F, 0 = never acted)", p, f, r);
}
static int mon_blank(char *o, int cap)      /* v22: 23Y words E64 / E65, MICBS, the transmit monitor (one line, < 200) */
{
    char u[48], k[24];
    uint32_t n = X.mon_blu & 0x3FFFFFFFu;
    if (!(X.mon_dbg2 & 128)) snprintf_(u, sizeof u, "none");
    else if (!n) snprintf_(u, sizeof u, "still blanking");
    else snprintf_(u, sizeof u, "%u.%u ms %s%s", n / 48u, n % 48u * 10u / 48u, X.mon_blu >> 30 & 1u ? "adaptive" : "fixed", X.mon_blu >> 31 ? ", ended by the 250 ms max" : "");
    if (!(X.mon_dbg2 & 256)) snprintf_(k, sizeof k, "none"); else snprintf_(k, sizeof k, "%u.%03u", f_milli(X.mon_blpk) / 1000u, f_milli(X.mon_blpk) % 1000u);
    { static const char *const sm[3] = { "on", "OFF", "nodraw (read, dropped)" };
      char g[80];
      if (!(X.mon_dbg2 & 512)) snprintf_(g, sizeof g, "none");
      else snprintf_(g, sizeof g, "%u cycles%s", X.mon_gap & 0x7FFFFFFFu, !(X.mon_gap >> 31) ? ""     /* v25: E13/E14 read in every batch */
                     : (X.mon_dbg2 & 2048) && (X.mon_sp0 >> 29 & 1u) ? ", underflow at the SPORT enable (sticky DERR_A from the key start, RF at 0: benign)"
                     : (X.mon_dbg2 & 1024) && (X.mon_sp1ms >> 29 & 1u) ? ", underflow in the first 1 ms (RF at 0: benign)"
                     : (X.mon_dbg2 & 1024) ? ", UNDERFLOW after the first 1 ms (REAL)" : ", UNDERFLOW (E13/E14 not answered)");
      return snprintf_(o, cap, "blank used %s (E64; tx blank %s%u ms), key-up transient %s FS (E65); MICBS %s; TX scope %s, frames %u dropped %u; TX frame gap max %s (E67, 5120 = 1 frame)",
                     u, X.blank_auto ? "auto, min " : "", (unsigned)X.blank_ms, k, X.micbs_rx ? "held (TX enabled, voice mode)" : "0 / switched at the key", sm[X.scope_mode % 3], rx_scope_tx_frames, rx_scope_tx_dropped, g); }
}
static void eq_of(uint32_t w, int8_t g[3]) { g[0] = (int8_t)((int)(w >> 10 & 31u) - 10); g[1] = (int8_t)((int)(w >> 5 & 31u) - 10); g[2] = (int8_t)((int)(w & 31u) - 10); }
static int mon_gate(char *o, int cap)       /* v21: 23W words E60 / E61 / E62 / E63 and the mic-release mute (one line, < 200) */
{
    char g[16], e[16], t[48], r[48]; int8_t q[3];
    if (!(X.mon_dbg2 & 8)) snprintf_(g, sizeof g, "none"); else if (!(X.mon_gg & 0x7F800000u)) snprintf_(g, sizeof g, "-inf"); else db100_txt(g, sizeof g, 2 * rx_pavg_db100(X.mon_gg));
    if (!(X.mon_dbg2 & 16)) snprintf_(e, sizeof e, "none"); else if (!(X.mon_genv & 0x7F800000u)) snprintf_(e, sizeof e, "-inf"); else db100_txt(e, sizeof e, 2 * rx_pavg_db100(X.mon_genv));
    if (!(X.mon_dbg2 & 32)) { snprintf_(t, sizeof t, "none"); snprintf_(r, sizeof r, "none"); }
    else { eq_of(X.mon_eqw, q); eq_text(t, sizeof t, (X.mon_eqw >> 15) & 1u, q); eq_of(X.mon_eqw >> 16, q); eq_text(r, sizeof r, (X.mon_eqw >> 31) & 1u, q); }
    return snprintf_(o, cap, "gate %s thr -%u dBFS (E63 %04x): gain %s dB (E60), detector %s dBFS (E61); EQ TX %s RX %s (E62); release mute %u",
                     !(X.mon_dbg2 & 64) ? "?" : (X.mon_gw & 1u) ? "ON" : "off", (X.mon_dbg2 & 64) ? (unsigned)(X.mon_gw >> 8 & 0xFFu) : (unsigned)X.gthr,
                     (unsigned)(X.mon_gw & 0xFFFFu), g, e, t, r, X.relmute_n);
}
static const char *slk_phase(uint32_t p)    /* v04: 25G main-loop PHASE */
{
    static const char *const n[] = { "-", "frame", "?", "?", "?", "scope slice", "after the slice", "?", "?" };   /* (25G PHASE: 1 tx_run .. the slice, 5 the slice, 6 after it) */
    return p < 9u ? n[p] : "?";
}
static int mon_slack(char *o, int cap)      /* v04: IF-DSP 25G SPORT2 A slack (E69..E6D) - a healthy key: 0 gaps, 0 empty, 4 words left */
{
    const uint32_t *s = X.mon_slk;
    for (unsigned k = 0; k < 5u; k++) {     /* read here, on `tx status` only (not in the keyed batch: 5 more link reads there doubled fw-tx/txscope's monitor pass) */
        uint32_t d;
        ka_service();
        if (dbg_val(0xE0000069u + k, &d)) { X.mon_slk[k] = d; X.mon_slkm |= (uint8_t)(1u << k); }
    }
    if ((X.mon_slkm & 31u) != 31u) return snprintf_(o, cap, "SPORT2 A slack: not read yet (E69..E6D)");
    return snprintf_(o, cap, "SPORT2 A slack: refill gaps > 80 %% of a frame %u (last in %s), longest %u cycles (in %s; 5120 = 1 frame); ring+buffer empty %u, fewest words left %u (4 = intact); longest frame pass %u cycles, > 80 %% %u, > 100 %% %u (E69..E6D)",
                     (unsigned)(s[0] >> 16 & 0x7FFFu), slk_phase(s[0] >> 8 & 0xFFu), (unsigned)s[1], slk_phase(s[0] & 0xFFu), (unsigned)(s[4] >> 16), (unsigned)(s[4] & 0xFFFFu),
                     (unsigned)s[2], (unsigned)(s[3] >> 16), (unsigned)(s[3] & 0xFFFFu));
}
static int mon_cessb(char *o, int cap)      /* 20261225 (issue 12): CESSB - the setting and the IF-DSP 27E readbacks E7F / E80 / E81, read here (on `tx status` only) */
{
    uint32_t g = 0, gm = 0, st = 0; int ng, nm, ns; char a[16], b[16], c[48];
    ka_service(); ng = dbg_val(0xE000007Fu, &g);
    ka_service(); nm = dbg_val(0xE0000080u, &gm);
    ka_service(); ns = dbg_val(0xE0000081u, &st);
    if (!ng || g >> 31 || !(g & 0x7F800000u)) snprintf_(a, sizeof a, "none"); else db100_txt(a, sizeof a, 2 * rx_pavg_db100(g));
    if (!nm || gm >> 31 || !(gm & 0x7F800000u)) snprintf_(b, sizeof b, "none"); else db100_txt(b, sizeof b, 2 * rx_pavg_db100(gm));
    if (!ns || !(st >> 31)) snprintf_(c, sizeof c, "not in this IF-DSP");
    else snprintf_(c, sizeof c, "%s, %s, %u dB", st >> 9 & 1u ? "RUNNING this key" : "not running", st >> 8 & 1u ? "on" : "off", (unsigned)(st & 0xFFu));
    return snprintf_(o, cap, "CESSB %s, level %u dB (txcessb / txcessbl; 7E 0E %02X %02X, voice USB / LSB only); IF-DSP %s (E81): gain now %s dB (E7F), max reduction %s dB since the key (E80)",
                     X.cessb ? "ON" : "off", X.cessb_lvl, (unsigned)(w7e0e() >> 8 & 0xFFu), (unsigned)(w7e0e() & 0xFFu), c, a, b);
}
static int mon_rel(char *o, int cap)        /* v03: the mic-release mute's latency and the IF-DSP 25E PTT-step mute (E68) (one line, < 200) */
{
    char ps[48];
    if (!(X.mon_dbg2 & 4096)) snprintf_(ps, sizeof ps, "none"); else snprintf_(ps, sizeof ps, "%u, step peak 0.%03u", (unsigned)(X.mon_psw & 0xFFFFu), (unsigned)(X.mon_psw >> 16 & 0x7FFFu) > 999u ? 999u : (unsigned)(X.mon_psw >> 16 & 0x7FFFu));
    return snprintf_(o, cap, "release mute %u: latency max %u ms, %u by the interrupt; PTT-step mutes %s (E68)", X.relmute_n, (unsigned)X.relmute_lat, (unsigned)X.relmute_irq, ps);
}
static int mon_split(char *o, int cap)      /* v17: the mic peak split at key + 300 ms and the voice detector after it (one line, < 200) */
{
    char e[32], l[72];
    if (X.pk300_ok == 1) snprintf_(e, sizeof e, "%u.%03u (read +%u ms)", f_milli(X.pk300) / 1000u, f_milli(X.pk300) % 1000u, X.pk300_t);
    else snprintf_(e, sizeof e, "%s", X.pk300_ok ? "not read" : "-");
    if (X.pklate_n) snprintf_(l, sizeof l, "NEW MAX %u.%03u at +%u ms (%u rises)", f_milli(X.pklate) / 1000u, f_milli(X.pklate) % 1000u, X.pklate_t, X.pklate_n);
    else if (X.late_polls) snprintf_(l, sizeof l, "no new max (<= the first 300 ms)");
    else snprintf_(l, sizeof l, "-");
    return snprintf_(o, cap, "mic peak 0-300 ms %s; after 300 ms %s; voice det. ON in %u of %u polls after 300 ms",
                     e, l, X.late_vox, X.late_polls);
}
static int mon_text(char *o, int cap, int dbg)/* v15: the microphone monitor of the last / current voice transmission (one line) */
{
    int n0 = 0;
    if (dbg && X.mon_dbg) {
        n0 = snprintf_(o, cap, "mic peak since the key %u.%03u (E1C%s), SPORT3 B words %u (E1E%s)\ntx: ", f_milli(X.mon_peak) / 1000u, f_milli(X.mon_peak) % 1000u,
                       X.mon_dbg & 1 ? "" : " none", X.mon_sp3b, X.mon_dbg & 2 ? "" : " none");
        if (n0 < cap) n0 += mon_level(o + n0, cap - n0);           /* v18 */
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: ");
        if (n0 < cap) n0 += mon_lim(o + n0, cap - n0);             /* v19: 23S limiter */
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: ");
        if (n0 < cap) n0 += mon_bw(o + n0, cap - n0);              /* v20: 23U blank / low pass / ALC */
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: ");
        if (n0 < cap) n0 += mon_blank(o + n0, cap - n0);           /* v22: 23Y adaptive blank / MICBS / TX scope */
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: ");
        if (n0 < cap) n0 += mon_gate(o + n0, cap - n0);            /* v21: 23W gate / EQ / release mute */
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: ");
        if (n0 < cap) n0 += mon_rel(o + n0, cap - n0);             /* v03 */
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: ");
        if (n0 < cap) n0 += mon_split(o + n0, cap - n0);
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: SPCTL2 at the enable %08x%s, +1 ms %08x%s (E13 / E14, bit 29 DERR_A); E67 raw %08x; longest monitor pass %u ms; keep-alive gap max %u ms",
                                      X.mon_sp0, X.mon_dbg2 & 2048 ? "" : " (not read)", X.mon_sp1ms, X.mon_dbg2 & 1024 ? "" : " (not read)", X.mon_gap, (unsigned)tx_dbg_pass_max_ms, (unsigned)tx_dbg_ka_gap_max_ms);   /* v25 */
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: ");
        if (n0 < cap) n0 += mon_slack(o + n0, cap - n0);           /* v04 */
        if (n0 < cap) n0 += snprintf_(o + n0, cap - n0, "\ntx: ");
    }
    if (n0 >= cap) return n0;
    o += n0; cap -= n0;
    return n0 + snprintf_(o, cap,"mic: gain %u %% (58 byte0 %u), DSP voice det. %s (on %ux), RF ramp %s, COMP %u max %u; polls %u flags %u meter %u; PTT edges %u, early rel. held %u",
                     X.micg, mic_byte(X.micg), X.mon_vox ? "ON" : "off", X.mon_vox_n, X.mon_ramp ? "seen" : "not seen", X.mon_comp, X.mon_comp_max,
                     X.mon_polls, X.mon_cl0_n, X.mon_cl2_n, mic_edges - X.mic_edges0, X.mic_short);
}
static uint8_t mon_dump;                    /* v25: the un-key's monitor log lines still to write (one per tx_poll pass; 0 = none) */
static void mon_dump_step(void)             /* v25: v17..v24 wrote all ~8 lines inside unkey(): ~300 ms of console output in one pass */
{
    char b[200];
    switch (mon_dump--) {
    case 9: mon_text(b, sizeof b, 0); log_printf("tx: %s", b); if (!X.mon_dbg) mon_dump = 0; break;
    case 8: mon_rel(b, sizeof b); log_printf("tx: %s", b); break;      /* v03 */
    case 7: log_printf("tx: mic (23Q) peak since the key %u.%03u, SPORT3 B words %u", f_milli(X.mon_peak) / 1000u, f_milli(X.mon_peak) % 1000u, X.mon_sp3b); break;
    case 6: mon_split(b, sizeof b); log_printf("tx: %s", b); break;
    case 5: mon_level(b, sizeof b); log_printf("tx: %s", b); break;
    case 4: mon_lim(b, sizeof b); log_printf("tx: %s", b); break;
    case 3: mon_bw(b, sizeof b); log_printf("tx: %s", b); break;
    case 2: mon_blank(b, sizeof b); log_printf("tx: %s", b); break;
    case 1: mon_gate(b, sizeof b); log_printf("tx: %s", b); break;      /* v17, v18, v19, v20, v21 */
    default: mon_dump = 0; break;
    }
}
static void unkey(int reason, const char *why)
{
    int fast = X.hw == HW_DROPPED;
    if (S.pend) {                           /* 20261218v29: a key-up still waiting for its TX delay: SEND open again, nothing was transmitted */
        send_cancel(why ? why : "PTT off");
        if (reason) set_st(0, reason, why); else set_st(1, 0, "un-keyed (in the TX delay)");
        return;
    }
    gb_announce = 1; gb_reason = reason; gb_why = why;   /* v25: the new state is set and sent inside give_back as soon as the RF is off,
                                                         * before the receiver's retune / lock wait (~300 ms; fw-tx/app: 0.50 s from the
                                                         * touch release to the TX key's state before) */
    give_back(fast);
    announce_off();                         /* (if give_back returned early) */
    mon_dump = X.voice ? 9u : 0u;
    idle_end();
}

/* ------------------------------------------------------------------ 20261218v29: the key-up of a PTT, its TX delay (SEND jack) and the
 * cancel of a key-up still in its TX delay. key_up() closes SEND first and makes everything up to the TX request; if the TX delay is not
 * over then, it returns KEY_PEND (S.pend: the RT-core ON for the clients, the transmitter set up, nothing switched to transmit) and
 * tx_poll / tx_send_hook run key_fin() once it is over */
static void pend_start(uint8_t kb, uint8_t rsv, uint32_t t_edge)
{
    S.pend = 1; S.pend_kb = kb; S.pend_rsv = rsv; S.t_pend = S.t_up; S.pend_dly = S.dly; S.t_edge = t_edge;
    X.st = 2; tx_dbg_state = 2;             /* (ON for the RT-core: CI-V / the external sessions see the PTT taken, unkey() cancels; EV_TX_STATE ON
                                             * only with the RF, at key_fin - the application's redraw for ON would hold the key-up a whole pass) */
    log_printf("tx: SEND closed: the TX request after the TX delay of %u ms (%s)", S.dly, S.x_used ? "transverter" : send_gname[S.grp]);
}
static int ptt_post(uint8_t rsv);
static int ptt_key(uint8_t rsv, int *detail)
{
    int r;
    X.hb_dead = tick_ms + X.hb_ms;
    X.hb_dead += 2000u;                                         /* (the key-up itself takes up to ~0.4 s at 25 MHz and up) */
    cw_edge_flush(); X.cw_delay_us = 0; X.cw_irq = 0;
    X.bt_key = (uint8_t)(rsv == O705_PTT_SRC_BT);
    S.key = (uint8_t)(rsv == O705_PTT_SRC_SEND);                /* 20261218v29: keyed by the SEND jack: TRAS not driven */
    r = key_up();
    X.bt_key = 0; S.key = 0;
    if (r == KEY_PEND) {                                        /* 20261218v29: the TX delay runs */
        X.keyed_by = rsv == O705_PTT_SRC_MIC ? KB_MIC : rsv == O705_PTT_SRC_EXT ? KB_EXT : rsv == O705_PTT_SRC_BT ? KB_BT : KB_PTT;
        pend_start(KB_PTT, rsv, 0);
        X.hb_dead = tick_ms + X.hb_ms;
        return O705_OK;
    }
    if (r) { *detail = r; X.dirty = 1; return O705_EDENIED; }
    return ptt_post(rsv);
}
static int ptt_post(uint8_t rsv)            /* (the key-up done: the source, its time-out, the state) */
{
    X.hb_dead = tick_ms + X.hb_ms;
    X.keyed_by = rsv == O705_PTT_SRC_MIC ? KB_MIC : rsv == O705_PTT_SRC_EXT ? KB_EXT : rsv == O705_PTT_SRC_BT ? KB_BT : rsv == O705_PTT_SRC_SEND ? KB_SEND : KB_PTT;   /* (M4: EXT; 20261216v05: BT; 20261218v29: SEND) */
    if (X.keyed_by == KB_BT) {                                  /* 20261216v05: the hard time-out of a headset key: min(bthstot, txtimeout) */
        uint32_t tm = (bt_tot_s < X.timeout_s ? bt_tot_s : X.timeout_s) * 1000u;
        if (X.timeout_ms > tm) X.timeout_ms = tm;
        X.bt_keyed = 1; bt_keys_n++; bt_kept = 1;
        log_printf("tx: keyed by the Bluetooth headset PTT (%s), hard time-out %u s", bt_mode == 2 ? "one-touch" : "level", X.timeout_ms / 1000u);
    }
    if (X.keyed_by == KB_SEND) { S.keys++; log_printf("tx: keyed by the SEND jack (external PTT, SENI high), time-out %u s", X.timeout_ms / 1000u); }
    if (X.keyed_by == KB_MIC) X.mic_keys++;
    X.cw_irq = 1;                                               /* v21: CW keyed by PTT: the interrupt sends the due key words */
    if (X.hw == HW_KEYED) set_st(2, 0, "keyed");
    rx_scope_tx_drop = (uint8_t)(X.scope_mode == 2);
    if (X.hw == HW_KEYED && X.voice && X.have_scope && X.scope_mode != 1 && rx_scope_tx(1)) { X.scope_tx = 1; X.scope_tx_n++; }   /* v22: the transmit monitor on the scope (v23: `tx scope`) */
    return O705_OK;
}
static void send_cancel(const char *why)
{
    if (!S.pend) return;
    S.pend = 0; S.cancels++;
    give_back(1);                           /* (the receiver back as after a failed key-up; TRAS low there, after the D/A zeros) */
    tras_set(0);
    if (S.pend_kb == KB_BKIN) cw_edge_flush();
    log_printf("tx: key-up cancelled during the TX delay (%s, %u of %u ms): SEND open, nothing transmitted", why, tick_ms - S.t_pend, S.pend_dly);
}

/* ------------------------------------------------------------------ API */
int tx_command(uint16_t type, const uint8_t *p, uint16_t n, int *detail)
{
    char why[160]; int r;
    (void)n;
    switch (type) {
    case O705_MSG_TX_ARM: {
        const struct o705_tx_arm *a = (const void *)p;
        if (a->power_max_pct > 100 || a->band_lo_hz > a->band_hi_hz) return O705_EINVAL;
        if (ota_busy()) { *detail = O705_TXR_STATE; log_printf("tx: ARM refused: a firmware update is running"); return O705_EDENIED; }   /* 20261224 (ota.c): before every other check */
        if (!X.enable) { *detail = O705_TXR_BAN; X.reason = O705_TXR_BAN; X.dirty = 1; return O705_EDENIED; }
        if (a->mode != TXMODE_TUNE && mode_code(a->mode, 0) < 0) { *detail = O705_TXR_STATE; return O705_ERANGE; }    /* v12: TUNE, USB, LSB, CW, CW-R, AM, FM */
        if (X.st == 2) {                                            /* while transmitting: the power (and the break-in delay) only */
            X.pct = cap_pct(a->power_max_pct); if (a->mode == X.mode) X.bkin_ms = 10u * a->rsv[0]; if (X.hw == HW_KEYED) retune_power(); return O705_OK;   /* (20261218v29: in the TX delay the drive is not set: key_fin takes X.pct) */
        }
        X.arm_lo = a->band_lo_hz; X.arm_hi = a->band_hi_hz; X.mode = a->mode; X.pct = cap_pct(a->power_max_pct); X.bkin = a->rsv[0];
        X.bkin_ms = (a->mode == O705_MODE_CW || a->mode == O705_MODE_CWR) ? 10u * a->rsv[0] : 0u;
        if (a->mode != TXMODE_TUNE && a->mode != X.rx_mode) { *detail = O705_TXR_STATE; X.reason = O705_TXR_STATE; X.dirty = 1; log_printf("tx: ARM refused: mode %u, the receiver is in mode %u", a->mode, X.rx_mode); return O705_EDENIED; }
        if ((r = ready(why, sizeof why))) { *detail = r; X.reason = (uint8_t)r; X.dirty = 1; log_printf("tx: ARM refused: %s", why); return O705_EDENIED; }
        X.arm_dead = tick_ms + BKIN_LEASE;
        cw_tx(a->mode == O705_MODE_CW || a->mode == O705_MODE_CWR);
        set_st(1, 0, "armed");
        return O705_OK; }
    case O705_MSG_PTT: {
        const struct o705_ptt *q = (const void *)p;
        unsigned dly;
        if (q->on > 1 || q->heartbeat_ms > 1000u || (q->on && !q->heartbeat_ms) || q->rsv > O705_PTT_SRC_SEND) return O705_EINVAL;   /* (M4: EXT; 20261216v05: BT; 20261218v29: SEND) */
        if (!q->on) { if (X.st == 2) unkey(0, 0); return O705_OK; }     /* (20261218v29: also a key-up waiting for its TX delay: unkey cancels it) */
        if (!X.enable) { *detail = O705_TXR_BAN; return O705_EDENIED; }
        if (ota_busy() && X.st != 2) { *detail = O705_TXR_STATE; log_printf("tx: PTT refused: a firmware update is running"); return O705_EDENIED; }   /* 20261224 (ota.c) */
        if (X.st == 0) { *detail = O705_TXR_STATE; return O705_EDENIED; }
        if (q->rsv == O705_PTT_SRC_MIC && !(mic_ok && mic_st)) { *detail = O705_TXR_STATE; return O705_EDENIED; }   /* v12: the mic PTT is not pressed */
        if (q->rsv == O705_PTT_SRC_BT && !(tx_bt_link && bt_lat)) { *detail = O705_TXR_STATE; return O705_EDENIED; }   /* 20261216v05: the headset PTT does not ask */
        if (q->rsv == O705_PTT_SRC_SEND && !send_asks()) { *detail = O705_TXR_STATE; return O705_EDENIED; }        /* 20261218v29: the SEND jack is not closed */
        X.hb_ms = q->heartbeat_ms;
        if (X.st == 2) { X.hb_dead = tick_ms + q->heartbeat_ms; if (X.keyed_by == KB_BKIN) X.keyed_by = q->rsv == O705_PTT_SRC_MIC ? KB_MIC : KB_PTT; return O705_OK; }
        dly = send_delay(vfo_tx_hz());
        S.dly = (uint16_t)(q->rsv != O705_PTT_SRC_SEND && S.out ? dly : 0u);    /* 20261218v29: the TX delay of this key-up (key_up / key_fin) */
        return ptt_key(q->rsv, detail); }
    case O705_MSG_TX_HEARTBEAT:
        if (!X.enable) { *detail = O705_TXR_BAN; return O705_EDENIED; }
        if (S.pend && S.pend_kb == KB_PTT) { X.hb_dead = tick_ms + X.hb_ms; return O705_OK; }    /* 20261218v29: the lease during the TX delay */
        if (X.st == 1 && X.bkin_ms) { X.arm_dead = tick_ms + BKIN_LEASE; return O705_OK; }    /* v12: the lease of CW semi break-in while ARMED */
        if (X.st != 2) { *detail = O705_TXR_STATE; return O705_ESTATE; }
        X.hb_dead = tick_ms + X.hb_ms;                               /* the lease of the PTT that keyed */
        if (X.bkin_ms) X.arm_dead = tick_ms + BKIN_LEASE;
        return O705_OK;
    case O705_MSG_TX_ABORT:
        if (X.st == 2) unkey(O705_TXR_ABORT, "TX_ABORT");
        else if (X.st) set_st(0, O705_TXR_ABORT, "TX_ABORT");
        return O705_OK;
    }
    return O705_EUNKNOWN;
}
int tx_rx_busy(void) { return X.hw != HW_IDLE; }
int tx_enabled(void) { return X.enable; }          /* 20261222v95: `rf ovr` refuses while TX is enabled */
/* 20261218 (apath.c, FreeDV): a voice transmission already keyed takes the CPU's transmit stream from now on (the source word now, the
 * DCR_PLAY stream started); 1 = the stream is the source */
int tx_stream_join(void)
{
    uint32_t sw;
    if (txa_src) return 1;
    if (X.hw != HW_KEYED || X.unkeying || !X.voice || !txa_is_open()) return 0;
    sw = txa_src_word(X.code == 0x0B || X.code == 0x0C);
    if (!sw || sw == 0xFFFFFFFFu) return 0;
    txa_src = 1;
    if (put(sw)) { txa_src = 0; log_printf("tx: word %08x (the transmit stream source) not taken", sw); return 0; }
    txa_key(1);
    log_printf("tx: the CPU's transmit stream is the source from now on (%08x)", sw);
    return 1;
}
/* 20261219v12 (apath.c): 1 = a voice transmission is keyed and not un-keying (the CPU audio paths may join it) */
int tx_voice_keyed(void) { return X.hw == HW_KEYED && !X.unkeying && X.voice; }
/* 20261219v12 (apath.c): a 7E 0C / 7E 0D word while the transmitter holds the IF-DSP (the receive guard rx_allowed admits both); 0 = sent */
int tx_ap_word(uint32_t w)
{
    if (X.hw == HW_IDLE || ((w >> 16) != 0x7E0Cu && (w >> 16) != 0x7E0Du) || !rx_allowed(w)) return -1;
    return put(w);
}
void tx_vfo_note(void) { if (X.hw != HW_KEYED && txflags(vfo_tx_hz()) != X.sent_flags) X.dirty = 1; }
void tx_rx_note(uint16_t type, const uint8_t *p, int status)
{
    if (status != O705_OK || !p) return;
    if (type == O705_MSG_SET_FREQ && p[0] == 0) {
        uint32_t hz; memcpy(&hz, p + 4, 4); X.rx_hz = hz;
        if (X.hw != HW_KEYED && txflags(vfo_tx_hz()) != X.sent_flags) X.dirty = 1;   /* v19: no "armed band" any more: the warning flags follow the frequency (0.9: the TX one) */
    } else if (type == O705_MSG_SET_MODE) {
        X.rx_mode = p[0];
        if (X.st == 1 && X.mode != TXMODE_TUNE && X.mode != X.rx_mode) set_st(0, O705_TXR_STATE, "the receiver's mode changed (arm again)");
    }
    else if (type == O705_MSG_STREAM_OPEN && p[0] == O705_STREAM_SCOPE) { uint32_t rt; memcpy(&rt, p + 4, 4); X.scope_rate = (uint8_t)rt; X.have_scope = 1; }
    else if (type == O705_MSG_STREAM_CLOSE) X.have_scope = 0;
    else if (type == O705_MSG_RX_STOP && X.st) set_st(0, O705_TXR_STATE, "receiver stopped");
}
/* 20261218v29: the SEND jack's keys. Stored (block S, checked by tx_send_check, then tx_send_load): sendout 0|1 (default 1), sendin 0|1
 * (default 1), txdelayhf / txdelay50 / txdelay144 / txdelay430 = 0 (OFF, default), 10, 15, 20, 25, 30 ms. RAM only (tx_setting): txdelayx
 * = 0 or 10..500 ms, the active transverter profile's TX delay (the application sets it; 0 = none), used in place of the band's when set */
static const char *const send_keys[8] = { "sendout", "sendin", "txdelayhf", "txdelay50", "txdelay144", "txdelay430", "txair", "region" };   /* (+ txair: the aviation band unlock; + region 1..4 (4 = Japan, 2026-12-22): the band plan of the out-of-band warning, 20261222v93) */
static int send_key(const char *kv, const char **v)    /* index in send_keys (v -> the value after '=', or "" for a bare key), -1 = none */
{
    for (int i = 0; i < 8; i++) {
        int n = (int)strlen(send_keys[i]);
        if (!strncmp(kv, send_keys[i], (size_t)n) && (kv[n] == '=' || !kv[n])) { *v = kv[n] ? kv + n + 1 : kv + n; return i; }
    }
    return -1;
}
static int send_val(int i, const char *v)               /* the value of key i, -1 = not valid */
{
    int x = 0, n = 0;
    for (; *v; v++, n++) { if (*v < '0' || *v > '9' || n > 3) return -1; x = x * 10 + (*v - '0'); }
    if (!n) return -1;
    if (i == 7) return x >= 1 && x <= O705_REGION_MAX ? x : -1;
    if (i < 2 || i == 6) return x <= 1 ? x : -1;
    return (x == 0 || (x >= 10 && x <= 30 && x % 5 == 0)) ? x : -1;
}
int tx_send_check(const char *kv)
{
    const char *v; int i = send_key(kv, &v);
    if (i < 0) return 0;
    return send_val(i, v) >= 0 ? 1 : -O705_ERANGE;
}
void tx_send_load(void)
{
    uint8_t reg0 = tx_reg;
    for (int i = 0; i < 8; i++) {
        struct o705_setting s; int n = (int)strlen(send_keys[i]), x;
        memset(&s, 0, sizeof s); memcpy(s.kv, send_keys[i], (size_t)n);
        x = eepcfg_get(&s) == O705_OK && s.kv[n] == '=' ? send_val(i, s.kv + n + 1) : -1;
        if (i == 0) S.out = (uint8_t)(x < 0 ? 1 : x); else if (i == 1) S.in = (uint8_t)(x < 0 ? 1 : x); else if (i == 6) S.air = (uint8_t)(x == 1); else if (i == 7) tx_reg = (uint8_t)(x < 0 ? tx_reg_def() : x); else S.d[i - 2] = (uint8_t)(x < 0 ? 0 : x);
    }
    if (tx_reg != reg0 && X.hw != HW_KEYED) X.dirty = 1;      /* 20261222v93: the band plan changed - the warning flags of the tuned frequency are sent again */
    if (!S.out && S.pend) send_cancel("SEND output off");
    log_printf("tx: SEND jack: output %s, input %s, TX delay HF %u / 50 MHz %u / 144 MHz %u / 430 MHz %u ms; aviation band 108-137 MHz TX %s", S.out ? "on" : "off", S.in ? "on" : "off", S.d[0], S.d[1], S.d[2], S.d[3], S.air ? "UNLOCKED (txair=1)" : "blocked");
    log_printf("tx: band plan: %s (region %u%s, warning only)", o705_region_name(tx_reg), (unsigned)tx_reg, tx_reg == tx_reg_def() ? ", the default of this radio" : "");
}
int tx_setting(const char *kv, int put_, char *out, int cap)
{
    {   /* 20261218v29: the SEND jack - stored keys read here (live values), written through tx_send_check / the store; txdelayx RAM */
        const char *v; int i = send_key(kv, &v);
        if (i >= 0) {
            if (put_) return 0;
            snprintf_(out, cap, "%s=%u", send_keys[i], i == 0 ? S.out : i == 1 ? S.in : i == 6 ? S.air : i == 7 ? tx_reg : S.d[i - 2]);
            return 1;
        }
        if (!strncmp(kv, "txdelayx", 8) && (kv[8] == '=' || !kv[8])) {
            uint32_t x = 0; const char *s = kv + 9; int n = 0;
            if (!put_) { snprintf_(out, cap, "txdelayx=%u", S.dx); return 1; }
            if (!kv[8]) return -O705_ERANGE;
            for (; *s; s++, n++) { if (*s < '0' || *s > '9' || n > 3) return -O705_ERANGE; x = x * 10u + (uint32_t)(*s - '0'); }
            if (!n || (x && (x < 10u || x > TXD_X_MAX))) return -O705_ERANGE;
            if (x != S.dx) log_printf("tx: transverter TX delay (txdelayx) %u ms%s", x, x ? "" : " (none: the band's)");
            S.dx = (uint16_t)x;
            return 1;
        }
        if (!strncmp(kv, "txcapx", 6) && (kv[6] == '=' || !kv[6])) {   /* 20261219: the transverter power cap (RAM, the application sets it with the TRV band) */
            uint32_t x = 0; const char *s = kv + 7; int n = 0;
            if (!put_) { if (S.capblk) snprintf_(out, cap, "txcapx=block"); else snprintf_(out, cap, "txcapx=%u", S.capx); return 1; }
            if (!kv[6]) return -O705_ERANGE;
            if (!strcmp(s, "block")) { if (!S.capblk) log_printf("tx: transverter power cap: TX blocked (profile power limit 0)"); S.capblk = 1; S.capx = 0; return 1; }
            for (; *s; s++, n++) { if (*s < '0' || *s > '9' || n > 2) return -O705_ERANGE; x = x * 10u + (uint32_t)(*s - '0'); }
            if (!n || x > 100u) return -O705_ERANGE;
            if (x != S.capx || S.capblk) log_printf("tx: transverter power cap (txcapx) %u %%%s", x, x ? " for every key-up" : " (none)");
            S.capx = (uint8_t)x; S.capblk = 0;
            if (x && X.pct > x) { X.pct = (uint8_t)x; if (X.hw == HW_KEYED) retune_power(); }   /* (keyed: down at once) */
            return 1;
        }
    }
    if (!strncmp(kv, "txenable", 8) && (kv[8] == '=' || !kv[8])) {
        if (!put_) { snprintf_(out, cap, "txenable=%u", X.enable); return 1; }
        if (kv[9] != '0' && kv[9] != '1') return -O705_EINVAL;
        if (kv[9] == '1') rfp_ovr_clear();      /* 20261222v95: the receive-word override of `rf ovr` never survives a TX enable (the stock words come back first) */
        X.enable = (uint8_t)(kv[9] == '1');
        X.micbs_kick = X.enable;            /* v23: MICBS on in receive at the next main-loop pass (pre-armed before the first key) */
        if (!X.enable && X.st) { if (X.st == 2) unkey(O705_TXR_BAN, "TX disabled"); else set_st(0, O705_TXR_BAN, "TX disabled"); }
        X.dirty = 1;
        log_printf("tx: TX enable %s (RAM only: off again at every power-on)", X.enable ? "ON" : "off");
        return 1;
    }
    if (!strncmp(kv, "txpmr", 5) && (kv[5] == '=' || !kv[5])) {    /* 20261218: PMR446 unlocked (1) / blocked (0, default); RAM, the application stores it */
        if (!put_) { snprintf_(out, cap, "txpmr=%u", tx_pmr); return 1; }
        if ((kv[6] != '0' && kv[6] != '1') || kv[7]) return -O705_EINVAL;
        tx_pmr = (uint8_t)(kv[6] == '1');
        if (!tx_pmr && X.st && pmr_hz(X.st == 2 ? X.hz : vfo_tx_hz())) { if (X.st == 2) unkey(O705_TXR_BAND, "PMR446 locked again"); else set_st(0, O705_TXR_BAND, "PMR446 locked again"); }
        X.dirty = 1;
        log_printf("tx: PMR446 TX %s (RAM)", tx_pmr ? "UNLOCKED by the operator: 0.5 W at most - not legal with this radio in the EU" : "blocked");
        return 1;
    }
    if (!strncmp(kv, "txtone", 6) && (kv[6] == '=' || !kv[6])) {   /* 20261218: the FM transmit tone (tone.c tokens), RAM: used from the next key-up */
        int k, v;
        if (!put_) { int n = snprintf_(out, cap, "txtone="); tone_text(out + n, cap - n, txt_kind, txt_val); return 1; }
        if (kv[6] != '=' || tone_parse(kv + 7, &k, &v)) return -O705_ERANGE;
        txt_kind = (int8_t)k; txt_val = (int16_t)v;
        return 1;
    }
    if (!strncmp(kv, "txtimeout", 9) && (kv[9] == '=' || !kv[9])) {
        uint32_t v = 0; const char *s = kv + 10;
        if (!put_) { snprintf_(out, cap, "txtimeout=%u", X.timeout_s); return 1; }
        while (*s >= '0' && *s <= '9' && v < 10000u) v = v * 10u + (uint32_t)(*s++ - '0');
        if (*s || v < 1u || v > 600u) return -O705_ERANGE;
        X.timeout_s = v;
        return 1;
    }
    if (!strncmp(kv, "txusbmod", 8) && (kv[8] == '=' || !kv[8])) {     /* M4: USB MOD level of the data modes (0..100, RAM, default 50; word 58 byte 2 at the key) */
        uint32_t v = 0; const char *s = kv + 9;
        if (!put_) { snprintf_(out, cap, "txusbmod=%u", X.usbmod); return 1; }
        if (!*s) return -O705_ERANGE;
        while (*s >= '0' && *s <= '9' && v < 1000u) v = v * 10u + (uint32_t)(*s++ - '0');
        if (*s || v > 100u) return -O705_ERANGE;
        X.usbmod = (uint8_t)v;                                      /* (used at the next key: no word 58 while keyed) */
        return 1;
    }
    {   /* 20261219v15: the MIC gain slots - stored keys read here (live values), written through tx_mic_check / the store */
        const char *v; int src, m = mic_key(kv, &v, &src);
        if (m >= 0) {
            if (put_) return 0;
            snprintf_(out, cap, "%s=%u", mic_keys[src][m], micg_t[src][m]);
            return 1;
        }
        if (!strncmp(kv, "txmicslot", 9) && (kv[9] == '=' || !kv[9])) {
            int s_, m_;
            if (put_) return -O705_EDENIED;
            mic_apply_cur(); mic_cur(&s_, &m_);
            snprintf_(out, cap, "txmicslot=%s,%s,%u", s_ ? "bt" : "mic", mic_mname[m_], X.micg);
            return 1;
        }
    }
    if (!strncmp(kv, "txmicgain", 9) && (kv[9] == '=' || !kv[9])) {   /* v15: MENU > Mic gain (0..100 %); 20261219v15: = the CURRENT slot, stored (mic_set_cur) */
        uint32_t v = 0; const char *s = kv + 10;
        if (!put_) { mic_apply_cur(); snprintf_(out, cap, "txmicgain=%u", X.micg); return 1; }
        if (!*s) return -O705_ERANGE;
        while (*s >= '0' && *s <= '9' && v < 1000u) v = v * 10u + (uint32_t)(*s++ - '0');
        if (*s || v > 100u) return -O705_ERANGE;
        mic_set_cur(v);
        if (X.hw == HW_KEYED && X.voice && !X.usb_src && !X.unkeying) {
            uint32_t w = 0x58000000u | mic_byte(X.micg) | (txa_mix() ? 0x8000u : 0u);
            if (w != X.w58 && !put(w)) X.w58 = w;
        }
        return 1;
    }
    if ((!strncmp(kv, "txbw", 4) && (kv[4] == '=' || !kv[4])) || (!strncmp(kv, "txblank", 7) && (kv[7] == '=' || !kv[7]))) {
        /* v20: txbw = the SSB TX audio upper edge 2100 | 2400 Hz (MENU > TX bandwidth, owner decision 2026-12-14; RAM, the application stores
         * "ssbbw"); txblank = "auto" (v22 default: the IF-DSP 23Y adaptive blank, minimum 20 ms) or a fixed start-of-key mic blank 0..200 ms (10 ms steps, console `tx blank`, RAM). Both go to the IF-DSP as 7E 06 mm bb
         * with every voice key-up and at once while keyed in a voice mode */
        int bw = kv[2] == 'b' && kv[3] == 'w';
        uint32_t v = 0; const char *s = kv + (bw ? 5 : 8);
        if (!put_) { if (bw) snprintf_(out, cap, "txbw=%u", X.txbw); else if (X.blank_auto) snprintf_(out, cap, "txblank=auto"); else snprintf_(out, cap, "txblank=%u", X.blank_ms); return 1; }
        if (!bw && !strcmp(s, "auto")) { X.blank_auto = 1; X.blank_ms = TXBLANK_DEF; if (X.hw == HW_KEYED && X.voice && !X.unkeying) (void)put(k7e06()); return 1; }   /* v22: the IF-DSP 23Y adaptive blank (default; minimum 20 ms) */
        if (!*s) return -O705_ERANGE;
        while (*s >= '0' && *s <= '9' && v < 100000u) v = v * 10u + (uint32_t)(*s++ - '0');
        if (*s || (bw ? (v != 2100u && v != 2400u) : v > 200u)) return -O705_ERANGE;
        if (bw) X.txbw = (uint16_t)v; else { X.blank_ms = (uint8_t)(v / 10u * 10u); X.blank_auto = 0; }   /* (v22: a number = the fixed blank of 23U / 23W) */
        if (X.hw == HW_KEYED && X.voice && !X.unkeying) (void)put(k7e06());
        return 1;
    }
    if ((!strncmp(kv, "txgate", 6) && (kv[6] == '=' || !kv[6])) || (!strncmp(kv, "txgthr", 6) && (kv[6] == '=' || !kv[6]))) {
        /* v21: txgate = the IF-DSP 23W mic noise gate on (1, default) / off (0); txgthr = its threshold 30..80 (-dBFS after the make-up gain,
         * default 50). RAM; the application stores "micgate". Sent as 7E 07 tt ff with every voice key-up and at once while keyed */
        int th = kv[3] == 't';
        uint32_t v = 0; const char *s = kv + 7;
        if (!put_) { if (th) snprintf_(out, cap, "txgthr=%u", X.gthr); else snprintf_(out, cap, "txgate=%u", X.gate); return 1; }
        if (!*s) return -O705_ERANGE;
        while (*s >= '0' && *s <= '9' && v < 1000u) v = v * 10u + (uint32_t)(*s++ - '0');
        if (*s || (th ? (v < 30u || v > 80u) : v > 1u)) return -O705_ERANGE;
        if (th) X.gthr = (uint8_t)v; else X.gate = (uint8_t)v;
        if (X.hw == HW_KEYED && X.voice && !X.unkeying) (void)put(k7e07());
        return 1;
    }
    if (!strncmp(kv, "txeq", 4) && (kv[4] == '=' || !kv[4])) {
        /* v21: txeq = "on,L,M,H": the IF-DSP 23W transmit equalizer (low shelf 200 Hz, peak 1 kHz, high shelf 2 kHz, -10..+10 dB; default
         * 0,0,0,0 = off). RAM; the application stores eqtx / eqtxl / eqtxm / eqtxh. 7E 08 with every voice key-up and at once while keyed */
        uint8_t on; int8_t g[3];
        if (!put_) { snprintf_(out, cap, "txeq=%u,%d,%d,%d", X.eq_on, X.eq[0], X.eq[1], X.eq[2]); return 1; }
        if (kv[4] != '=' || eq_parse(kv + 5, &on, g)) return -O705_ERANGE;
        X.eq_on = on; X.eq[0] = g[0]; X.eq[1] = g[1]; X.eq[2] = g[2];
        if (X.hw == HW_KEYED && X.voice && !X.unkeying) (void)put(k7e08());
        return 1;
    }
    if ((!strncmp(kv, "txcessbl", 8) && (kv[8] == '=' || !kv[8])) || (!strncmp(kv, "txcessb", 7) && (kv[7] == '=' || !kv[7]))) {
        /* 20261225 (issue 12): txcessb = CESSB on (1) / off (0; default 1 since 20261227); txcessbl = its level 1..12 dB (default 6). RAM; the application stores
         * "cessb" / "cessblvl" (MENU > Receiver > CESSB / CESSB level). 7E 0E with every voice key-up and at once while keyed (the IF-DSP takes
         * on / off from the next key, the level at once) */
        int lv = kv[7] == 'l';
        uint32_t v = 0; const char *s = kv + (lv ? 9 : 8);
        if (!put_) { if (lv) snprintf_(out, cap, "txcessbl=%u", X.cessb_lvl); else snprintf_(out, cap, "txcessb=%u", X.cessb); return 1; }
        if (!*s) return -O705_ERANGE;
        while (*s >= '0' && *s <= '9' && v < 1000u) v = v * 10u + (uint32_t)(*s++ - '0');
        if (*s || (lv ? (v < 1u || v > 12u) : v > 1u)) return -O705_ERANGE;
        if (lv) X.cessb_lvl = (uint8_t)v; else X.cessb = (uint8_t)v;
        if (X.hw == HW_KEYED && X.voice && !X.unkeying) (void)put(k7e0e());
        return 1;
    }
    if (!strncmp(kv, "txpocorr", 8) && (kv[8] == '=' || !kv[8])) {
        /* 20261228 (GitHub issue 16): txpocorr = the Po meter bench correction on (1) / off (0, default). RAM; the application stores "pocorr"
         * (MENU > Meters > Po bench correction). Display only (po_disp_mw) */
        const char *s = kv + 9;
        if (!put_) { snprintf_(out, cap, "txpocorr=%u", X.pocorr); return 1; }
        if (kv[8] != '=' || (s[0] != '0' && s[0] != '1') || s[1]) return -O705_ERANGE;
        X.pocorr = (uint8_t)(s[0] - '0');
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ v12: CW keying (the keyer's edges -> key words), break-in, mic PTT */
/* v21 (fw-tx/breakin: one element 70.3 ms for 60): the key words went out only when the main loop called tx_cw_pump (rtcore_poll,
 * tx_poll, the UI's api_sample) - its passes and the UI's draws leave 2..9 ms between calls, so every edge left late by up to that
 * (elements 52..70 ms in the model). The keyer's edges are timed in the 1 kHz interrupt already; now the same interrupt also SENDS
 * the due key word (cw_pump_irq, from tx_irq), unless the main loop is inside its own IF-DSP link work (tx_link_main: put(),
 * the debug-word reads, rx_cw_level, `rx restart`) or a reply waits (HSK0 high: the main loop reads it); then the main loop's pump sends it as before. */
volatile uint8_t tx_link_main;              /* v21: > 0 while the main loop may be in a transfer / reply sequence of the IF-DSP link */
static volatile uint32_t t_cwkey = 0x80000000u;   /* 20261216v01: tick_ms of the last CW key word (tx_poll: no refresh word right after one) */
uint32_t tx_cw_defer_link, tx_cw_defer_hsk, tx_cw_defer_pump, tx_cw_late_max_us[2], tx_cw_late_hist[2][4];  /* 20261216v01: ticks a due key word was kept from the interrupt (link busy / reply waiting);
                                             * the latest key word sent, us after its time ([0] main loop, [1] interrupt) */
static int edge_due(uint32_t now)           /* v21: the oldest queued edge is due (its time + the break-in delay reached) */
{
    uint32_t t; int k;
    return cw_edge_peek(&t, &k) && (int32_t)(now - (t + X.cw_delay_us)) >= 0;
}
static void cw_pump(int irq)
{
    uint32_t now, t; int k;
    if (X.hw != HW_KEYED || !X.cw || X.in_pump || X.unkeying) { if (irq && X.in_pump) tx_cw_defer_pump++; return; }
    now = cw_us();
    if (!edge_due(now)) {                   /* (v21: nothing to send - in_pump is not taken, so the interrupt is never kept out for nothing) */
        if (!irq && X.keyed_by == KB_BKIN && X.bkin_ms && !X.cwdown && !cw_edge_peek(&t, &k) && (int32_t)(now - X.t_up_us) >= (int32_t)(X.bkin_ms * 1000u)) X.bk_due = 1;
        /* (v21b: signed - the interrupt may send a key-up after `now` was read: t_up_us is then LATER than now, and the unsigned
         * difference wrapped to ~4295 s, un-keying the break-in at once instead of 300 ms after the last element) */
        return;
    }
    if (irq && (!X.cw_irq || tx_link_main || dl_hsk0())) {        /* (the main loop's pump sends it: at most its pass later) */
        rt_prof_cw_late[rt_prof_cur % RT_P_N]++;
        if (tx_link_main) tx_cw_defer_link++; else if (X.cw_irq) tx_cw_defer_hsk++;
        return;
    }
    X.in_pump = 1;
    while (X.hw == HW_KEYED && cw_edge_peek(&t, &k)) {
        uint32_t w;
        if ((int32_t)(now - (t + X.cw_delay_us)) < 0) break;     /* (break-in: every edge later by the key-up time, spacing kept) */
        if (irq && dl_hsk0()) break;                            /* (a reply waits: the main loop reads it, then sends) */
        cw_edge_pop();
        if (k == X.cwdown) continue;
        w = X.w_tx3 | (k ? W00_KEY : 0u);                        /* stock: 00A10516 / 00800516 */
        if (put(w)) { snprintf_(X.dwhy, sizeof X.dwhy, "CW key word %08x not taken by the IF-DSP link", w); drop_irq(O705_TXR_DSP); break; }
        { uint32_t late = now - (t + X.cw_delay_us); if (late > tx_cw_late_max_us[irq != 0]) tx_cw_late_max_us[irq != 0] = late; tx_cw_late_hist[irq != 0][late >= 3000u ? 3 : late / 1000u]++; }   /* 20261216v01 */
        X.cwdown = (uint8_t)k; X.w00key = w; X.cw_keys++;             /* (the 200 ms refresh + TXERR poll go on: t_w00 untouched) */
        t_cwkey = tick_ms;                                            /* 20261216v01: (a key word within the refresh period: no refresh word) */
        if (irq) X.cw_irq_keys++;
        if (!k) X.t_up_us = t + X.cw_delay_us;
    }
    X.in_pump = 0;
}
void tx_cw_pump(void) { txa_pump(); cw_pump(0); }       /* rtcore_poll + the UI's api_sample(): never from inside a transfer of the transmitter */
static void cw_pump_irq(void) { cw_pump(1); }
static void mic_poll(void)
{
    uint8_t m = mic_st;
    tx_dbg_mic = (uint8_t)(m | mic_ok << 1);
    if (!mic_ok) { if (m && !X.mic_note) { X.mic_note = 1; log_printf("tx: mic PTT reads pressed at power-on: ignored until released"); } return; }
    if (!m && X.st == 2 && X.keyed_by == KB_MIC && X.hw == HW_KEYED && tick_ms - X.t_on < MIC_MIN_KEY) {    /* v15: the minimum key time */
        if (!X.mic_held) { X.mic_held = 1; X.mic_short++; log_printf("tx: mic PTT released %u ms after the key: held to the minimum key time (%u ms)", tick_ms - X.t_on, MIC_MIN_KEY); }
        return;                             /* (neither the release event nor the un-key yet: looked at again after the time) */
    }
    if (m) X.mic_held = 0;
    if (m != X.mic_sent) {
        struct o705_key e = { O705_KEY_MICPTT, (uint8_t)(m ? O705_KEY_PRESS : O705_KEY_RELEASE), 0 };
        if (rt_event(O705_EV_KEY, &e, sizeof e)) X.mic_sent = m;
    }
    if (!m && X.st == 2 && X.keyed_by == KB_MIC && X.hw == HW_KEYED) unkey(0, "mic PTT released");
}
/* v02 (radio v01: a release thump, -39 dBm at ~250 Hz audio = ~0.1 W PEP at 10 %, the owner's meter to full scale): the main loop sent
 * the mute up to one pass (and longer while the UI draws) after the line released, the click was modulated meanwhile. Now the 1 kHz
 * interrupt sends it (unless the main loop is inside an IF-DSP link transfer or a reply waits: then the next tick, or the main loop's
 * pass), and the IF-DSP (25B) delays the mic term by 20 ms in front of the mute: the click is muted before it leaves the delay line. */
/* 20261216v05: the Bluetooth headset PTT in the main loop (see btptt_irq): its logical state (bt_lat) -> EV_KEY BTPTT for the
 * application, and the RT-core's own un-key when it stops asking. One-touch: a debounced press toggles; an ON that is not keyed within
 * BT_KEY_WAIT (TX disabled, not armed, refused) or a transmission that ended by itself (time-out, an interlock, the screen) drops it, so
 * the next press always means "transmit". */
static void bt_poll(void)
{
    uint8_t p = (uint8_t)(tx_bt_link && bt_mode && bt_ok && bt_st), want = bt_lat;
    int keyed = X.st == 2 && X.keyed_by == KB_BT;
    if (!tx_bt_link || !bt_mode) want = 0;
    else if (bt_mode == 1) want = p;
    else {
        if (p && !bt_prev) want = (uint8_t)!bt_lat;
        if (want && bt_lat && !keyed && (bt_kept || tick_ms - bt_t_lat > BT_KEY_WAIT)) want = 0;
    }
    bt_prev = p;
    if (want != bt_lat) {
        bt_lat = want; bt_t_lat = tick_ms; if (!want) bt_kept = 0;
        log_printf("tx: Bluetooth headset PTT %s (%s)", want ? "ON" : "off", bt_mode == 2 ? "one-touch" : bt_mode == 1 ? "level" : "off");
    }
    if (bt_lat != bt_sent) {
        struct o705_key e = { O705_KEY_BTPTT, (uint8_t)(bt_lat ? O705_KEY_PRESS : O705_KEY_RELEASE), 0 };
        if (rt_event(O705_EV_KEY, &e, sizeof e)) bt_sent = bt_lat;
    }
    if (!bt_lat && keyed && X.hw == HW_KEYED) unkey(0, !tx_bt_link ? "Bluetooth headset gone" : bt_mode == 2 ? "Bluetooth headset PTT (one-touch) off" : "Bluetooth headset PTT released");
    tx_dbg_bt = (uint8_t)(bt_st | bt_ok << 1 | bt_lat << 2 | tx_bt_link << 3);
}
void tx_bt_set(int link, int mode, unsigned tot_s)
{
    bt_tot_s = tot_s >= 10u && tot_s <= 600u ? tot_s : 180u;
    bt_mode = (uint8_t)(link && mode >= 0 && mode <= 2 ? mode : 0);
    if (!link && tx_bt_link) {
        tx_bt_link = 0;
        if (X.st == 2 && X.keyed_by == KB_BT) unkey(O705_TXR_ABORT, "Bluetooth headset gone");    /* (main loop: at once; the interrupt already dropped the RF) */
        bt_poll();
        return;
    }
    tx_bt_link = (uint8_t)(link != 0);
}
int tx_bt_active(void) { return bt_lat || (X.st == 2 && X.keyed_by == KB_BT); }
int tx_bt_describe(char *o, int cap)
{
    return snprintf_(o, cap, "PTT %s, line %s, %s, keys %u, edges %u, time-out %u s", bt_mode == 2 ? "one-touch" : bt_mode == 1 ? "level" : "off",
                     !tx_bt_link ? "-" : !bt_ok ? "not seen low yet" : bt_st ? "pressed" : "released", bt_lat ? "asks for TX" : "idle", bt_keys_n, bt_edges,
                     (bt_tot_s < X.timeout_s ? bt_tot_s : X.timeout_s));
}
static volatile uint8_t rm_busy;            /* v02: the main loop is inside relmute_do (the interrupt keeps out) */
static void relmute_do(int irq)
{
    int want;
    if (X.hw != HW_KEYED || !X.voice || X.keyed_by != KB_MIC || X.unkeying || X.tone || mic_blank_on) return;   /* (the switching window: v15 rules) */
    if (irq && (rm_busy || tx_link_main || X.in_pump || (!mic_raw) == X.relmute || dl_hsk0())) return;   /* (v02: the interrupt: nothing to do, or the link is the main loop.s) */
    if (!irq) { rm_busy = 1; __asm__ volatile("" ::: "memory"); }   /* (the barrier: X.relmute is read after the interrupt is kept out) */
    want = !mic_raw;
    if (!want && X.relmute && tick_ms - mic_t < MIC_DEB_ON) want = 1;   /* v03: contact bounce: the mute is lifted only once the line reads pressed for 20 ms */
    if (want != X.relmute) {
        X.relmute = (uint8_t)want;
        if (put(k7e07())) X.relmute = (uint8_t)!want;               /* (tried again in the next tick / pass) */
        else if (want) { uint32_t l = tick_ms - mic_rel_t; X.relmute_n++; if (irq) X.relmute_irq++; if (l > X.relmute_lat) X.relmute_lat = l; if (!X.relmute_said) X.relmute_log = 1; }
    }
    if (!irq) { __asm__ volatile("" ::: "memory"); rm_busy = 0; }
}
static void relmute_poll(void)              /* v21: the mic PTT's release step is on the audio conductor (SM p81): mute the mic term at the RAW release */
{
    relmute_do(0);
    if (X.relmute_log && !X.relmute_said) { X.relmute_said = 1; log_printf("tx: mic PTT line released (raw): mic muted in the IF-DSP (7E 07 %02X %02X) ahead of the un-key", X.gthr, (unsigned)(w7e07() & 0xFFu)); }
}
static void bkin_key(uint32_t t);
static void bkin_poll(void)
{
    uint32_t t; int k;
    if (X.hw == HW_KEYED && X.bk_due) { X.bk_due = 0; log_printf("tx: CW break-in: %u ms after the last element: un-keyed", X.bkin_ms); unkey(0, 0); return; }
    X.bk_due = 0;
    if (X.hw != HW_IDLE) return;
    if (X.st != 1 || !X.bkin_ms) { if (X.st != 2) cw_edge_flush(); return; }     /* (no break-in: the paddle keys nothing until PTT) */
    if (!cw_edge_peek(&t, &k)) return;
    if (!k) { cw_edge_pop(); return; }
    if ((int32_t)(tick_ms - X.arm_dead) > 0) {
        static uint32_t n;
        cw_edge_flush();
        if (!(n++ & 15)) log_printf("tx: CW break-in: paddle ignored, the armed lease ran out (no TX_HEARTBEAT for %u ms)", BKIN_LEASE);
        return;
    }
    if (S.pend) return;                                           /* 20261218v29: the TX delay runs (tx_poll keys) */
    X.hb_ms = BKIN_LEASE; X.hb_dead = tick_ms + BKIN_LEASE + 2000u;
    S.dly = (uint16_t)(S.out ? send_delay(vfo_tx_hz()) : 0u);    /* 20261218v29: the TX delay of this key-up */
    X.hb_dead += S.dly;
    bkin_key(t);
}
static void bkin_post(uint32_t t);
static void bkin_key(uint32_t t)            /* 20261218v29: (from bkin_poll) the key-up of a CW break-in over whose first edge came at t */
{
    int r;
    r = key_up();
    if (r == KEY_PEND) { X.keyed_by = KB_BKIN; pend_start(KB_BKIN, 0, t); return; }   /* 20261218v29: the TX delay runs */
    if (r) { cw_edge_flush(); set_st(0, r, X.why); return; }
    bkin_post(t);
}
static void bkin_post(uint32_t t)           /* (the key-up done: the first element now, the rest keep their spacing) */
{
    X.hb_dead = tick_ms + BKIN_LEASE;
    X.keyed_by = KB_BKIN; X.bk_keys++;
    X.cw_delay_us = cw_us() - t;                                  /* the first element starts now; the rest keep their spacing */
    if (X.cw_delay_us > 500000u + 1000u * S.dly) { X.cw_delay_us = 0; cw_edge_flush(); }   /* (20261218v29: + the TX delay) */
    X.t_up_us = cw_us();
    X.cw_irq = 1;                                                 /* v21: from here the 1 kHz interrupt sends the due key words */
    if (X.hw == HW_KEYED) set_st(2, 0, "keyed (CW break-in)");
    tx_cw_pump();
}
/* 20261218v29: the SEND jack in the main loop - the key-up waiting for its TX delay (a state, never a wait: the delay may be 500 ms),
 * the input's logical state -> EV_KEY SEND for the application, the RT-core's own un-key when the jack opens */
static void send_pend_poll(void)
{
    const char *c; int rs, r;
    if (!S.pend) return;
    rs = !X.enable ? O705_TXR_BAN : (int32_t)(tick_ms - X.hb_dead) > 0 ? O705_TXR_NOLEASE : 0;
    c = !X.enable ? "TX disabled" : X.st != 2 ? "the transmission was ended" : X.hw != HW_SETUP ? "transmitter state changed" : rs ? "PTT lease lost (no heartbeat)" : 0;
    if (c) { send_cancel(c); if (X.st == 2) set_st(rs ? 0 : 1, rs, c); return; }
    if (tick_ms - S.t_pend < S.pend_dly) return;
    S.pend = 0;
    log_printf("tx: TX delay over (%u ms after SEND closed): the TX request", tick_ms - S.t_pend);
    r = key_fin();                          /* (a failure: key_fail gave the receiver back, TRAS low, state 0 with the reason) */
    if (r) { if (S.pend_kb == KB_BKIN) cw_edge_flush(); if (X.st == 2) set_st(0, r, X.why); return; }
    if (S.pend_kb == KB_BKIN) bkin_post(S.t_edge); else (void)ptt_post(S.pend_rsv);
}
void tx_send_hook(void)                     /* 20261218v29: main.c, between the long main-loop participants (top level only, never inside a
                                             * draw): a key-up whose TX delay is over goes now, not one whole pass later */
{
    if (!S.pend || tx_link_main) return;
    send_pend_poll();
    if (X.dirty) state_ev();
}
static void send_poll(void)
{
    uint8_t m = (uint8_t)send_asks();
    if (!send_ok && send_st && !S.note) { S.note = 1; log_printf("tx: SEND jack reads closed at power-on: ignored until seen open"); }
    if (m != S.sent) {
        struct o705_key e = { O705_KEY_SEND, (uint8_t)(m ? O705_KEY_PRESS : O705_KEY_RELEASE), 0 };
        if (rt_event(O705_EV_KEY, &e, sizeof e)) S.sent = m;
    }
    if (!m && X.st == 2 && X.keyed_by == KB_SEND && X.hw == HW_KEYED) { log_printf("tx: SEND jack open (SENI low %u ms): un-key", tick_ms - send_t); unkey(0, "SEND jack open"); }
}

/* ------------------------------------------------------------------ main loop */
void tx_poll(void)
{
    uint32_t now = ms_now();
    tx_cw_pump();
    if (mon_dump && X.hw != HW_KEYED) mon_dump_step();   /* v25: one line of the last un-key's monitor report a pass */
    relmute_poll();                         /* v21: before mic_poll (the un-key follows only after the 50 ms release debounce) */
    mic_poll();
    bt_poll();                              /* 20261216v05: the Bluetooth headset PTT */
    mic_poll_slot();                        /* 20261219v15: the current MIC gain slot to the application (txmicslot) */
    send_poll();                            /* 20261218v29: the SEND jack input */
    send_pend_poll();                       /* 20261218v29: a key-up waiting for its TX delay */
    micbs_poll();                          /* v22: MICBS held while TX is enabled in a voice mode */
    pocv_poll();                           /* 20261228: POCV held in receive (the APC gain bus parked high: full power within ms of the key) */
    bkin_poll();
    tx_con_poll();
    if (X.hw == HW_DROPPED) {
        static const char *const nm[] = { "-", "ban", "band", "PLL unlock", "PA supply", "PA temperature / thermistor", "reflected power (SWR)",
                                          "PA current", "time-out", "sub-CPU silent (no FD 31 answer for 350 ms)", "PTT lease (heartbeat) lost", "fault",
                                          "IF-DSP (TXERR / silent)", "state", "abort" };
        int r = X.drop;
        tx_dbg_drop = (uint8_t)r;
        char b[160];                        /* v14: the whole reason in one log line ("[t] tx: OFF: " + this < 200, log.c) */
        if (X.dwhy[0]) snprintf_(b, sizeof b, "interlock (main loop): %s", X.dwhy);    /* v14: found by the main loop, with its detail */
        else snprintf_(b, sizeof b, "interlock (timer IRQ): %s", r < 15 ? nm[r] : "?");
        X.dwhy[0] = 0;
        unkey(r ? r : O705_TXR_FAULT, b);
    }
    if (X.hw == HW_KEYED) {
        int win;
        ka_service();                       /* v25: the FD 31 keep-alive first, independent of the monitor and the scope */
        if (P.idw_req && !X.unkeying) { P.idw_req = 0; pa_fold(); if (X.hw != HW_KEYED) return; }   /* 20261221: the drain current guard */
        txa_pump();
        if ((txa_src || txa_mix()) && !X.unkeying && txa_done()) { unkey(0, 0); log_printf("tx: the transmit stream ended (eos): un-keyed"); return; }   /* 20261218: a burst ends by itself */
        if (X.btg_sent != 0xFFu && X.btg_sent != rx_bt_mic_db() && !X.unkeying && !put(W7E_BTG | rx_bt_mic_db())) X.btg_sent = (uint8_t)rx_bt_mic_db();   /* 20261216v07: MENU > Headset > Mic gain while keyed */
        mon_dump = 0;                       /* v25: keyed again: the last un-key's monitor lines are dropped (their words were reset) */
        if (X.scope_tx) drain_ka();         /* 20261216v01: frames waiting: read one at a time, keep-alive between (forwarded below) */
        win = fr_window();
        if (now - X.t_w00 >= dsp_ms && (win || now - X.t_w00 >= dsp_ms + FR_WAIT_MS)) {   /* refresh the wanted key word; TXERR watch (23I / 23J / 23K) (20261216v01: in the frame window) */
            uint32_t v; uint8_t pv; uint32_t c0 = sect_in(RT_P_TXREF, &pv);
            X.t_w00 = now;
            /* 20261216v01: CW - a key word (word 00 itself) went out within the refresh period: no refresh word, the TXERR poll as always
             * (fw-iq/tx_with_stream cw_keying: a refresh of the key-DOWN word landed between the paddle and the PTT-off un-key; while
             * keying it only doubled the link traffic) */
            int w00_recent = X.cw && tick_ms - t_cwkey < dsp_ms;
            if (!w00_recent && put_w00key()) { if (X.hw == HW_KEYED) { snprintf_(X.dwhy, sizeof X.dwhy, "refresh word %08x not taken by the IF-DSP link", X.w00key); drop_irq(O705_TXR_DSP); } }
            else if (ifd_dbg_raw(0xE0000012u, &v)) {                    /* the answer: the first class-0 word of the next blocks */
                int got = 0, any0 = 0;
                X.mon_polls++;
                for (int k = 0; k < 6 && !got; k++) {
                    if (k && !ifd_poll_raw(&v)) break;
                    if (ifd_is_scope_hdr(v)) { tx_link_main++; ifd_reply(v); tx_link_main--; ka_pre(); continue; }      /* v22: a panorama frame (transmit monitor): read it, then the answer (v25: keep-alive; 20261216v01: early) */
                    if ((v >> 28) == 2u) { (void)cl_take(v); continue; }
                    if ((v >> 28) != 0u) continue;
                    any0 = 1;
                    if (cl_take(v)) continue;                            /* (20261216v01: cl_take - TXERR, t_dsp, the monitor's flags, as before) */
                    got = 1;
                }
                if (!any0) { static uint32_t n; if (!(n++ & 3)) log_printf("tx: E0000012 answer not class 0: %08x", v); }
                if (got && X.voice && X.hw == HW_KEYED) {            /* v16: the 23O microphone debug words (read only, as E0000012) */
                    X.mon_late = X.pk300_ok == 1 && tick_ms - X.t_on > MON_EARLY_MS;
                    if (X.mon_late) { X.late_polls++; if (X.mon_vox) X.late_vox++; }     /* v17: the voice detector after the first 300 ms */
                    X.mon_odd = (uint8_t)(X.mon_polls & 1u);
                    if (X.mon_step == 0xFFu && tx_mon_keyed) { X.mon_step = 0; t_monw = tick_ms; }   /* (v05: only with `tx mon on`) v25: a batch starts (not restarted while one runs); mon_batch() reads MON_PER_PASS words a pass */
                }
            }
            sect_out(RT_P_TXREF, c0, pv);
        }
        if (X.hw == HW_KEYED && X.mon_step != 0xFFu && X.scope_tx) drain_ka();   /* 20261216v01: (outside the monitor pass) */
        if (X.hw == HW_KEYED && X.mon_step != 0xFFu && (fr_window() || tick_ms - t_monw >= FR_WAIT_MS)) {   /* v25: bounded (the keep-alive below is not delayed by ~200 ms any more); 20261216v01: in the frame window */
            uint8_t pv; uint32_t c0 = sect_in(RT_P_TXMON, &pv); mon_batch(); sect_out(RT_P_TXMON, c0, pv);
        }
        if (X.hw == HW_KEYED && X.voice && !X.pk300_ok && tick_ms - X.t_on >= MON_EARLY_MS) {     /* v17: E000001C at key + 300 ms = the
                                                                    * peak of the first 300 ms (23O cannot reset it while keyed) */
            uint32_t d;
            X.pk300_ok = 2;
            if (dbg_val(0xE000001Cu, &d) && !(d >> 31)) { X.pk300 = d; X.pk300_t = tick_ms - X.t_on; X.pk300_ok = 1; X.mon_peak = d; X.mon_dbg |= 1; }
        }
        ka_service();                       /* v25: (was the inline ANA_MS block) after the monitor too */
        /* v05 (radio 20261215v04: the S-meter at full scale after every transmission): the EV_TX_STATE 2 goes out BEFORE the first TX
         * EV_METER. v12..v04 sent the meter first in the key's pass (state_ev at the end of tx_poll): the application, still in state 1,
         * took that record (s_raw 0, dbm_x10 0 = 0 dBm) for an S reading - the hidden S needle ran to full scale for the whole
         * transmission and was shown there at the release (the meter widget back from Po to S). No TX meter before the state is out. */
        if (X.hw == HW_KEYED && X.dirty) state_ev();
        if (X.hw == HW_KEYED && X.sent_st == 2 && now - X.t_meter >= 100u) {
            struct o705_meter m; int g = BT(X.band, 5); unsigned rho = rho10(X.forl, X.refl, g);
            X.t_meter = now;
            memset(&m, 0, sizeof m);
            m.po_x10w = (uint16_t)(po_disp_mw(X.forl, tgrp(X.band), X.hz) / 100u);   /* 20261221: corrected per band row (po_k); v80: group 1's Po points on 4 m (tbl4m) */ m.swr_x100 = (uint16_t)swr100(rho); m.alc = X.alc;
            m.id_ma = (uint16_t)(X.idl * 1000u / 780u); m.vd_mv = (uint16_t)(X.vdl * 1000u / 53u); m.vin_mv = O705_NA16; m.iin_ma = O705_NA16;
            m.thml_x10c = (int16_t)X.thml;
            rt_event(O705_EV_METER, &m, sizeof m);
        }
        if (X.hw == HW_KEYED && X.scope_tx) { uint8_t pv; uint32_t c0; drain_ka(); c0 = sect_in(RT_P_TXSCOPE, &pv); tx_link_main++; rx_scope_tx_poll(now); tx_link_main--; sect_out(RT_P_TXSCOPE, c0, pv); ka_service(); }   /* (20261216v01: what waits read by drain_ka first) */   /* v22: the transmit monitor frames -> the scope ring (v25: keep-alive after) */
    }
    if (X.dirty) state_ev();
}
/* ------------------------------------------------------------------ v13: the service console's transmit client (`tx ...`). It is one
 * more API client: every action goes through tx_command() / tx_setting() / rx_command() exactly as a TX_ARM / PTT / TX_HEARTBEAT /
 * SETTINGS_PUT / SET_MODE of the application would (txenable, the checks, the interlocks in the IRQ, the lease) - no bypass. A keyed
 * console transmission is PTT(on, 500 ms) renewed by TX_HEARTBEAT from the main loop (tx_con_poll) until its time is over (max 10 s),
 * then PTT off; a stalled main loop loses the lease in the timer interrupt like any client. */
static struct { uint8_t keyed, mode, pct, cwdown; uint32_t t_end, t_hb, last_st, last_detail; char last[64]; } K = { 0, TXMODE_TUNE, 10, 0, 0, 0, 0, 0, "" };
static const char *const rsn[] = { "-", "TX not enabled", "outside the armed / a ham band", "PLL unlock", "PA supply", "PA temperature / thermistor",
                                   "reflected power (SWR)", "PA current", "time-out", "sub-CPU", "lease lost (heartbeat)", "fault", "IF-DSP (no TX / TXERR / silent)",
                                   "state (not armed / receiver / mode)", "abort" };
static const char *rname(int r) { if (r == O705_TXR_BAND && pmr_hz(vfo_tx_hz()) && !tx_pmr) return "TX blocked: PMR446 - MENU > Receiver > PMR446 TX to unlock (not legal with this radio in the EU)"; return r >= 0 && r < 15 ? rsn[r] : "?"; }
static int con_arm(uint8_t mode)
{
    struct o705_tx_arm a; int d = 0, b = ham_of(vfo_tx_hz()), st;
    memset(&a, 0, sizeof a);
    a.band_lo_hz = b >= 0 ? ham_tab()[b].lo : vfo_tx_hz(); a.band_hi_hz = b >= 0 ? ham_tab()[b].hi : vfo_tx_hz(); a.power_max_pct = K.pct; a.mode = mode;
    st = tx_command(O705_MSG_TX_ARM, (const uint8_t *)&a, sizeof a, &d);
    K.last_st = (uint32_t)st; K.last_detail = (uint32_t)d;
    return st == O705_OK ? 0 : (d ? d : 0x100 + st);
}
static int con_key(uint8_t mode, uint32_t secs, char *o, int cap)
{
    struct o705_ptt q = { 1, O705_PTT_SRC_SCREEN, 500 }; int r, d = 0, st;
    if (secs < 1u || secs > 10u) return snprintf_(o, cap, "tx: refused: 1..10 s");
    if (X.st == 2) return snprintf_(o, cap, "tx: refused: already transmitting (tx off first)");
    if ((r = con_arm(mode))) {
        snprintf_(K.last, sizeof K.last, "ARM refused: %s", r >= 0x100 ? "bad request" : rname(r));
        return snprintf_(o, cap, "tx: %s%s%s", K.last, X.why[0] ? " - " : "", X.why);
    }
    st = tx_command(O705_MSG_PTT, (const uint8_t *)&q, sizeof q, &d);
    if (st != O705_OK) { snprintf_(K.last, sizeof K.last, "PTT refused: %s", rname(d)); return snprintf_(o, cap, "tx: %s (%s)", K.last, X.why); }
    K.keyed = 1; K.cwdown = 0; K.t_end = tick_ms + 1000u * secs; K.t_hb = tick_ms;
    snprintf_(K.last, sizeof K.last, "keyed %u s", secs);
    { const char *wn = txwarn(X.flags); return snprintf_(o, cap, "tx: ON %s %u Hz power %u %% for %u s (%s)%s%s", mode == TXMODE_TUNE ? "TUNE" : "mode", vfo_tx_hz(), K.pct,
                     secs, X.hw == HW_KEYED ? "keyed" : "?", wn[0] ? ", WARNING: " : "", wn); }   /* v19: warned, not refused */
}
/* 20261227 (rtcore/rec.c `tx play`): 0 = a play may key now, else the refusal text's length in o */
int tx_play_ok(char *o, int cap)
{
    if (!X.enable) return snprintf_(o, cap, "tx: refused: TX enable is off (tx enable on)");
    if (X.st == 2 || X.hw != HW_IDLE) return snprintf_(o, cap, "tx: refused: already transmitting (tx off first)");
    if (K.mode != O705_MODE_USB && K.mode != O705_MODE_LSB) return snprintf_(o, cap, "tx: refused: tx play only in usb / lsb (tx mode usb|lsb)");
    return 0;
}
int tx_play_key(uint32_t secs, char *o, int cap) { return con_key(K.mode, secs < 1u ? 1u : secs > 10u ? 10u : secs, o, cap); }   /* (the stream is open: key_up takes it) */
static void con_off(const char *why)
{
    struct o705_ptt q = { 0, 0, 0 }; int d = 0;
    K.keyed = 0; K.cwdown = 0;
    if (X.st == 2) (void)tx_command(O705_MSG_PTT, (const uint8_t *)&q, sizeof q, &d);
    snprintf_(K.last, sizeof K.last, "%s", why);
}
static void tx_con_poll(void)               /* tx_poll: the console's lease, its time, the CW key held for `tx key` in CW */
{
    int d = 0;
    if (!K.keyed) return;
    if (X.st != 2) { K.keyed = 0; snprintf_(K.last, sizeof K.last, "ended by the RT-core: %s", rname(X.reason)); return; }
    if ((int32_t)(tick_ms - K.t_end) >= 0) { con_off("time over: PTT off"); return; }
    if (tick_ms - K.t_hb >= 150u) { K.t_hb = tick_ms; (void)tx_command(O705_MSG_TX_HEARTBEAT, 0, 0, &d); }
    if (X.cw && X.hw == HW_KEYED && !X.cwdown) {                   /* `tx key` in CW: the key held down (the key word as the keyer's) */
        uint32_t w = X.w_tx3 | W00_KEY;
        if (put(w)) { snprintf_(X.dwhy, sizeof X.dwhy, "CW key word %08x not taken by the IF-DSP link", w); drop_irq(O705_TXR_DSP); return; }
        X.cwdown = 1; X.w00key = w; K.cwdown = 1;
    }
}
static int con_status(char *o, int cap)
{
    int n, g = BT(X.band, 5); unsigned rho = rho10(X.forl, X.refl, g);
    n = snprintf_(o, cap, "tx: %s (hw %u), TX enable %s, %u Hz, receiver mode %u, console mode %s power %u %%, last: %s; RT-core reason %u = %s%s%s\n",
                  X.st == 2 ? "ON" : X.st == 1 ? "ARMED" : "off", X.hw, X.enable ? "ON" : "off", X.rx_hz, X.rx_mode,
                  K.mode == TXMODE_TUNE ? "tune" : K.mode == O705_MODE_USB ? "usb" : K.mode == O705_MODE_LSB ? "lsb" : K.mode == O705_MODE_CW ? "cw" : K.mode == O705_MODE_AM ? "am" : "fm",
                  K.pct, K.last[0] ? K.last : "-", X.reason, rname(X.reason), X.why[0] ? " - " : "", X.why);
    if (n < cap && !X.pocorr)   /* 20261228 (issue 16): the bench correction off (default) - the raw Po */
        n += snprintf_(o + n, cap - n, "tx: Po %u.%u W (raw), SWR %u.%02u, ALC %u, Id %u mA, Vd %u mV, THML %u (FORL %u REFL %u IDL %u)%s\n",
                       po_mw(X.forl, tgrp(X.band)) / 1000u, po_mw(X.forl, tgrp(X.band)) / 100u % 10u, swr100(rho) / 100u, swr100(rho) % 100u, X.alc, X.idl * 1000u / 780u,
                       X.vdl * 1000u / 53u, X.thml, X.forl, X.refl, X.idl, X.st == 2 ? "" : " (last values)");
    else if (n < cap) n += snprintf_(o + n, cap - n, "tx: Po %u.%u W (raw %u.%u W x %u.%03u, 20261222v98 Siglent table), SWR %u.%02u, ALC %u, Id %u mA, Vd %u mV, THML %u (FORL %u REFL %u IDL %u)%s\n",
                                po_disp_mw(X.forl, tgrp(X.band), X.hz) / 1000u, po_disp_mw(X.forl, tgrp(X.band), X.hz) / 100u % 10u, po_mw(X.forl, tgrp(X.band)) / 1000u, po_mw(X.forl, tgrp(X.band)) / 100u % 10u,
                                po_k(X.hz, po_mw(X.forl, tgrp(X.band))) / 1000u, po_k(X.hz, po_mw(X.forl, tgrp(X.band))) % 1000u, swr100(rho) / 100u, swr100(rho) % 100u, X.alc, X.idl * 1000u / 780u,
                                X.vdl * 1000u / 53u, X.thml, X.forl, X.refl, X.idl, X.st == 2 ? "" : " (last values)");
    if (n < cap) n += snprintf_(o + n, cap - n, "tx: debug attenuation (tx att) %u dB, 7E 05 00 LL of the last key %d dB\n", att_dbg, att_last == 0xFFFFFFFFu ? -1 : (int)att_last);   /* v03 */
    if (n < cap) n += snprintf_(o + n, cap - n, "tx: PA protection: 4 m cap here %u %%, current fold %s%u %% (at %u Hz), folds %u%s\n", cap4m_pct(X.st == 2 ? X.hz : vfo_tx_hz()),
                                P.fold ? "" : "none ", P.fold, P.fold_hz, P.folds, P.idle ? ", IDLE key (no drive)" : "");   /* 20261221 */
    if (n < cap) n += snprintf_(o + n, cap - n, "tx: word 00 log (newest last):");
    for (uint32_t i = w00_n > 16u ? w00_n - 16u : 0u; i < w00_n && n < cap; i++) n += snprintf_(o + n, cap - n, " %u:%08x", w00_t[i & 15u], w00_log[i & 15u]);
    if (n < cap) n += snprintf_(o + n, cap - n, "\n");
    if (n < cap) n += tx_describe(o + n, cap - n);
    if (n < cap) { n += snprintf_(o + n, cap - n, "\ntx: "); if (n < cap) n += mon_cessb(o + n, cap - n); }   /* 20261225 (issue 12) */
    if (n < cap) { n += snprintf_(o + n, cap - n, "\ntx: %s", X.st == 2 && X.voice ? "" : "(last voice TX) "); if (n < cap) n += mon_text(o + n, cap - n, 1); }   /* v15 */
    return n;
}
static const char *kb_name(uint8_t k)
{ return k == KB_BKIN ? "break-in" : k == KB_MIC ? "mic PTT" : k == KB_EXT ? "external session" : k == KB_BT ? "Bluetooth headset" : k == KB_SEND ? "SEND" : "PTT"; }
static int send_describe(char *o, int cap)  /* 20261218v29: `tx send` (also `send`) */
{
    int n = snprintf_(o, cap, "tx: SEND jack: output (sendout) %s, input (sendin) %s, TX delay HF %u / 50 MHz %u / 144 MHz %u / 430 MHz %u ms, transverter (txdelayx) %u ms%s\n",
                      S.out ? "on" : "off", S.in ? "on" : "off", S.d[0], S.d[1], S.d[2], S.d[3], S.dx, S.dx ? "" : " (none)");
    if (n < cap) n += snprintf_(o + n, cap - n, "tx: TRAS %s%s; SENI raw %u debounced %u%s%s, edges %u\n", tras_on ? "high (SEND closed by us)" : "low",
                                S.pend ? " - key-up waiting for the TX delay" : "", send_raw, send_st,
                                tras_on ? " (ignored: TRAS is ours, TXIO held low by us)" : "", !send_ok ? " (not seen open since power-on: ignored)" : send_asks() ? " (asks for TX)" : "", send_edges);
    if (n < cap) n += snprintf_(o + n, cap - n, "tx: aviation band 108-137 MHz: TX %s (txair)\n", S.air ? "UNLOCKED" : "blocked");
    if (n < cap) n += snprintf_(o + n, cap - n, "tx: last key-up: TX delay %u ms (%s), %s by %s; SEND keys %u, key-ups cancelled in the TX delay %u",
                                S.dly, S.x_used ? "transverter" : send_gname[S.grp], X.st == 2 ? "keyed" : "last keyed", kb_name(X.keyed_by), S.keys, S.cancels);
    return n;
}
int tx_console(const char *arg, char *o, int cap)
{
    char w[8]; int i = 0; uint32_t v = 0; const char *p;
    while (*arg == ' ') arg++;
    while (arg[i] && arg[i] != ' ' && i < 7) { w[i] = arg[i]; i++; }
    w[i] = 0; p = arg + i; while (*p == ' ') p++;
    { const char *q = p; while (*q >= '0' && *q <= '9' && v < 100000u) v = v * 10u + (uint32_t)(*q++ - '0'); if (*q && *q != ' ') v = 0xFFFFFFFFu; if (q == p) v = 0xFFFFFFFFu; }
    if (!strcmp(w, "send")) return send_describe(o, cap);         /* 20261218v29: the SEND jack */
    if (!strcmp(w, "pocorr")) {                                    /* 20261222v94: the Po meter correction table and its coverage; 20261228 (issue 16): on|off (txpocorr, default off) */
        char t[16];
        if (*p && strcmp(p, "on") && strcmp(p, "off")) return snprintf_(o, cap, "tx: usage: tx pocorr [on|off] (the Po meter bench correction, display only; now %s)", X.pocorr ? "on" : "off");
        if (*p && tx_setting(!strcmp(p, "on") ? "txpocorr=1" : "txpocorr=0", 1, t, sizeof t) <= 0) return snprintf_(o, cap, "tx: Po meter correction not set");
        return pocorr_describe(o, cap);
    }
    if (!strcmp(w, "class")) {                                    /* 20261218v29: o705_tx_freq_class (api/o705api.h) of a frequency in Hz */
        uint32_t hz = 0; const char *q = p; int c;
        while (*q >= '0' && *q <= '9' && hz < 429496729u) hz = hz * 10u + (uint32_t)(*q++ - '0');
        if (q == p || *q) return snprintf_(o, cap, "tx: usage: tx class <Hz>");
        c = o705_tx_freq_class_r(hz, S.air, tx_reg);
        return snprintf_(o, cap, "tx: class %d at %u Hz: %s%s%s", c, hz, c == O705_TXC_HAM ? "TX allowed (amateur band " : c == O705_TXC_OUTSIDE ? "TX allowed outside the amateur bands (warning)" : o705_air_of(hz) ? "TX blocked (aviation band, txair=0)" : o705_notxf_if_of(hz) ? "TX blocked (no TX filter: the IF notch 37-50 MHz)" : o705_notxf_of(hz) ? "TX blocked (no TX filter path 200-390 MHz)" : "TX not possible (outside the radio's range)",
                         c == O705_TXC_HAM ? ham_tab()[ham_of(hz)].name : "", c == O705_TXC_HAM ? ")" : "");
    }
    if (!strcmp(w, "enable")) {
        char t[16]; int r;
        if (strcmp(p, "on") && strcmp(p, "off")) return snprintf_(o, cap, "tx: usage: tx enable on|off");
        r = tx_setting(!strcmp(p, "on") ? "txenable=1" : "txenable=0", 1, t, sizeof t);
        return snprintf_(o, cap, "tx: TX enable %s%s", X.enable ? "ON (RAM only: off again at power-on)" : "off", r > 0 ? "" : " (refused)");
    }
    if (!strcmp(w, "power")) {
        if (v > 100u) return snprintf_(o, cap, "tx: usage: tx power <0..100>");
        K.pct = (uint8_t)v;
        if (X.st == 2) (void)con_arm(X.mode);                   /* (while ON: TX_ARM = the power only) */
        return snprintf_(o, cap, "tx: power %u %%%s", K.pct, X.st == 2 ? " (applied now)" : "");
    }
    if (!strcmp(w, "tune")) { if (v == 0xFFFFFFFFu) return snprintf_(o, cap, "tx: usage: tx tune <1..10 s>"); return con_key(TXMODE_TUNE, v, o, cap); }
    if (!strcmp(w, "idle")) {                                     /* 20261221: the idling current (SM p.23), no drive */
        int n;
        if (v == 0xFFFFFFFFu) {
            if (!idle_last_ok) return snprintf_(o, cap, "tx: usage: tx idle <1..10 s> (TUNE with no drive: DRIV 0, POCV 0, 60 dB down; Id logged at the un-key) - no idle measurement yet");
            return snprintf_(o, cap, "tx: idle: last Id %u mA at %u Hz, FIDV %u DIDV %u%s", idle_last_ma, idle_last_hz, idle_last_f, idle_last_d, P.idle ? " (keyed now)" : "");
        }
        if (X.st == 2) return snprintf_(o, cap, "tx: refused: already transmitting (tx off first)");
        P.idle = 1;
        n = con_key(TXMODE_TUNE, v, o, cap);
        if (X.st != 2) P.idle = 0;
        else if (n < cap) n += snprintf_(o + n, cap - n, " - IDLE: no drive (DRIV %u POCV %u), FIDV %u DIDV %u, Id now %u mA", X.dac[DM][CH_DRIV], X.dac[DM][CH_POCV],
                                         X.dac[DP][CH_FIDV], X.dac[DP][CH_DIDV], idl_ma(X.idl));
        return n;
    }
    if (!strcmp(w, "bias")) {                                     /* 20261221: FIDV / DIDV by hand (RAM only) */
        unsigned a[3] = { 0, 0, 0 }; int k = 0, n = 0; const char *q = p;
        if (!*p) {
            for (int g = 0; g < 5 && n < cap; g++)
                n += bias_ovr[g].on ? snprintf_(o + n, cap - n, "tx: bias group %d: FIDV / DIDV %u / %u (tx bias, RAM; block %u / %u)\n", g, bias_ovr[g].fidv, bias_ovr[g].didv, cal_get()[0x124 + g], cal_get()[0x129 + g])
                                    : snprintf_(o + n, cap - n, "tx: bias group %d: FIDV / DIDV %u / %u (calibration block)\n", g, cal_get()[0x124 + g], cal_get()[0x129 + g]);
            return n;
        }
        while (k < 3 && *q >= '0' && *q <= '9') { unsigned x = 0; while (*q >= '0' && *q <= '9' && x < 1000u) x = x * 10u + (unsigned)(*q++ - '0'); a[k++] = x; while (*q == ' ') q++; }
        if (k == 1 && a[0] < 5u && !strcmp(q, "off")) {
            bias_ovr[a[0]].on = 0;
            if (X.hw == HW_KEYED && BT(X.band, 5) == (int)a[0]) retune_bias();
            return snprintf_(o, cap, "tx: bias group %u: back to the calibration block (FIDV / DIDV %u / %u)", a[0], cal_get()[0x124 + a[0]], cal_get()[0x129 + a[0]]);
        }
        if (k != 3 || *q || a[0] > 4u || a[1] > 255u || a[2] > 255u)
            return snprintf_(o, cap, "tx: usage: tx bias [<group 0..4> <fidv 0..255> <didv 0..255> | <group> off] (RAM only; groups 0 HF, 1 50M, 2 70M, 3 VHF, 4 UHF; ICOM's adjust value 00..FF, SM p.23)");
        bias_ovr[a[0]].on = 1; bias_ovr[a[0]].fidv = (uint8_t)a[1]; bias_ovr[a[0]].didv = (uint8_t)a[2];
        if (X.hw == HW_KEYED && BT(X.band, 5) == (int)a[0]) retune_bias();
        return snprintf_(o, cap, "tx: bias group %u: FIDV %u DIDV %u (RAM only, not written to the calibration block%s)", a[0], a[1], a[2],
                         X.hw == HW_KEYED && BT(X.band, 5) == (int)a[0] ? "; applied now" : "; from the next key-up");
    }
    if (!strcmp(w, "play")) { int rec_txplay(const char *nm, char *o, int cap); return rec_txplay(p, o, cap); }   /* 20261227: rtcore/rec.c */
    if (!strcmp(w, "key")) {
        const char *r = p; int tone = 0, n;
        while (*r >= '0' && *r <= '9') r++;
        while (*r == ' ') r++;
        if (!strcmp(r, "tone")) tone = 1; else if (!strcmp(r, "twotone")) tone = 2; else if (*r) v = 0xFFFFFFFFu;
        if (v == 0xFFFFFFFFu) return snprintf_(o, cap, "tx: usage: tx key <1..10 s> [tone|twotone] (in the mode of `tx mode`; tone = the IF-DSP's 1 kHz test tone as the source, twotone = 700 + 1900 Hz at -6 dB each: the same PEP)");
        if (K.mode == TXMODE_TUNE) return snprintf_(o, cap, "tx: refused: tx mode usb|lsb|cw|am|fm first (or tx tune)");
        if (tone && (K.mode == O705_MODE_CW || K.mode == O705_MODE_CWR)) return snprintf_(o, cap, "tx: refused: tone only in a voice mode (usb / lsb / am / fm)");
        X.tone_req = (uint8_t)tone;                                /* v17: key_up() takes it (one key-up only) */
        n = con_key(K.mode, v, o, cap);
        X.tone_req = 0;
        if (tone && n > 0 && n < cap) n += snprintf_(o + n, cap - n, !X.tone ? ", test tone NOT on" : tone == 2 ? ", TWO-TONE 700 + 1900 Hz from the start (7E 02 03 04; off at the un-key)" : ", TEST TONE 1 kHz from the start (7E 02 03 00; off at the un-key)");
        return n;
    }
    if (!strcmp(w, "mode")) {
        static const char *const nm[5] = { "usb", "lsb", "cw", "am", "fm" };
        static const uint8_t md[5] = { O705_MODE_USB, O705_MODE_LSB, O705_MODE_CW, O705_MODE_AM, O705_MODE_FM };
        struct o705_set_mode m; int k, d = 0, st;
        for (k = 0; k < 5 && strcmp(p, nm[k]); k++) { }
        if (k == 5) return snprintf_(o, cap, "tx: usage: tx mode usb|lsb|cw|am|fm");
        if (X.st == 2) return snprintf_(o, cap, "tx: refused: transmitting");
        memset(&m, 0, sizeof m); m.mode = md[k]; m.filter = md[k] == O705_MODE_FM ? 1 : 2;
        st = rx_command(O705_MSG_SET_MODE, (const uint8_t *)&m, sizeof m, &d);   /* the receiver's mode: a mode transmits only from receive in it */
        tx_rx_note(O705_MSG_SET_MODE, (const uint8_t *)&m, st);
        if (st != O705_OK) return snprintf_(o, cap, "tx: receiver mode not set (status %d)", st);
        K.mode = md[k];
        return snprintf_(o, cap, "tx: mode %s (the receiver too)", nm[k]);
    }
    if (!strcmp(w, "tone")) {                                      /* v16: the IF-DSP's 1 kHz test tone as the TX source (remote SSB checks) */
        int on = !strcmp(p, "on");
        if (!on && strcmp(p, "off")) return snprintf_(o, cap, "tx: usage: tx tone on|off (only while keyed in a voice mode)");
        if (X.st != 2 || X.hw != HW_KEYED || !X.voice || X.unkeying) return snprintf_(o, cap, "tx: refused: tone only while keyed in a voice mode (usb / lsb / am / fm)");
        if (put(on ? W7E_TONE : W7E_SRC)) return snprintf_(o, cap, "tx: word %08x not taken", on ? W7E_TONE : W7E_SRC);
        X.tone = (uint8_t)on;
        log_printf("tx: test tone %s (7E 02 %s 00)", on ? "ON" : "off", on ? "03" : "00");
        return snprintf_(o, cap, "tx: test tone %s (word %08x; off again at the un-key)", on ? "ON (IF-DSP 1 kHz)" : "off (microphone)", on ? W7E_TONE : W7E_SRC);
    }
    if (!strcmp(w, "micgain")) {                                   /* v15: as MENU > Mic gain (through the settings path) */
        char kv[20], t[16];
        if (v > 100u) return snprintf_(o, cap, "tx: usage: tx micgain <0..100> (now %u %%)", X.micg);
        snprintf_(kv, sizeof kv, "txmicgain=%u", v);
        (void)tx_setting(kv, 1, t, sizeof t);
        return snprintf_(o, cap, "tx: mic gain %u %% (word 58 byte 0 = %u)%s", X.micg, mic_byte(X.micg), X.st == 2 && X.voice ? " (applied now)" : "");
    }
    if (!strcmp(w, "bw") || !strcmp(w, "blank")) {                /* v20: SSB TX low pass edge / start-of-key mic blank (IF-DSP 23U 7E 06) */
        char kv[20], t[16]; int bw = w[1] == 'w', r;
        if (!*p) return bw ? snprintf_(o, cap, "tx: SSB TX bandwidth 100-%u Hz (7E 06 %02X %02X; tx bw 2100|2400)", X.txbw, (unsigned)(w7e06() >> 8 & 0xFFu), (unsigned)(w7e06() & 0xFFu))
                           : X.blank_auto ? snprintf_(o, cap, "tx: mic blank AUTO: until the codec input settled, %u..250 ms, then a 10 ms rise (7E 06 %02X; tx blank auto|0..200)", X.blank_ms, (unsigned)(w7e06() >> 8 & 0xFFu))
                           : snprintf_(o, cap, "tx: mic blank %u ms after the key (fixed), then a 10 ms rise (tx blank auto|0..200)", X.blank_ms);
        if (!bw && !strcmp(p, "auto")) {                            /* v22: the IF-DSP 23Y adaptive blank */
            (void)tx_setting("txblank=auto", 1, t, sizeof t);
            return snprintf_(o, cap, "tx: mic blank AUTO, minimum %u ms, maximum 250 ms (word %08x)%s", X.blank_ms, w7e06(), X.st == 2 && X.voice ? " (applied from the next key)" : " (sent with the next voice key)");
        }
        if (bw ? (v != 2100u && v != 2400u) : v > 200u) return snprintf_(o, cap, bw ? "tx: usage: tx bw 2100|2400 (now %u Hz)" : "tx: usage: tx blank auto|<0..200 ms> (now %u ms)", bw ? X.txbw : X.blank_ms);
        snprintf_(kv, sizeof kv, bw ? "txbw=%u" : "txblank=%u", v);
        r = tx_setting(kv, 1, t, sizeof t);
        if (r <= 0) return snprintf_(o, cap, "tx: %s not set", bw ? "bandwidth" : "blank");
        if (bw) return snprintf_(o, cap, "tx: SSB TX bandwidth 100-%u Hz (word %08x)%s", X.txbw, w7e06(), X.st == 2 && X.voice ? " (applied now)" : " (sent with the next voice key)");
        return snprintf_(o, cap, "tx: mic blank %u ms fixed (word %08x)%s", X.blank_ms, w7e06(), X.st == 2 && X.voice ? " (applied from the next key)" : " (sent with the next voice key)");
    }
    if (!strcmp(w, "gate")) {                                      /* v21: the IF-DSP 23W mic noise gate (7E 07) */
        char kv[20], t[16]; int r;
        if (!strcmp(p, "on") || !strcmp(p, "off")) snprintf_(kv, sizeof kv, "txgate=%u", !strcmp(p, "on"));
        else if (*p && v >= 30u && v <= 80u) snprintf_(kv, sizeof kv, "txgthr=%u", v);
        else if (*p) return snprintf_(o, cap, "tx: usage: tx gate on|off|<30..80> (threshold -dBFS after the make-up gain; now %s, -%u dBFS)", X.gate ? "on" : "off", X.gthr);
        else kv[0] = 0;
        if (kv[0] && (r = tx_setting(kv, 1, t, sizeof t)) <= 0) return snprintf_(o, cap, "tx: gate not set");
        return snprintf_(o, cap, "tx: mic noise gate %s, threshold -%u dBFS, depth 15 dB (word %08x)%s", X.gate ? "ON" : "off", X.gthr, w7e07(),
                         !kv[0] ? "" : X.st == 2 && X.voice ? " (applied now)" : " (sent with the next voice key)");
    }
    if (!strcmp(w, "eq")) {                                        /* v21: the IF-DSP 23W transmit equalizer (7E 08) */
        uint8_t on = X.eq_on; int8_t g[3] = { X.eq[0], X.eq[1], X.eq[2] }; char kv[32], t[16]; int n;
        if (*p && eq_args(p, &on, g)) return snprintf_(o, cap, "tx: usage: tx eq <low> <mid> <high> (-10..+10 dB, turns it on) | on | off");
        if (*p) { snprintf_(kv, sizeof kv, "txeq=%u,%d,%d,%d", on, g[0], g[1], g[2]); if (tx_setting(kv, 1, t, sizeof t) <= 0) return snprintf_(o, cap, "tx: equalizer not set"); }
        n = snprintf_(o, cap, "tx: equalizer ");
        if (n < cap) n += eq_text(o + n, cap - n, X.eq_on, X.eq);
        if (n < cap) n += snprintf_(o + n, cap - n, ", word %08x (low shelf 200 Hz, peak 1 kHz, high shelf 2 kHz; mic only)%s", w7e08(),
                                    !*p ? "" : X.st == 2 && X.voice ? " (applied now)" : " (sent with the next voice key)");
        return n;
    }
    if (!strcmp(w, "cessb")) {                                     /* 20261225 (issue 12): the IF-DSP 27E CESSB (7E 0E) */
        char kv[20], t[16];
        if (!strcmp(p, "on") || !strcmp(p, "off")) snprintf_(kv, sizeof kv, "txcessb=%u", !strcmp(p, "on"));
        else if (*p && v >= 1u && v <= 12u) snprintf_(kv, sizeof kv, "txcessbl=%u", v);
        else if (*p) return snprintf_(o, cap, "tx: usage: tx cessb on|off|<1..12> (level dB; now %s, %u dB)", X.cessb ? "on" : "off", X.cessb_lvl);
        else kv[0] = 0;
        if (kv[0] && tx_setting(kv, 1, t, sizeof t) <= 0) return snprintf_(o, cap, "tx: CESSB not set");
        return snprintf_(o, cap, "tx: CESSB %s, level %u dB (word %08x; voice USB / LSB only)%s", X.cessb ? "ON" : "off", X.cessb_lvl, w7e0e(),
                         !kv[0] ? "" : X.st == 2 && X.voice ? " (level now, on / off from the next key)" : " (sent with the next voice key)");
    }
    if (!strcmp(w, "mon")) {                                       /* v05: the monitor batch while keyed (diagnostics; ~16 ms bursts every refresh) */
        if (!strcmp(p, "on")) tx_mon_keyed = 1; else if (!strcmp(p, "off")) tx_mon_keyed = 0;
        else if (*p) return snprintf_(o, cap, "tx: usage: tx mon on|off (now %s)", tx_mon_keyed ? "on" : "off");
        return snprintf_(o, cap, "tx: monitor batch while keyed %s (RAM; off = the mic / limiter lines of `tx status` are not refreshed)", tx_mon_keyed ? "ON" : "off");
    }
    if (!strcmp(w, "prof")) {                                      /* 20261216v01: the main-loop profile (rtcore.c) and the CW key-word timing */
        int n = rt_prof_describe(o, cap);
        if (n < cap) n += snprintf_(o + n, cap - n, "\ntx: keep-alive gap max %u ms, monitor pass max %u ms; CW key words kept from the interrupt: link %u, reply %u, pump %u; latest key word main %u us / interrupt %u us; ticks without their interrupt %u",
                                    (unsigned)tx_dbg_ka_gap_max_ms, (unsigned)tx_dbg_pass_max_ms, (unsigned)tx_cw_defer_link, (unsigned)tx_cw_defer_hsk, (unsigned)tx_cw_defer_pump,
                                    (unsigned)tx_cw_late_max_us[0], (unsigned)tx_cw_late_max_us[1], (unsigned)tick_skips);
        return n;
    }
    if (!strcmp(w, "refresh")) {                                   /* v05: the word-00 refresh period (bench) */
        if (*p) { if (v == 0xFFFFFFFFu || v < 50u || v > 600u) return snprintf_(o, cap, "tx: usage: tx refresh <50..600 ms> (now %u ms)", dsp_ms); dsp_ms = v; }
        return snprintf_(o, cap, "tx: word-00 refresh every %u ms (RAM; default %u)", dsp_ms, DSP_MS);
    }
    if (!strcmp(w, "tbl4m")) {                                     /* 20261220v80: 4 m with group 1's Po points / power curve / drive bytes (RAM) */
        if (*p) { if (strcmp(p, "on") && strcmp(p, "off")) return snprintf_(o, cap, "tx: usage: tx tbl4m on|off (60..74.8 MHz: group 1's Po points, power curve and drive bytes while group 2's are ICOM's ROM default; RAM, on at power-on)"); tbl4m = !strcmp(p, "on"); }
        return snprintf_(o, cap, "tx: 4 m (60..74.8 MHz): tbl4m %s - Po points / power curve / drive bytes of group %d (group 2: %s / %s / %s, group 1: %s / %s / %s)",
                         tbl4m ? "on" : "off", tbl4m_on() ? 1 : 2,
                         cal_po_default(2) ? "ROM default" : "aligned", cal_curve_default(2) ? "ROM default" : "aligned", cal_drive_default(2) ? "ROM default" : "aligned",
                         cal_po_default(1) ? "ROM default" : "aligned", cal_curve_default(1) ? "ROM default" : "aligned", cal_drive_default(1) ? "ROM default" : "aligned");
    }
    if (!strcmp(w, "drv4m") || !strcmp(w, "bias4m")) {            /* 20261220v68: 4 m (60..74.8 MHz) compensation (RAM, from the next key / power change) */
        if (w[0] == 'd' && *p) { if (v > 100u) return snprintf_(o, cap, "tx: usage: tx drv4m <0..100> (DRIV counts added in 60..74.8 MHz; RAM, 0 at power-on)"); drv4m_fix = v; }
        if (w[0] == 'b' && *p) { if (strcmp(p, "on") && strcmp(p, "off")) return snprintf_(o, cap, "tx: usage: tx bias4m on|off (60..74.8 MHz: group 1's PA bias while group 2's is ICOM's ROM default; RAM, on at power-on)"); bias4m = !strcmp(p, "on"); }
        return snprintf_(o, cap, "tx: 4 m (60..74.8 MHz): bias4m %s - FIDV / DIDV %u / %u%s (group 2: %u / %u%s, group 1: %u / %u%s); drv4m +%u DRIV counts (RAM only)",
                         bias4m ? "on" : "off", bias4m_val(0x124), bias4m_val(0x129), bias4m_on() ? " = group 1's" : " = group 2's",
                         cal_get()[0x126], cal_get()[0x12B], cal_bias_default(2) ? " = ICOM's ROM default, never aligned" : " aligned",
                         cal_get()[0x125], cal_get()[0x12A], cal_bias_default(1) ? " = ICOM's ROM default" : " aligned", drv4m_fix);
    }
    if (!strcmp(w, "cal")) {                                       /* 20261220v68: the calibration block's transmit bytes per group (READ ONLY: EEPROM 0x3FD00..) */
        static const char *const gn[5] = { "HF", "50M", "70M", "144M", "430M" };
        static const uint16_t df[5] = { 0xCD, 0xEB, 0xF4, 0xF7, 0x100 }; static const uint8_t dn[5] = { 30, 9, 3, 9, 12 };
        const uint8_t *r = cal_rom(), *c = cal_get();
        int n = snprintf_(o, cap, "tx: calibration block %s (EEPROM 0x3FD00, read only); per group: Po points +0x1A.., power curve +0x5E.., drive bytes, ICCV\n",
                          cal_from_eeprom() ? "this radio's" : "NOT readable / not plausible - ICOM's ROM default in use");
        for (int g = 0; g < 5 && n < cap; g++)                     /* 20261228 (issue 16): a group whose power table alone was replaced */
            if (cal_group_default(g)) n += snprintf_(o + n, cap - n, "tx: group %d (%s): power table not plausible - ICOM's ROM default for it; bias / drive this radio's\n", g, gn[g]);
        for (int g = 0; g < 5 && n < cap; g++) {
            int same = 1;
            for (int k = 0; k < 12; k++) if (c[0x1A + 14 * g + k] != r[0x1A + 14 * g + k]) same = 0;
            n += snprintf_(o + n, cap - n, "tx: g%d %-4s Po", g, gn[g]);
            for (int k = 1; k < 7 && n < cap; k++) n += snprintf_(o + n, cap - n, " %u", c16(c, 0x18 + 14 * g + 2 * k));
            n += snprintf_(o + n, cap - n, "%s, curve", same ? " (ROM default)" : "");
            same = 1; for (int k = 0; k < 8; k++) if (c[0x5E + 8 * g + k] != r[0x5E + 8 * g + k]) same = 0;
            for (int k = 0; k < 7 && n < cap; k++) n += snprintf_(o + n, cap - n, " %u", c[0x5E + 8 * g + k]);
            n += snprintf_(o + n, cap - n, "%s, drive", same ? " (ROM default)" : "");
            for (int k = 0; k < dn[g] && k < 12 && n < cap; k++) n += snprintf_(o + n, cap - n, " %02x", c[df[g] + k]);
            if (n < cap) n += snprintf_(o + n, cap - n, "%s%s, FIDV / DIDV %u / %u%s, ICCV %u, AM ratio %u\n", dn[g] > 12 ? " .." : "", cal_drive_default(g) ? " (ROM default: never aligned)" : " (aligned)",
                                        c[0x124 + g], c[0x129 + g], cal_bias_default(g) ? " (ROM default: never aligned)" : " (aligned)", c[0x12E + g], c[0x135 + g]);
        }
        for (int k = 0; k < 20 && n < cap; k++) n += snprintf_(o + n, cap - n, "%s %u%s", !k ? "tx: Po balance (FORL at 100 %): HF" : k == 10 ? ", 50M" : k == 13 ? ", 144M" : k == 16 ? ", 430M" : "", c16(c, 0x152 + 2 * k), k == 19 ? "\n" : "");   /* 20261228 (issues 16 / 5): the Po meter divides by it */
        if (n < cap) n += snprintf_(o + n, cap - n, "tx: 4 m (60..74.8 MHz) uses FIDV / DIDV %u / %u (%s), Po / curve / drive of group %d%s, DRIV + %u (`tx bias4m`, `tx tbl4m`, `tx drv4m`)",
                                    bias4m_val(0x124), bias4m_val(0x129), bias4m_on() ? "group 1's: group 2's never aligned" : "group 2's",
                                    tbl4m_on() ? 1 : 2, tbl4m_on() ? " (group 2's never aligned)" : "", drv4m_fix);
        return n;
    }
    if (!strcmp(w, "att")) {                                       /* v03: debug transmit attenuation (7E 05 on top of the DAC headroom; RAM, from the next key) */
        if (*p) { if (v == 0xFFFFFFFFu || v > 30u) return snprintf_(o, cap, "tx: usage: tx att <0..30> (dB of digital transmit attenuation on top of everything; now %u dB)", att_dbg); att_dbg = v; }
        { char ax[12]; if (att_last == 0xFFFFFFFFu) snprintf_(ax, sizeof ax, "-"); else snprintf_(ax, sizeof ax, "%u dB", att_last);
          return snprintf_(o, cap, "tx: debug transmit attenuation %u dB (RAM only; from the next key; 7E 05 00 LL = the DAC headroom + this, last key LL %s)", att_dbg, ax); }
    }
    if (!strcmp(w, "scope")) {                                     /* v23: the transmit monitor on the scope (RAM; radio A/B aid) */
        static const char *const nm[3] = { "on", "off", "nodraw" };
        int k;
        for (k = 0; k < 3 && strcmp(p, nm[k]); k++) { }
        if (*p && k == 3) return snprintf_(o, cap, "tx: usage: tx scope on|off|nodraw (now %s)", nm[X.scope_mode % 3]);
        if (*p) X.scope_mode = (uint8_t)k;
        return snprintf_(o, cap, "tx: transmit monitor on the scope %s (from the next voice key; RAM)%s", nm[X.scope_mode % 3],
                         X.scope_mode == 2 ? ": the IF-DSP computes and sends its frames, the firmware reads and drops them (nothing drawn)" : "");
    }
    if (!strcmp(w, "off")) { con_off("tx off"); return snprintf_(o, cap, "tx: off"); }
    if (!strcmp(w, "status") || !w[0]) return con_status(o, cap);
    if (!strcmp(w, "help"))
        return snprintf_(o, cap, "tx: commands (service console; every check, TX enable and every interlock apply; a console key lasts at most 10 s):\n"
                         "tx enable on|off          TX enable (RAM only)\n"
                         "tx power <0..100>         power %%\n"
                         "tx mode usb|lsb|cw|am|fm  the mode (the receiver too)\n"
                         "tx key <s> [tone|twotone] key for <s> seconds; tone = the IF-DSP's 1 kHz test tone, twotone = 700 + 1900 Hz at -6 dB\n"
                         "                          each (the same PEP as tone: an IMD / linearity test) - both from the first sample, off at the un-key\n"
                         "tx tune <s>               the TUNE carrier\n"
                         "tx tone on|off            the 1 kHz test tone while keyed\n"
                         "tx micgain <0..100> | bw 2100|2400 | blank auto|<ms> | gate on|off|<thr> | eq L M H|on|off\n"
                         "tx cessb on|off|<1..12>   CESSB (Controlled Envelope SSB, voice USB / LSB only; off by default) and its level in dB\n"
                         "tx play <file.WAV>        a mono 16-bit WAV from \\OPEN705\\REC through the microphone chain (USB / LSB, the mic gain, limiter, CESSB; up to 10 s)\n"
                         "tx att <0..30>            debug: digital transmit attenuation in dB on top of everything (RAM, from the next key)\n"
                         "tx cal                    the calibration block's transmit bytes per group (EEPROM 0x3FD00, read only)\n"
                         "tx bias4m on|off          60..74.8 MHz: group 1's PA bias while group 2's was never aligned (RAM, on at power-on)\n"
                         "tx tbl4m on|off           60..74.8 MHz: group 1's Po points / power curve / drive bytes while group 2's were never aligned (RAM, on)\n"
                         "tx pocorr [on|off]        Po meter bench table (one radio; off)\n"
                         "tx drv4m <0..100>         60..74.8 MHz: DRIV counts added (RAM, 0 at power-on)\n"
                         "tx bias [<g> <fidv> <didv>|<g> off]  PA / driver bias of group g by hand (RAM)\n"
                         "tx idle <1..10 s>         TUNE with no drive: the idling current Id (SM p.23)\n"
                         "tx scope on|off|nodraw    the transmit monitor on the scope (nodraw: read and dropped)\n"
                         "tx send                   the SEND jack: TRAS / SENI levels, sendout / sendin / TX delay, the last key-up (also `send`)\n"
                         "tx class <Hz>             the transmit class of a frequency: 0 amateur band, 1 outside (warning), 2 not possible (airband locked / no TX filter / out of range)\n"
                         "tx off | status | help");
    return snprintf_(o, cap, "tx: usage: tx enable on|off | power <0..100> | micgain <0..100> | bw 2100|2400 | blank auto|<ms> | gate on|off|<thr> | eq L M H|on|off | cessb on|off|<1..12> | tone on|off | tune <s> | mode usb|lsb|cw|am|fm | key <s> [tone|twotone] | play <file.WAV> | scope on|off|nodraw | att <0..30> | bias4m on|off | drv4m <0..100> | cal | off | status | help   (max 10 s; TX enable and every interlock apply)");
}
int tx_describe(char *o, int cap)
{
    int b = ham_of(X.st == 2 ? X.hz : vfo_tx_hz()); unsigned f = txflags(X.st == 2 ? X.hz : vfo_tx_hz());
    int n = snprintf_(o, cap, "tx: %s, enable %u, hw %u, %u Hz band %s (TX at any frequency: outside = warning only), power %u %%, mode %02x, time-out %u s, keys %u refused %u drops %u, "
                     "last reason %u (%s); POCV %u DRIV %u; FORL %u REFL %u IDL %u VDL %u THML %u; last word 00 %08x",
                     X.st == 2 ? "ON" : X.st == 1 ? "ARMED" : "off", X.enable, X.hw, X.st == 2 ? X.hz : vfo_tx_hz(), b >= 0 ? ham_tab()[b].name : txwarn(O705_TXF_OUTBAND), X.pct, X.mode, X.timeout_s,
                     X.keys, X.refused, X.drops, X.reason, X.why[0] ? X.why : "-", X.dac[DM][CH_POCV], X.dac[DM][CH_DRIV],
                     X.forl, X.refl, X.idl, X.vdl, X.thml, tx_w00_last);
    if (n > 0 && n < cap)                                          /* v19: the out-of-band warning and its log */
        n += snprintf_(o + n, cap - n, "\ntx: band warning: %s; keyed outside the amateur bands %u times", f ? txwarn(f) : "none (inside a standard band)", X.oob_keys);
    if (n > 0 && n < cap && X.oob_keys) n += snprintf_(o + n, cap - n, " (last %u Hz)", X.oob_hz);
    if (n > 0 && n < cap)
        n += snprintf_(o + n, cap - n, "\ntx: words rx %08x tx %08x / %08x 58 %08x, keyed by %s, CW keys %u (%u by the timer) break-in %ums (%u overs, delay %u us), mic PTT %s%s (%u)",
                       X.w_rx, X.w_tx2, X.w_tx3, X.w58, kb_name(X.keyed_by), X.cw_keys, X.cw_irq_keys, X.bkin_ms,
                       X.bk_keys, X.cw_delay_us, mic_st ? "pressed" : "released", mic_ok ? "" : " (not yet seen released: ignored)", X.mic_keys);
    if (n > 0 && n < cap - 1) { o[n++] = '\n'; o[n] = 0; n += send_describe(o + n, cap - n); }   /* 20261218v29: the SEND jack */
    return n;
}
#else   /* TX_BUILD = 0: the M1 behaviour - every transmit request refused (BAN), nothing of the transmitter linked */
void tx_irq(uint32_t now) { (void)now; }
int tx_command(uint16_t type, const uint8_t *p, uint16_t n, int *detail)
{
    (void)n;
    if (type == O705_MSG_TX_ABORT) return O705_OK;
    if (type == O705_MSG_PTT) { const struct o705_ptt *q = (const void *)p; if (q->on > 1 || q->heartbeat_ms > 1000u || (q->on && !q->heartbeat_ms) || q->rsv > O705_PTT_SRC_SEND) return O705_EINVAL; if (!q->on) return O705_OK; }
    *detail = O705_TXR_BAN; return O705_EDENIED;
}
void tx_poll(void) { }
void tx_ka_hook(void) { }
void tx_send_hook(void) { }
void tx_cw_pump(void) { }
volatile uint8_t tx_link_main;
void tx_safe(void) { }
void tx_power_key(void) { }
void tx_bt_set(int link, int mode, unsigned tot_s) { (void)link; (void)mode; (void)tot_s; }
int tx_bt_active(void) { return 0; }
int tx_bt_describe(char *o, int cap) { return snprintf_(o, cap, "PTT: no transmitter in this build"); }
int tx_rx_busy(void) { return 0; }
int tx_enabled(void) { return 0; }
int tx_stream_join(void) { return 0; }
int tx_ap_word(uint32_t w) { (void)w; return -1; }
int tx_voice_keyed(void) { return 0; }
void tx_vfo_note(void) { }
void tx_rx_note(uint16_t type, const uint8_t *p, int status) { (void)type; (void)p; (void)status; }
int tx_setting(const char *kv, int put_, char *out, int cap) { (void)put_; (void)out; (void)cap; return !strncmp(kv, "txenable", 8) ? -O705_EDENIED : 0; }
int tx_frame_ok(const uint8_t *f, int n) { (void)f; (void)n; return 0; }
int tx_send_check(const char *kv) { (void)kv; return 0; }         /* 20261218v29: no transmitter, no SEND jack */
void tx_send_load(void) { }
int tx_mic_check(const char *kv) { (void)kv; return 0; }          /* 20261219v15: no transmitter, no MIC gain slots */
void tx_mic_load(void) { }
int tx_micgain_civ(int set, unsigned v) { (void)set; (void)v; return -1; }
int tx_sub_txbit(void) { return 0; }
int tx_describe(char *o, int cap) { return snprintf_(o, cap, "tx: not in this build (TX_BUILD=0)"); }
int tx_console(const char *arg, char *o, int cap) { (void)arg; return snprintf_(o, cap, "tx: not in this build (TX_BUILD=0)"); }
int tx_play_ok(char *o, int cap) { return snprintf_(o, cap, "tx: not in this build (TX_BUILD=0)"); }
int tx_play_key(uint32_t secs, char *o, int cap) { (void)secs; return snprintf_(o, cap, "tx: not in this build (TX_BUILD=0)"); }
uint8_t tx_bl_level = 60;
#endif
