# IC-705 receive path: RF-unit and PA-unit shift registers (diag 0.6)

What `main/diag/rf_path.c` sends, where every value comes from, and how sure it is. **Emulation only: nothing here
has run on a radio.** Receive only: no transmit function is described or implemented here.

## 1. Sources and what "confirmed" means

| tag | source | used for |
|---|---|---|
| **N** | the project notes: `docs/RX_CONTROL.md` section 5 (one static pass over SM p88-p94 + stock code), `docs/HW_INVENTORY.md` row "RF/PA serial bus" | wiring of the bus, the one known frame `00 1D 4C 48 32`, the relay recipe `02 55 55` / `44 00 08` / `40 00 00` |
| **F** | stock firmware 705E 1.40: band table `0x20307A9C` (29 x 0x18 bytes), pre-amplifier table `0x2030C088` (6 x 3 bytes) and the routines below, **executed** in the harness (`emu/diag/stockrf.py`) and read in the decompile corpus | every frame value, order and timing |
| **E** | the shared emulator's bit-name table and decoder, `qemu-machine/src/rz_a1h.c` (`rf_bits[]`, `pa_bits[]`, `rfbus_get_filters()`), written from SM p89 / p91-p95 | bit NAMES and the filter ranges. The schematic itself was not re-read for 0.6 |

Confidence column: **2 src** = the name (E, schematic) and the way stock uses the bit (F) agree, e.g. the bit is set
exactly on the rows whose frequency range needs that filter; **E only** = name from the schematic table, stock value
recorded, function not understood from the code: **replicated from stock**; **F only** = seen in stock code, no schematic name.

Stock routines (all in `re/fwmap`):

