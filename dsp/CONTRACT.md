# Contract between firmware-main and the IF-DSP program

Written 2026-12-07 by reading, not changing: `main/diag/m_ifdsp.c`, `main/diag/t_dsp.c`,
`main/probes/dsp_boot/main.c`, `main/probes/audio_common/dsplink.c`, `docs/DSP_FPGA_BOOT.md`,
`docs/RX_CONTROL.md`, `main/diag/M_IFDSP.md`, `main/diag/M_AUDIO.md` (open705) and
`tools/sharc/examples/*.asm`, `docs/ref/*.md` (here). "dsp_radio" = `dsp_radio.asm` +
`ic705_dsp.inc` + `boot_kernel.asm`; dsp_min has the same boot, link and identity and no audio.
Nothing in this file was measured on a radio. Since 2026-12-07 (later) there is a second program,
`src/dsp_rx.asm` ("dsp_rx", same boot, link and identity, successor of dsp_radio for RECEIVE); the tables
of sections 1.1 to 1.4 describe dsp_radio as copied, section 1.5 says what dsp_rx does about each gap,
section 4 documents its laws and decisions. Marks: **OK** no gap known in emulation;
**GAP** missing or different; **HW** depends on a hardware fact of section 3.

## 1. Table

### 1.1 Boot

| Item | firmware-main (open705 diag) | ICOM's program | dsp_radio today | Gap |
|---|---|---|---|---|
| Where the stream comes from | IC553 region 1. READ address `0x040008` is hard-coded (`SHARC_ADDR`, `main/probes/dsp_boot/main.c:105`, included by `main/diag/t_dsp.c`); region start `REG_SHARC 0x040000` (`t_dsp.c:64`). The region is only refused when its first 16 bytes are all FF or all 00; tag and content are not checked | tag `30601120`, stream of 0x233E4 bytes | `dsp_radio_r1.bin`: tag `00010000` + 8824-byte stream, same format | **GAP (delivery)**: firmware-main only reads IC553 (opcodes 03 / 9F). Nothing in open705 can write region 1, back it up or restore ICOM's. A RAM-fed boot is not possible on the known wiring (the SHARC hears the flash output, not the CPU) |
| Boot select | RSPI3 word `02000090` (select 1, flag 1), 1 ms; RSPI4 32-bit frames 16 MHz, word `03040008`; DRESD high; 0.5 ms; then `FFFFFFFF` words | boot ROM takes 384 words (kernel) by DMA, kernel takes the blocks | same path, own kernel; in the runner: 2206 words by DMA, 0 lost (modelled boot ROM, no ROM dump exists) | **HW**: real boot ROM behaviour, 16 MHz into the slave, delay after reset (0.5 ms here; `docs/ref/sharc.md` says 500 ms for stock) |
| HSK0 during the stream | after every word: HSK0 low = pause (up to 2 s per pause, at most 0x4000 pauses, each resumes with one uncounted word); HSK0 high = go on | kernel paces the CPU with HSK0 | kernel drives HSK0 high at its start, low only during zero-fill blocks (mkldr.py emits none). Since 2026-12-07 `src/boot_kernel.asm` writes SYSCTL = 0x600000 first: without it FLAG2 is the unconnected ball E14, not DATA2 = HSK0 [C p81 120 350 200 135, 365 252 140 100; D HWR p.24-30; I ICOM kernel 8C095] | settled: HSK0 has R331 220 k to 3R3V [C p81 960 470 150 110], so it reads high ("go on") while the pin is an input |
| End of the stream | stops when HSK1 reads low (checked before HSK0), or after 0x40000 counted bytes (then waits 500 ms more for HSK1 low), or 10 s. HSK1 low before the first word = "no boot" | HSK1 low when the program has started | `board_init` writes FLAGS once: HSK1 low and HSK0 low together, right after the PLL write | OK in emulation. HSK1 has R332 220 k to 3R3V [C p81 960 470 150 110]: high while the pin is an input. dsp_rx (src/board.inc) keeps it an input until the link listens, then drives it low |
| After the stream | RSPI4 off, word `020000A0` (select 2), wait up to 2 s for HSK1 high, 50 ms, then the link | reads region 2 "DSP Data" with its SPI **master** through the FPGA, then HSK1 high | no flash access at all; HSK1 high after 4800 SPORT4 interrupts (about 0.1 s) (dsp_min: core timer, 0.1 s) | **GAP**: dsp_radio's HSK1 depends on BCLK / FRM from the FPGA; without them firmware-main reports "HSK1 not high within 2 s". Use the core timer as dsp_min does |
| Clock | - | PMCTL sequence with divider enable / PLL bypass steps (`0x8014`, `0x8100`), final x20 = 245.76 MHz | writes `PMCTL = 0x14` once, in the kernel and again in `board_init` | **GAP / HW**: no bypass and lock wait as the hardware reference asks for; the model does not punish this |

### 1.2 Link and identity

