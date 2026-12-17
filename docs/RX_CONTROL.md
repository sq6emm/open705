# IC-705: audio path and receive control seen from the main CPU

Static reverse engineering of the stock firmware 705E 1.40 (main application, load base 0x20005000;
`FUN_xxxxxxxx` = function address in the decompilation corpus of the 705 tree) and of the service
manual (`IC-705_SM.pdf`, "SM pNN" = PDF page). Nothing here has been measured on a radio.

Confidence tags:
**[E]** = the stock function was executed in the emulator against a register model and the result is
quoted from that run (`emu/audiomodel/`, tests in `test_audio.py`);
**[C]** = read from code / data / schematic, one independent check;
**[M]** = one source, or meaning inferred from names and neighbouring code;
**[L]** = guess; **[?]** = unknown.
Sections 4 and 5 rest largely on one static pass each (sub-agents of this work package); they were
not re-derived a second time. Treat [M] there as "plausible, verify before relying on it".

## Summary

1. **The main CPU has no direct control over the speaker.** Both codecs (IC251 and IC301,
   AK4951AEN), their I2C, the power-down lines and the enable of the speaker amplifier IC273 (TPA0211,
   net AFOS) belong exclusively to the IF-DSP (IC202, SHARC). The audio clocks (MCLK/BCLK/FRM) come from the FPGA.
   Volume, mute, "beep" and side tone are **command words to the DSP**, not CPU registers.
2. **What the CPU sees of the audio:** three I2S streams from the DSP (SSIF0 = DCX_REC, SSIF3 = DCX_LAN, SSIF5 =
   DCX_FMT) and one to the DSP (SSIF0 TX = DCR_PLAY). 48 kHz, 2 x 32 bits, 24-bit data, the CPU is
   slave. The left channel of DCX_REC is the receiver audio **before** the volume control. The left channel of DCR_PLAY
   is "playback to the speaker" (8 kHz, every sixth frame), the right one is the audio to the transmit modulator -
   always zero in every probe.
3. **The command link CPU -> IF-DSP** is RSPI3 (P3_0..P3_3), 32-bit words, opcode in the most significant
   byte, with the HSK0 line (P7_6) "DSP has a reply". The stock driver was run in the emulator and gave
   a reference register sequence; the probes send exactly the same, byte for byte.
4. **The set of receive words** is known with high confidence as to format (27 words of the "default
   block" + about 20 operating-mode words, most of them copied 1:1 from the trace of the stock
   firmware). The frequency goes to the DSP as `0x13` = f/100 Hz. The transmit bit is bit 23 of word
   `0x00` - the send function in the probes refuses to send it (and several other TX words).
5. **The DSP alone is not enough to receive a station.** The RF path (band-pass filters, switches, LPF
   relays, antenna relay) is controlled by shift registers on the MCK/MDAT bus
   (RFSTB/PASTB) from the main CPU, and the LO synthesizer (above 25 MHz) and the keying lines TXS/VTXS/UTXS
   by the **sub-CPU** (STM32). Without a word to the RF chain no band-pass filter is selected and
   the antenna does not reach the ADC. These chains are shared with bits of the transmit path and with the
   PA bias D/A converters, so **today's probes do not touch them**. The recipe for
   minimal HF receive is in section 5 - to be carried out only after an owner decision and after
   the DSP part has been confirmed on hardware.
6. **Probes (section 6, details in `docs/PROBES.md`):** `audio_capture` (records a stream from the DSP into a
   WAV in RAM), `audio_tone` (a tone on DCR_PLAY with a level cap; mode 3 also opens the
   AF gate in the DSP), `rx_tune` (set of receive words + level report; **without the RF path we will hear
   noise, not a station**). All of them can start the FPGA and the DSP themselves with the code of the `dsp_boot` probe and
   switch the power off at the end. In emulation: 8/8 tests, including a comparison with the stock firmware's own drivers
   run on the same models.
7. **What we do not know without hardware:** whether the DSP starts delivering audio and enables the
   amplifier (AFOS) after the word block alone; how loud `0x10` in the volume word is; whether `0x13` tunes at all (who
   programs the NCO in the FPGA); the content of the R channel in DCX_REC; whether DCR_PLAY playback is mixed
   without an extra command.

---

## 1. Audio hardware (who controls what)

Block diagram SM p77; MAIN UNIT 2/8 = SM p81 (IF-DSP, codecs, AF amplifier), 6/8 = p85 (CPU),
8/8 = p87 (USB / Bluetooth), 4/8 = p83 (FPGA), 3/8 = p82 (ADC / DAC, drawn as empty blocks), 1/8 = p80 (power).

### 1.1 Chain to the speaker [C]