| routine | does |
|---|---|
| FUN_2011ec88 / FUN_2011ed38 / FUN_2011ebbc | build one frame as a list of PSR6 words (byte 0 first, LSB first, MDAT valid before the rising MCK edge, strobe pulse after the last bit) and play it by DMAC channel 10 |
| FUN_2011f254 | power-on: 40 zero bits + RFSTB, 24 zero bits + PASTB (RESL still low) |
| FUN_2011f58c | DMSTB / DPSTB outputs high; three set-up words to each DAC (`009`, `FFC`, `FFF`) - replicated for IC131 (PA unit) only, section 5a; IC111 gets no word |
| FUN_2011f398 | zero to the 8 channels of both DACs - replicated for IC131 only (section 5a) |
| FUN_2011f2fc | PA `02 55 55` (every reset coil incl. HTXRS and HF_VURS), 30 000 us, PA `00 00 00` |
| FUN_2011b1a4 | RF bytes 1..4 and PA byte 0 bits 7..5 from the band-table row |
| FUN_2011f78c (+ FUN_2011f708) | pre-amplifier / attenuator bits: RF byte 0 bits 7..4, RF byte 1 bit 0, PA byte 0 bits 4..3 from table `0x2030C088` |
| FUN_2011e6d4 / FUN_2011e704 | wanted low-pass relay = row byte +8, wanted HF_VU position = row byte +9 bit 4 |
| FUN_2011e9e8 | change of low-pass filter: "no filter" for 8 ticks (old relay reset), then the new one |
| FUN_2011c03c / FUN_2011bc58 / FUN_2011bd58 | coil pulses: set or reset coil on, off once the relay's tick counter exceeds 0x16 (low-pass, HTX) or 0x3E (HF_VU); 3 ticks gap before the same relay is pulsed again |
| FUN_2011f620 / FUN_2011f1d8 / FUN_2011eea8 | a frame is sent only when it differs from the last one sent |
| FUN_20121fe4 | the tick: called from every second timer interrupt of FUN_20005c48 (compare += 8000). 200 ticks advance the 100 ms counter `0x20380BCE`, so one tick = **0.5 ms** (F only; the timer's clock was not traced to a register) |
| FUN_2012269c | RXS = 1 in receive, VRXS = row byte +9 bit 1, URXS = bit 0 (PSR3 writes), SCTXS = 0 |
| FUN_201224c4 | only presets three state bytes of FUN_2012269c (`40 FF FF`): no bus traffic |

## 2. Bus

MDAT P6_0, MCK P6_1; RFSTB P6_2 latches the last 40 bits into IC152..IC156 (RF unit), PASTB P6_5 the last 24 into
IC601..IC603 (PA-A unit). RESL P10_6 = output enable of all eight 74HC4094 and reset of both BH2226 DACs (low = outputs
off, DACs in reset). DMSTB P6_3 / DPSTB P6_6 = chip selects of the two DACs (low = selected). RXS / VRXS / URXS = P3_13 / 14 / 15.
[N, E, F agree.]

Frame notation in this file and on the console: bytes in transmission order, byte 0 first, each LSB first. The last bit
sent sits in chip 1 Q1. The emulator's bit index i (0 = chip 1 Q1 = newest) is byte `4 - i/8`, bit `7 - i%8` of an RF
frame and byte `2 - i/8`, bit `7 - i%8` of a PA frame.

## 3. RF unit chain, 40 bits

| byte.bit | chip.Q | name (E) | function | stock value in receive (F) | confidence |
|---|---|---|---|---|---|
| 4.7 | IC152.1 | TXIFS | transmit IF switch | 0 on every row; set only by the transmit variant (row byte +0x0A bit 7) | 2 src; **never sent** (refused in `rfb_rx_rf`) |
| 4.6 | IC152.2 | RXIFS | receive IF switch | 0 below 25 MHz (rows 0-16), 1 from 25 MHz up | 2 src (0 where DIRCTS = 1: direct sampling needs no IF) |
| 4.5 | IC152.3 | LOF1S | LO filter select 1 | 1 on rows 0-16 and 28 | E only, replicated from stock |
| 4.4 | IC152.4 | LOF2S | LO filter select 2 | 1 on rows 0-20 and 28 | E only, replicated from stock |
| 4.3 | IC152.5 | LOF3S | LO filter select 3 | 1 on rows 25-28 | E only, replicated from stock |
| 4.2 | IC152.6 | VUTXFS | V/UHF TX filter switch | 0 | E only, replicated from stock |
| 4.1 | IC152.7 | VURXFS | V/UHF RX filter switch | 1 on rows 0-16 and 25-28, 0 on 17-24. Why it is set below 25 MHz is not understood | E only, replicated from stock |
| 4.0 | IC152.8 | HIFS | HF IF switch | 1 on rows 17-24 (25-74.8 MHz) | E only, replicated from stock |
| 3.7 | IC153.1 | TRAPS | trap | 1 on rows 17, 18, 23, 24 (row byte +0x0C) | E only, replicated from stock |
| 3.6 | IC153.2 | DIRCTS | direct-sampling path | 1 on rows 0-16 (below 25 MHz), row byte +0x0D | 2 src (N: "DIRCTS"; LO is off below 25 MHz) |
| 3.5 | IC153.3 | TXF1S | TX drive filter 25-49.99 MHz | 1 on rows 17-22 | 2 src; a transmit-side select that stock leaves set in receive: replicated |
| 3.4 | IC153.4 | TXF2S | TX drive filter 50-470 MHz | 1 on rows 23-28 | as TXF1S |
| 3.3 | IC153.5 | TXF3S | TX drive filter 0.03-24.99 MHz | 1 on rows 0-16 | as TXF1S |
| 3.2 | IC153.6 | VTXFS | VHF TX low-pass 74.8-200 MHz | 1 on rows 25-27 | as TXF1S |
| 3.1 | IC153.7 | UTXFS | UHF TX SAW 390-470 MHz | 1 on row 28 | as TXF1S |
| 3.0 | IC153.8 | HF_75S | (25-75 MHz path) | 1 on rows 17-24 | E only, replicated from stock (the name fits the rows) |
| 2.7 | IC154.1 | HFTXFS | HF transmit filter switch | 0 on every row; set only by the transmit variant (row byte +0x0F bit 7) | 2 src; **never sent** (refused in `rfb_rx_rf`) |
| 2.6 | IC154.2 | HFRXFS | HF receive filter switch | 1 on rows 0-24, 0 on 25-28; **cleared while the attenuator is on** (row byte +0x0F bit 6 replaces +0x10 bit 6) | 2 src for the rows; the attenuator rule is F only |
| 2.5 | IC154.3 | HSSOE | band-pass multiplexers off (active high) | 0 on rows 0-20, 1 on 21-28 | 2 src (B7 / B8 bypass the multiplexers) |
| 2.4 | IC154.4 | B0S | B0 path | 1 on row 0 | 2 src |
| 2.3 | IC154.5 | B1_6S | B1..B6 path | 1 on rows 1-20 | 2 src |
| 2.2 | IC154.6 | B0_6S | B0..B6 path | 1 on rows 0-20 | 2 src |
| 2.1 | IC154.7 | B7S | B7 40-59.99 MHz | 1 on rows 21-23 | 2 src |
| 2.0 | IC154.8 | B8S | B8 60-74.79 MHz | 1 on rows 24-28 (also on the V/UHF rows) | 2 src for row 24; on 25-28 replicated from stock |
| 1.7 | IC155.1 | B7_8S | B7 / B8 path | 1 on rows 21-28 | 2 src for 21-24; on 25-28 replicated from stock |
| 1.6 / 1.5 / 1.4 | IC155.2-4 | HSS0S / HSS1S / HSS2S | input multiplexer IC472 select: n = filter Bn | 0,1,2,3,3,3,4,4,4,4,5,5,5,5,6,... per row; 7 on rows 21-28 | 2 src (n follows the frequency ranges of B0..B6) |
| 1.3 / 1.2 / 1.1 | IC155.5-7 | NHSS0S / NHSS1S / NHSS2S | output multiplexer IC551 select = complement of HSS | always 7 - HSS on rows 0-20 | 2 src (the emulator flags a mismatch; stock never produces one) |
| 1.0 | IC155.8 | HPREOFS | HF pre-amplifier bypass | 1 = pre-amplifier off; 0 with P.AMP 1 / 2 on HF; always 1 on rows 25-28 | 2 src |
| 0.7 | IC156.1 | HPREONS | HF pre-amplifier in | 1 with P.AMP 1 or 2 (rows 0-24) | 2 src |
| 0.6 | IC156.2 | HPRE1S | P.AMP 1 | 1 with P.AMP 1 | 2 src |
| 0.5 | IC156.3 | HPRE2S | P.AMP 2 | 1 with P.AMP 2 | 2 src |
| 0.4 | IC156.4 | HATONS | HF attenuator (20 dB in the emulator's model) | 1 with ATT on (rows 0-24); **always 1 on rows 25-28** | 2 src; the V/UHF rule is F only |
| 0.3-0.0 | IC156.5-8 | CP151..CP154 | test points | 0 (stock only ever writes bits 7..4 of this byte) | E only |

Pre-amplifier table `0x2030C088` (bytes: RF byte 1 bit 0, RF byte 0 high nibble, PA byte 0 bits 4..3), index from FUN_2011f708:
0 = HF off `01 00 00`, 1 = HF P.AMP 1 `00 C0 00`, 2 = HF P.AMP 2 `00 A0 00`, 3 = V/UHF off `01 00 00`, 4 = rows 25-27 on `01 00 10`
(VPRES), 5 = row 28 on `01 00 08` (UPRES). Rows 0-24 count as HF (band index <= 0x18). On V/UHF there is one pre-amplifier:
`preamp 1` and `preamp 2` give the same frame.

## 4. PA unit chain, 24 bits

| byte.bit | chip.Q | name (E) | function | stock use (F) | confidence |
|---|---|---|---|---|---|
| 2.7 / 2.6 | IC601.1-2 | L1SS / L1RS | low-pass L1 (1.9M, 0.03-2 MHz) set / reset coil | set on rows 0-1 | 2 src |
| 2.5 / 2.4 | IC601.3-4 | L2SS / L2RS | L2 (3.5M, 2-4.7) | rows 2-3 | 2 src |
| 2.3 / 2.2 | IC601.5-6 | L3SS / L3RS | L3 (5M/7M, 4.7-7.3) | rows 4-6 | 2 src (also N: `44 00 08`) |
| 2.1 / 2.0 | IC601.7-8 | L4SS / L4RS | L4 (10M/14M, 7.3-14.35) | rows 7-10 | 2 src |
| 1.7 / 1.6 | IC602.1-2 | L5SS / L5RS | L5 (18M/21M, 14.35-21.45) | rows 11-14 | 2 src |
| 1.5 / 1.4 | IC602.3-4 | L6SS / L6RS | L6 (24M/28M, 21.45-33) | rows 15-19 | 2 src |
| 1.3 / 1.2 | IC602.5-6 | L7SS / L7RS | L7 (50M/70M, 33-75) | rows 20-24 | 2 src |
| 1.1 | IC602.7 | HTXSS | HF transmit relay, set coil | never in receive | 2 src; **never sent** (refused in `rfb_rx_pa`, as in 0.5) |
| 1.0 | IC602.8 | HTXRS | HF transmit relay, reset coil | only in the power-on frame `02 55 55` | 2 src |
| 0.7 | IC603.1 | VUF1S | V/UHF filter 74.8-108 MHz | row 25 (row byte +0x13) | 2 src |
| 0.6 | IC603.2 | VUF2S | V/UHF filter 108-200 MHz | rows 26-27 **and all HF rows 0-24** | 2 src for 26-27; on HF replicated from stock |
| 0.5 | IC603.3 | VUF3S | V/UHF filter 400-470 MHz | row 28 | 2 src |
| 0.4 | IC603.4 | VPRES | VHF pre-amplifier | rows 25-27 with the pre-amplifier on | 2 src |
| 0.3 | IC603.5 | UPRES | UHF pre-amplifier | row 28 with the pre-amplifier on | 2 src |
| 0.2 | IC603.6 | HF_VUSS | antenna relay, set coil = HF side | pulsed on entering rows 0-24 (row byte +9 bit 4 = 1) | 2 src (E: "set = HF" was itself derived from watching stock; N has it in `44 00 08`) |
| 0.1 | IC603.7 | HF_VURS | antenna relay, reset coil = V/UHF side | pulsed on entering rows 25-28, and in `02 55 55` | as HF_VUSS |
| 0.0 | IC603.8 | (n.c.) | - | 0 | E only |

"Set = filter in circuit" is the stock code's logic and the emulator's model; it was never measured on a relay.
There is no line from the shift registers or the relays back to the CPU: nothing can be read back.

Relay timing in stock (ticks of 0.5 ms; the main loop adds up to one pass to each figure):

| step | stock | 0.6 |
|---|---|---|
| power-on reset frame `02 55 55` | 30 000 us delay, then `00 00 00` | 30.0 ms between the two strobes |
| old low-pass relay reset coil + HF_VU coil on | first pass after the change | one PA frame |
| new low-pass relay set coil on | 8 ticks = 4.0 ms later | 4.0 ms after the strobe of the previous frame (+ one frame time) |
| low-pass coil off | counter > 0x16: 11.5 ms after it went on | 11.5 ms (+ one frame time: about 0.2 ms of pin writes on the radio, 0.45 ms in the harness) |
| HF_VU coil off | counter > 0x3E: 31.5 ms | 31.5 ms (+ one frame time) |

A pulse is never shorter than stock's. The emulation tests accept 0 .. +2.5 ms against the executed stock code.

## 5. Sequence

Path up (first `band` / `bpf` / `lpf` / `preamp` / `att` after idle), PWRS on with the stock idle pin set:

1. RF `00 00 00 00 00` + RFSTB, PA `00 00 00` + PASTB, RESL low (FUN_2011f254).
2. DMSTB and DPSTB driven high, read back on the pin; then RESL high. *Deviation from stock:* stock raises RESL first and
   the selects right after (FUN_2011f58c); here the selects are high before RESL rises, so no instant exists with the
   DACs out of reset and a select floating. If a select does not read high, RESL is not raised.
3. PA `02 55 55`, 30 ms, PA `00 00 00` (FUN_2011f2fc). All low-pass relays out, HF_VU on the V/UHF side, HTX reset.

Band (each time): RXS / VRXS / URXS; RF frame if it changed; PA frame (static bits) if it changed; relay pulses if the
low-pass relay or the antenna relay changes. Between two bands with the same frames nothing is sent (e.g. rows 26 -> 27).

`rfoff`: RXS / VRXS / URXS low, RF and PA zero frames (no coil: the latching relays stay), RESL low, selects released
(inputs), PWRS reference given back.

Not replicated from stock, on purpose: every word to IC111 (POCV / DRIV / ICCV, the MAIN unit's DAC); the audio mute around a filter change
(FUN_2011bb0c, DSP side); the settle flags of FUN_2011e9e8 that hold a change back during transmit.

### 5a. Receive D/A words (IC131, PA unit): VUT1V / VUT2V / TRAPV

Found with the shared emulator's V/UHF receive check: up to here 0.6 sent no D/A word in receive, so the two varactor
voltages of the V/UHF tuned band-pass filter stood at 0 V. The stock firmware sets them in receive on every band
(stock trace `bias_q.log`, "PA D/A (IC131)"; values from the calibration block, stock FUN_200d3c7c):

| frequency | DA3 VUT1V | DA4 VUT2V | DA5 TRAPV |
|---|---|---|---|
| 14.100 MHz (any HF row) | 255 | 255 | 255 |
| 28.500 MHz | 255 | 255 | 163 |
| 50.100 MHz | 255 | 255 | 189 |
| 145.000 MHz | 184 | 116 | 255 |
| 433.000 MHz | 182 | 136 | 255 |

What `rf_path.c` sends now, all on DPSTB (P6_6 low around one 12-bit word: A0..A3 LSB first, D7..D0):

- path up, after step 3: `009`, `FFC`, `FFF` (addresses 9 / 12 / 15), then 0 to channels 1..8;
- `band <MHz>`: channels 3, 4, 5 with the stock receive values for that frequency, interpolated from the stock default
  calibration block (`mtx_cal_default`, +0x17A.. VHF five points, +0x184.. UHF three points, +0x18A..0x18C trap; the
  same numbers the transmit module uses for its return to receive), right after the RF / PA frames, a word only when the
  value changes. `band <row>` uses the row's lower edge. `preamp` / `att` / `bpf` / `lpf` keep the values;
- after transmit (`rfp_resume`): all three again;
- `rfoff`: RESL low = DAC in reset.

`dac131()` refuses any non-zero value for another channel: FIDV / DIDV (PA bias, channels 1 / 2) are only ever written
with 0 by this file, and IC111 (DMSTB) is never selected. `rfpath` prints the three values. Tests: `test_rf.py vut_rx`
(values against the stock trace, word order, nothing else written), `test_m_rxtx.py preamp_gain`.

`preamp` and `band` also give the IF-DSP its RX total gain byte for the pre-amplifier state (word 27, M_IFDSP.md 4) when
the receiver is on; `ifdsp on` asks for the state when it starts later.

Transmit (M_TX.md 14): while a selection is up, `tx on` borrows the bus (`rfp_lend`: RESL and the selects stay as
they are, the relays are moved with this file's receive pulses if transmit is on another band) and gives it back
(`rfp_resume`: pins, RF frame, PA byte 0 and relay positions of the selection again). This file still sends receive
frames only.

## 6. The 29 rows: what stock sends in receive (pre-amplifier off, attenuator off)

Ranges are the table's lower edges; the upper edge of a row is the next row's lower edge - 1 Hz (row 28: 470 MHz, the
radio's coverage, not in the table). Rows 27 / 28 leave a gap in the radio's coverage (200-400 MHz); `band` still maps it.
Relay pulses: PA frames after the power-on reset, time in ms from the first coil frame (stock ticks, executed).
BPF / LPF columns: the shared emulator's decoder on these frames.

| row | range (MHz) | RF frame | PA frame | relay pulses after the power-on reset | RXS VRXS URXS | BPF | LPF |
|---|---|---|---|---|---|---|---|
| 0 | 0.03 - 1.599999 | `00 0f 54 48 32` | `40 00 00` | 44 00 00 @0; 44 00 80 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B0 0.03-1.59 | L1 1.9M (0.03-2) |
| 1 | 1.6 - 1.999999 | `00 47 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 80 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B1 1.60-1.99 | L1 1.9M (0.03-2) |
| 2 | 2 - 3.399999 | `00 2b 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 20 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B2 2.00-3.39 | L2 3.5M (2-4.7) |
| 3 | 3.4 - 4.699999 | `00 63 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 20 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B3 3.40-6.89 | L2 3.5M (2-4.7) |
| 4 | 4.7 - 5.999999 | `00 63 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 08 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B3 3.40-6.89 | L3 5M/7M (4.7-7.3) |
| 5 | 6 - 6.899999 | `00 63 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 08 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B3 3.40-6.89 | L3 5M/7M (4.7-7.3) |
| 6 | 6.9 - 7.3 | `00 1d 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 08 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B4 6.90-13.89 | L3 5M/7M (4.7-7.3) |
| 7 | 7.300001 - 7.999999 | `00 1d 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 02 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B4 6.90-13.89 | L4 10M/14M (7.3-14.35) |
| 8 | 8 - 10.999999 | `00 1d 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 02 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B4 6.90-13.89 | L4 10M/14M (7.3-14.35) |
| 9 | 11 - 13.899999 | `00 1d 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 02 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B4 6.90-13.89 | L4 10M/14M (7.3-14.35) |
| 10 | 13.9 - 14.35 | `00 55 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 00 02 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B5 13.90-20.89 | L4 10M/14M (7.3-14.35) |
| 11 | 14.350001 - 14.999999 | `00 55 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 80 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B5 13.90-20.89 | L5 18M/21M (14.35-21.45) |
| 12 | 15 - 19.999999 | `00 55 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 80 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B5 13.90-20.89 | L5 18M/21M (14.35-21.45) |
| 13 | 20 - 20.899999 | `00 55 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 80 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B5 13.90-20.89 | L5 18M/21M (14.35-21.45) |
| 14 | 20.9 - 21.45 | `00 39 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 80 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B6 20.90-39.99 | L5 18M/21M (14.35-21.45) |
| 15 | 21.450001 - 21.999999 | `00 39 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 20 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B6 20.90-39.99 | L6 24M/28M (21.45-33) |
| 16 | 22 - 24.999999 | `00 39 4c 48 32` | `40 00 00` | 44 00 00 @0; 44 20 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B6 20.90-39.99 | L6 24M/28M (21.45-33) |
| 17 | 25 - 25.999999 | `00 39 4c a1 51` | `40 00 00` | 44 00 00 @0; 44 20 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B6 20.90-39.99 | L6 24M/28M (21.45-33) |
| 18 | 26 - 29.999999 | `00 39 4c a1 51` | `40 00 00` | 44 00 00 @0; 44 20 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B6 20.90-39.99 | L6 24M/28M (21.45-33) |
| 19 | 30 - 32.999999 | `00 39 4c 21 51` | `40 00 00` | 44 00 00 @0; 44 20 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B6 20.90-39.99 | L6 24M/28M (21.45-33) |
| 20 | 33 - 39.999999 | `00 39 4c 21 51` | `40 00 00` | 44 00 00 @0; 44 08 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B6 20.90-39.99 | L7 50M/70M (33-75) |
| 21 | 40 - 44.999999 | `00 f1 62 21 41` | `40 00 00` | 44 00 00 @0; 44 08 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B7 40.00-59.99 | L7 50M/70M (33-75) |
| 22 | 45 - 49.999999 | `00 f1 62 21 41` | `40 00 00` | 44 00 00 @0; 44 08 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B7 40.00-59.99 | L7 50M/70M (33-75) |
| 23 | 50 - 59.999999 | `00 f1 62 91 41` | `40 00 00` | 44 00 00 @0; 44 08 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B7 40.00-59.99 | L7 50M/70M (33-75) |
| 24 | 60 - 74.799999 | `00 f1 61 91 41` | `40 00 00` | 44 00 00 @0; 44 08 00 @4; 44 00 00 @15.5; 40 00 00 @31.5 | 1 0 0 | B8 60.00-74.79 | L7 50M/70M (33-75) |
| 25 | 74.8 - 107.999999 | `10 f1 21 14 4a` | `80 00 00` | none (all relays stay reset) | 1 1 0 | - (V/UHF path) | V/UHF VUF1 74.8-108 |
| 26 | 108 - 136.999999 | `10 f1 21 14 4a` | `40 00 00` | none (all relays stay reset) | 1 1 0 | - (V/UHF path) | V/UHF VUF2 108-200 |
| 27 | 137 - 399.999999 | `10 f1 21 14 4a` | `40 00 00` | none (all relays stay reset) | 1 1 0 | - (V/UHF path) | V/UHF VUF2 108-200 |
| 28 | 400 - 470 | `10 f1 21 12 7a` | `20 00 00` | none (all relays stay reset) | 1 0 1 | - (V/UHF path) | V/UHF VUF3 400-470 |

With a band already selected, a change sends: the reset coil of the old low-pass relay (and the antenna-relay coil when the
path changes) at 0 ms, the set coil of the new one at 4 ms, old coil off at 11.5 ms, new coil off at 15.5 ms, antenna coil
off at 31.5 ms. Examples executed from stock: row 6 -> 7: `40 00 04`, `40 00 06`, `40 00 02`, `40 00 00`; row 24 -> 25: RF
`10 f1 21 14 4a`, PA `80 00 00`, `82 04 00`, `82 00 00`, `80 00 00`.

Pre-amplifier / attenuator on top (executed from stock): row 6 P.AMP 1 `c0 1c 4c 48 32`, P.AMP 2 `a0 1c 4c 48 32`,
ATT `10 1d 0c 48 32`; rows 25-27 pre-amplifier on: PA `50 00 00` (row 25: `90 00 00`); row 28: PA `28 00 00`;
attenuator setting on rows 25-28: no change.

## 7. What the decoder of the shared emulator should show per row

```
 0  0.03        RX-BPF: B0 0.03-1.59 MHz | LPF: L1 1.9M (0.03-2) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 1  1.6         RX-BPF: B1 1.60-1.99 MHz | LPF: L1 1.9M (0.03-2) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 2  2           RX-BPF: B2 2.00-3.39 MHz | LPF: L2 3.5M (2-4.7) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 3  3.4         RX-BPF: B3 3.40-6.89 MHz | LPF: L2 3.5M (2-4.7) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 4  4.7         RX-BPF: B3 3.40-6.89 MHz | LPF: L3 5M/7M (4.7-7.3) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 5  6           RX-BPF: B3 3.40-6.89 MHz | LPF: L3 5M/7M (4.7-7.3) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 6  6.9         RX-BPF: B4 6.90-13.89 MHz | LPF: L3 5M/7M (4.7-7.3) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 7  7.300001    RX-BPF: B4 6.90-13.89 MHz | LPF: L4 10M/14M (7.3-14.35) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 8  8           RX-BPF: B4 6.90-13.89 MHz | LPF: L4 10M/14M (7.3-14.35) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
 9  11          RX-BPF: B4 6.90-13.89 MHz | LPF: L4 10M/14M (7.3-14.35) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
10  13.9        RX-BPF: B5 13.90-20.89 MHz | LPF: L4 10M/14M (7.3-14.35) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
11  14.350001   RX-BPF: B5 13.90-20.89 MHz | LPF: L5 18M/21M (14.35-21.45) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
12  15          RX-BPF: B5 13.90-20.89 MHz | LPF: L5 18M/21M (14.35-21.45) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
13  20          RX-BPF: B5 13.90-20.89 MHz | LPF: L5 18M/21M (14.35-21.45) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
14  20.9        RX-BPF: B6 20.90-39.99 MHz | LPF: L5 18M/21M (14.35-21.45) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
15  21.450001   RX-BPF: B6 20.90-39.99 MHz | LPF: L6 24M/28M (21.45-33) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
16  22          RX-BPF: B6 20.90-39.99 MHz | LPF: L6 24M/28M (21.45-33) MHz | TX: 0.03-24.99  | preamp: off | HF ATT: off
17  25          RX-BPF: B6 20.90-39.99 MHz | LPF: L6 24M/28M (21.45-33) MHz | TX: 25-49.99  | preamp: off | HF ATT: off
18  26          RX-BPF: B6 20.90-39.99 MHz | LPF: L6 24M/28M (21.45-33) MHz | TX: 25-49.99  | preamp: off | HF ATT: off
19  30          RX-BPF: B6 20.90-39.99 MHz | LPF: L6 24M/28M (21.45-33) MHz | TX: 25-49.99  | preamp: off | HF ATT: off
20  33          RX-BPF: B6 20.90-39.99 MHz | LPF: L7 50M/70M (33-75) MHz | TX: 25-49.99  | preamp: off | HF ATT: off
21  40          RX-BPF: B7 40.00-59.99 MHz | LPF: L7 50M/70M (33-75) MHz | TX: 25-49.99  | preamp: off | HF ATT: off
22  45          RX-BPF: B7 40.00-59.99 MHz | LPF: L7 50M/70M (33-75) MHz | TX: 25-49.99  | preamp: off | HF ATT: off
23  50          RX-BPF: B7 40.00-59.99 MHz | LPF: L7 50M/70M (33-75) MHz | TX: 50-470  | preamp: off | HF ATT: off
24  60          RX-BPF: B8 60.00-74.79 MHz | LPF: L7 50M/70M (33-75) MHz | TX: 50-470  | preamp: off | HF ATT: off
25  74.8        RX-BPF: - (V/UHF path) | LPF: V/UHF VUF1 74.8-108 | TX: 50-470 + VHF LPF 74.8-200  | preamp: off | HF ATT: on
26  108         RX-BPF: - (V/UHF path) | LPF: V/UHF VUF2 108-200 | TX: 50-470 + VHF LPF 74.8-200  | preamp: off | HF ATT: on
27  137         RX-BPF: - (V/UHF path) | LPF: V/UHF VUF2 108-200 | TX: 50-470 + VHF LPF 74.8-200  | preamp: off | HF ATT: on
28  400         RX-BPF: - (V/UHF path) | LPF: V/UHF VUF3 400-470 | TX: 50-470 + UHF SAW 390-470 | preamp: off | HF ATT: on
```
(two spaces after the TX field are the decoder's own.)

On the V/UHF rows 25-28 the pre-amplifier field names the PA unit's LNA line, as the emulator's decoder does since
2026-12-06: `preamp: ON VPRES` (rows 25-27, PA byte 0 bit 0x10), `preamp: ON UPRES` (row 28, bit 0x08), else `off`.
`HF ATT: on` there is what the frames say: stock keeps HATONS set on these rows (section 6, `t_preamp_att` compares
the frames with stock's for every setting).

## 8. Not verified

- Nothing on hardware. Relay coil polarity ("set = in circuit"), coil times and the tick period are stock code read and
  executed, not measured.
- The schematic was not re-read for 0.6: bit names and filter ranges are the shared emulator's (which cites SM p89-p95)
  and the notes'. Where the table says "E only" the function of the bit is not understood; the stock value is sent.
- The stock main-loop pass rate is unknown; the reference run assumes one pass per 0.5 ms tick.
- RXS / VRXS / URXS: the formula of FUN_2012269c was read, not executed (the function depends on much of the stock state).
- The BH2226 DACs are assumed to come out of reset with all outputs at zero (the emulator models that; the data sheet
  was not consulted). IC111 is never selected in receive; IC131 gets the words of section 5a.
- VUT1V / VUT2V / TRAPV come from `mtx_cal_get()` (since 2026-12-07): this radio's calibration block in the settings
  EEPROM when it reads plausible (read once, read only), else the stock default block. Found on the radio: with the
  defaults the UHF tuned filter sat about 15 dB off (VUT2V 136 where this radio's block gives about 95 at 433 MHz).
  The plausibility test covers the transmit rows only; the receive fields (+0x17A..0x18C) are taken as they are. The values equal the stock trace at five
  frequencies only; between them the interpolation is the transmit module's port of FUN_20126ec0.
- The shared emulator does not apply the tuned-filter loss to its scene signals (only to the compatibility carrier), so
  the effect of these words on the S-meter is not shown there; `/hw` shows the D/A registers.
- The upper edge of the last row and the 200-400 MHz gap are not in the table.