| Item | firmware-main | ICOM's program | dsp_radio today | Gap |
|---|---|---|---|---|
| Framing | RSPI3 2 Mbit/s, mode 0, 32-bit words MSB first; writes only while HSK0 is low, reads (`FFFFFFFF`) while it is high; a waiting reply is drained first | SPIB slave, chained DMA, HSK0 = reply ready | SPIB slave `SPICTLB 0x4306`, DMA ring of 64 words, polled once per SPORT4 interrupt; HSK0 as ICOM | OK in emulation. The ring is polled, not interrupt driven: a burst of more than 64 words between two polls would be lost (firmware-main sends one word at a time with a gap and a drain before each, so it has not been seen) |
| Status poll | `80000000`, waits for HSK0, reads one word; `mif_service` polls twice | queues changed status words (classes 0, 1, 2, 7, 8, 9) | always the one class-1 word | OK for receive (firmware-main uses classes 1 and 9 only) |
| Identity | six requests `E0000002, 3, 0, 1, 4, 5`, each read up to 18 times until a class-F word; values are shown, **not compared** (`m_ifdsp.c:456`, `t_dsp.c:320`) | program `F0333036` = 3.06 (second half 1.12), FPGA 3.00 / 1.01, data 3.00 / 1.00 | constants: program `F0333036` / `F0303031`, FPGA `F0333030` / `F0313031`, data `F0333030` / `F0313030`; ready at the third frame after the request | **GAP (decision)**: dsp_radio claims ICOM's version 3.06 so that ICOM's main firmware accepts it. For open705 the program should say what it is; its FPGA and data versions are invented constants (ICOM's come from the flash tags) |

### 1.3 Command words sent at `ifdsp on` (M_IFDSP.md section 3)

dsp_radio stores every word in `CMDTAB[opcode]` and acts on three opcodes.

| Word(s) | firmware-main sends | ICOM's program | dsp_radio today | Gap |
|---|---|---|---|---|
| 00 function bits | `00400306` then `00400106`; AGC off, NB, NR, ANF, notch, RTTY bits | receive on, AGC on/off, NB, NR, notches | ignored | **GAP**: AGC off, NB, NR, notches; "receive on" bit 22 |
| 01 gate / hold | `01000201`, `01001201`, `01841651` (hold), `01841650`, `01841E50` (gate open); hold around every change and while the PLL is unlocked | bit 11 = AF gate; bit 0 = hold: S-meter 0, noise 0, no audio | bit 11 only (mute factor 0 / 1) | **GAP**: bit 0 ignored: audio and S-meter go on during hold; firmware-main's rule "level 0 while held" does not hold |
| 02 route | `020000A0`, `020001A0`, `020001A4` (HF USB), `..A6` CW/RTTY/FM, `..A5` AM; bits 9:8 speaker route 1..3 | output routing; the FPGA snoops bits 5:4 (boot select, stays 2 = the SHARC's SPI master is routed to IC553) | ignored | **GAP**: route (speaker / jack), band bit. Consequence for safety: route 2 is the normal operating state, see STATUS.md |
| 11 BFO offset | CW +pitch, CW-R -pitch, RTTY mark | used | ignored: fixed +/-600 Hz beat note | **GAP** |
| 13 dial / 100 Hz | sent | used (not for tuning the FPGA: the sub-CPU does that) | ignored | OK (nothing to do in receive as far as known) |
| 20 / 21 pass band | edges per mode and filter, shape | FIR accelerator filters | ignored: one 8th-order 1.5 kHz low pass (Weaver, 3 kHz SSB band; same for CW and AM); FM unfiltered | **GAP**: filters per mode |
| 22 mode | `22 TX RX 13`; RX code LSB 01, USB 00, CW 02, CW-R 03, RTTY 04 / 05, AM 0A, **FM 0C (FIL1) / 0B (FIL2, FIL3)**, WFM 0F, DV 10 | all | reads bits 23..16 (the TX-mode byte; firmware-main always sends TX = RX). 00 / 01 SSB, 02 / 03 CW, **0A and 0B = AM**, 0C / 0D / 10 = FM discriminator, others = raw I channel | **GAP / bug**: FM FIL2 / FIL3 (code 0B) is demodulated as AM; RTTY, WFM are pass-through; DV is plain FM |
| 23 RF gain / AGC index | `2300FF07` etc. | used | ignored: fixed AGC (attack about 1.3 ms, decay about 0.4 s, target -12 dBFS) | **GAP** |
| 24, 25, 46 NB, notch, NR | sent when on | used | ignored | **GAP** |
| 27 RX total gain | `27004A00` (HF), other bytes per band / pre-amplifier; 00 = deaf | linear factor before the S-meter | ignored | **GAP**: S-meter does not follow the gain byte |
| 12, 30, 31 scope | `12000000 30000500 3100CB33`, `30000502` | band scope | ignored | not needed for receive audio |
| 40, 41, 42, 43, 45, 51, 57, 58, 59, 61, 62, 71 | replicated constants | various | ignored | 43 (CW pitch) and 41 (audio HPF / LPF) matter later |
| 44 beep | `44tt0000` / `44000000` | tone to the speaker | ignored | **GAP** (test `beep` of diag only checks that the words are taken) |
| 50 / 52 AF level | `50808033`, mute `50000000` | AF gain, beep / side-tone levels; 52 second output | byte 0 of word 50 -> (aa / 255)^2 | partly: taper is ours, 52 ignored |

### 1.4 Replies, audio, analogue control

| Item | firmware-main | ICOM's program | dsp_radio today | Gap |
|---|---|---|---|---|
| S-meter | class 1 (or 9), bits 25..16 = 10-bit level; scale from the stock default rows (HF 61 / 252 / 558 = S0 / S9 / S9+60) | measured level after RX total gain; 253 = S9 on HF | every 10 ms: `473.8 + 10.687 log2(P)` of the averaged IF power, 0..1023; fitted to the emulator's FPGA gain | **HW**: absolute IF level; **GAP**: word 27, hold, slope check against the stock rows above S9 |
| Noise sample (FM / AM / DV squelch) | class 1 with bits 27..26 = 2: byte 0 noise; expected in FM, AM, WFM, DV | every other word in those modes | FM / DV only, in the same word as the level, derived from the level (not a noise measurement) | **GAP**: no real noise detector; none in AM |
| ADC overload | class 9 (bit 31) | reported | never | **GAP** |
| Audio out | none on the CPU side: "the main CPU controls no analogue audio part" (M_AUDIO.md) | DAX_DET1 L -> IC251 -> amplifier; also IC301 (USB / BT), DCX_REC, DCX_LAN, DCX_FMT | DAX_DET1 L only (SPORT2 B, I2S 32-bit) | **GAP**: USB / BT audio, recorder and LAN streams (not needed for a first receiver) |
| Codec IC251 | - | PDN low, then high, AK4951 dummy command, register set over TWI (`docs/ref/ak4951.md`) | PDN lines high from the first FLAGS write; 15 register writes, no explicit dummy command (in the model the first write is not acknowledged and serves as one), no PDN pulse. **dsp_rx since 2026-12-07**: PDN low at start, PDN high, explicit dummy command, ICOM's register list, speaker-on writes (check `pin_audio`) | **HW**: waits between PDN and the first command are [G] (about 1 ms) |
| Codec IC301 | - | initialised first | untouched (PDN_CODEC2 high, registers at reset). **dsp_rx**: initialised first, as ICOM (14 registers on SCL2 / SDAT2); no audio is sent to it | **GAP** (USB / BT audio streams) |
| Amplifier shutdown AFOS | - | switches it (mute) | FLAG13 high for ever, copied from ICOM's steady FLAGS value. **dsp_rx**: low from the first FLAGS write, high only after both codecs and the speaker-on writes, ICOM's order [I 127aa8..127b34] | settled 2026-12-07: ball E3 = ADDR5 = FLAG13, R204 4.7 k to GND, IC273 pin 2 [C p81 120 350 200 135, 850 345 260 115]; low = shut down [D TPA0211 SLOS275E p.3, 9.4.1] |
| ADC / DAC / attenuator | - | owns `SCS_ADC`, `SCS_DAC`, `SCS_ATT`, `DACTLS`, `RXATTS`, `RXTHRUS`, `TXFS` (FLAG7, 6, 9, 14, 10, 5, 4). Corrected 2026-12-07: `SCS_DAC`, `SCS_ATT`, `DACTLS` and the SPI data / clock go to the undrawn blocks of sheet 3/8; **`SCS_ADC` goes to the FPGA sheet (ball C14 per the audit), not to sheet 3/8** [C p81 790 676 310 70]; `TXFS` / `RXTHRUS` / `RXATTS` go to the RF switches IC441 / IC442 [C p82 60 640 300 110]. What ICOM sends: `CONVERTERS.md` [I]. The part types (AD9266 / AD9706) are NOT in the manual [G] | lines held at ICOM's idle levels (`SCS_ATT` low is the idle level of a latch strobe, not a selected part); no converter set-up | **HW, the largest unknown**: `CONVERTERS.md` sections 4, 6, 7 |
| Primary SPI (DPI P01-P04) | - | master: region 2, converters | `SPICTL = 0`, never a master (check 7). dsp_radio / dsp_min: `SRU2` copied from ICOM's master configuration (`SRU2_PBEN0 = 0x0004C001` = DPI_P01 and P04 driven, P03 on the SPI clock enable [D HWR tables A-113 / A-114]). **dsp_rx since 2026-12-07** (`src/board.inc`): DPI_P01..P04 are inputs, no SPI or flag signal routed to them; `RBT_CS_IF` is an input until word 02 selects route 2, then FLAG8 drives it high, never low (checks `pin_static`, `pin_handover`) | dsp_min / dsp_radio keep the defect: examples, not for a radio |
| Transmit | guard in firmware-main: no transmit bit ever sent by the receive module | full TX chain | none: SPORT2 A (DFX_TXIF) never enabled, TXFS low | OK: receive only |

### 1.5 dsp_rx against the gaps of 1.3 / 1.4 (all checked in the runner: `tools/rxcheck.py`, `check.sh` step 8)

| Word / item | dsp_rx | Check group (cases) | Still open |
|---|---|---|---|
| 22 mode | RX mode = byte bits 15..8; table of section 4.1; **0B = FM** (was AM), 04 / 05 RTTY as side-band demodulators, 0F WFM and every unknown code muted | `modes` (31: every code and every FIL of m_ifdsp.c, plus 0D 11 7F) | WFM audio (DFR_WFM) not implemented; DV is FM without a decoder |
| 01 gate / hold | bit 11 AF gate with a 4 ms ramp; bit 0 hold: audio off, S-meter 0, noise 0, sequence byte still | `gate` (13) | other bits (14, 15, 13, ...) ignored |
| 50 AF level | byte 0 through ICOM's measured law (section 4.3); byte 2 = beep level; byte 1 (side tone) stored, not used | `levels` (AF 0..255, bytes 2 / 1 do not move the receiver audio) | side tone needs the keying word (not known); transmit anyway |
| 51 / 52 | stored only (no IC301 path, no second speaker output) | `levels` (speaker audio unchanged by 51 / 52) | decision, 4.4 |
| 44 beep | sine at tt x 10 Hz, level = word 50 byte 2 / 255, independent of AF and gate | `levels` (6 beep cases, off) | |
| 23 RF gain | byte 1 sets the AGC's maximum gain (section 4.5); the AGC index (byte 0) is ignored | `levels` (255 .. 0 on a -100 dBFS tone) | AGC time constant, word 00 bit 8 (AGC off) |
| 27 RX total gain | byte 1 / 0x4A is a linear factor in front of everything (audio and S-meter) | `levels`, `smeter` | the value for unity is our choice, 4.6 |
| 11 BFO | CW / CW-R: moves the window so that the audio beat note is the word's value | `modes`, `demod` | |
| 20 / 21 pass band | window centre and half width from the last of the two; 11 low-pass classes, 8th-order Butterworth (section 4.7) | `filters` (21 cases: pass, -3 dB edge, stop band) | shape bit (sharp / soft), PBT / IF shift, notch (25), NB (24), NR (46) |
| S-meter | post-filter (in-band) power, 5.08 steps per dB, S9 = 253 at -62.2 dBFS, word 27 and hold honoured | `smeter` (11) | overload flag, noise detector in AM / WFM, HW calibration |
| AM / FM | AM: envelope, AGC on the carrier; FM: arcsine discriminator, no AGC | `demod` (22) | de-emphasis, squelch noise from a real detector |
| Frame budget | 342 .. 365 instructions per frame (6.7 .. 7.1 % of the 5120 core cycles); dsp_radio 333 | `budget` | |

## 2. Main gaps, in short

1. No way to put the program into IC553 and to restore ICOM's (firmware-main side).
2. Converter and analogue bring-up owned by the DSP: ADC / DAC set-up lines, codec sequence, AFOS.
3. Command-word set: hold bit, mode codes (0B), RX total gain, BFO, AF route, AGC settings, filters.
4. S-meter and noise words: level law tied to the emulator, no noise detector, no overload flag.
5. Identity: the program should stop claiming to be ICOM's 3.06 once only open705 firmware talks to it.
6. Robustness: HSK1 tied to the FPGA frame clock, PLL write without the bypass sequence, SRU2 copy.

## 3. Hardware facts that are guesses and need a measurement on the radio

1. **ADC / DAC / attenuator set-up.** Does DFR_RXIF carry a usable signal when the SHARC never
   writes the AD9266 (ICOM's FPGA may need the ADC's DCO delay register, `docs/ref` and
   `705-qemu/docs/research/fpga_design_spec.md` 2, all [G])? Which wires carry that SPI (assumed:
   the primary SPI on DPI P01-P03, the same pins that reach IC553 - confirmed for data and clock [C p81
   790 676 310 70])? Meaning and idle levels of
   `SCS_ADC`, `SCS_DAC`, `SCS_ATT`, `DACTLS`, `RXATTS`, `RXTHRUS`, `TXFS`. If the ADC needs the SPI
   master, the rule "never enable it" has to be replaced by a reviewed, chip-select-safe design.
2. **Clocks.** MCLK = 12.288 MHz at CLKIN and present right after FPGA configuration; CLK_CFG
   straps (CLK_CFG0 = 0 by R214 47 k to GND [C p81 100 230 180 130], CLK_CFG1 = 1 by R208); BCLK 3.072 MHz on DAI_P04 and FRM 48 kHz on DAI_P14 (the emulator pin
   shows 96 kHz edges on P2_9); whether the FPGA needs anything from the DSP before it sends them.
3. **Sample format and level on the FPGA links.** DFR_RXIF: slot order (L = Q, R = I), sign of Q
   (side-band sense), 24 bits left-justified, I2S one-bit delay, a possible status word in the
   stream; full scale ("0 dBm at the ADC + 10.8 dB on HF" is the emulator's calibration); centre
   frequency = the sub-CPU's tuning word. DFR_WFM, DFR_SCIF likewise.
4. **AFOS.** Settled 2026-12-07: ball E3 (ADDR5 = FLAG13), R204 4.7 k to GND, IC273 pin 2 SHUTDOWN [C];
   low = shut down, TTL-compatible input [D TPA0211 SLOS275E p.3]. Left to measure: nothing but the
   audible result (pop at power-up).
5. **Codecs.** PDN_CODEC1 / 2 on FLAG11 / 12 (high = running assumed from the AK4951 data sheet),
   I2C buses (IC251 on DPI P13 / P14, IC301 on P10 / P11), the second I2C target 0x18 ICOM's
   program addresses, data format of DAX_DET1 against the register values copied from ICOM.
6. **Handshake lines.** Levels of HSK0, HSK1, RTD while the SHARC is in reset and in its boot
   ROM (settled: R331 / R332 220 k on HSK0 / HSK1, R209 100 k on RTD, to 3R3V [C]: all read high); real timing of HSK1 low / high with ICOM's program; how many bytes the
   SHARC takes; number of HSK0 pauses. `ifdsp_stream()` prints all of these.
7. **FPGA routing.** What ICOM's FPGA really does for boot select 1 / 2 / 3 and for the `02`
   words in operation (the routing table in the notes is the emulator's own FPGA design), and
   whether in route 2 a floating or driven `RBT_CS_IF` can select IC553.
8. **Boot ROM.** No dump: kernel size (384 words), the P1I hand-over, SPI mode and word order
   are from ADI documents and ICOM's stream, modelled, never run on silicon with our kernel.
9. **Identity timing.** Reply at the third frame after the request; firmware-main's 2 ms / 20 ms
   waits are guesses too (DSP_FPGA_BOOT.md 8).
10. **PSVS** (FLAG0 input, CPU P7_3): function not determined.

## 4. Laws and decisions of dsp_rx (receive only)

Marks: **ICOM** = value or law taken from the notes (copied, not measured here); **own** = our choice.

4.1 **Mode table** (word 22, RX mode byte = bits 15..8; firmware-main sends TX = RX, `m_ifdsp.c:169`,
guard `mif_allowed` :216). Codes from `m_ifdsp.c:56-67` and :158, `M_IFDSP.md` section 4:
00 USB, 01 LSB, 02 CW, 03 CW-R: side-band demodulator (Weaver); 04 RTTY (lower side band as the row's
normal = 1, like LSB), 05 RTTY-R (like USB) [own: RTTY demodulated as SSB, the mark / shift are audio
tones]; 0A AM; 0B and 0C FM (0C = FIL1, 0B = FIL2 / FIL3, `m_ifdsp.c:158`); 10 DV = FM (no decoder);
0F WFM and every other code (06..09, 0D, 0E, 11..FF) muted [own: dsp_radio passed the raw I channel
and took 0D as FM; firmware-main sends neither].
4.2 **Word 01**: bit 11 = AF gate (open = 1), bit 0 = hold (`M_IFDSP.md` 4, `dsp_mock.md` 4: hold =
level 0, noise 0, no audio, class-1 sequence byte stands still; ICOM). The gate gain ramps over 4 ms
(1/192 per sample; `dsp_mock.md` 5 uses a 4 ms ramp, own). Before any word 01 the gate is closed [own].
Hold and a closed gate both silence the receiver; the S-meter keeps measuring with a closed gate and
reads 0 only in hold.
4.3 **AF level** (word 50 byte 0 = AF 0..255): the speaker amplitude of a steady tone follows ICOM's
measured law (`dsp_mock.md` 8.2: AF 16 / 32 / 64 / 96 / 128 / 160 / 192 / 224 / 255 -> 0.0034 / 0.0108 /
0.053 / 0.158 / 0.358 / 0.683 / 0.836 / 0.870 / 0.879, peak amplitude assumed [own reading of "level"]);
log-log interpolation between the points and below AF 16 with the slope of the first segment, AF 0 =
silence [own]. One factor table (`gen_rx_tables.py` AFTAB), 256 entries, strictly increasing. The
reference amplitude 0.30 at factor 1 is the common output level of a steady SSB tone after the AGC, a
fully modulated AM carrier and a 5 kHz FM deviation [own]; at AF 255 these are 0.879.
4.4 **Words 50 bytes 2 / 1, 51, 52, 44**: byte 2 = beep level; the beep (word 44 byte 2 = pitch in 10 Hz,
00 = off; `M_AUDIO.md` 124, `dsp_mock.md` 4) is a sine of amplitude byte / 255 [own: the notes give the
bytes only as "level"; firmware-main sends 0x80 at low AF falling to 0x28 at AF 255 so that the beep
stays audible]. It is independent of AF, of the gate and of hold [decision, section 5]. Byte 1 (side tone)
is stored; there is no keying word and no transmit path. Words 51 (USB / BT line) and 52 (second output)
change nothing: dsp_rx has one output, DAX_DET1 L (IC301 is not configured).
4.5 **RF gain** (word 23 byte 1 = rr): maximum AGC gain = 10 000 (80 dB) x 10^(-60 dB x (255 - rr) /
255 / 20) [own: the notes only say that RF gain attenuates before the AGC and lifts the meter floor].
Below the AGC's knee (a signal under about -90 dBFS at rr 255) the audio follows it, 60 dB over the
travel; strong signals are held by the AGC as before. The S-meter does not follow RF gain.
4.6 **RX total gain** (word 27 byte 1 = g): linear factor g / 74 in front of the demodulator and the
S-meter; 0x4A (HF default row) = 1.0, 00 = deaf [ICOM: "a linear factor", 00 deaf; own: unity at 0x4A].
Preamp rows (0x37 etc.) therefore read 2.6 dB lower for the same IF level; whether ICOM's analogue gain
change compensates that is not known.
4.7 **Pass band** (words 20 / 21, the one sent last wins; `20000000` of the default block is not a pass
band). Word 20: lo = 25 x bits 17..9 - 8000 Hz, hi = 25 x bits 8..0, centre c = (lo + hi) / 2, half width
h = (hi - lo) / 2 (`m_ifdsp.c:131`). Word 21 narrow: c = 5 x bits 23..11, width = 50 x bits 5..0, h =
width / 2 (:135). Word 21 FM: width = (code - 10) x 500 + 500 Hz, h = width / 2 (:137). Window centre in
the baseband (shift of the first NCO): USB c, LSB -c, CW c - bfo, CW-R -c - bfo (bfo = word 11, signed
13 bit), AM / FM 0; the second NCO puts it back at the audio centre (+c / -c). Filter = 8th-order
Butterworth low pass of cut-off h, picked from 11 classes (h = 125, 250, 600, 900, 1200, 1500, 3000,
3500, 4500, 5000, 7500 Hz, the half widths of every filter firmware-main sends; the first class with
cut-off >= 0.95 h): -3 dB at the requested edges, > 45 dB down at 1.9 h from the centre. The shape bit
(sharp / soft) is ignored. Without a valid word: SSB c = h = 1500, CW c = |bfo|, AM h = 4500, FM h = 5000.
4.8 **S-meter**: power of the filtered complex signal u (in-band, 256-sample average), field = 568.6 +
15.292 log2(P), clamped 0..1023 = **5.08 steps per dB** [ICOM: `dsp_mock.md` 8, one slope from the noise
floor to S9+60, S9 = 253 at -73 dBm HF]; S9 anchored at -62.2 dBFS = -73 dBm + 10.8 dB [the emulator's
FPGA calibration, carried over from dsp_radio]; the HF rows 61 / 252 / 558 of `M_IFDSP.md` 5 are not
fitted (S0 = 61 sits near -111 dBm, which `dsp_mock.md` 8 says no single slope fits together with the
V/UHF rows). dsp_radio had 3.55 steps per dB (the older CI-V-derived law). Noise word (FM / DV): 2 x (30 -
field) clamped 0..81, field unclamped (about the same dB window as before). Hold: field 0, noise 0.
4.9 **AM / FM level**: AM audio = modulation depth x 0.30 for any carrier level (AGC on the mean of |u|,
time constants as before); FM audio = deviation / 5 kHz x 0.30 (arcsine of the discriminator, THD < 3 %
at 5 kHz), independent of the carrier level; no AGC in FM.

## 5. Decisions needed from the main-CPU side

1. Word 22: DSP reads the RX byte (bits 15..8); dsp_radio read the TX byte (bits 23..16). Equal as long
   as the guard keeps TX = RX.
2. Words 20 / 21: "the one sent last" is a DSP-side rule taken from `M_IFDSP.md` 4. SSB with word 21
   (`21096001..0A`, V) is treated like CW narrow (centre / width): its meaning is not known.
3. WFM (0F) and DV: WFM is muted here (its audio is on DFR_WFM); DV is FM. Say if WFM should be FM.
4. Beep / side-tone bytes: `dsp_mock.md` 4 calls them attenuations, `M_IFDSP.md` levels. dsp_rx reads
   them as levels (byte / 255), independent of AF, gate and hold. Also: words 51 / 52 only stored.
5. Word 43 (CW pitch): `M_IFDSP.md` 4 `(pitch - 300) / 5`, `dsp_mock.md` `pitch / 10`: both give 3C at
   600 Hz. dsp_rx ignores it (the beat note comes from word 11).
6. Word 27: unity = 0x4A is our choice; VHF / UHF rows (0x72, 0x68) shift the meter by +3.8 / +3.2 dB.
7. Hold and the beep: ICOM "gives no audio" in hold; dsp_rx silences the receiver, not the beep.

**Resolved 2026-12-07 (night) from ICOM's code, addresses in `ICOM_FINDINGS.md`:** 1 settled (RX = bits 15..8, TX =
23..16; byte 0 = CW rise time bits 5..4 + TX filter bits 3..0, not a constant). 2 settled (last word wins; SSB with
word 21 = a narrow band-pass at 1500 Hz; no PBT / IF-shift word exists, the CPU folds it into the edges). 3 settled:
WFM is ready audio on DFR_WFM slot 0, DV audio returns from the DV-DSP on DDR_DVO (muting WFM stays right until that
stream is handled). 4 settled: levels, byte / 255; ICOM adds the beep BEFORE the AF law and gates it with word 01
bit 12 (dsp_rx: after, ungated - open change). 5 settled: bits 14..8, 300 + 5 x field Hz, side tone / CW auto tune
only. 6 settled: a linear factor with no unity in ICOM's code; 0x4A = 1.0 stays our calibration choice. 7 settled:
ICOM's tones continue during hold. New, also from the code: RF gain is ICOM's step attenuator (0.5 dB steps), not an
AGC limit; S-meter slope 5.184 steps / dB taken from the AGC state; a reply is a block of ten words.
**Still needs the radio or the main-CPU side:** the real frame rate behind ICOM's 4-frame blocks; sharp / soft
polarity of word 20 bit 23; S-meter absolute calibration; TX side-band sign and level against power; what the FPGA
puts into the low bytes of its words; which IC301 channel is USB and which Bluetooth; words 57, 61, 62.

## 6. OUR extension: IQ stream to the main CPU (extension word `7E 01`; not ICOM's)

Status: implemented in `src/iqout.inc`, checked by `tools/iqcheck.py` (check.sh step 10) in the standalone runner only.
Nothing here was measured on a radio. Tags: **[C]** schematic, **[D]** data sheet / manual, **[I]** ICOM's program 3.06,
**[G]** guess / own choice. Format version of this section: **1**.

### 6.1 What it is, and which link carries it

The decoders on the main CPU (FT8 / JT / PI4 / CW, DCF77 / eCzas phase decoders) need complex baseband. The DSP puts it on
one of the three serial streams that go from the DSP to the CPU, next to the normal speaker audio (which is never touched):

| Stream | DSP side | CPU side | What ICOM's program sends there | open705 firmware-main reads it today |
|---|---|---|---|---|
| `DCX_REC` | DAI_P02 (N8), SPORT7 B [C audit 1.3] | P2_10 = SSIRxD0 = SSIF0 RX | L = receive audio before the AF volume after the squelch, R = microphone / TX monitor (`M_AUDIO.md`, `dsp_mock.md` 5) | yes (audio capture, meters) |
| `DCX_LAN` | DAI_P05 (M12), SPORT6 A [C] | P2_6 = SSIRxD3 = SSIF3 RX | demodulated audio and the band-scope packets in-band [M, `RX_CONTROL.md` 2.2] | no |
| `DCX_FMT` | DAI_P10 (L11), SPORT6 B [C] | P7_10 = SSIRxD5 = SSIF5 RX | network audio; in FM the sub-audible discriminator for CTCSS / DCS [M, `dsp_mock.md` 10.3a] | no |

All three are clocked by the FPGA (BCLK on DAI_P04, FRM on DAI_P14, 48 kHz frames, I2S, two 32-bit slots per frame, L slot first);
each carries 2 x 32 bit x 48 000 words per second, in every mode of this stream [C audit 1.3; ICOM's SPCTL = 0x4189F0 / 0x24189F0 = 32-bit
slots, `sharc.md` 5]. SSIF3 and SSIF5 have no clock pins of their own: stock sets `SSIPMD_CIM = 0x4101`, which makes them use the SSIF0 pins
(`RX_CONTROL.md` 1) [E/M].

**Choice: default `DCX_FMT` (SSIF5), selectable `DCX_LAN` or `DCX_REC` with the `xx` byte.** Reasons: `dsp_rx` sends nothing on any of the three
today, so nothing is lost on a free one; `DCX_REC` is the stream firmware-main already uses for recorder audio, meters and the audio scope, so the
IQ stream would take that away; `DCX_LAN` will be needed for scope data from the DSP (ICOM sends the scope in-band there). What is lost while the IQ
stream runs on `DCX_FMT`: only what ICOM puts there and `dsp_rx` does not produce anyway: network (LAN) audio and, in FM, the sub-audible stream
for CTCSS / DCS decoding on the CPU. If a later DSP program sends those, they need another stream, or the IQ mode is off while they are wanted.
The speaker audio (`DAX_DET1` L) and the class-1 replies are bit-identical with the stream on or off (checked, every mode and stream).

### 6.2 Control: extension word `7E 01 mm xx`

Opcode 7E is not one of ICOM's 27 command opcodes (`dsp_mock.md` 9.1: 00 01 02 11 13 20 22 23 24 25 27 40 41 42 43 44 45 46 50 51 52 57 58 59
61 62 71, plus 10 12 21 30 31 47 48 6B 70 80 E0 in the dispatcher). ICOM's DSP has the 256-entry jump table at DM 0xB2AFA: the init block at
0xB2AF8 holds the default handler 0x125C3B in slot 0x7E (read from `r1blocks/033_INIT_L32_0b2af8.bin`), and 0x125C3B is a bare return [I]. So ICOM's
DSP ignores the word; our DSP takes it. Only our DSP answers it, so a CPU that wants to use it must first ask `7E 00 00 00` (below).

| Word | Meaning |
|---|---|
| `7E 00 xx xx` | version / capability query (bit 7: side tone in receive; bit 15: `7E 05` transmit attenuation, 23G / 23H). Reply| the coordinator's query (dsp_rx.asm `ext_cmd`): reply `FE 4F vv cc`, vv = `EXT_VERSION` (1), **cc bit 2 = IQ stream present** (`IQ_CAP` = 1) |
| `7E 01 mm xx` | mm = 0 off, 1 raw 48 kS/s, 2 decimated 12 kS/s, 3 channel-filtered `u`, 4..FE ignored; `xx` = stream: 0 `DCX_FMT` (default), 1 `DCX_LAN`, 2 `DCX_REC`, 3..FF: the word is ignored |
| `7E 01 FF xx` | query (xx ignored). Reply (class F, like an identity reply: queued, the first word of the next poll's reply block, no HSK0 of its own; section 7): `FE 49 vm sc` |

Reply `FE 49 vm sc`: byte 2 = 0x49 ('I'); `v` = stream format version (1); `m` = active mode 0..3; `s` = active stream 0..2; `c` = modes available as a bit
mask (bit 0 mode 1, bit 1 mode 2, bit 2 mode 3: 7). Example: mode 2 on `DCX_LAN` -> `FE 49 12 17`; off -> `FE 49 10 07`.
A mode word is not answered. Every valid `7E 01 mm xx` with mm != FF **restarts** the stream: the old SPORT is disabled, the sequence counter and the
filter state are cleared, the new SPORT is enabled. Mode 0 disables the SPORT (SPCTL = 0): the stream is idle, no word on the net, as before this
extension. The state after boot is mode 0.

### 6.3 Stream formats (what the CPU sees; word n of the stream = slot n of the DMA buffer, even n = L slot)

The CPU receives 32-bit slots. Everything the CPU needs to find its way is in the **top 24 bits** of the words, except the tag of modes 1 / 3, so a receiver
set to 24-bit data (the stock `SSICR` DWL = 101) still synchronises in mode 2; it then reads 24-bit samples (the 8 low bits are dropped).
Full 32-bit samples need DWL = 32 bit (110) with SWL = 32 bit [D RZ/A1H manual chapter 19, SSICR table: DWL 101 = 24, 110 = 32 bit;
local text copy of the manual, line 53355]. [G] CPU side: SSICR for SSIF5 would be the stock `0x0C2B0031` with DWL changed to 110 = `0x0C330031`; that the
SSIF delivers a 32-bit word at DWL = 32 as the I2S slot, MSB first, is the manual's table but was not tried.
The model starts a stream with one zero frame (an empty transmit buffer); a real SPORT may send one or two as well: a receiver must skip anything before the lock.

**Scaling.** Full scale 1.0 = 2^31 in a 32-bit word = the FPGA's 24-bit word `0x7FFFFF` left-justified (`DFR_RXIF`, L = Q, R = I). Positive frequency = above the
dial: z = I + jQ. [G: that the FPGA's Q sign gives the true side-band sense is the receiver's own assumption, `CONTRACT.md` section 3 item 3.] No gain word acts on
the stream (word 27, AGC, AF level, gate, hold, noise blanker: none); words are clipped to +-0.99999988.

#### 6.3.1 Mode 1: raw, 48 kS/s, bandwidth +-24 kHz (what the FPGA delivers)

One frame per 48 kHz frame: **L = Q word, R = I word**, 24 bit left-justified (bits 31..8), exactly the words DSP received (checked bit for bit). Bits 7..0
carry a tag (the FPGA's low byte is zero [G]; mask it off when reading the sample):

    L (Q) bits 7..0 = n                      n = frame counter, 8 bit, counts up by 1 every frame, wraps at 256
    R (I) bits 7..2 = (~n) bits 7..2         complement check of the counter, 6 bit
          bit 1     = TX                     1 while the DSP was transmitting in the previous frame (see 5)
          bit 0     = kind                   0 = raw (mode 1), 1 = u (mode 3)

A pair (a, b) is valid when `(b & 0xFC) == (~a & 0xFC)`. Lock = 8 consecutive pairs valid with `a` counting up. A start on the R slot is found because then the pairs fail
the check. A missing frame is `(n_new - n_old - 1) mod 256 != 0` (up to 255 frames, 5.3 ms; after a longer gap the CPU cannot tell: use mode 2 for long runs).

#### 6.3.2 Mode 2: decimated complex baseband, 12 kS/s, +-4.5 kHz

A group is four 48 kHz frames = **8 words** = one complex sample (12 000 groups per second, 5.46 s for the 16-bit sequence to wrap):

    word 0 (L, frame 0)  HDR   = 0xA5 | seq16 << 8 | 0x00         bits 31..24 = A5, 23..8 = sequence number, 7..0 = 0
    word 1 (R, frame 0)  INFO  = 0x5A | v << 20 | mode << 16 | flags << 8 | 0x00
                                  bits 23..20 = format version (1), 19..16 = mode (2), flag bit 8 = TX, flag bit 9 = SETTLING, other bits 0
    word 2 (L, frame 1)  Q     = quadrature sample, int32 (bits 31..0; a 24-bit receiver sees bits 31..8)
    word 3 (R, frame 1)  I     = in-phase sample,   int32
    words 4..7           0     reserved, zero

Sequence: `seq16` counts groups, +1 per group, from 0 at the restart. SETTLING (bit 9) is set in the first 20 groups after a start: the 81-tap window is not yet
full of new samples (group 20 is the first whose window is entirely new). TX: see 5.

**Finding the samples at any start.** The receiver looks for a word `w[p]` with top byte 0xA5 and `w[p+1]` with top byte 0x5A, confirmed at p + 8 and p + 16 (same
markers, sequence numbers consecutive). Then `Q = w[p+2]`, `I = w[p+3]`, and every 8 words the same again. I / Q order cannot be confused: the header fixes the
phase; no assumption about which slot (L / R) the first word is in. The data words can hold 0xA5.. / 0x5A.. by chance, but not at stride 8 with consecutive
numbers (the zero words 4..7 and the counter exclude it; tested with a captured stream started at 16 different words).
**Loss detection:** `d = (seq - last) & 0xFFFF`; d = 1 normal; 1 < d < 0x8000: d - 1 groups lost (up to 2.7 s); d = 0 or >= 0x8000: a repeat, drop the group.
A lost word (not a multiple of 8) breaks the markers: lock lost, search again; the samples lost are counted from the sequence numbers after the relock.

**Filter** [own, `src/gen_iq_tables.py`]: 81-tap linear-phase FIR, Kaiser window (beta 8.0) on a low pass of 5900 Hz, gain 1.0 at DC, float32 arithmetic, one output every 4th
input frame (no further filter: the FIR is the anti-alias filter). Design response (float32 coefficients): 0 dB .. 4500 Hz (-0.01 dB at 4500), -0.38 dB at 5000, -3 dB at 5605,
-7.4 at 6000, -17.6 at 6500, -36.5 at 7000, -82 dB at 7500 and at least 80.8 dB down from 7500 Hz up (7.5 .. 16.5 kHz and 19.5 .. 24 kHz are the bands that fold into
+-4.5 kHz). White input noise: output power x 0.233 (sum of squares of the taps). **Measured in the runner** (tones through the whole DSP and the stream): flat within +-0.0104 dB
over +-4500 Hz (-0.0104 dB at the edges), image of a +-0.5 .. 4.5 kHz tone at least 101 dB down, alias rejection 84.1 dB at +-7600 Hz (worst), 89.7 dB at 8 kHz, >= 92 dB elsewhere
from 9 kHz to 23.9 kHz (17 tones, both signs).

**Group delay and time stamp.** The FIR is symmetric: delay exactly 40 input samples = 10 output samples = 0.8333 ms, the same for all frequencies. A sample whose HDR word is in
stream frame J (word index 2J of the DMA stream) describes the signal that a mode 1 frame at stream position J - 40 carries (checked: residual < 0.001 frame for tones at
100 Hz and 3000 Hz). So the CPU can time-stamp with its own SSIF frame count: `t = (J - 40) / 48000` relative to the time the raw frame at stream position J would be seen; the
constant ADC-to-stream latency is a pipeline property [G on silicon; unknown, not observable by the CPU] and is the same in all modes.

#### 6.3.3 Mode 3: channel-filtered complex signal u, 48 kS/s

The same frame format as mode 1 (L = Q, R = I, low-byte tags, kind bit = 1), carrying `u` of `dsp_rx`: the raw sample (without the word-27 gain and without the noise blanker)
mixed down by the receiver's first NCO (window centre c: USB c, LSB -c, CW c - bfo, CW-R -c - bfo, AM / FM 0; `CONTRACT.md` 4.7) and low-passed by the 8th-order Butterworth
class the receiver selected from words 20 / 21 (cut-off = half width h of the window). Zero frequency of `u` = the window centre; band = +-h (125 .. 7500 Hz). Implementation
inside the hook: own copies of the mixer phase and of the filter state (identical arithmetic, same coefficients and step words as the receiver, run from the stream start; the
receiver's own NCO is not stepped while it is muted, so the copy keeps running and `u` is available even then, checked with WFM). The absolute carrier phase of `u` is arbitrary
(own phase accumulator), its frequency is exact. The group delay is not constant (about 0.82 / cut-off at DC, derived, rising towards the cut-off). Measured (default start-up
words, class 1200 Hz): tone at the window centre + 500 Hz: -20.00 dB (0 dB error), 8th-order Butterworth gain within 0.1 dB at -36 dB, 0.8 dB at -84 dB; image >= 92 dB down.
A word 20 / 21 / 22 change is followed by the next frame. It is not the receiver's `u` bit for bit (a different NCO phase), and it is not available as a decimated 12 kS/s stream.

### 6.4 Cost and side effects

| | instructions per frame (all of `dsp_rx`, measured) | added to the idle hook | share of 5120 cycles |
|---|---|---|---|
| mode 0 | 373.8 | (stub before: 371.8; the idle hook costs 2) | 7.3 % |
| mode 1 | 405.8 | +32 | 7.9 % |
| mode 2 | 583.0 (average) | +209 average; frames 0 / 1 of a group about +385, frames 2 / 3 about +33 | 11.4 % (peak about 14.9 %) |
| mode 3 | 617.8 | +244 | 12.1 % |

Mode 2 stores a sample pair into two 162-word delay lines every frame (positions p and p + 81, so the FIR window is contiguous) and computes Q in frame 0 and I in frame 1 of
each group (two 81-tap loops, 327 instructions each). Memory: `0xB6000..0xB6FFF` (state 0xB6000, stream table 0xB6040, coefficients 0xB6100, delay lines 0xB6200 / 0xB6300, mode 3 states
0xB6400). SPORT registers touched (only while a mode is on): SPCTL6 `0x4800` / SPCTL7 `0x4801` and TXSP6A / 6B / 7B `0x4860 / 0x4862 / 0x4866` [D HWR rev 1.1 appendix A]. The
control word is `0x038189F0` (B channel: SPEN_B bit 24, SPTRAN bit 25 which sets the direction of A and B together [D HWR 11, SPCTL], SLEN 32, I2S as `dsp_rx`'s SPORT2 B) or
`0x028189F1` (A channel), both with BHD (bit 23) so that a write to a full transmit buffer overwrites instead of stalling the core. Clock, frame sync and pin routing of SPORT6 / 7
are those of `board_init` (ICOM's SRU values) and unchanged. SPICTL / SPIFLG / SPIBAUD / TXSPI are not touched (check.sh step 7).

### 6.5 Behaviour in transmit

The stream does not stop and does not change its format. `iq_tap` runs before `tx_sample`; it reads `DM(TXF)` (the answer of the **previous** frame: 1 frame late) and sets the TX
flag (mode 1 / 3: R word bit 1; mode 2: INFO flag bit 8). The data are whatever `DFR_RXIF` delivers while the radio transmits (on the real radio that depends on the receive path
during TX: not known [G]); mode 3's `u` keeps running on them. The CPU must not decode while the flag is set. The flag is **not tested in the simulator**: `tx.inc` is a stub at this point
(`TXF` is always 0); the logic is two instructions per mode.

### 6.6 CPU-side receiver (C-like pseudo-code; tools/iqcheck.py has the same as `Rx12` / `Rx48` and runs it on the captured streams)

    // enable (command link): send 7E 00 00 00 and check cc bit 2 of the FE 4F vv cc reply; then 7E 01 02 00 (mode 2, DCX_FMT)
    // SSIF5: slave, SWL 32, DWL 32 (or 24: see 3), SSIPMD_CIM as stock, DMA ping-pong as the audio driver; words[] = the received 32-bit units
    typedef struct { uint16_t last; int locked; } rx12_t;
    static int is_hdr(const uint32_t *g) { return (g[0] >> 24) == 0xA5 && (g[1] >> 24) == 0x5A; }
    static uint16_t seq(const uint32_t *g) { return (g[0] >> 8) & 0xFFFF; }
    // feed n words; calls out(i, q, seq, flags) for every sample, lost(k) for k missing samples
    void rx12(rx12_t *r, const uint32_t *w, int n) {
        for (int p = 0; p + 8 <= n; ) {
            if (!r->locked) {                       // search: markers at stride 8, three consecutive sequence numbers
                if (p + 24 <= n && is_hdr(w + p) && is_hdr(w + p + 8) && is_hdr(w + p + 16) &&
                    seq(w + p + 8) == (uint16_t)(seq(w + p) + 1) && seq(w + p + 16) == (uint16_t)(seq(w + p) + 2)) {
                    r->locked = 1; r->last = seq(w + p) - 1;
                } else { p++; continue; }
            }
            if (!is_hdr(w + p)) { r->locked = 0; p++; continue; }       // a word was lost or added: search again
            uint16_t d = seq(w + p) - r->last;
            if (d == 0 || d >= 0x8000) { p += 8; continue; }            // repeated group: drop
            if (d > 1) lost(d - 1);                                     // samples lost
            r->last = seq(w + p);
            int flags = (w[p + 1] >> 8) & 0xFF;                         // bit 0 = word bit 8 = TX, bit 1 = word bit 9 = SETTLING (skip the sample while set)
            out((int32_t)w[p + 3] / 2147483648.0, (int32_t)w[p + 2] / 2147483648.0, r->last, flags);   // I, Q
            p += 8;
        }                                                               // (keep the unread tail words for the next call)
    }
    // modes 1 / 3: frame = (a = w[i], b = w[i + 1]); valid when ((b ^ ~a) & 0xFC) == 0; lock after 8 valid frames with a & 0xFF counting up;
    // Q = (int32_t)(a & ~0xFF), I = (int32_t)(b & ~0xFF); lost = ((a & 0xFF) - last - 1) & 0xFF; TX = (b >> 1) & 1; kind = b & 1

### 6.7 Facts still [G] / open

1. **[G] CPU side**: SSIF5 (`DCX_FMT`, P7_10 second alternative) / SSIF3 (`DCX_LAN`) can be run with the stock set-up as in `RX_CONTROL.md` 2.1 (nobody uses them in open705 yet); the SSICR value for 32-bit data is
   from the manual's DWL table, not tried; that SSIF3 / SSIF5 take their clock from the SSIF0 pins with `SSIPMD_CIM = 0x4101` is the stock set-up's bit pattern with an interpretation [M].
2. **[G]** the low byte of the FPGA's receive words is zero (the tag overwrites it); a real SPORT may send one or two zero frames at the start; the first frame after a start is one SPORT frame later than in the model.
3. **[G]** the SPORT6 / 7 pins really reach the CPU balls named in the audit (nets matched in [C audit 1.3]; SSIF channel names are `RX_CONTROL.md` 1, not printed on the symbol).
4. **[G]** that ICOM's table slot 0x7E is untouched at run time (it is only the init value).
5. TX flag untested (tx.inc not merged); behaviour of `DFR_RXIF` during TX unknown.
6. Open for the owner: the stream choice (FMT default); whether the IQ should be muted (zero words) while transmitting instead of flagged; whether the decoders want the mode 2 band as +-4.5 kHz around the dial or a
   shifted window (a mixer in front of the FIR would be a different table, not a different format).

## 7. OUR extension words, summary (opcode 7E; none of them is ICOM's)

ICOM's program drops opcode 7E like every unknown opcode (handler table DM 0xB2AFA + opcode, slot 7E = the
default handler, a bare return [I `ICOM_FINDINGS.md` 13]); ICOM's main firmware never sends it (27-opcode list,
`dsp_mock.md` 9.1). A main CPU finds out what it talks to with the query: ICOM's program gives no reply.

**How every 7E reply (and the identity / debug answer to `E0 00 00 kk`) reaches the CPU** (corrected 2026-12-10, DIAG08O; radio:
08M / 08N read "no reply"): the handler only QUEUES the class-F style word (`LK_IDWORD`, `LK_IDCNT`; `src/board.inc` `f_id`). It
raises **no HSK0 of its own**. The word goes out as the FIRST word of the reply block that the DSP builds for the next poll
`80000000` (`f_req`: class 0 if changed, class 7, then this word, class A, the status word). So the CPU sends the 7E word and then
polls, as for an identity request (stock FUN_201195b0 / `dl_identity`: up to 18 reads of `80000000` + `FFFFFFFF`); a CPU that only
waits for HSK0 after the 7E word never sees the answer, and the next status poll then gets it instead. A newer query replaces an
answer that was not yet read. (The emulator's SHARC models follow this since DIAG08P.)

| Word | Meaning | Where |
|---|---|---|
| `7E 00 xx xx` | version / capability query. Reply (like an identity reply: queued, the first word of the next poll's reply block; no HSK0 of its own) `FE 4F vv cc`: `4F` = 'O', vv = extension version (1), cc bits: 0 receive features, 1 transmit compiled in AND enabled, 2 IQ stream, 3 converter set-up enabled, 4 C control code, 5 tone module (class-A word, CTCSS / DTCS encode where TX is enabled), 6 RF gain is the DIGITAL fall-back (the step attenuator is not driven: CONV_ENABLE = 0). dsp_rx answers `FE4F0165`, dsp_trx `FE4F0167`, dsp_conv `FE4F012D` | `src/dsp_rx.asm` `ext_cmd` |
| `7E 01 mm xx` | IQ stream to the CPU: section 6 | `src/iqout.inc` |
| `7E 02 mm xx` | transmit data source, active only where TX_ENABLE = 1 (dsp_trx; dsp_rx ignores it). mm 00 (default): sources as ICOM's bits say: MIC = IC251 SDTO (SPORT3 B, R slot [D AK4951 p.81, p.40; C p81]) x word 58 byte 0 / 128 unless word 00 bit 2; USB MOD = IC301 SDTO (SPORT0 A, R slot) x word 58 bits 23..16 / 100 unless word 00 bit 1. 01: DCR_PLAY L (SPORT5 B, from the CPU) is the AUDIO of the normal modulator of the selected mode (WSJT audio); 1.0 = full drive. 02: DCR_PLAY is baseband IQ (L = Q, R = I) straight to DFX_TXIF through the limiter and the TX ramp only (PI4, FT8 as IQ). xx bit 0: output conjugated (side-band swap); xx bit 1: wire slots swapped (L = I, R = Q) | `src/tx.inc` |
| `7E 04 xx xx` | start-up / converter status query (2026-12-08). Reply class-F style `FE 43 hh cc` ('C'): hh = HSK1 state (0 not armed, 1 waiting for the converter list, 2 raised normally, 3 raised by the 0.5 s timeout: the list was not complete, e.g. no FPGA frame clock); cc bits 2..0 converter error (CV_ERR: 1 FLAG8 not high, 2 route left, 3 bad attenuator value), 3 init list sent, 4 CONV_ENABLE, 5 receive-on words sent, 6 FPGA frame clock seen. Normal start: dsp_rx `FE430240`, dsp_conv `FE430258` | `src/dsp_rx.asm` `ext_st`, `src/board.inc` |
| `7E 05 00 LL` | (23G) attenuation of every transmit output after the modulators, LL = 0..60 dB; TX_ENABLE = 1 only | `src/tx.inc` `tc_att` |
| `7E 06 mm bb` | (23U) SSB transmit band limit and start-of-key microphone blank, TX_ENABLE = 1 only (dsp_rx ignores it). bb: `15` (21) = a 7th-order elliptic low pass with its edge at 2100 Hz, `00` = no low pass (23S behaviour), anything else (product: `18` = 24) = 2400 Hz; the low pass sits AFTER the 23S peak limiter, in USB / LSB with the mic mix (`7E 02 00 xx`) only. mm = microphone blank in 10 ms steps after the key (0..20, larger = 20): the DC-blocked microphone term of the mix is 0, then rises linearly over 10 ms; mm = 0: neither blank nor rise. (23Y) mm bit 7 = ADAPTIVE: the term stays 0 until the codec input has settled (\|raw - its mean at the key\| < 0.5 and \|DC-blocked\| < 0.5 of the codec word for 10 ms in a row), at least bits 6..0 x 10 ms (at least 20 ms), at most 250 ms; bit 7 clear = the fixed 23U blank. At the end of either blank the 23S limiter (envelope, hold, gain, lowest gain) and the DC block's output state start from rest. A `7E 06` received while transmitting changes the configuration from the NEXT key (23U: at once). Defaults (before any `7E 06`): 2400 Hz, 50 ms (23U / 23W); 23Y: 2400 Hz, adaptive with a 20 ms minimum (`7E 06 82 18`). Readbacks E0000064 (23Y: frames blanked in this key, bit 30 adaptive, bit 31 ended by the maximum, 0 while still blanking), 65 (23Y: largest \|raw - mean\| during the blank), Readbacks E000005D (raw mic peak after the blank), 5E (blank frames << 16 \| edge Hz), 5F (lowest after-modulator ALC bound since the key). Not answered | `src/tx.inc` `tc_bw` |
| `7E 07 tt ff` | (23W) microphone noise gate and mic-release mute, TX_ENABLE = 1 only (dsp_rx ignores it). tt = gate threshold in -dB re full scale AFTER the x 2.0 make-up (30..80; 0 = 50); ff bit 0 = gate on: detector = peak envelope of \|mic x 2\| (20 ms decay), open at >= -tt dBFS, closed below -(tt + 6) dBFS, gain 1.0 open (exactly) / -15 dB closed, opening with a 1 ms, closing with a 50 ms time constant. ff bit 1 = mic-release mute: the mic term ramps to 0 in 2 ms and stays 0 while set (the fw sets it at the raw mic PTT release edge: the PTT is sensed on the MIC conductor itself, SM p81 Q251, so its release is a full-scale step on the audio); cleared by a word without bit 1 and at every key; E5D is not updated while set. Default (before any `7E 07`): `7E 07 32 01` (gate on, -50 dBFS). Readbacks E0000060 (gate gain), 61 (detector envelope), 63 (tt << 8 \| ff in effect). Not answered | `src/tx.inc` `tc_gate`, `tx_gate` |
| `7E 08 hh ll` | (23W) transmit equalizer, TX_ENABLE = 1 only: 3 sections on the microphone term only, after the make-up and the gate, before the mic gain, the blank, ICOM's band pass, the 23S limiter and the 23U SSB low pass (all voice modes; never the `7E 02 03` test tone, `7E 02 01 / 02`, USB MOD or CW). 16-bit payload: bit 15 on, bits 14..10 low shelf 200 Hz, 9..5 peak 1 kHz (Q 1), 4..0 high shelf 2 kHz, each = gain dB + 10 (0..20 = -10..+10 dB, larger = +10). RBJ biquads (shelves S = 1, f0 = the half-gain point) from build-time tables (gen_tx_tables.py TXEQLS / TXEQPK / TXEQHS, 0xB3140..). Off or all three 0 dB = not run at all (bit-exact bypass). Default off. Readback E0000062 bits 15..0. Not answered | `src/tx.inc` `eq_set` |
| `7E 09 hh ll` | (23W) receive equalizer, EVERY variant: the same encoding (low shelf 200 Hz, peak 1 kHz Q 1, high shelf 2.5 kHz: RXEQHS), on the speaker / phones audio only - after the USB AF tap (DAX_DET2: digi / WSJT decoders stay flat; the IQ stream is upstream anyway), receive only (not the transmit monitor), before the side tone / beep, the fixed factor, the AF level law and the speaker limiter. Off or flat = not run (bit exact). Default off. Readback E0000062 bits 31..16 (23Y: both EQ words start as `294A` = off, 0 / 0 / 0 dB; 23W started them at 0, which E62 showed as -10 / -10 / -10). Not answered | `src/dsp_rx.asm` `s_mix`, `src/tx.inc` `eq_set` |
| `6C rr ss aa` while transmitting | (23Y, TX_ENABLE = 1 images only) the panorama (CONTRACT section 1 / `src/scope.inc`, narrow spans 0..3) takes ITS samples from this program's transmit output while word 00 bit 23 holds the transmitter (TXST = 2): z = I + jQ exactly as written to DFX_TXIF (after the after-modulator limiter, the RF ramp, 7E 05 and the 7E 02 conjugation; L = Q, R = I as DFR_RXIF: USB at +f), x 1/32 (-30.1 dB: the SSB PEP ceiling \|z\| 0.2645 shows at -41.6 dBFS = bin 237, below the bins' 255 clip), same decimation, window, FFT and bin axis as the receiver (bin 120 = the carrier = the dial). Frame header flag bit 3 = the capture took transmit samples. The wide spans 4..8 (FPGA scope link) are unchanged (they never carry the DSP's signal). No frame is announced while an identity / 7E / debug answer waits for the CPU's next poll (`LK_IDCNT`). Readback E0000066 = transmit samples taken since power-up | `src/scope.inc` `sc_tap`, `src/tx.inc` `tz_nc` |
| `7E 0A 00 gg` | (25Q / 25R, product 20261216v07) BT MOD (headset mic) gain, TX_ENABLE = 1 only (dsp_rx ignores it): gg = 0..30 dB (larger = 30), 1 dB steps, default (before any `7E 0A`) 20 = x 10.0. BT MOD x 10^(gg / 20) after its DC block, before the mix (`bt_mix`), and on the VOX detector's BT input (word 00 bit 5); MIC1 is never scaled. Takes effect at once (no tx_recalc). Readbacks E0000071 = 80000000 OR gg in effect (every variant; bit 31 = an image with the gain), E0000072 = the BT term's mean square at the mix = E6F x 10^(gg / 10) (float bits, computed at the read). Byte 1 must be 0. Not answered. Section 7.1 | `src/tx.inc` `tc_btg`, `bt_mix`, `tx_vox`; `src/board.inc` `dm39` / `dm40` |
| `7E 03 xx xx` | receive options, low 16 bits replace all: bit 0 FM de-emphasis (750 us [G]), 1 AFOS follows the route of word 02 (ICOM: amplifier on only for bits 9..8 = 1 [I 127aa8..127b34]), 2 noise word in AM, 3 ADC-overload flag (class 9 = bit 31), 4 real FM noise detector. Default 0x0010 | `src/rxfeat.inc` |
| `7E 57 0m oo` / `7E 58 A5 3C` | (wide IQ, `docs/BANDWIDTH.md`; the CPU sends them beside the FPGA OWN20W's own words `AB mm gg oo` / `AC 01 gg 3C`, which this program does not look at) DAI pin-to-pin routes, no core time, nothing per frame and nothing in the path of other command words: `7E 57` m bits 1..0 = 1: DCX_LAN repeats DFR_SCIF; 2 / 3: and DCX_FMT repeats DFR_WFM (the `7E 01` stream on that pin is cut off meanwhile; SPORT4 B is fed zero words, so the DFR_WFM side channel reads 0); 0: back to SPORT6 A / B. `7E 58 A5 3C` (TX_ENABLE = 1 only; A5 3C is a key): DFX_TXIF repeats DCR_PLAY (the CPU feeds the FPGA's up-converter; this program's transmit words do not reach the FPGA); any other `7E 58` word: back to SPORT2 A. Acknowledge (`7E 57`: with oo bit 6; `7E 58`: always): reply `FE 57 tr vv` (t transmit route, r receive mode, vv = 1), queued like the `7E 00` reply. A program without `src/wide.inc` never answers | `src/wide.inc`, `tools/widecheck.py` (check.sh step 17) |
| `7E 0B hh ll` | (25Y / 25Z, PMR446 + FM repeaters, 2026-12-18) receive TONE SQUELCH, EVERY variant. 16-bit payload: bits 15..12 kind 0 off (default: the audio bit for bit as 25U / 25V), 1 CTCSS, 2 DCS normal, 3 DCS inverted (other = off); bits 8..0 = for CTCSS the tone index of ICOM's table (the index of word 61 bits 23..16 / `TXCTCSS`: 0..50 = 67.0 .. 254.1 Hz WITH 150.0 Hz at index 24, > 50 = off), for DCS the 9-bit code (3 octal digits as word 61 bits 8..0; the 23-bit word = 1 0 0 + code + Golay (23,12) parity 0xC75 as `src/tx.inc` builds it for the encoder, all 23 bits inverted for kind 3; a 1 = negative deviation, the encoder's sign). FM demodulation only: the speaker AF gate (AND word 01 bit 11) and the headset receive gate (AND word 01 bit 21) open only while the tone / code is detected; the 300 Hz FM high-pass stays (the tone is not heard); USB AF (DAX_DET2 slot 1) is not gated. Detector on the discriminator (16-frame average, 300 Hz Butterworth low pass at 3 kHz, 1500 Hz samples): CTCSS = two Goertzel windows of 0.4 s half a window apart (a decision every 0.2 s: tone share of the power >= 0.35 and >= 150 Hz deviation to open, >= 0.1 and >= 100 Hz to stay open); DCS = slicer + 134.4 bit/s DPLL + 23-bit register: the word twice within 0.4 s opens, 0.5 s without it closes. Model (`tools/tonecheck.py` tsql / dcs): CTCSS opens 170..335 ms after the tone starts, closes 340..525 ms after it stops; DCS opens 430..435 ms, closes 450 ms; adjacent EIA tones (2.3 Hz apart and more) rejected; tones less than 2 Hz apart (ICOM's 150.0 / 151.4) are NOT told apart. Class-A word: bit 8 = tone squelch active, bit 9 = matched; written at once (LK_CLASEQ + 1) whenever bit 9 changes, besides the 96-frame word. A new 7E 0B restarts the detector, closed. Not answered. Cost +20 instructions a frame on average (tsqlbudget) | `src/tone.inc` `tn_cmd`, `tone_rx`, `tn_gate`, `tn_btg`; `src/dsp_rx.asm` `s_neq`; `src/board.inc` `bt_out` |
| `7E 0C 00 0m` | (27A / 27B, product 20261219v12) MICROPHONE -> CPU on DCX_REC; (27C / 27D, 20261225v31) bit 1 the RECORDER (receive audio / modulation). TX_ENABLE = 1 only (dsp_rx / dsp_conv ignore it). Section 7.2. Not answered | `src/apath.inc` `ap_cmd`, `ap_rec`, `ap_tap`, `ap_gmc`; `tools/apathcheck.py` (check.sh step 18) |
| `7E 0D 00 vv` | (27A / 27B) CPU (DCR_PLAY L) -> SPEAKER / PHONES / BT HEADSET in receive (vv bit 0), the receiver's own audio muted (bit 1), TX_ENABLE = 1 only. Section 7.2. Not answered | `src/apath.inc` `ap_cmd`, `ap_rx`, `ap_key`; `src/dsp_rx.asm` `s_gst` |
| `7E 0E mm dd` | (27E / 27F, product 20261225v50, GitHub issue 12) CESSB, Controlled Envelope SSB, TX_ENABLE = 1 only (dsp_rx / dsp_conv ignore it): mm bit 0 = on (off by default, can be switched on), dd = the level in dB (0 = 6, the default; larger than 12 = 12). A look-ahead windowed gain on the Hilbert modulator's complex baseband that keeps \|z\| at the SSB ceiling while the 23S limiter in front is relaxed by the level; voice USB / LSB with the mic mix only. On / off take effect at the next key, the level at once (slewed). Section 7.3. Readbacks E000007F..81. Not answered | `src/cessb.inc` `cs_cmd`, `cs_alc`; `tools/txcheck.py` group `cessb` |
| `7E 0F 00 mm` | USB output `00` AF (default), `01` real IF centered at 12 kHz. A bounded broadband peak gain precedes the USB level law; receive IQ is filtered before mixing. WFM falls back to AF and TX is silent. USB gate and output level remain in effect. Not answered. Product use requires the 27M image; see `docs/BANDWIDTH.md` section 10 for bandwidth and validation limits. | `src/usbif.inc`, `tools/usbifcheck.py` |

### 7.2 The CPU audio paths (27A / 27B, 2026-12-19; the main CPU's `main/firmware/rtcore/apath.c` = FreeDV's `apath.h`; `tools/apathcheck.py`, `check.sh` step 18)

Both words are ours (opcode 7E), in the TX_ENABLE = 1 images only (the product pair); a program without them drops them like any
unknown 7E word. **Capability**: no bit of the `7E 00` reply is free (cc bits 7..0 are all used, vv bits 14..8 are the version that
the CPU's rtcore/iq.c checks: a bit there would cost the IQ stream), so the CPU reads debug word `E000007C`: bit 31 = this image has
the paths (27A answers `80000000` | vv << 16 | m of the last 7E 0D / 7E 0C; older images and dsp_rx answer 0).

| Item | Rule |
|---|---|
| `7E 0C 00 0m`, m bit 0 | SPORT7 B (DCX_REC, DAI_P02 -> the CPU's SSIRxD0 = SSIF0 receive) on: one frame per 48 kHz frame, BOTH slots the same 24-bit sample (low byte 0; an L / R slip cannot swap it). Receiving: 0. Transmitting (TXST = 2) with a voice source (`7E 02 00 / 01 / 03`; not `02` = IQ, not CW): the microphone term of the transmit chain after the x 2.0 make-up, the BT MOD mix, the noise gate (`7E 07`), the TX EQ (`7E 08`), the mic gain (word 58 byte 0 x 4 / 128, 0 with word 00 bit 2 unless BT MOD is in the mix - the mic mix's own gain also when the source is `7E 02 01`), the start-of-key blank (`7E 06`), the 30 ms delay line, the PTT-step and release mutes; then an 8th-order Butterworth low pass (BQC class 30: -3 dB 3000 Hz, -6 dB 3212 Hz, -20 dB 4 kHz, -35 dB 5 kHz, -48 dB 6 kHz) and a clip at +-0.999; full scale 1.0. The CPU decimates by taking every (48000 / rate)-th frame. With `7E 02 01` the modulator still gets no microphone; with `7E 02 00` it gets the same microphone term as without the tap. m = 0: SPCTL7 = 0. While the IQ stream runs on DCX_REC (`7E 01 mm 02`) SPORT7 is not touched |
| `7E 0C 00 0m`, m bit 1 (27C / 27D, product 20261225v31, GitHub issue 7: the RECORDER of the CPU's rtcore/rec.c) | DCX_REC on as with bit 0 (both slots the same 24-bit word, one frame per 48 kHz frame), the word: receiving, the RECEIVE AUDIO the speaker mixer gets (bt_ap's F0: the demodulator after the AF gate / squelch, the RX EQ, the tone vector when word 01 bit 12) BEFORE the CPU playback, the 7E 0D mute, the fixed factor and law B (the AF level does not change it: `apathcheck recorder` AF 33 = AF 60 +-0.05 dB, speaker = it x the mixer +-0.2 dB); keyed, the MODULATION the voice chain forms at the tap's place (the microphone term x GM + USB MOD x GU + DCR_PLAY L x GD + R x GP; not the 7E 02 03 test tone; CW keyed: 0). Both through the receiver's low-pass class 33 (8th-order Butterworth, -3 dB 4497 Hz, -6 dB 4817 Hz, -20 dB 6 kHz, -35 dB 7.5 kHz, -40 dB 8 kHz) with their own states (receive AP_RLS, transmit AP_LPS from rest at every key), clip +-0.999: the CPU takes every 4th frame = 12 kS/s. Bit 1 REPLACES bit 0 (no ap_gmc / ap_tap: the modulator exactly as without 7E 0C; a word with both bits = bit 1). Capability: E000007C bit 30 (27C answers `C0000000` \| vv << 16 \| m; 27A 80000000 \| ...). Cost: both bits off as 27A (the tap's gate reads AP_MQ = bit 0 OR bit 1: the same 3 instructions); receive +102 instructions a frame, keyed +107 (7E 02 01) / +107 (7E 02 00); the microphone tap +3 (the dispatch ap_tsel). The routines sit after 27A's code and the debug-word reply keeps 27A's instruction count (`cosim txpoll` stall seeds are sensitive to the addresses of board.inc's hot code) |
| `7E 0D 00 vv`, bit 0 PLAY | receive only: SPORT5 B (DCR_PLAY, the CPU's SSITxD0) enabled; per frame the L-slot word (low byte masked; none = 0: underrun = silence) x 0.5 is ADDED to the receive audio after the AF gate (word 01 bit 11: the CPU audio is not squelched), the RX EQ and the tone vector (MUTE keeps the tones), before the fixed factor, law B of word 50 (the AF level: the volume follows AF), the limiters and DAX_DET1 (speaker / phones); the same sum goes to the BT headset's word-52 mixer (word 01 bit 21 gate, law B of word 52). int16 full scale x 0.5 = 0.50 = the receiver's nominal level (ICOM's AGC level of a steady SSB tone). USB AF (DAX_DET2 slot 1) and the IQ stream stay the receiver's |
| bit 1 MUTE | the receiver's own audio (after the AF gate) is 0 on the speaker / phones and BT paths, with or without PLAY; USB AF stays |
| key-up | clears PLAY (the CPU's DCR_PLAY belongs to the transmitter while keyed; the CPU sends `7E 0D` again after the transmission); MUTE stays. Nothing of 7E 0D acts while transmitting (the transmit monitor as before) |
| vv = 0 | SPORT5 B off in receive; the receive path bit for bit as without the file (`apathcheck play`) |
| latency | DCR_PLAY -> DAX_DET1: the word read in frame n is in frame n's speaker sample (`apathcheck exact`: speaker = 0.5 x the mixer gain x the pattern word, residual -147 dB). Microphone -> DCX_REC: the 30 ms delay line + 1 frame + ~0.3 ms group delay |
| cost | both words off: NONE (the hook `bt_ap` sits behind the existing BTIDLE test of s_tone; `ap_any` holds BTIDLE 0 while a word is on). Receive: +67 instructions a frame with 7E 0D 00 03, +77 with 7E 0D 00 01 and 7E 0C 00 01 (USB AF on: 1300 of 5120 cycles); transmit: +107 with 7E 02 01, +94 with 7E 02 00 (worst 2019 of the 2500 limit) |
| debug words | `E000007C` (above), `E000007D` DCX_REC frames not written (buffer full), `E000007E` DCR_PLAY words read since 7E 0D bit 0 last enabled SPORT5 B |


### 7.3 CESSB, Controlled Envelope SSB (27E / 27F, 2026-12-25, GitHub issue 12; `src/cessb.inc`, `tools/txcheck.py` group `cessb`, `check.sh` step 12)

Off by default, can be switched on (`7E 0E 01 dd`; the product: MENU > Receiver > CESSB / CESSB level, rtcore/tx.c `txcessb` / `txcessbl`).
With it off - no `7E 0E`, or bit 0 clear - DFX_TXIF is that of 27C / 27D bit for bit (group `cessb`: against the delivered
main/firmware/images/O705RX27C.LDR in USB / LSB speech, USB-D, CW, the 7E 02 01 / 02 03 sources and the AM / FM test tone; within this
build CESSB on against off in USB-D, LSB with USB MOD, 7E 02 01 / 03, CW, AM, FM; the 23Q test-tone hashes unchanged).

| Item | Rule |
|---|---|
| where | on z = I + jQ of the Hilbert modulator (`tm_ssb`), before `tx_alc` (kept as the last-resort backstop), the RF ramp, `7E 05` and DFX_TXIF; the TX panorama (`TXZI` / `TXZQ`) sees the signal that goes out. The word-22 band pass and the 23U SSB low pass (`7E 06`) stay ahead of the Hilbert pair: the occupied bandwidth stays the TX bandwidth's |
| when | the key latched it (`7E 0E` bit 0 at the key's first frame through `tz_alc`; a `7E 0E` while transmitting changes the level at once and on / off from the NEXT key) AND, every frame, MODEC 0 / 1 (USB / LSB) AND TXMM = 0 (the mic mix: never `7E 02 01 / 02 / 03`, the test tones) AND word 00 bit 1 (USB MOD muted = the voice word: never USB-D / LSB-D, whose word mutes the microphone instead). CW, AM, FM, RTTY, DV, TUNE: never. A frame that does not qualify goes through `tx_alc` undelayed with the 23U target |
| the gain | blocks of CS_B = 8 frames; r_b = min(1, C / max \|z\| of the block), C = 0.9999 x ALCMX (0.37733: the SSB PEP ceiling); points P[b] = min(r_{b-1}, r_b); M[b] = min(P[b .. b + 15]) (erosion over 16 points = 2.67 ms); G[b] = sum h_s M[b - s] with h = 16 Hann taps, sum <= 1 (gen_tx_tables.py `TXCSH`); the gain ramps linearly from G[c - 1] to G[c] over the 8 samples of block c - 1, I and Q alike. Every term of G[c] is <= P[c] <= r_{c-1}: \|z\| <= C at every sample by construction - peaks are taken down before they arrive, over a ~5 ms raised-cosine-like window (2.67 ms flat + 2.67 ms edges), never clipped; feed-forward (no loop: a steady tone gets a constant gain, no limit cycle) |
| the drive | while it runs, `tr_cta`'s SSB target (CSLT) is 0.23808 x 10^(dd / 20) (dd = 6: +2 dB over the ceiling instead of -4 dB below it), slewed with a 10 ms time constant; else exactly 0.23808 (the 23U immediate it replaced) |
| latency | +CS_D = (16 + 1) x 8 = 136 frames = 2.83 ms on the microphone path while it runs (txcheck `cessb` latency); the start-of-key blank is >= 20 ms and the RF hold-off + ramp ~63 ms, so nothing of an over is lost at its start; at the un-key the fw's ramp-down (8 ms) acts on the delayed signal. Small against the TX delay settings (SEND, 10..500 ms) |
| measured (model, txcheck `cessb`) | speech fixture (hts1a of codec2, -20 dBFS RMS at the codec, mic gain 0x40): mean power at the same ceiling +2.9 / +5.3 / +6.9 / +8.2 dB at levels 3 / 6 / 9 / 12 dB, peak-to-average 12.2 dB -> 8.5 dB at 6 dB; max \|z\| 0.26443 against the ceiling 0.26446 (x FULL) under two-tone, speech bursts, a whistle +10 dB, the key-up transient and noise bursts, E5F 1.0 (tx_alc never acts); speech beyond +3 kHz -79.6 dB (default chain -89.2), beyond -3 kHz -84.4 dB, opposite side band -63.1 dB (-66.8), worst 2048-frame window beyond +-3 kHz -73.2 dBc (-77.4) at 6 dB; -74.1 / -79.7 / -55.2 / -67.5 at 12 dB |
| cost | off: 3 instructions a frame (the `CALL cs_alc` of `tz_alc` replaces `CALL tx_alc`, every routine of 27C keeps its address); on: about +80 a frame on average (txcheck `budget`: USB with the mic 1946 -> 2024 instructions a transmit frame; the worst transmit case 2278 of the 2500 allowed, LSB over-driven with CESSB 12 dB and the 48 kHz panorama) |
| speaker slack (27E, every key) | SPK_PRE 3 -> 4 zero frames in the speaker ring at every key (25K): `cosim txpoll` at 60 % core stalls ran SPORT2 B dry once (stall seed 2: DERR_B, with FS_BOTH that frame of DFX_TXIF went out as 0) when the boot stream grew - 27C itself with only 400 words of boot padding shows the same DERR_B; with 4, 16 stall seeds give DFX_TXIF word for word and no DERR_B. +20.8 us of speaker (side tone, monitor) latency while transmitting; DFX_TXIF unchanged (the same six instructions in tx_begin: a loop of 8 stores) |
| memory | CSD 0xB39D0..0xB39EF (state), CSRI 0xB3902..0xB3989 / CSRQ 0xB3D58..0xB3DDF (the I / Q rings), CSPR / CSMR 0xB398A..0xB39B9 (points), TXCSH 0xB3EA0..0xB3EAF (window): free words of tx.inc's block (after TXSIN, after TXLPF21, after TXSTRISE); none of apath.inc (0xB7700..), tone.inc (0xB7C00..), wide.inc (0xB77F0..) is touched |
| readbacks | `E000007F` the gain now (float bits; 1.0 = none), `E0000080` the lowest gain point since the key (float bits), `E0000081` = 80000000 \| running in this key << 9 \| configured on << 8 \| level dB (bit 31 = this image has CESSB: the CPU's capability test; 0 in TX_ENABLE = 0 images) |
### 7.1 Bluetooth headset audio (25O / 25P, 2026-12-16; 25Q / 25R: the BT MOD gain `7E 0A`; `docs/BT_HEADSET_PLAN.md` 8 step 1; `tools/btcheck.py`, `check.sh` step 16)

ICOM's own words and bits, implemented as ICOM's program uses them [I `ICOM_FINDINGS.md` 4.3, 4.4, 7, 8.5, 11.5, 12.1]; no new opcode.
The module IC1131 is analogue only and is the LEFT I2S channel of codec IC301 [SM p81, p87]: BT AF = DAX_DET2 (SPORT1 A) slot 0 ->
IC301 LOUT (pin 20) -> BT_AF; BT MOD = IC301 LIN1 (pin 7) -> SDTO -> SPORT0 A slot 0 (L). USB AF / USB MOD stay on slot 1 (R).

| Word / bit | Meaning in 25O / 25P | Where |
|---|---|---|
| word 01 bit 21 | gate of the receive audio into DAX_DET2 slot 0 (ICOM's word-52 mixer, object 2 b3f68): ramp +1/480 per frame (10 ms) while set, -1/240 (5 ms) while clear, down to -0.5; the audio x max(ramp, 0). The audio = the speaker mixer's input at the USB AF tap (receiver flat: before the receive equalizer and the speaker gate bit 11; while transmitting, the transmit monitor, as USB AF). Every variant | `src/board.inc` `bt_out` |
| word 01 bit 22 | the tone vector into slot 0: beep (word 44) x 2.1 x word 52 byte 2 / 255 + side tone (word 00 bit 21, pitch word 43) x 6.0 x trunc(0.7 x word 52 byte 1) / 255, added in front of the level law. Every variant | `bt_out`, `src/tx.inc` `tx_stone` / `st_calc` (STLEVB) |
| word 52 `52 bb ss aa` | aa = level, law B as word 50 byte 0 (0 for aa <= 1, 2.065 at FF), smoothed per frame (g += 0.01 (target - g)); fixed factor 4.11; clip at +-0.999; low byte of the word 0. bb / ss: beep / side-tone levels above. Was stored only before 25O | `src/dsp_rx.asm` `c_52` |
| slot 0 | = (audio x gate + bit 22 x tones) x 4.11 x lawB(aa), one frame (20.8 us) late (the beep of a frame is made after the DAX_DET2 write). Bits 21 and 22 clear and the ramp at its floor: exactly 0, as before 25O (`btcheck rxout`, `same`). Not done: word 01 bit 23 (ICOM's voice-player source; ours has none) | |
| word 01 bit 10 | (TX_ENABLE = 1) BT MOD in the transmit mic mix x (bit 10 ? 0 : 1) [I 128f5a]. The stock base 01841650 has it SET (BT MOD out: 25M / 25N behaviour). ICOM fw 1.40's start-up words 01000201 / 01001201 have it clear | `src/tx.inc` `bt_calc`, `bt_mix` |
| word 00 bit 5 | (TX_ENABLE = 1) BT MOD REPLACES MIC1 [I 128f65, likely]: MIC1 x 0, BT MOD in the mix whatever bit 10 says (counted once, not doubled), the VOX detector (class-0 bit 5) runs on BT MOD (raw, x 1.0, not muted by bit 2), the PTT-step mute (25D) is not applied (the wired mic's PTT step is not in the headset's audio), SPORT0 A runs in RECEIVE too (VOX, readbacks). Bit 5 clear: SPORT0 A only while transmitting, as before | `bt_calc`, `tx_vox`, `tx_mmute`, `bt_rd` |
| word 00 bit 2 | mutes MIC1 only; with BT MOD in the mix (bit 5, or bit 10 clear) BT MOD stays | `bt_calc` (M1F), mix gain GMB |
| E000006E | largest \|BT MOD\| (raw SPORT0 A L word / 2^31, float bits) since the previous read of 6E; reading restarts it. E6E / 6F / 70 follow BT MOD only while it is read: in receive with word 00 bit 5, while transmitting with BTON (bit 5 or word 01 bit 10 clear); else they hold (frame budget) | `src/board.inc` `dm36` |
| E000006F | BT MOD mean square after its DC block (one pole, 100 Hz), exponential over ~0.5 s (float bits; RMS dBFS = 10 log10) | `dm37` |
| E0000070 | bit 31 SPORT0 A enabled now, bit 30 BTON (BT MOD in the mix), bit 29 BTSEL (word 00 bit 5), bits 28..0 BT MOD words read since power-up (one per frame while SPORT0 A runs) | `dm38` |
| `7E 0A 00 gg` | (25Q) BT MOD gain gg dB (0..30, default 20): IN_BTH x BTG in the mix, IN_BT x BTG into the VOX detector; MIC1 untouched | `src/tx.inc` `tc_btg`, `bt_mix`, `tx_vox` |
| E0000071 | (25Q) 80000000 OR the BT MOD gain in dB in effect (20 until a `7E 0A`; dsp_rx: always 20) | `src/board.inc` `dm39` |
| E0000072 | (25Q) the BT term's mean square at the mix = E6F x BTG^2 (float bits; RMS dBFS = 10 log10). The radio's Shokz headset (RMS -41 dBFS at LIN1) reads about -21 dBFS with the default | `dm40` |
| E0000073 | (25U) 80000000 OR the board straps read at power-up (BRDV): bit 0 FLAG11 = IC251 is an AK4951, bit 1 FLAG12 = IC301 is an AK4951; a clear bit = ICOM's 0x18 codec (ICOM_FINDINGS 12.3a), programmed with ICOM's lists | `src/board.inc` `dm41` |
| E0000074..7B | (25U) codec write log entries 40..47 (format as E23..E4A: reg << 24, value << 16, bit 8 timed out, TWIIRPTL low byte: 0x10 done, 0x20 not acknowledged); E22 counts up to 48 | `dm42` |

**The mix with BT MOD in it (BTON = word 00 bit 5 OR NOT word 01 bit 10)**: mic term = MIC1 (DC-blocked) x 2.0 (the 23W make-up) x M1F
+ BT MOD (DC-blocked, one pole 100 Hz) x BTG (25Q: 10^(gg / 20) of `7E 0A 00 gg`, default +20 dB; 25O / 25P: x 1.0), M1F = 0 with word 00 bit 5 or bit 2, else 1; then the SAME chain as the microphone:
noise gate (7E 07, its threshold applies to this sum), transmit equalizer (7E 08), x word 58 byte 0 / 128 x 4 (GMB: without the
bit-2 zero), start-of-key blank (7E 06; the adaptive end still watches the IC251 codec input: a timer for BT MOD, 20..250 ms), the
30 ms delay line, the mic-release mute (7E 07 bit 1: the fw sends it at the wired mic PTT release only), band pass, limiter, SSB low
pass, ALC. So with `7E 0A 00 00` a BT MOD sample of amplitude a gives the same output as a MIC1 sample of a after the make-up (`btcheck txmix`: +-0.2 dB);
with gain gg it is a x 10^(gg / 20) (`btcheck gain`: 0 / 10 / 19 / 20 / 30 dB and the clamp, +-0.2 dB; MIC1 unchanged at +30 dB; -6 dBFS x +30 dB stays under
the SSB ceiling). BTON = 0: the chain is exactly the one of 25M / 25N. (25Q) The module's level at LIN1, measured on the radio 2026-12-16
(Shokz OpenComm2, HFP, its own mic gain 9 / 15): peak 0.08..0.095 FS, RMS about -41 dBFS while speaking - far too quiet at x 1.0 even with word
58 byte 0 = FF; hence `7E 0A`, default +20 dB (-21 dBFS at the mix; speech wants about -20..-15). The transmit chain's own readbacks E5A (modulator
input mean square), E5B / E5C (limiter gain now / lowest), E5F (lowest ALC bound) have existed since 23S / 23U and follow the BT term as they follow
MIC1 (the same chain); the firmware's monitor batch that reads them while keyed is off by default since 20261215v05 (`tx mon on`), so `tx status`
showed "none" - `dsp bt` reads them on demand since 20261216v07.

## 8. Transmit path (variant dsp_trx; SIMULATION ONLY, `tools/txcheck.py`, `check.sh` step 12)

Driven by ICOM's words (`dsp_mock.md` 9.1): word 00 bit 23 TX, bit 21 carrier / CW key, bit 15 RTTY space, bits 2 / 1
MIC / USB MOD muted; word 22 bits 23..16 modulator, bits 3..0 SSB TX bandwidth; 40 compressor; 43 pitch (300 + 5 x
bits 14..8 Hz); 50 byte 1 side-tone level; 58 mic gain / USB level; 59 monitor. Output DFX_TXIF (SPORT2 A),
48 kS/s, full drive = 0.7. Measured in the runner: unwanted side band >= 63.9 dB down (USB and LSB), carrier -93 dB;
CW 10..90 % rise 2.35 ms, key clicks at 25 ms dots -47.0 dB outside +-300 Hz and -56.6 dB outside +-500 Hz; AM depth
exact; FM / FM-N peak deviation 5000 / 2500 Hz; |z| <= 0.6993 at 21.5 dB overdrive; RX -> TX: 1.02 ms of exact zero,
4.2 ms ramp, no burst; class-2 status with the COMP meter in bits 23..16. RF switch lines as ICOM's word-00 handler
[I 12636d..126397]. With TX_ENABLE = 0 (dsp_rx) nothing of this acts (group `safety`).
**The paragraph above is the state of 2026-12-08; section 9 gives what changed when ICOM's facts were applied**
(slot order, key bits, levels, ramps, CTCSS / DTCS, VOX, pre-emphasis, DAC power word). Where the two differ,
section 9 holds.

## 9. ICOM's behaviour applied (2026-12-07 continuation; evidence addresses are ICOM code, `ICOM_FINDINGS.md`)

### 9.1 Boot hand-over and link (co-simulation: `tools/cosim.py`, `tools/cosim_seq.py`, `check.sh` step 13)

- **HSK1** goes high on the FIRST word 02 whose bits 5..4 = 2 (firmware-main's `020000A0`), not after a time
  [I 126415..126453]. With CONV_ENABLE = 1 it waits until the converter list has been sent (ICOM's order: converters,
  then ready; if the list is not complete after 0.5 s, e.g. without the FPGA frame clock, HSK1 rises anyway and `7E 04` reports
  state 3); with CONV_ENABLE = 0 (dsp_rx, the radio candidate) there is nothing to wait for and it rises at once
  (38.5 ms after the word in the runner: the codec set-up of `board_init` runs first). It can not stay low for lack
  of the FPGA frame clock: a core-timer interrupt polls the link until the frame interrupt is seen alive.
- **Reply to a status poll** is a block as ICOM builds it [I 125c85, 125d2e]: the class-0 word if it changed, class
  7, F, A if they changed, then the main word (class 1 / 9 receive, 2 transmit). firmware-main's `reply()`
  (`main/diag/m_ifdsp.c:244-252`) takes classes 1 / 9 and skips the others. No unsolicited identity word.
- **Class 0** bits: 25 side tone, 15 TX envelope, 6 beep running, 5 VOX voice, 4 anti-VOX. **Class A**: FM loop
  value `A00000vv`. ICOM's DSP has no tone detector and takes no VOX decision: both are the CPU's.
- Status word: class bits 27..26 in every mode; the noise byte is real in FM and AM (AM x 1.1; off with 7E 03 bit 2
  clear); the S-meter field is 5.185 steps / dB (575.4448 + 15.6054 log2 P), 0 with AGC off.

### 9.2 Receive

- **Level contract**: the audio in front of ICOM's speaker mixer is ICOM's AGC loop A output, 0.50 at the knee
  rising to about 0.63 at +100 dB (the loop squares its gain term [I 124b8f]); AM audio = 0.50 x m; FM 0.50 at 5 kHz
  deviation [G]. Mixer [I 12922c, 129291, 12fd3f, 129067]: (audio x gate ramp + tone vector when word 01 bit 12) x
  3.0 (word 02 bits 9..8 = 1) or 4.11, x level law B of word 50 byte 0, limiter 0.7026 / 0.9615, x 0.99.
  The beep and the side tone are in the tone vector, in front of the level law.
- **RF gain** (word 23 byte 1): steps = trunc((255 - rr) x 0.48235) = 0..123 of ICOM's step attenuator
  [I 124a31..3e], 0.5 dB each, plus ICOM's automatic level loop [I 124f34]. CONV_ENABLE = 1: the byte goes out
  through `conv_att` (latch, then strobe, ICOM's order [I 12d0be]) and only there. CONV_ENABLE = 0: nothing reaches
  the pins; the same attenuation is applied digitally in front of the AGC and capability bit 6 says so.
- **AFOS** follows the route of word 02 (amplifier on only for bits 9..8 = 1); `board_init` no longer raises it.
  firmware-main must therefore send word 02 with route 1 to hear anything (it does: `020001A0` at `main/diag/m_ifdsp.c:470-471`, `020001A4..A6` per mode).
- Receiver on = word 00 bit 22; hold zeroes the input and the AGC state, release 10 ms silence + 10 ms fade-in;
  a change of filter class starts the filters from rest; the low 8 bits of the FPGA's words are masked (side
  channels); WFM (mode 0F) takes its audio from DFR_WFM (SPORT4 B) and its meter from the FPGA's level number.
  20261218 (FPGA OWN19T): in WFM the FPGA puts the RDS subcarrier at baseband on DFR_RXIF instead of the receiver IQ; the program
  is unchanged, its IQ stream (mode 2) carries it to the CPU's RDS decoder (`tools/rdscheck.py`, `docs/WFM_RDS.md`).

### 9.3 Transmit (dsp_trx, SIMULATION ONLY)

- DFX_TXIF: I on slot 0, Q on slot 1, x 0.70795 x 0.99 = 0.70087 full drive [I 12e4ac, 12ee02, 12e53c, 125973].
- Transmit = word 00 bit 23 AND NOT bit 22; RF ramp on bit 4; 490-block hold-off after a band-width change; CW
  carrier keyed by bit 16 with ICOM's step tables; side tone by bit 21.
- FM pre-emphasis (ICOM's coefficients b8cee), CTCSS and DTCS encode (word 61, table b92bc), VOX / anti-VOX
  measurement into class 0 (word 57 thresholds), the DAC / ADC power words as a call into `conv_tick`
  (acts only with CONV_ENABLE = 1).

### 9.4 What is still a guess [G] and what differs from ICOM on purpose

| Item | State |
|---|---|
| TX side-band sign (ICOM's rotation at 12ea10 not read) | [G]; `7E 02 .. 01` conjugates |
| S-meter anchor: S9 = 253 at -62.2 dBFS; AGC base gain 17321 (knee at -90.3 dBFS with word 27 = 4A) | [G], needs the radio |
| Which of the FPGA's two streams the automatic attenuator loop reads; its scale 0.7526 | [G] |
| Content of the low bytes of the FPGA's words, DFR_WFM scaling, WFM filter start state | [G] |
| When the FPGA starts the frame clock; SPIB transmit prefetch; boot rate | [G] |
| FM audio level, FM noise high pass and its 0.35 scale (ICOM's filter b4a9d not read) | [G] |
| NR / auto-notch step factors 0.125 / 0.4, NB detector | [G] (our filter lengths differ) |
| Speaker ceiling: code 0.7026, measured on ICOM 0.84..0.88 | open |
| AD97xx power-down register of the DAC power word | re-read 2026-12-08: AD970x Rev. G p.34 / p.39, 0x00 = 01 running + external reference, 0F = CLKOFF + Sleep + PDN (CONVERTERS.md 10) |
| With CONV_ENABLE = 1 HSK1 waited for ever without the frame clock; attenuator job during TX | fixed 2026-12-08: 0.5 s timeout, state 3 in `7E 04`; attenuator held back while transmitting (CONVERTERS.md 10) |
| AGC detector on \|u\|^2 (ICOM: real IF at fs / 4); notch on audio (ICOM at 12 kHz); 48-tap NR (ICOM 8 / 32) | by design |
| Not done: 24-block mute after receiver on, word 20 bit 23 / word 21 bit 10 shapes, words 51 / 52 outputs, per-route codec writes, tone filter bank for the CPU stream (word 00 bits 18 / 17), manual-notch widths | open |
| dsp_trx with frames 40..100 times faster than the wire allows repeated DFX_TXIF words (fuzz group `trx_overrun`) | fixed 2026-12-08: link_poll takes 2 frames per call always, more only within 2500 cycles (EMUCLK); group in check.sh step 14. Open: a steady stream of word 00 with bit 9 at wire rate still underflows (xf_clr, ~4000 cycles); faster than the wire the ring laps and frames are lost |

## 10. Main-CPU sample streams over DCR_PLAY (product firmware 20261218v35; docs/API.md 22)

The product firmware (main/firmware/rtcore/txa.c) drives DCR_PLAY (SSIF0 transmit, 48 kHz frames of two 32-bit words) ONLY while the
transmitter is keyed with the transmit sample stream open, and selects the source with `7E 02 mm 00` before the mode words of the key-up
(and `7E 02 00 00` again after the un-key ramp):

| Stream format | `7E 02` | DCR_PLAY frame | Used by |
|---|---|---|---|
| `O705_TXA_FMT_AUDIO` | `7E 02 01 00` | L = audio sample << 16 (int16 full scale = 1.0 = full drive), R = 0 | FreeDV (SSB), CPU-made voice / tones |
| `O705_TXA_FMT_FMFREQ` | `7E 02 02 00` | L = Q, R = I of z = 0.37733 exp(j phi) (Q31; the FM carrier level of `tx.inc`), phi integrated from the CPU's instantaneous frequency | APRS AFSK 1200, D-PRS GMSK 4800 (DC coupled, exact deviation) |

Needed from a later IF-DSP program for the FreeDV RECEIVER (docs/API.md 22.2, reserved): DCR_PLAY L as speaker playback in receive (an
extension word: playback on, the demodulated audio muted meanwhile); dsp_rx does not mix DCR_PLAY into the speaker path today.