```
IF-DSP IC202 (ADSP-21478) --DAX_DET1--> IC251 AK4951AEN (DAC) --pin 20 SPP/LOUT--> IC271 TLV9002
   (unity-gain inverting low-pass) --> IC273 TPA0211DGN --> internal speaker (BTL) / [SP] jack J271
[MIC] J251 --> IC251 pin 6 (ADC) --DAR_MIC1--> IF-DSP
IF-DSP <--DAX_DET2 / DAR_MIC2--> IC301 AK4951AEN <--> USB_AF/USB_MOD (PCM2901E IC1191), BT_AF/BT_MOD (BT module IC1131)
```

| Item | Controlled by | Evidence |
|---|---|---|
| Codec I2C: SCL/SDAT (IC251), SCL2/SDAT2 (IC301) | **IF-DSP only** (DPI pins, balls M1/N1, L2/M5). The nets exist on no CPU or sub-CPU pin | SM p81 [C] |
| Codec power-down PDN_CODEC1 / PDN_CODEC2 | IF-DSP balls C2 / D2 | SM p81 [C] |
| Speaker amplifier enable **AFOS** -> IC273 pin 2 (SHUTDOWN) | IF-DSP ball E3; R204 4.7k to GND: **amplifier off until DSP code raises it** | SM p81 [C]; polarity from the TPA0211 data sheet [M] |
| SE/BTL (headphone plugged) and internal-speaker cut | the jack's switch contact, analogue; detect line EXTSPK goes to the **sub-CPU** (PC14), not to the main CPU | SM p81, p86 [C] |
| Headphone drive | both TPA0211 VO+ (through C283) and codec HPL/HPR (R252/R251 4.7R) reach the jack contacts; which one stock uses is not visible | SM p81 [?] |
| MCLK / BCLK / FRM | **FPGA IC521** outputs (balls A2 / B3 / A3) to DSP, both codecs, DV-DSP; BCLK and FRM also to the CPU. MCLK is the SHARC's CLKIN. Frequencies are printed nowhere; FPGA reference X411 = 64.512 MHz | SM p83, p77 [C] / rates [?] |
| Supplies of codecs, IC271, IC273, DSP, FPGA | 3R3V, 1R8V, 5R3V, 1R2V: all switched by **PWRS = P7_15** (R806 100k pull-down) | SM p80, p81, p83 [C] |
| USB codec PCM2901E (hub port 4) | purely **analogue** to IC301 (USB_AF -> VINL+VINR, VOUTL -> USB_MOD); no digital audio to the CPU. Power USB3R3V = UPWS (P7_13), 12 MHz X1191, HID/SSPND pins unconnected, D+ pull-up gated by the hub's port-4 power enable | SM p87 [C] |
| Bluetooth audio | analogue only (BT_AF / BT_MOD) | SM p87 [C] |
| Analogue beep input of the codecs (RIN3/BEEP) | not connected: beeps are generated in the DSP (word 0x44) | SM p81 [C] |

Consequence: speaker audio needs PWRS high, the FPGA configured (clocks), the IF-DSP running its
program (it initialises IC251 over its own I2C, releases PDN_CODEC1, raises AFOS) and the right
command words. The main CPU reaches all of it only through the links below.

Correction of an earlier assumption: **MUDL is not a mute line.** It is the microphone jack's UP/DN
contact, an input on P1_14 (SM p81, p85) [C].

### 1.2 Digital audio wires at the CPU [C, pins verified by coordinates on SM p85; functions [E]]

| CPU pin | Function (stock pin set-up FUN_200fedc4) | Net | Direction | Other end (IC202 ball) |
|---|---|---|---|---|
| P2_8 | SSISCK0 (4th alternative) | BCLK | in | FPGA B3 (also DSP L14) |
| P2_9 | SSIWS0 | FRM | in | FPGA A3 (DSP N14) |
| P2_10 | SSIRxD0 | DCX_REC | in | N8 (DAI_P02) |
| P2_11 | SSITxD0 (no PIPC: needs PM2.11 = 0, stock PM2 = 0x87E8) | DCR_PLAY | out | N11 (DAI_P09) |
| P2_6 | SSIRxD3 | DCX_LAN | in | M12 (DAI_P05) |
| P7_10 | SSIRxD5 (2nd alternative) | DCX_FMT | in | L11 (DAI_P10) |

SSIF3 and SSIF5 have no clock pins of their own: `SSIPMD_CIM = 0x4101` (SCUX, 0xE820975C) makes
them use the SSIF0 clock pins [E for the value, M for the bit meaning].

## 2. The SSIF / DMA audio link (stock driver 0x200fed70..0x201002d8)

### 2.1 Stock bring-up FUN_200ff40c, register by register [E]

Obtained by running the stock function in Unicorn against `emu/audiomodel/hw.py`
(`test_audio.py: stock_audio_reference`); 237 writes, in this order:

