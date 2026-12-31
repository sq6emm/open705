# RX and TX bandwidth of the IC-705 with open705: limits, the wide IQ path, DATV

Date: 2026-12-18. Scope: what limits the usable receive and transmit bandwidth, stage by stage; what was
built to widen it (FPGA OWN20W, IF-DSP `src/wide.inc`, firmware `rtcore/iqw.c`, `rtcore/datv.c`, the DVB-S
modem `main/datv/`); and what that means for DATV and the other wide modes.

**Nothing in this document was run on the radio.** Everything measured here was measured in the FPGA
simulation (Verilator, `fpga/sim`), the IF-DSP runner (`dsp/tools`), the product-firmware emulator
(`emu/fw`) and host / emulated-CPU builds of the modem. The new FPGA images are built and meet timing but
have never been loaded. No transmission took place.

Tags: **[SM pNN]** read in the service manual with `tools/smview.sh` for this document (PDF page);
**[D]** data sheet / hardware manual text; **[code]** this repository; **[sim]** measured in simulation /
emulation here; **[M]** measured on the radio earlier (file cited); **[E]** estimate; **[?]** not known.

## 1. Summary

| | As built today (v0.4, OWN18T + 25U) | With the changes of this branch (firmware / FPGA / DSP only) | Not without hardware changes |
|---|---|---|---|
| **RX to the main CPU** | 12 kS/s complex, flat +-4.5 kHz (the API's IQ ring). On the wire the DSP can also send 48 kS/s raw (flat +-20 kHz), not offered by the API | **96 kS/s 16 bit (+-42.5 kHz), 192 kS/s 16 bit (+-85 kHz), 384 kS/s 8 bit (+-170 kHz)**, continuous, selectable, beside the normal receiver. Further possible, not built: 576 kS/s 8 bit on three lines (no normal receiver meanwhile); more only with a demodulator in the FPGA | more than 9.2 Mbit/s from the FPGA to the CPU at the 3.072 MHz bit clock; more than about 1 MHz above 25 MHz (IF filters) |
| **RX to the scope** | bursts of 2048 samples at up to 6.45 MS/s (span 2 MHz on HF, 500 kHz above 25 MHz) | unchanged | - |
| **TX** | 48 kS/s complex from the IF-DSP, flat +-20 kHz; the modulators use 2.4 kHz (SSB) / +-5 kHz (FM) | **192 kS/s 8 + 8 bit samples from the CPU to the up-converter (+-85 kHz)** in FPGA and DSP (the CPU's feeder is not written). Further possible, not built: a symbol shaper in the FPGA for 250..500 kS/s QPSK / 8PSK | more than about 1 MHz above 25 MHz (IF filters); the PA's linearity (IMD3 about -29 dBc measured on HF) |
| **DATV** | none | **DVB-S receive to the transport stream: 125 kS/s (30..38 % of the CPU) and 250 kS/s (59..75 %)**; transmit path wide enough for 125 kS/s | 333 / 500 kS/s need FPGA work (section 7); pictures on the radio's screen only for small H.264 at the low rates |

What each wide mode can use is in section 6, the DATV verdict in section 7, what the other agents can
rely on in section 8.

## 2. Receive chain, stage by stage

| Stage | Hard limit | Setting today | Source |
|---|---|---|---|
| RF filters below 25 MHz | band-pass bank 0.03-1.6 / 1.6-2.0 / 2.0-3.4 / 3.4-6.9 / 6.9-13.9 / 13.9-20.9 / 20.9-40 MHz, then a low pass fc = 25 MHz, straight to the ADC ("0~25MHz" path). Narrowest: 400 kHz (160 m) | selected per band | [SM p76] crop `76 55 330 620 300 220` |
| RF filters above 25 MHz | band filters 40-60, 60-74.8, 75-108, 108-200 MHz, 400-470 MHz: all tens of MHz wide | per band | [SM p76] |
| Mixer + IF, 25..470 MHz | mixer IC352, IF amplifier Q341, **LPF fc = 39.35 MHz, BPF "38.85MHz"**, IC301, HPF fc = 38.35 MHz in the TX direction: a window of **1.0 MHz nominal** (38.35..39.35 MHz). Slopes, ripple and group delay are not printed | fixed | [SM p76] crop `76 55 100 330 240 400` |
| First LO (sub-CPU, LMX2571) | fractional-N: any step | **1 MHz steps**: LO = f - f mod 1 MHz + 39.35 MHz, so the IF of the dial is 39.35 MHz - f mod 1 MHz: anywhere in the window, **on its edge for a dial on a whole MHz** (437.000 MHz!) | [code] `sub/subfw/op.c:156,169` |
| ADC | AD9266, 16 bit; hidden in the "RX ADC BLOCK" of the manual | 64.512 MS/s (TCXO X411), above 25 MHz the IF is taken in the second Nyquist zone (alias 25.16..26.16 MHz) | [SM p77] crop `77 110 90 560 300 240` (block, clock chain); part: board photo, `fpga/SPEC.md` 2 |
| FPGA receiver DDC -> DFR_RXIF | 10CL025: 24 624 LE | NCO, CIC5 /168, FIR 256 taps /8: **48 kS/s, 24 bit, flat to +-20 kHz** (0.01 dB), stop band from 28 kHz 80 dB | [code] `fpga/rtl/ddc.v`, `model/gen_tables.py` (report) |
| FPGA scope DDC -> DFR_SCIF + DFR_WFM R | - | second NCO (dial + offset word 12), CIC5 /21 (3.072 MS/s), CIC10 /D; bursts of 2048 samples every 1/30 s, sent at 96 kS/s of link capacity. Fastest: 6.4512 MS/s (span 2 MHz) | [code] `fpga/rtl/scope_ddc.v`, `scope_link.v`; `docs/WIDE_SCOPE.md` |
| FPGA wide FM -> DFR_WFM L | - | CIC5 /42, FIR /4 (384 kS/s, +-120 kHz), discriminator in the FPGA, 48 kS/s audio out | [code] `fpga/rtl/wfm_rx.v` |
| **FPGA -> IF-DSP links** | **three data nets only: DFR_RXIF, DFR_SCIF, DFR_WFM**, each an I2S line of 2 x 32 bit per 48 kHz frame on BCLK = 3.072 MHz: **3.072 Mbit/s a line, 9.216 Mbit/s in all** | RXIF: receiver IQ; SCIF + WFM R: scope; WFM L: FM audio | [SM p83] nets at the FPGA (word list: DFR_WFM, DFR_RXIF, DFR_SCIF, DFX_TXIF, FRM, MCLK, BCLK, DSPCS, DSPR, DSPCK, HSK0); [SM p81] DAI_P01 / P07 / P06; [code] `fpga/rtl/dsp_links.v` |
| BCLK / FRM / MCLK | made by our FPGA, so in principle free. **But the same nets clock both AK4951 codecs (BICK, LRCK, MCKI), every SHARC SPORT, the DV-DSP and the CPU's SSIF0 pins** | 3.072 MHz / 48 kHz / 12.288 MHz | [SM p81] codec pins (audit `fpga/SCHEMATIC_AUDIT.md` 185-186, 319-327 with crops); [SM p85] P2_8 BCLK, P2_9 FRM |
| IF-DSP (ADSP-21478, 245.76 MHz) | 5120 core cycles per 48 kHz frame | our program: about 1156 instructions a frame (receive, FM, scope) | [sim] `dsp/tools/widecheck.py` budget line |
| **IF-DSP -> CPU links** | **three data nets: DCX_REC (DAI_P02 -> P2_10 = SSIRxD0), DCX_LAN (DAI_P05 -> P2_6 = SSIRxD5), DCX_FMT (DAI_P10 -> P7_10 = SSIRxD3)**, on the same BCLK / FRM: 3.072 Mbit/s each. Plus the command SPI (RSPI3, 2 Mbit/s, replies only) | REC: receive audio / monitor from the DSP (the product firmware does not read it); FMT: the 12 kS/s IQ stream; LAN: unused | [SM p81] DAI pins; [SM p85] P2_6, P2_10, P7_10 (word list); [D] RZ/A1H pin tables (man.txt 5536, 153399); [code] `rtcore/iq.c` |
| FPGA -> CPU directly | **no data net.** The FPGA only listens to the CPU's RSPI3 (DSPCK / DSPCS / DSPR) | - | [SM p83], [SM p85]; `docs/WIDE_SCOPE.md` 1 |
| CPU SSIF | slave bit clock up to 12.5 MHz (tSCKcyc 80 ns); FIFO 8 words: DMA is mandatory | 3.072 MHz | [D] man.txt 211715 (table 59.16), 53966 |
| CPU DMA | 16 channels; a line is 96 000 words/s whatever it carries | channel 8 (SSIF3). New: + channel 12 (SSIF5) | [code] `rtcore/iq.c`, `rtcore/iqw.c` |
| CPU RAM | 10 MiB on chip; rings region 0x20500000..0x206FFFFF uncached | IQ ring 307 kB at 0x20600000. New: wide rings 2 x 307 kB at 0x2064C000 | [code] `main/firmware/link.ld`, `api/o705api.h` |
| CPU | Cortex-A9, 384 MHz, NEON; no measured MIPS on the radio (the project assumes 192 MIPS) | FT8 14-34 %, FT4 24-85 % [E] | `docs/ARCH_LINUX_SPLIT.md` |
| Out of the radio | USB full speed 12 Mbit/s; WLAN CC3120 (2..5 Mbit/s realistic [E]) | - | `docs/DATV_FEASIBILITY.md` 2 |

**What limits receive bandwidth today:** not the analog chain and not the ADC, but (1) the firmware's choice
of the 12 kS/s stream, (2) the 48 kS/s rate of the only continuous FPGA output, (3) the capacity of the
FPGA -> DSP -> CPU serial lines: 64 bits per line and frame.

## 3. Transmit chain, stage by stage

| Stage | Hard limit | Setting today | Source |
|---|---|---|---|
| Source | - | IF-DSP modulators: SSB low pass 2.1 / 2.4 kHz, FM +-5 / +-2.5 kHz deviation, CW, AM | `dsp/CONTRACT.md` 7, 8 |
| IF-DSP -> FPGA | **one net: DFX_TXIF** (DAI_P03), 64 bit per 48 kHz frame = 3.072 Mbit/s | 48 kS/s complex, 24 bit | [SM p83], [SM p81]; `fpga/SPEC.md` 4.2 |
| CPU -> IF-DSP | DCR_PLAY (P2_11 = SSITxD0 -> DAI_P09), 3.072 Mbit/s; RSPI3 command words 2 Mbit/s | audio for the digital modes | [SM p85], [SM p81] |
| FPGA DUC | - | FIR 256 taps x8 (384 kS/s; **flat to +-20 kHz**, images from 28 kHz 93 dB down), CIC5 x168, NCO mixer, 12 bit | [code] `fpga/rtl/duc.v`, `gen_tables.py` report |
| DAC | AD9706, 12 bit, 175 MS/s rated; hidden in the "TX DAC BLOCK" with the reconstruction filter and the ALC-controlled gain stage | 64.512 MS/s; above 25 MHz the second Nyquist image 38.35..39.35 MHz is used | [SM p77], [SM p82] (block only); part: `fpga/SPEC.md` 3 |
| TX below 25 MHz | direct synthesis; no band-pass before the PA | - | [SM p76] "(0.03~25MHz TX)" |
| TX 25..470 MHz | RF_I/O, IC301, **HPF fc 38.35 MHz, IF amp Q291, HPF 38.35, LPF 39.35 MHz**, IC351, mixer IC352: the same 1.0 MHz nominal window, shape unknown | LO in 1 MHz steps as on receive | [SM p76] crop `76 55 100 330 240 400` |
| After the mixer | 144 MHz: BEF 180-230, HPF + LPF "144~148MHz"; 430 MHz: BPF FI421 / FI422 "430~450MHz": 4 / 20 MHz wide | per band | [SM p76] |
| PA | pre-drive, drive, PA (one broadband chain), LPF bank 0.03-2.0 ... 33.0-74.8 MHz, VHF / UHF low pass | - | [SM p76], [SM p93] |
| Power control | **analog ALC loop**: forward power detectors (HF D781 / D782, VHF / UHF D1010 / D1011) -> FORP against the CPU's POCV (IC1051), hold capacitor C1008 2.2 uF with megohm discharge paths -> ALCV into the TX DAC block. Peak-detecting, fast attack, release of the order of seconds (not calculated exactly, not measured) | firmware sets POCV / DRIV / ICCV once per key; no software loop | [SM p86] crops `86 640 340 520 290 280`, `86 380 500 760 280 200`; [code] `rtcore/tx.c` |
| Linearity | two-tone IMD3 **-29.5 / -29.4 / -30.4 / -28.6 dBc** per tone at 10 / 25 / 50 / 100 % power, 1.8..28.5 MHz -27..-33 dBc; flat with power, so the PEP sits at the ALC set point | - | [M] `docs/STATUS.md` 2072-2104 (HF only; **nothing measured on 2 m / 70 cm**) |
| Rating | 10 W at 13.8 V, 5 W on the battery; no duty figure in the specification | TX time-out 180 s, THML watch | [SM p4]; [code] `rtcore/tx.c` |

**What limits transmit bandwidth today:** the modulators (a few kHz), then the 48 kS/s DFX_TXIF format and the
DUC's +-20 kHz interpolation filter. Nothing analog is narrower than about 1 MHz (above 25 MHz) or the PA's
output filters (below).

## 4. End-to-end limits

### (a) As built today

- Receive: 12 kS/s IQ to the applications (+-4.5 kHz), 48 kS/s inside the DSP (+-20 kHz); scope snapshots to
  2 MHz.
- Transmit: +-20 kHz at most (48 kS/s into the DUC), used: SSB / FM / CW / AM widths.

### (b) With firmware / FPGA / DSP changes only

Built in this branch (sections 5, 7):

- Receive 96 / 192 / 384 kS/s continuous to the CPU on two of the three serial lines, the normal receiver
  and its audio running beside it.
- Transmit 192 kS/s samples from the CPU through the DSP's pins into a wide interpolator in the FPGA.

Possible, not built:

1. **576 kS/s 8 bit (or 288 kS/s 16 bit) on all three lines** (DFR_RXIF -> DCX_REC as the third route): the
   normal receiver and the audio stop meanwhile. Needs a decimation by 112 (64.512 MS/s / 576 kS/s), which
   the scope DDC's /21 x /D chain does not give: a new decimator. Use: DVB-S 333 kS/s.
2. **A raised bit clock.** BCLK = 12.288 MHz (the SSIF limit is 12.5 MHz [D]) would carry four times as
   much, but the codecs and the SHARC's audio SPORTs hang on the same BCLK / FRM [SM p81]: no audio in such
   a mode, every SPORT re-programmed, and the AK4951's behaviour with 256 fs on BICK is not in any document
   here. Possible in principle, unproven, a research item on the radio.
3. **Demodulation in the FPGA** (matched filter, timing, carrier), soft symbols on the lines: 500 kS/s QPSK
   is 500 k x 2 x 4 bit = 4 Mbit/s. The TX image is at 97 % of the FPGA's logic (section 5.1): this needs a
   separate DATV bitstream without the wide-FM receiver (3 033 LE) or the wide-scope decimator.
4. **A symbol shaper for transmit** in the FPGA: 16 QPSK / 8PSK symbols of 4 bit per frame on DFX_TXIF
   (768 k symbols/s of capacity), root-raised-cosine shaping and resampling to 64.512 MS/s behind it:
   250..500 kS/s transmit. Same remark on FPGA room.
5. **IF centring by the sub-CPU**: an LO grid that keeps the IF near 38.85 MHz (today a signal on a whole MHz
   sits on the window's edge). `sub/subfw/op.c:156-169`; the FPGA follows the tuning word, no change there.
6. The 48 kS/s raw stream of the DSP (`7E 01 01`) as an API format: +-20 kHz without any new image.

### (c) Not possible without hardware changes

- More than **9.2 Mbit/s** of samples from the FPGA to the CPU at the present bit clock (three lines), and
  no path at all that avoids the IF-DSP's pins: the FPGA has no data net to the CPU [SM p83, p85].
- More than about **1 MHz** of spectrum above 25 MHz in either direction (the 38.85 MHz IF filters; their
  real shape is not known and must be measured before anything above about 500 kHz is promised).
- More than about 400 kHz on 160 m, a few MHz on the other HF bands (the band-pass bank).
- Raw IQ out of the radio above about 6..8 Mbit/s (USB is full speed only).
- A cleaner wide-band transmit signal than the PA gives (IMD3 about -29 dBc on HF).

## 5. What was built

### 5.1 FPGA OWN20W / OWN20WT (`fpga/rtl`, VERSION 46441308)

| Image | File (listed in MANIFEST, not built into the firmware) | Bytes | CRC-32 | Logic | Timing (64.512 MHz) |
|---|---|---|---|---|---|
| OWN20W (receive only) | `main/firmware/images/OWN20W.RBF` | 383 003 | 30a0ce22 | 22 606 LE (92 %) | setup +1.442 ns, hold +0.224 ns |
| OWN20WT (macro IC705_TX) | `main/firmware/images/OWN20WT.RBF` | 406 267 | 29ad8f59 | 23 986 LE (97 %), 94 / 132 multipliers, 284 512 memory bits | setup +0.408 ns, hold +0.212 ns |

Quartus Prime Lite 25.1std in Docker, pin check PASS for both. These images are the **merge** of two branches: the WFM / RDS
work ("OWN19": in WFM a 57 kHz RDS baseband replaces the receiver IQ on DFR_RXIF) and the wide IQ work of this document.
Logic of the transmit image: OWN18T 22 602 LE; with RDS 23 150; with wide IQ alone 23 930; **with both 23 986 of 24 624
(638 free)**. With both in the device the old single-clock receiver gain path (shift + multiplier in front of DFR_RXIF)
missed timing by 0.2..1.2 ns on five fitter seeds; it is two clocks now (same values, one clock later). Outside WFM and
without the two new command words the images behave as OWN18 / OWN18T (every earlier simulation suite passes). The new
functions start only with two new command words, snooped from the CPU's RSPI3 like A7 / A8 / AA:

**`AB mm gg oo` - wide IQ receive** (`wide_rx.v`):

| mm | Rate | Sample | Per 48 kHz frame | Lines | Flat within | to | Alias band |
|---|---|---|---|---|---|---|---|
| 0 | off: the scope links as before | | | | | | |
| 1 | 96 kS/s | 16 + 16 bit | 2 | DFR_SCIF | 0.21 dB | +-42.5 kHz | 86 dB down |
| 2 | 192 kS/s | 16 + 16 bit | 4 | DFR_SCIF + DFR_WFM | 0.17 dB | +-85 kHz | 92 dB down |
| 3 | 384 kS/s | 8 + 8 bit | 8 | DFR_SCIF + DFR_WFM | 0.02 dB | +-170 kHz | 73 dB down (8-bit floor) |

- Chain: the scope DDC (NCO = dial + offset word 12, CIC5 /21, CIC10 /16 / 8 / 4) -> a 96-tap FIR /2 that
  takes out the CIC droop (pass band to 0.443 fs, stop band from 0.557 fs, 95 dB by design) -> gain 2^gg
  (gg 0..15), rounding, saturation. Level: a full-scale ADC tone is 0.486 x 2^gg of the sample's full scale
  in both formats (so gg = 0 keeps the whole ADC range; a weak band needs gg up to about 8..12).
- Words: 16 bit: one word {Q, I} per sample; 8 bit: {Q1, I1, Q0, I0}; so the bytes in the CPU's memory are
  I, Q, I, Q, ... After a start: 32 zero frames, one marker frame (`705AA5m0` / its complement on line A,
  `705AA5m1` on line B), then data. oo bit 0 = a counter pattern (I = n, Q = ~n) instead of the signal; bit 7
  = restart. A word with the same mm changes gain / pattern without a restart.
- While it runs: the scope words (30 / 31 / 6C) do not disturb the shared DDC; mode 1 leaves DFR_WFM alone
  (WFM audio keeps working); modes 2 / 3 use its two slots. DFR_RXIF is never touched.
- [sim] `fpga/sim/test_wide.py` (41 checks, part of `run_all.sh`): `wide_rx` bit-exact against the model
  in all modes; through the whole design with a comb of 8 ADC tones to the band edge and one in the alias
  band: level within 0.01 dB of the calculation, the figures of the table; mode 1 leaves DFR_RXIF and the
  WFM audio slot bit-identical.

**`AC 01 gg 3C` - wide transmit samples** (`duc.v`; 3C is a key - any other AC word switches the path off, so a damaged
word can only end it): DFX_TXIF then carries four 8 + 8 bit samples per frame
(192 kS/s), x gg / 128, a 192-tap FIR x4 (768 kS/s, flat to +-85 kHz), the CIC5 as x84, the mixer. Any other AC word:
the 48 kS/s path again (the interpolator is cleared at every switch).

- [sim] bit-exact against the model; six tones from -80 to +84 kHz flat within 0.02 dB at the DAC; images
  of the 192 kS/s input 88 dB down; spurious within +-2 MHz 51 dBc, set by the 8-bit samples; through the
  whole design (DFX_TXIF serial words in, key word, DAC out) a +60 kHz tone at the calculated level, the
  opposite side 105 dB down.
- The transmit gate is unchanged (word 00 bit 23, route 2, the 1 s key timer, TX_EN).

### 5.2 IF-DSP: `dsp/src/wide.inc`

The SHARC does not process the wide samples. Its DAI routes the pins, on its own extension words (the CPU sends them beside the FPGA's): `7E 57 0m oo`, m != 0: DCX_LAN repeats
DFR_SCIF; m >= 2: DCX_FMT repeats DFR_WFM; `7E 58 A5 3C`: DFX_TXIF repeats DCR_PLAY (SRU group D sources
DAI_PB07_O / PB06_O / PB09_O [D HWR table A-79]). No core time (nothing runs per frame), no
word can slip. The words are sub-functions of 7E, so no other command word passes an extra test (the first version tested the opcodes AB / AC for every word). The transmit route exists only in the transmit programs (TX_ENABLE) and needs the key A5 3C (16 bits: the link fuzzer sends 7E words with random arguments). With oo bit 6 (AC: always) the DSP acknowledges
(`FE 57 tr 01`). In modes 2 / 3 SPORT4 B is fed zero words (its SRU input tied LOW), so the samples on DFR_WFM are never
read as ICOM's overload side channel or as WFM audio.

- [sim] `dsp/tools/widecheck.py` (check.sh step 17, 16 checks): 67 312 / 38 412 consecutive pattern words
  bit-identical on DCX_LAN / DCX_FMT, back to the SPORTs after `7E 57 00` (the 12 kS/s stream then runs on
  DCX_FMT again), speaker audio and status replies bit-identical with and without the stream, DFX_TXIF =
  DCR_PLAY between `7E 58 A5 3C` and the next 7E 58 word, nothing without the key, nothing in the receive-only program. The runner (`sharc_iop.c`) learned pin-to-pin routes for this.
- Image names: `dsp/build.sh` still calls its radio images 25U / 25V; built from this branch they are **not**
  the released 25U (they contain `wide.inc`). The coordinator names the merged build.

### 5.3 Firmware: `rtcore/iqw.c` (console `iqw`), `rtcore/datv.c` (console `datv`)

- `iqw_open(mode, gain, pattern)`, `iqw_read(dst, max_frames)`, `iqw_gain`, `iqw_close`; console
  `iqw open 1|2|3 [gain] [pat]`, `stat`, `check`, `gain`, `close`.
- SSIF5 (line A, DMA channel 12) and SSIF3 (line B, DMA channel 8), each with the ping-pong DMA of `iq.c`
  into a ring of 16 x 50 ms. The marker is found in each line's stream, after that words are counted.
- A DMA overrun (main loop away for more than 50..100 ms) restarts the stream by itself and counts the lost
  samples. No marker within 400 ms = the loaded FPGA / DSP images do not know the word: the stream closes
  with that reason. **With the released images (OWN18T + 25U) that is what happens**: the firmware side is
  inert until OWN20W / OWN20WT and a DSP with `wide.inc` are built in.
- Rules: exclusive with the 12 kS/s stream (`STREAM_OPEN` IQ gives ESTATE while the wide stream is open,
  and the reverse); modes 2 / 3 refused in WFM; scope spans 4..8 refused / clamped while it runs
  (`rx_wide_iq`); paused while the transmitter holds the IF-DSP; closed with the receiver.
- [sim] `emu/fw/test_fw_iqw.py` (suite fw-iqw): section 5.4.

### 5.4 Measured end to end (emulator)

| Test | Result |
|---|---|
| FPGA RTL words -> DSP route model -> SSIF / DMA models -> firmware -> `iqw_read`, 384 kS/s | the samples read are the FPGA's, in order; 8 tones -165..+170 kHz within **0.02 dB**, level -24.68 dBFS as in the RTL run; alias tone **73 dB** down |
| the same at 192 kS/s, 16 bit | within 0.17 dB to +-85 kHz, alias 97.6 dB down |
| counter pattern, mode 3, 120 s, consumer in the main loop | 46 080 000 samples in order, 0 lost, 0 resyncs, 0 overruns (section 9) |
| forced overrun (DMA re-arm dropped for 0.3 s) | re-synchronises itself, pattern in order again |
| images without the wide mode | closes within 0.5 s, sends `AB 00`, the 12 kS/s stream opens afterwards |
| CPU cost | stream service under 1 %, `iqw_read` 0.8 % at 384 kS/s (192 MIPS assumed; section 9) |

## 6. The wide modes, one by one

"Today" = the released images and firmware; "wide" = with OWN20W + `wide.inc` + this firmware.

| Mode | Needs | Receive today | Receive, wide | Transmit |
|---|---|---|---|---|
| DRM (10 kHz) | +-5 kHz | no: the 12 kS/s ring is +-4.5 kHz. The DSP's 48 kS/s raw stream would do (API format missing) | mode 1 (96 kS/s) | today's path (+-20 kHz) carries it; needs an IQ source for the DUC (the DSP's `7E 02` data sources are audio) |
| AIS, 9600 Bd packet (25 kHz) | +-12.5 kHz | as DRM: 48 kS/s raw only | mode 1 | fits +-20 kHz; 9600 Bd FSK through the FM modulator if its audio path passes 5 kHz [?] |
| VDL2 (25 kHz, D8PSK 10.5 kBd) | +-12.5 kHz | as DRM | mode 1 | - |
| Radiosondes (about 20 kHz) | +-10 kHz | as DRM | mode 1 | - |
| APT (about 40 kHz, 137 MHz) | +-20 kHz + Doppler | marginal even with 48 kS/s raw (flat to +-20 kHz only) | mode 1 (+-42.5 kHz) | - |
| LoRa 125 kHz | +-62.5 kHz | no | mode 2 (192 kS/s 16 bit, +-85 kHz) | the 192 kS/s transmit path (+-85 kHz), CPU feeder missing |
| LoRa 250 kHz | +-125 kHz | no | mode 3 (384 kS/s 8 bit) | no (shaper / wider path needed) |
| LoRa 500 kHz | +-250 kHz | no | no (576 kS/s three-line mode, not built) | no |
| DVB-S 125 kS/s (169 kHz) | +-84.4 kHz | no | mode 2 or 3 | 192 kS/s path (+-85 kHz): fits |
| DVB-S 250 kS/s (338 kHz) | +-169 kHz | no | mode 3 | no (symbol shaper needed) |
| DVB-S 333 kS/s (450 kHz) | +-225 kHz | no | no (576 kS/s mode not built; CPU too slow) | no |
| DVB-S 500 kS/s (675 kHz) | +-338 kHz | no | no (FPGA demodulator needed) | no |

Above 25 MHz every entry also needs the signal inside the IF window: with today's 1 MHz LO steps a channel
within the mode's half width of a whole MHz is cut by the window's edge (item 5 of section 4b). 146.500 MHz
is in the middle; 437.000 MHz is on the edge.

## 7. DATV

### 7.1 What exists now

- `main/datv/`: DVB-S (EN 300 421) receiver and coder, own code, GPL-3 (nothing ported). Receiver: mixer,
  64-phase polyphase root-raised-cosine matched filter (roll-off 0.35), Gardner timing, fourth-power
  frequency estimate (carrier within +-10 % of the symbol rate), decision-directed phase loop, 4-bit soft
  decisions, Viterbi K = 7, search over code rate / puncture phase / rotation / inversion, deinterleaver,
  RS(204,188), energy dispersal -> 188-byte packets. Any sample rate from 1.25 to 8 samples per symbol.
- [sim] host tests (`main/datv/test`, 749 checks): bit-exact transport stream for 125 kS/s at 192 kS/s
  (16 bit) and 250 kS/s at 384 kS/s (8 bit, rms 25 LSB), all code rates, with +-7..10 % carrier offset and
  20 ppm clock offset. Error-free from Es/N0 **2.4..2.65 dB (rate 1/2), 4.1 (2/3), 5.2 (3/4), 6.1..6.4 (5/6),
  7.0 dB (7/8)**; first packet 0.14..1.2 s after the start (to 2.3 s with the rate searched).
- [sim] cost on the Cortex-A9 (instruction counts in Unicorn, the digi library's method; 192 MIPS assumed,
  not measured on the radio):

  | Signal | Instructions per sample | CPU |
  |---|---|---|
  | 125 kS/s at 192 kS/s, rate 1/2 .. 7/8 | 304 .. 384 | 30 .. 38 % |
  | 250 kS/s at 384 kS/s, rate 1/2 | 294 | 59 % |
  | 250 kS/s at 384 kS/s, rate 3/4 / 7/8 | 347 / 375 | 69 / 75 % |

  RAM 41.2 kB per receiver + 6.6 kB tables; code about 14 kB.
- `rtcore/datv.c`: `datv rx <symbols/s> [12|23|34|56|78]` opens the wide stream in the right mode, runs the
  receiver in 8 ms slices, steps the FPGA gain, counts packets / PIDs / continuity. [sim] the receiver as
  built into the firmware image decodes the 250 kS/s capture to the same 44 packets as the host
  (section 9).
- Transmit coding (`dvbs_tx.c`: TS -> 2-bit QPSK symbols) and a floating-point shaper for test signals.

### 7.2 Verdict

| Question | Answer |
|---|---|
| Receive DVB-S 125 kS/s to a transport stream in the radio | **Yes** (30..38 % of the CPU; wide mode 2 or 3) |
| Receive DVB-S 250 kS/s to a transport stream | **Yes, as a dedicated mode** (59..75 % of the CPU: no digital-mode decoders beside it, the UI gets what is left). Rate 1/2 gives a 230 kbit/s stream |
| Receive 333 kS/s | **No** as built: needs the 576 kS/s three-line mode and about 100 % of the CPU. Only with the matched filter / timing / carrier in the FPGA |
| Receive 500 kS/s | **No** without an FPGA demodulator; analog: inside the nominal 1 MHz window but unmeasured |
| DVB-S2 | not implemented. LDPC for normal frames is about 42..85 % of the SHARC at 125 kS/s [E, `docs/DATV_FEASIBILITY.md` 4.3]; the wide stream does not pass through the SHARC's core today |
| Transmit DVB-S 125 kS/s | **Path exists in FPGA and DSP** (192 kS/s samples, +-85 kHz >= the 84.4 kHz needed). Missing: the CPU's feeder (SSIF0 transmit DMA + keying in `tx.c`), an integer shaper, the level plan against the analog ALC. Coding cost on the CPU is negligible |
| Transmit 250..500 kS/s | needs the symbol shaper in the FPGA (section 4b item 4) |
| Linearity for QPSK with roll-off 0.35 (not constant envelope, 3..5 dB peak to average [E]) | IMD3 -29 dBc measured on HF means shoulders of about -25..-30 dBc [E]; decodable, neighbours see it. The analog ALC holds the peaks at the set point (release of seconds), so average power is PEP minus the peak-to-average ratio: about 3..5 W from 10 W PEP [E]. Not measured on 2 m / 70 cm, never tried with a continuous wide signal: first tests at the lowest power into the Siglent, watching THML |
| Where the modem runs | main CPU (built). The FPGA has no room in the standard image (97 %). The SHARC uses about a quarter of its frame time for the receiver but does not see the wide samples in its core (they pass its pins) |
| Video on the 480x272 screen | **built (20261219, docs/DATV_VIDEO.md)**: H.264 (libavcodec, all profiles, 8 bit) on the DATV screen; 320x240 15 fps = 16 % of the CPU, 352x288 25 fps = 33 % [sim]; supported with 125 kS/s. H.265 / MPEG-2: not decoded; no audio |
| QO-100 | only as the 70 cm / 2 m IF of a transverter: the same answers as above for the IF signal |

### 7.3 What is missing for DATV on the air

1. OWN20WT + a DSP with `wide.inc` built into the firmware and loaded on the radio (first load with the
   owner present), then the level and flatness of the wide stream measured against the HP 8642B.
2. The IF window measured (amplitude, group delay) and the LO centred by the sub firmware.
3. A sink for the transport stream (UDP / TCP over the WLAN or USB), PSI parsing, a player.
4. For pictures on the radio: an H.264 decoder port and its benchmark; MP2 / AAC audio.
5. For transmit: the CPU feeder and shaper, the ALC behaviour with a wide signal, IMD on VHF / UHF.
6. Band plan: 437 MHz (436-438 MHz DATV, satellites have priority); nothing wider than 20 kHz on 2 m
   (`docs/DATV_FEASIBILITY.md` 8).

## 8. For the other agents: what the IQ path offers

- **Unchanged:** the 12 kS/s ring (`O705_RING_IQ`, mode 2 groups, +-4.5 kHz), the scope, the receiver.
  `rtcore/iq.c` got two lines (`iq_is_open()`, the refusal while the wide stream is open), `rx.c` the word
  `AB` in `rx_allowed`, `rx_wide_word()` (it sends the DSP route word `7E 57 0m 00` and the FPGA word `AB mm gg oo`) and the span clamp `rx_wide_iq`.
- **New rates** (only with OWN20W + `wide.inc` loaded; else `iqw open` ends with "no marker"): 96 kS/s
  int16 (+-42.5 kHz), 192 kS/s int16 (+-85 kHz), 384 kS/s int8 (+-170 kHz), centred on the dial (+ word 12,
  which the firmware sends as 0). `iqw_read()` gives interleaved I, Q in memory order; a consumer must come
  back within 50 ms or call `iqw_read` at least that often while it works.
- **Not at the same time:** the wide stream and the 12 kS/s ring (CPU side: one owner of the SSIF clock
  set-up; FPGA and DSP would allow mode 1 beside it); wide modes 2 / 3 and WFM (DFR_WFM carries samples);
  the FPGA's wide scope spans 4..8.
- **RDS** (the WFM / RDS branch, merged into the FPGA sources here): its baseband travels on DFR_RXIF and the 12 kS/s
  stream; the wide stream never touches DFR_RXIF, but since the CPU side is exclusive there is no RDS while the wide stream
  is open.
- **DSP:** `src/wide.inc` uses 0xB77F0..0xB77FF and one compare at the end of `app_cmd` (opcodes above AA jump to `wd_cmd`); nothing runs per frame (for modes 2 / 3
  it ties SPORT4 B's data input LOW through SRU_DAT1 and restores it at `7E 57 00` / `7E 57 01`).
  Sub-functions 7E 57 / 7E 58 are taken; reply class `FE 57`. One known red check: section 9.
- **FPGA:** command words AB / AC (strict, like A7), debug word 44, VERSION 46441308. A decoder that wants 25 kHz channels
  without new images can ask for the DSP's `7E 01 01` stream (48 kS/s raw) - not exposed by `iq.c`.

## 9. Measured numbers of the emulator runs

`emu/fw/test_fw_iqw.py` (suite fw-iqw, 12 / 12), firmware 20261218v41, 2026-12-19. The emulator's CPU clock is 8 cycles an
instruction (48 M instructions a virtual second); percentages at 192 MIPS are the project's assumption for the real CPU.

| What | Result |
|---|---|
| Mode 3 (384 kS/s), counter pattern, 120 s, the firmware's own consumer in the main loop | **46 080 000 samples in order, 0 pattern errors, 0 lost, 0 resyncs, 0 DMA overruns**; 95 904..96 000 words/s on each line |
| Mode 2 (192 kS/s) / mode 1 (96 kS/s), 20 s each | 3 840 000 / 1 920 512 samples, 0 errors, 0 lost |
| 384 kS/s: RTL frame words through routes, SSIF, DMA, `iqw_read` | samples identical to the FPGA's; 8 tones to +-170 kHz within 0.024 dB (-24.68 dBFS); alias tone 73.1 dB down |
| 192 kS/s, 16 bit, the same | 8 tones to +-85 kHz within 0.17 dB; alias tone 97.6 dB down |
| DMA re-arm dropped for 0.3 s | 5 overruns, 5 automatic resyncs, 12 201 frames counted lost, pattern in order again afterwards |
| Images without the wide mode (FPGA or DSP) | closed after 0.4 s with the reason; the 12 kS/s stream opens afterwards |
| `iqw_poll` while the stream runs | about 2 500 instructions a main loop pass more (1.5 M a second at the emulator's 614 passes/s: under 1 % at 192 MIPS) |
| `iqw_read` | 3.9 instructions per sample: 1.5 M a second at 384 kS/s (0.8 %) |
| pattern consumer (`iqw_read` + a test of every sample) | 34.8 instructions per sample: 13.3 M a second at 384 kS/s (7 %) |
| DVB-S receiver in the firmware image, capture 250 kS/s rate 1/2 at 384 kS/s int8 (Es/N0 8 dB, +5 % carrier, +20 ppm), fed from memory | 44 packets, 0 uncorrectable, FNV-1a c0b8fb2b = the host build; **272 instructions per sample = 104.6 M a second (54 % at 192 MIPS)** |
| `datv rx 250000` with silence | stream RUN, AGC steps the FPGA gain; the emulator's 48 MIPS cannot run the receiver in real time at this rate (samples dropped, no DMA overrun). `datv rx 62500` (mode 1): 2 s, 0 lost |

IF-DSP (`dsp/check.sh`, 122 steps): all pass except **`cosim_txpoll`, case span0+stall60** (the transmit ring under a 60 % core
stall: "ring + buffer empty 1" where 0 is wanted). On main the case passes with 2 words to spare; in this branch it fails
as soon as `wide.inc` is linked in, even when nothing calls it - a longer boot stream shifts the phase of the injected stalls.
It is not caused by anything the new code executes, but it is red and the coordinator should know that this case decides on
program length. (Resolved 2026-12-19, IF-DSP 25W: over 8 stall seeds main's 25U fails the same ring criterion too, every run keeps DFX_TXIF word for word; the case now checks that over four seeds - dsp/STATUS.md.) The link fuzzer found the first transmit-route key (8 bits) once in a random 7E word; the key is 16 bits now
(fuzz groups rx, trx, trx_overrun, trxconv pass).

FPGA: `fpga/sim/run_all.sh` on the merged sources: every suite passes (test_wide 41, test_rds 6, test_top 46, test_link 57,
test_duc 7, ...).

## 10. USB 12 kHz IF output

The 27M IF-DSP candidate provides selectable USB output: CI-V `1A 05 01 09` reads or writes `00` (AF,
the power-on default) or `01` (IF). The setting is kept in RAM and restored across receiver
restarts. Writes are refused while RX is stopped or TX owns the DSP, and IF is refused unless
the running DSP is the supported 27M image. IF is silent during transmit; WFM falls back to AF
because its FPGA input is FM baseband rather than receiver IQ. USB output keeps the existing
USB gate and level law; speaker and Bluetooth audio remain AF.

The IF is 48 kS/s real PCM centered on 12 kHz, made from the FPGA's 48 kS/s IQ using a
129-tap FIR with a nominal 11 kHz cutoff and 64-sample delay. A broadband IQ peak detector sets
a common gain for the IF, independent of the receiver's narrowband AF AGC. It attacks immediately,
releases with a 300 ms time constant, and is capped at 32768x on weak input or silence. Strong
off-channel signals can reduce the gain of the wanted signal. The existing USB output level and gate
remain in effect. The simulator measured gain flat
within 0.1 dB at tested offsets through +-10 kHz, and strong rejection at +-12 kHz; this is
not a full +-12 kHz passband guarantee. FIR history is cleared after hold, WFM, transmit,
or a mode selection. The simulator checks AF compatibility, sideband images and fallback.

On a radio receiving NOAA with the scope disabled, demodulation of the centered USB IF was
unintelligible, although speaker and USB AF were clear. With the radio tuned 5 kHz below the
station, an offline decoder recovered clear speech at the offset, but the capture showed
nearly equal mirror-image energy around 12 kHz. A separate 3 kHz offset test showed coherent
quadrature in the existing mode-2 IQ stream. These observations did not identify the cause.

A temporary radio diagnostic counted 121244 unsuccessful SPORT1 output attempts in 242488
input frames in AF mode, and 120548 in 241092 frames in IF mode. An unsuccessful attempt can
occur after the Bluetooth word was already written; these figures do not count complete lost
frames. A candidate software queue preserves partially written pairs and counts whole frames
dropped when the queue is full. Its `E0000082` debug readback is exposed by `dsp report` for
the matching DSP image. The queue passes simulated partial-write and overflow tests. On the radio,
with the scope open, its counter increased by 4517 frames over roughly eight seconds. With the
scope closed it did not increase over an eight-second AF interval or a ten-second IF capture;
one drop was observed across an additional AF capture and AF-to-IF transition. Sustained
backpressure can still overflow it.

With the radio tuned 5 kHz below NOAA, a ten-second scope-off IF capture had 24.5 dB less
integrated energy around 7 kHz than around 17 kHz; the earlier capture had nearly equal
energy. This is an off-air comparison, not a controlled image-rejection measurement.
The user reported that both the centered-IF and offset-IF offline demodulations were
intelligible. The user also reported clear SDRoxide CAT/Audio reception after an I/Q 48 kHz,
-12000 Hz offset, correction-off setup was suggested; the settings and image behavior were not
independently verified. The scope was closed for these tests.

The approximately 1896 instructions per frame measured for the queued candidate with IF and IQ
mode 2 is an average, not proof that all peak workloads meet the 5120-cycle frame deadline.
The existing transmit-budget suite passes its transmit cases for the candidate, but its two
receive cases exceed their 1260-instruction limits; they also exceed those limits on the
preceding 27I simulation image. These failures have not been waived or resolved.