| Step | Writes | Stock function |
|---|---|---|
| buffers | memset of 0x20400800 / 0x20400A40 / 0x20400C80 / 0x20400EC0 (0x240 bytes each) | FUN_200fed70 |
| clocks | STBCR11 (0xFCFE0440) &= ~0x25 (SSIF0, SSIF3, SSIF5); STBCR8 (0xFCFE0434) &= ~0x02 (SCUX) | FUN_200fedc4 |
| pins | port 2 mask 0x0F40: PBDC=0, PFC=1, PFCE=1, PFCAE=0, PIPC=0x0740, PMC=1; port 7 mask 0x0400: PBDC=0, PFC=1, PFCE=0, PFCAE=0, PIPC=1, PMC=1 | FUN_200fedc4 |
| SCUX | SWRSR_CIM (0xE8209700) = 0 then 1; SSIPMD_CIM = 0x4101 | FUN_200fedc4 |
| SSIF x3 | SSICR = 0x002B0030, SSIFCR = 0xC3, SSISR = 0 | FUN_200feda8 |
| DMAC | ch3: N0SA=N1SA=0xE820B01C (SSIFRDR_0), N0DA=0x20400800, N1DA=0x20400920, TB=0x120, CHCFG=**0x61122263**, DMARS1 high half = 0xE2, CHCTRL=SWRST; ch4: N0SA=0x20400A40, N1SA=0x20400B60, DA=0xE820B018 (SSIFTDR_0), CHCFG=**0x6122226C**, DMARS2 low = 0xE1; ch8: SSIFRDR_3 -> 0x20400C80/0x20400DA0, CHCFG=0x61122260, DMARS4 = 0xEE; ch12: SSIFRDR_5 -> 0x20400EC0/0x20400FE0, CHCFG=0x61122264, DMARS6 = 0xF6 | FUN_200fef94 |
| start | SSIF0: SSIFCR = 0xCC, SSICR = **0x3C2B0033**, SSIFTDR = 0; SSIF3/5: SSIFCR = 0xC4, SSICR = **0x0C2B0031** | FUN_200fef1c via FUN_200ff160 |
| sync | ten alternating levels of **P2_9 (FRM)** read through PPR2, each wait bounded by an MTU2 time-out | FUN_200ff160 |
| go | CHCTRL = SETEN directly after the tenth edge, interrupts masked: channel 4 (SSIF0 transmit) first, then the receive channels 3, 8, 12; running flag 0x20380874 = 1. The instant fixes which slot the first transmit word goes out in (left) | FUN_200ff160 |
| stop | CHCTRL = CLREN x4; SSIFCR = 0xC0, SSICR = 0x022B0030 x3; wait for SSISR bit 25 (idle) on all three; STBCR11 \|= 0x25 | FUN_200ff430 |

SSICR 0x3C2B0033 = slave (SCKD = SWSD = 0), DWL = 24 bit, SWL = 32 bit, error interrupt enables,
TEN | REN. CHCFG = 32-bit units, level request, DMA-end interrupt masked (DEM), two register sets
in ping-pong (REN | RSW).

### 2.2 Format and timing [E for the mechanics, C for the rate]

- One DMA half buffer = 0x120 bytes = 72 words = **36 stereo frames = 0.75 ms at 48 kHz**.
  No DMA interrupt: the MTU2 TGI4A tick (250 us, FUN_20005c48) polls CHSTAT (END/TC, bit 7 = which
  register set), clears with `CHCTRL |= 0x60` and re-arms with `CHCFG |= 0x41000000`.
  A caller slower than one buffer makes the stock driver restart the whole link (seen in emulation).
- **48 kHz** frame rate: two independent proofs in the local RE notes (not published) [C]
  (36 -> 6 decimation to the 8 kHz recorder; 36 frames = 3 ticks). Not measured.
- Receive pump FUN_200ffd54: word 0 of a frame (left) >> 16 -> ring 0x204014A2 (8 x 36 samples);
  word 1 (right) -> ring 0x20401928. Only the top 16 bits are used.
- Transmit pump FUN_200ffe2c, per 36 frames:
  - **left slot = playback to the speaker**: 6 samples (8 kHz) from ring 0x2040119E, each written to
    one frame as `sample << 16`, the next five frames zero;
  - **right slot = audio to the transmit modulator**, by gate byte 0x20380875: 0 = zeros,
    1 = 6 samples x gain (8 kHz), 2 = 36 samples x gain (48 kHz, data / network modulation).
- Third receiver FUN_20100030 (SSIF3, DCX_LAN): besides audio it carries the **spectrum-scope data**
  in-band (state machine at 0x20380BAC, 475 points into 0x20498F04) [M].
- Fourth FUN_2010010c (SSIF5, DCX_FMT): feeds the network-audio ring; on the IC-7300 the same net
  is the per-mode demodulator output used by the RTTY tuning scope and the CTCSS detector [M].

### 2.3 Content of the streams

| Stream | Slot | Content | Conf |
|---|---|---|---|
| DCX_REC | L | receive audio **before** AF gain (ICAP taps it; RMS about 6400 was observed on hardware through the ICAP patch); during TX: unknown | C / ? |
| DCX_REC | R | second stream; on the IC-7300 it is the microphone / TX audio monitor | M |
| DCR_PLAY | L | playback to the speaker (voice recorder, voice-memory monitor) | C (CPU side), M (that the DSP mixes it without a command) |
| DCR_PLAY | R | TX modulation audio | C |

## 3. Command link main CPU -> IF-DSP (and FPGA)

### 3.1 Wires [C; pin functions E]

| Net | CPU pin | Function | DSP ball | Notes |
|---|---|---|---|---|
| DSPCK | P3_0 | RSPCK3 (8th alternative: PFC=PFCE=PFCAE=1) | K3 | also to FPGA ball A5 |
| DSPCS | P3_1 | SSL30 | L4 | R239 100k pull-up; also FPGA A4 |
| DSPR | P3_2 | MOSI3 | L3 | also FPGA B5 |
| DSPX | P3_3 | MISO3 | M4 | R328 220k pull-up |
| HSK0 | P7_6 (in) | "reply word waiting" | A13 | R331 220k pull-up; also to the FPGA |
| HSK1 | P7_7 (in) | boot done / running | A12 | |
| DRESD | P7_5 | DSP reset, low = reset | B5 | R325 47k pull-up |
| PSVS | P7_3 | power save | B14, M2 | also FPGA A7 |
| RTD | P0_5 (in) | RTTY mark/space bit | A11 | sampled by a software UART, FUN_20118938 |

The FPGA listens on the same SPI: word 0x02 bits 7, 5:4 are its **boot-select field** (who is
connected to the DSP flash IC553; see `docs/DSP_FPGA_BOOT.md`). `DSP_CK/STB/SO/SI/REQ/PD/DEMP` are a
different link (RSPI0, to the DV-DSP IC602).

### 3.2 Stock driver [E]

Set-up FUN_20119304 (run in the emulator, `stock_link_reference`):
STBCR10.4 = 0; port 3 bits 0..3: PBDC=0, PFC=1, PFCE=1, PFCAE=1, PIPC=1, PMC=1;
SPCR=0, SPCR=0x08 (master), SPPCR=0x20, SPBR=1, SPDCR=0x20 (byte access), SPCKD=SSLND=SPND=0,
SPSCR=0, **SPCMD0=0xE70C** (8 bit, MSB first, CPOL=CPHA=0, BRDV=/8 -> 2.0 Mbit/s with
P1 = 64 MHz), SPBFCR=0xF2 then 0x32 (receive trigger 4 bytes), SSLP=0. Interrupts: MTU2 TGI4D
(GIC 162) as a one-shot delay timer, RSPI3 SPRI (GIC 280), and the HSK0 pin interrupt (GIC 521).

Protocol (FUN_2011eea8 queue of 0x4A entries, FUN_20118e68 timer/pin handler, FUN_2011913c SPRI
handler, FUN_20118fa4 reply classifier):

| Operation | Sequence |
|---|---|
| **write** word W | only while HSK0 is low: SPCR=0xE8, four bytes MSB first, on the 4th received byte SPCR=0x08; 0x3C0 timer counts (30 us at P0 = 32 MHz) before the next entry. If HSK0 is high when the entry comes up the stock driver skips that word |
| **read** | send `80000000`; wait for HSK0 high (pin interrupt, time-out 0x14E0 counts, about 167 us); send `FFFFFFFF` and take the four bytes clocked in = reply word; repeat while HSK0 stays high and the caller wants more |
| reply | class = top nibble (9 is treated as 1), stored per class at 0x20498770 + 4*class; classes 1, 2, 8 end a poll, 0xF = identity |
| identity | `E0000000 | rec << 1 | half`, then up to 18 reads until a class-F word: bytes 2..0 = three ASCII digits, low nibble of byte 3 = fourth (FUN_201195b0, FUN_2011955c). Records 0 = DSP program ("3.06"), 1 = FPGA, 2 = DSP data |
| direct | FUN_20119520(sel, flag) writes `02 00 00 (flag << 7 | sel << 4)` without the queue: the boot-select words 02000030 / 02000090 / 020000A0 |

In the emulator the stock driver sends one word, polls, and reads the identity "3.06" from the
model without a protocol error; the probes' driver produces the same byte stream (difference:
SPCR = 0x48 instead of 0xE8, i.e. no interrupt enables; the receive count is polled).

What the DSP answers to a poll (meters, squelch state) was not analysed [?]; stock polls
continuously (41 644 polls in one 80 s boot trace).

## 4. Command words for receive

Sources: the stock builder at 0x20119cc8 (Ghidra shows it as FUN_2011b120), which fills 27 words at
0x204987C0 from the state structure 0x203E1B30 (`st`); FUN_2011977c sends each word that changed
(shadow at +0x6C). Ground truth for values: the stock boot trace of 705E 1.40 in the QEMU harness
(blank settings: 14.100 MHz USB FIL2) - the words marked V below are copied from it.
The IF-DSP program itself is a black box (packed image), so every *meaning* is CPU-side inference;
the IC-7300 notes (`notes/dsp-protocol.md` of a local reference checkout of ic7300-homebrew) are the same protocol
family and agree where marked "= 7300".

### 4.1 Words that matter for receive

| Op | Field | Source | Meaning | Conf |
|---|---|---|---|---|
| 00 | bit 23 | T/R state table 0x2030C038 | **transmit**. Never set by any probe | C (= 7300) |
| 00 | bit 22 | same table, RX state 0x40 | receive / operate; 0 during init | C |
| 00 | bits 16, 15, 3 | 0x20380B39..3B | CW key, FSK key, FM tone on (TX keying) | M |
| 00 | bit 4; bits 5, 2, 1; bit 10 | T/R table; st+0x331..333; st+0x335 | TX modulation on; modulation source routing (stock leaves 2 and 1 set in RX) | M |
| 00 | bit 14 / 13 / 12 / 6 | st+0x38F / 0x393 / 0x395 | NB / NR / auto notch / manual notch | C (= 7300) |
| 00 | bit 9 | 0x20380B8F | one-shot re-initialise, cleared after it was sent (FUN_20119718) | M |
| 00 | bit 8 | st+0x38D != 0 | AGC on | C |
| 01 | **bit 11** | FUN_2011abbc / FUN_2011b5dc | **AF gate: 1 = audio on.** Closed by squelch, mute, not-ready, TX without monitor | C (trace 01841650 -> 01841E50) |
| 01 | **bit 0** | FUN_2011acec | mute / hold: 1 during init and pulsed around band or mode changes | M |
| 01 | bits 23, 18, 6, 12, 9, 5..3, 1 | constants / st | unknown: copied from the trace | L |
| 02 | bits 7, 5:4 | FUN_20119520 only | FPGA boot-select field; run value 1,1,0 (0xA0). **Must not be changed** | C |
| 02 | bits 9:8 | FUN_2011ad80 | audio output route: 1 = internal speaker, 2 / 3 with a plug by "SP Jack Function" | M |
| 02 | bit 2 | band table 0x20307A9C +0xD | **1 = below 25 MHz (direct sampling)** | C |
| 02 | bit 1 / bit 0 | mode class | 1 for CW/RTTY/FM/WFM/DV; 1 for AM | M |
| 11 | [12:0] signed Hz | FUN_2011e5d8 | carrier offset: CW +pitch, CW-R -pitch, RTTY +mark, RTTY-R -(mark+shift), else 0 | C (formula) |
| 13 | [23:0] | slot record 0x20498EC0 + 4, `udiv 100` at 0x2011A28C | **dial frequency in Hz / 100, truncated** | C (trace: 0x0226C8 = 14.1000 MHz) |
| 20 | [23] shape, [22] normal-sideband flag, [17:9] (lo + 8000)/25, [8:0] hi/25 | st+0x3AC, 0x3A2, 0x3A4 | pass-band edges in audio Hz incl. PBT (SSB, CW, RTTY, AM) | C (layout), M (bit 23 sense) |
| 21 | forms B / C | st+0x3A6, 0x3A8 | narrow filter in 50 Hz steps; FM / DV IF filter (`21000027` = 15 kHz) | M |
| 22 | byte 2 TX mode, byte 1 RX mode, low 6 bits TX only | table 0x2030C02D, FUN_20119bbc | codes: USB 00, LSB 01, CW 02, CW-R 03, RTTY 04, RTTY-R 05, AM 0A, FM 0C (0B narrow), WFM 0F, DV 10, DD 11 | C (= 7300 for the first seven) |
| 23 | byte 1; [3:0] | st+0x38C; st+0x38D - 1 | RF gain (0xFF = max); AGC time-constant index (7 = MID in SSB) | C (= 7300) |
| 24 | bytes | st+0x390..392 | NB level / width / depth; inert while NB is off | C |
| 25 | | FUN_20119bf8 | manual notch; only built when word 00 bit 6 | M |
| 40 | 5-bit fields | st | RX / TX bass and treble (15 = flat), COMP level. Default `4007BDEF` | M |
| 41 | [9:5], [4:0] | st+0x3B5, 0x3B6 | RX HPF / LPF | M |
| 42, 43 | | st | RTTY mark/shift (`4201C222` = 2125/170), CW pitch (`43003C00` = 600 Hz) | C |
| 44 | byte 2 | st+0x3BE | beep generator (0x64 / 0x32 = the two tones, 0 = off). Stock sends `44320000` in its operate block = the power-on beep, and `44000000` after the AF gate is open (trace) | M |
| 45 | | st+0x3C3.. | speech synthesiser; `45800000` = idle | M |
| **50** | byte 2 / byte 1 / **byte 0** | st+0x3BF / 0x369 / **0x38A** | beep level / side-tone level / **AF volume** 0..255 (CI-V 14 01 -> level id 0x1E -> 0x203EB118 -> st+0x38A; factory default 0x33) | C |
| 51 | bytes | | unlimited copies of beep / side tone + USB output level (0x64) | M |
| 52 | as 50 | st+0x3C0 / 0x36A / 0x38B | second output set (headphone or Bluetooth?) | M |
| 57, 27, 61, 62, 71 | | | unknown / FM tone squelch; trace values copied | L |
| 58, 59 | | | TX audio input levels, TX monitor level. Zero in every probe | M |
| 12, 30, 31 | block 0x20498EEC, FUN_20120054 | | spectrum scope (centre, span, sweep); not needed for audio | M |

Squelch is decided **on the CPU** (FUN_20062300 from the SQL level and DSP meter replies) and acts
only through word 01 bit 11; no squelch level goes to the DSP [C].

### 4.2 Frequency [C for the format, ? for sufficiency]

- `13` carries the dial frequency / 100 Hz, the same below and above 25 MHz (no IF offset is
  added on the main CPU). The sub-100 Hz remainder is in **no** DSP word, and RIT never reaches the
  DSP.
- The 1 Hz frequency (5-byte BCD), RIT and the "below 25 MHz" flag leave the main CPU only in a
  0x16-byte frame to the **sub-CPU** over SCIF3 (composer FUN_201215b4, sender FUN_20120960,
  payload 0x20499589, handshake SCTRG P7_11 / SCACK P7_9).
- So either the DSP/FPGA tune in 100 Hz steps from word 13 and somebody else does the rest, or
  word 13 only selects band-dependent processing and the real NCO value takes another path.
  **Which one is the single biggest open question; only hardware can answer it** (tune rx_tune by
  +-100 Hz and +-1 kHz and listen to / record a known carrier, once the RF path exists).

Worked examples: 7.074 MHz USB -> `13011454 11000000 22000013 020001A4`; 7.030 MHz CW (pitch 600)
-> `1301129C 11000258 22020213 020001A6`; 145.500 FM -> `131633B8 21000027 220C0C13 020001A2`.

### 4.3 The receive sequence the probes send (`main/probes/audio_common/dsplink.c`)

V = verbatim from the stock trace, D = derived.

1. After the boot (boot-select words are sent by the boot code, not by this sequence):
   the **default block**, all V:
   `00000000 01000200 020000A0 11000000 13000000 20000000 22000000 2300FF00 24000000 25000000
   27000000 4007BDEF 41000000 42000000 43000000 44000000 45000000 46000000 50000000 51000000
   52000000 57000000 58000000 59000000 61000000 62000000 71000000`, then `020001A0 01000201 01001201` (V).
   Stock also sends the six identity requests and the words `12000000 30000500 3100CB33` here, and
   `30000502` in its operate block; the probes send one identity request (to see that the DSP
   lives, before the default block) and none of the 12 / 30 / 31 words (not receive words; the
   guard refuses those opcodes).
2. **Operate block** for USB: `00400306` (V) - `020001A4` (V) - `13......` (D) -
   `2082986C` (V, FIL2 300..2700 Hz) - `22000013` (V) - `2300FF07` (V) - `24078080` (V) -
   `4201C222` (V) - `43003C00` (V) - `44000000` (D: no beep; stock `44320000`) - `45800000` (V) -
   `500000vv` (D: beep and side tone 0, volume vv; stock `50808033`) - `51808064` (V) -
   `520000vv` (D; stock `52808033`) - `572B2B00` (V).
   Word 11 is sent here only when it differs from the default block (CW pitch), as stock does.
   Word 00 is sent once: stock clears the one-shot bit 9 in its own state after sending and does
   not put `00400106` on the wire (it is not in the trace); an earlier version of the probe sent
   that word - removed.
3. **Gate**: `01841651` - `01841650` - `01841E50` (all V; the last opens the AF gate). Stock then
   sends `44000000` (beep off); the probe never started a beep and does not.

This is checked against the trace itself, not against a copy of it in the test: the 62 command
words of the stock boot are in `docs/evidence/stock_rspi3_trace_705E140.txt` (excerpt of the QEMU
log, provenance and md5 in its header); `emu/audiomodel/test_audio.py` (`probe_rx_tune`) runs
`rx_tune` for USB on 14.100 MHz - the settings of the trace - and requires the words on the wire
to equal the trace word for word, with exactly the differences listed above.
4. Retune: `0184xx51`, `13......`, `0184xx50`-or-`E50` (the hold pulse stock makes; around the
   gate state that is current - after an unmute that is the open gate `01841E50`). Mute:
   `01841651`, `50000000`, `52000000`. Unmute: `500000vv`, `520000vv`, `01841E50`.

Other modes (derived, lower confidence): LSB `20C2986C 22010113`; CW `020001A6 11000258 20C29C22
22020213` (filter word [L]); AM `020001A5 20819078 220A0A13` (filter word [L]).

**Guard** (`dl_allowed()`, tested with 29 forbidden words): refuses word 00 with any of bits 23
(transmit), 20, 19, 16 (CW key), 15 (FSK key), 10 (modulation source routing), 4 (TX modulation),
3 (tone key); word 02 unless its boot-select field is "run" (bits 7, 5, 4 = 1, 1, 0); word 22
unless byte 2 (the TRANSMIT mode code) equals byte 1 (receive mode), is one of 00 / 01 / 02 / 03 /
0A, and the low byte is 00 or 13 as in the trace; word 40 with anything but the stock default
`4007BDEF`; words 58 / 59 with a non-zero payload (TX audio levels, TX monitor); identity requests
with other bits; and every opcode that is not in the receive list (12, 30, 31, flash and unknown
ones among them). Every command word of the stock trace that is a receive word passes the guard
(tested against the trace file).

## 5. RF front end: what receive needs beyond the DSP (NOT driven by any probe yet)

Result of one static pass over the RF-unit / PA-unit schematics (SM p88..p94) and the stock serial
code. Confidence is lower than in sections 1 to 3. It is recorded so that the next step can be
decided; **no probe of this package writes any of it.**

### 5.1 Who drives what [C unless noted]

| Device | Bus | Driven by |
|---|---|---|
| RF unit IC152..IC156 (5 x 74HC4094, 40 bits: band-pass filters, pre-amplifiers, attenuator, RX/TX IF routing, TX-filter selects) | MDAT P6_0, MCK P6_1, strobe **RFSTB P6_2** | main CPU |
| PA-A unit IC601..IC603 (24 bits: **latching relays** of the low-pass filters L1..L7, HF T/R relay HTX, antenna relay HF_VU, VHF/UHF pre-amplifiers) | same data/clock, strobe **PASTB P6_5** | main CPU |
| IC111 (BH2226FV on MAIN: POCV, DRIV, ICCV = TX power / drive / current, MICBS) | same, chip select **DMSTB P6_3** | main CPU |
| IC131 (BH2226FV on PA-A: **FIDV, DIDV = final and driver bias**, VUT1V, VUT2V, TRAPV) | same, chip select **DPSTB P6_6** | main CPU |
| output enable of both shift-register chains and reset of both DACs | **RESL P10_6** | main CPU |
| RXS P3_13 (1 in RX), VRXS P3_14, URXS P3_15 (VHF / UHF receive supply) | GPIO | main CPU, FUN_201224e0 |
| local oscillator IC201 **LMX2571** (only for >= 25 MHz: LO = floor(f / 1 MHz) x 1 MHz + 39.35 MHz, PLL off below) | PLSTB / PDAT / PCK | **sub-CPU** IC901 |
| **TXS / VTXS / UTXS** (transmit supply switching) | GPIO | **sub-CPU**, only with SCTXS (main CPU P4_9) high *and* the TX flag in its frame |
| TXFS / RXATTS / RXTHRUS (MAIN-unit T/R switch and ADC-input attenuator, IC441 / IC442) | DSP pins | **IF-DSP** |

Stock shifts the bits by DMA: a list of PSR6 words played by DMAC channel 10 paced by MTU2 channel 2
(builder FUN_2011ec88, launcher FUN_2011ebbc); byte 0 first, LSB first, data valid on the rising
MCK edge; then a strobe pulse (shift registers) or chip-select low around 12 bits (DACs).

### 5.2 Minimal HF receive recipe (7.074 MHz, pre-amplifier and attenuator off) [M]

1. Pins at the stock power-on levels and PWRS on (what `rails_pwrs_on()` / `df_rails_on()` of the
   other probes already do: MDAT, MCK, RFSTB, PASTB low, RESL low, SCTXS low, TRAS low).
2. With RESL still low: 40 zero bits + RFSTB pulse, 24 zero bits + PASTB pulse (FUN_2011f254).
3. RESL high (`PSR10 = 0x00400040`); **immediately** DMSTB and DPSTB driven high (FUN_2011f58c) -
   before any further shifting, so that no stream bit can be latched into a bias DAC.
4. Relays (PA chain): all reset `02 55 55` for 30 ms, then `00 00 00` (FUN_2011f2fc); set L3
   (4.7..7.3 MHz low-pass) and HF_VU: `44 00 08` for about 12 ms / 32 ms, then `40 00 00`.
   Never the HTX *set* coil (byte 6 bit 1).
5. RF chain bytes `00 1D 4C 48 32` + RFSTB pulse (6.9..13.9 MHz band-pass, HFRXFS, DIRCTS,
   RX IF routing). Other bands: band table 0x20307A9C, 29 entries x 0x18 bytes.
6. RXS = 1 (`PSR3 = 0x20002000`).
7. The IF-DSP in receive (section 4), which makes it drive TXFS low / RXTHRUS.
8. The sub-CPU frame is not needed for the signal path below 25 MHz (the PLL is simply off) [M];
   whether the sub-CPU needs periodic frames at all is unknown [?].

With nothing sent (RESL low or all-zero words) no band-pass filter is selected and DIRCTS = 0:
**HF receive is dead** - which is the state every probe of tonight leaves the RF unit in.

### 5.3 Why this was left out tonight

- The chains are shared with transmit bits: a wrong word can set TXIFS / HFTXFS (RF chain) or the
  HTX set coil. None of them powers a stage (that needs TXS from the sub-CPU and non-zero bias
  DACs), but it is a path "towards TX" that deserves a second, independent review.
- A chip select that floats while 40 bits are shifted with RESL high could write the PA bias DAC.
  The stock order avoids it; the order has to be reproduced exactly.
- Relay coil timing depends on a tick whose period is assumed (0.5 ms), and "set" = "in circuit"
  is code logic, not a measurement.
- The brief for tonight was: no rx probe unless the commands are known with good confidence. The
  DSP words qualify; the RF words do not yet.

A practical shortcut for a later session: the low-pass and antenna relays are latching and keep
the state the stock firmware left them in, so selecting the wanted HF band in the stock firmware
before switching to the service image removes step 4 (and the PA chain) from the recipe.

## 6. Probes built on this (details and commands: `docs/PROBES.md`)

| Probe | Does | Never does |
|---|---|---|
| `audio_capture` | mode 0: looks at BCLK / FRM / DCX_REC as inputs; modes 1..3: records DCX_REC / DCX_LAN / DCX_FMT by one DMA transfer into RAM, statistics, WAV image at 0x20200000 | drives no pin, sends nothing to the DSP |
| `audio_tone` | 1 kHz / 400 Hz on the left slot of DCR_PLAY, level default -40 dBFS, refused above -18 dBFS, 2 s with fades; mode 3 also sends the receive sequence with a capped AF volume. Both DMA channels are set up first and enabled directly after the tenth word-select edge in the order stock FUN_200ff160 uses when executed (ch 3 SSIF0 RX, then ch 4 TX; not "TX first" as the review assumed): that instant decides the slot of the first word | right slot (TX modulation) is zero in every frame **on the wire** (the model places every word in the slot the transmitter is in when it gets it; tested at five start instants) |
| `rx_tune` | identity request, receive sequence for a frequency / mode from the command line, live levels of DCX_REC and DSP replies, retune / volume / mute keys | nothing to the RF unit, PA unit, sub-CPU; guard refuses TX words |

## 7. Open questions

Only hardware can answer:
1. Does the IF-DSP start the codec and raise AFOS by itself after its boot, or only after some word
   (candidates: word 00 bit 22, word 01 bit 11, word 02 bits 9:8)?
2. Loudness of volume 0x10 / taper of word 50 byte 0; does word 52 feed the headphone path?
3. Is DCR_PLAY (left) mixed to the speaker without a command, and does AF volume apply to it?
4. Does word 13 tune (section 4.2)? Who gives the FPGA its NCO value?
5. Real BCLK / FRM / MCLK rates and the content of DCX_REC right, DCX_LAN, DCX_FMT
   (`audio_capture` records all three).
6. What the DSP answers to polls in receive (reply classes 0, 1, 2, 8: meters?).
7. Does the DSP accept the sequence without the scope words and the remaining identity requests?
8. Section 5: relay sense and timing, behaviour of the sub-CPU without frames, default state of
   TXFS / RXTHRUS before the DSP is commanded.

Still open statically: filter words for CW / AM / RTTY (the writer of the edge values st+0x3A2..
0x3A8 was not found), words 57 / 27 / 62 / 71 / 6B, the constant bits of word 01, the DSP->CPU
reply classes, the in-band scope format on DCX_LAN.
