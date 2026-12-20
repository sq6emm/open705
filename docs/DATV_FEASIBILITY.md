# DATV (DVB-S2) on the IC-705 with open705: feasibility study

Update 2026-12-18: part of this was built and measured in simulation since - the wide IQ path (96 / 192 / 384 kS/s), a DVB-S
receiver to the transport stream and the FPGA / DSP side of a 192 kS/s transmit path. Limits, numbers and the verdict:
`docs/BANDWIDTH.md`. The estimates below stand where that document does not replace them.

Date: 2026-12-17. Status: **desk study only**. No code was changed, nothing ran on the radio or the
emulator, nothing was measured for this document.

Owner's question: can the radio receive DVB-S2 on 2 m / 70 cm and show the video on its screen with
sound, can it transmit the same, and can a small web page served by the radio over WLAN take the
camera and microphone of a laptop or phone and send them out?

Tags used below: **[V]** = verified in this repository (file cited) or in the cited external source;
**[E]** = my estimate, not measured; **[?]** = open, could not be verified.

## 1. Short answer

| Question | Answer |
|---|---|
| Transmit DVB-S2 (QPSK / 8PSK, 33..333 kS/s, maybe 500 kS/s) on 70 cm and 2 m | **Yes, plausible.** The transmit side is cheap: FEC encoding fits the main CPU, the FPGA needs a new symbol shaper in front of the DUC it already has. Limits: PA linearity (-29 dBc IMD3 measured on HF), continuous duty, the 1 MHz IF window. |
| Web page on the radio that takes camera + microphone from a browser and transmits it | **Yes for the data path, with one real obstacle:** browsers allow camera access and WebCodecs only on HTTPS or `localhost`. Workarounds exist (section 7). The bit rates (0.1..0.7 Mbit/s) are far below what the CC3120 can carry. |
| Receive DVB-S2 and forward the transport stream to a phone / PC that shows it | **Yes up to about 125 kS/s inside the radio** (LDPC in the SHARC), **250..333 kS/s only if the LDPC decoding is done outside** (soft symbols or IQ to the phone / PC). |
| Receive DVB-S2 and show the video **on the radio's own screen** | **Only a narrow subset:** H.264 at about QVGA / CIF, 10..25 fps, low symbol rate. The usual amateur DATV picture today (H.265, 720p) cannot be decoded by a 384 MHz Cortex-A9 without a video decoder block. Between two open705 radios (we choose the format) it can work. |
| Is any of it legal on 2 m? | **Not under the IARU Region 1 band plan:** the widest 2 m segment allows 20 kHz. Even 33 kS/s needs 40..45 kHz. On 70 cm the plan names 436-438 MHz for DATV (simplex, satellites have priority). |

The most useful first step is the cheapest one: **the radio as an IQ / soft-symbol front end and as a
DVB-S2 exciter**, with video coding and (for the faster rates) LDPC decoding on the phone or PC.
The full stand-alone receiver with a picture on the 480x272 screen is the most expensive item and
gives the least compatible result.

## 2. Hardware facts that decide it

| Item | Fact | Source |
|---|---|---|
| ADC | AD9266, 16 bit, **64.512 MS/s**, direct sampling below 25 MHz | [V] `fpga/SPEC.md` 2 |
| Receive above 25 MHz | superhet: mixer IC352, first LO LMX2571 (on the sub CPU, **our own firmware**), IF about 38.85 MHz, LPF fc 39.35 MHz + BPF + HPF fc 38.35 MHz, ADC in the second Nyquist zone (IF appears at 25.16..26.16 MHz) | [V] `docs/VHF_SINAD.md`, `docs/WIDE_SCOPE.md` 2 (SM p.76) |
| **IF window above 25 MHz** | **about 1 MHz wide (38.35..39.35 MHz); roll-off and group delay not given in the SM** | [V] `docs/WIDE_SCOPE.md` 2 |
| LO stepping | 1 MHz steps today (LO = f - f mod 1 MHz + 39.35 MHz), the FPGA NCO does the rest, so the signal sits anywhere in the window, including on the filter edges | [V] `sub/PARITY.md` line 45, `docs/VHF_SINAD.md` |
| Transmit DAC | AD9706, 12 bit, 64.512 MS/s, 12-bit parallel from the FPGA. Above 25 MHz the FPGA word is the same f mod 1 MHz + 25.162 MHz, so the transmit signal goes through the **same 1 MHz IF window** (second Nyquist image) | [V] `fpga/SPEC.md` 3, `sub/PARITY.md`, `docs/WIDE_SCOPE.md` 2 ("HPF fc = 38.35 MHz in the TX direction") |
| FPGA | Cyclone 10 LP **10CL025** (U256, speed grade 8): 24 624 LE, 132 9-bit multipliers, 66 M9K = 608 256 memory bits, 4 PLL. Our own design, built with Quartus Lite 25.1std in Docker here (`fpga/quartus/build.sh`, image `q705fpga-qbase:1`, volume `q705fpga-quartus`) | [V] `fpga/README.md`, `docs/WIDE_SCOPE.md` 7 |
| FPGA used today | OWN15: **20 703 LE (84 %)**, 60 multipliers, 214 816 memory bits (35 %); Fmax about 73..75 MHz against 64.512 MHz | [V] `docs/WIDE_SCOPE.md` 7, `fpga/SPEC.md` 9 |
| FPGA is loaded by the CPU | passive serial, .rbf about 370 kB streamed by the CPU, so a **separate "DATV" bitstream** can be loaded for the mode | [V] `fpga/SPEC.md` 6, 9; `docs/HW_INVENTORY.md` "FPGA config" |
| Receive DDC | NCO, CIC5 /168, FIR 256 /8: **48 kS/s complex, 24 bit**, to the DSP | [V] `fpga/SPEC.md` 7 |
| Scope DDC | second NCO, 3.072 MS/s / D, bursts of 2048 samples; not a continuous wide stream | [V] `docs/WIDE_SCOPE.md` 1, 4 |
| FPGA to DSP links | three serial lines (DFR_RXIF, DFR_SCIF, DFR_WFM), each 64 bit per 48 kHz frame = **3.072 Mbit/s, 9.2 Mbit/s in total** | [V] `docs/WIDE_SCOPE.md` 1, `fpga/README.md` (BCLK 3.072 MHz) |
| DSP to FPGA (transmit) | DFX_TXIF, 48 kS/s IQ 24 bit = 3.072 Mbit/s; DUC = FIR x8, CIC5 x168, mixer | [V] `fpga/SPEC.md` 7, `docs/TX_OWN.md` 2.3 |
| FPGA to CPU | **no data path.** The FPGA only listens to the CPU's RSPI3 words (2 Mbit/s today) | [V] `docs/WIDE_SCOPE.md` 1, `fpga/README.md` (`cmd_snoop.v`), `dsp/CONTRACT.md` line 31 |
| IF-DSP | ADSP-21478 SHARC, core clock **245.76 MHz** (20 x MCLK). Our receive program: base 7.5 %, everything on 35.4 % | [V] `fpga/README.md`, `dsp/STATUS.md` line 77 |
| IF-DSP memory | 3 Mbit on-chip RAM per third-party listing; no external memory on the board | [?] vendor listing [S9]; [V] `docs/ARCH_LINUX_SPLIT.md` 1 (no memory on the SDRAM nets) |
| DSP to CPU | three I2S lines into SSIF0/3/5 (DCX_REC, DCX_LAN, DCX_FMT), each 3.072 Mbit/s; today an IQ stream at 12 or 48 kS/s; SPI words at 2 Mbit/s | [V] `dsp/CONTRACT.md` 229-238, `dsp/src/iqout.inc`, `docs/API.md` 14 |
| Main CPU | RZ/A1H R7S721001, **one Cortex-A9 at 384 MHz**, NEON/VFPv3, L1 32+32 KiB, L2 128 KiB, **10 MiB RAM in total, no external RAM**, 16 MiB QSPI flash | [V] `docs/ARCH_LINUX_SPLIT.md` 1 |
| CPU load already | FT8 14-34 %, FT4 24-85 % of the CPU (estimate in that document) | [V] `docs/ARCH_LINUX_SPLIT.md` 2.5 |
| Screen | 480x272 RGB565 on VDC5, frame buffer 255 KiB; no GPU, no video decoder used (the SoC's video input is tied off) | [V] `docs/HW_INVENTORY.md` "LCD", "USB1, video in" |
| USB | **full speed only, 12 Mbit/s** (hub TUSB2046), CDC-ACM | [V] `docs/HW_FACTS.md` "USB0" |
| WLAN | CC3120MOD on RSPI1 (16 Mbit/s SPI in our driver); station and access point (192.168.59.1, one station, WPA2); one TCP client on port 50705 | [V] `main/diag/m_wlan.c` line 41, `main/firmware/rtcore/wlan.h`, `wlansvc.c`, `docs/STATUS.md` 2597-2601 |
| CC3120 throughput | data sheet: UDP 16 Mbit/s, TCP 13 Mbit/s (ideal conditions, one socket). A user measured 2.3..2.7 Mbit/s with iperf | [V] [S7], [S8] |
| CC3120 TLS | HTTPS server and TLS server sockets inside the module, up to 6 TLS peers | [V] [S7], [S8b] |
| PA linearity | two-tone IMD3 **about -29 dBc per tone**, constant from 0.2 W to 8 W PEP, measured on HF. Not measured on 2 m / 70 cm | [V] `docs/STATUS.md` 2072-2093 |

## 3. DVB-S2 numbers

Transport-stream bit rate = symbol rate x spectral efficiency (normal frames, no pilots; ETSI
EN 302 307 table 13 [S1]; values quoted from memory of that table **[E]**, check before use):

| MODCOD | Efficiency (bit / symbol) | Es/N0 needed (dB) |
|---|---|---|
| QPSK 1/2 | 0.989 | 1.0 |
| QPSK 2/3 | 1.322 | 3.1 |
| QPSK 3/4 | 1.487 | 4.0 |
| QPSK 5/6 | 1.655 | 5.2 |
| 8PSK 2/3 | 1.981 | 6.6 |
| 8PSK 3/4 | 2.228 | 7.9 |

| Symbol rate | Occupied bandwidth (roll-off 0.20 / 0.35) | TS rate QPSK 1/2 | QPSK 2/3 | QPSK 3/4 | 8PSK 2/3 |
|---|---|---|---|---|---|
| 33 kS/s | 40 / 45 kHz | 33 kbit/s | 44 | 49 | 65 |
| 66 kS/s | 79 / 89 kHz | 65 | 87 | 98 | 131 |
| 125 kS/s | 150 / 169 kHz | 124 | 165 | 186 | 248 |
| 250 kS/s | 300 / 338 kHz | 247 | 331 | 372 | 495 |
| 333 kS/s | 400 / 450 kHz | 329 | 440 | 495 | 660 |
| 500 kS/s | 600 / 675 kHz | 494 | 661 | 744 | 990 |

(The "331 kbit/s for 250 kS/s QPSK 2/3" figure also appears in a BATC forum post [S5].)

What that buys in picture [E], guided by amateur practice [S5]: a BATC example script uses 160x140
below 150 kbit/s, 352x288 below 300 kbit/s and 720 lines above, 15 fps below 300 kbit/s. Audio takes
16..32 kbit/s of the total. So:

- 33..66 kS/s: slide show or a tiny picture.
- 125 kS/s: QVGA / CIF at 10..15 fps with H.264; with H.265 a watchable talking head.
- 250..333 kS/s: CIF..VGA with H.264, 720p low motion with H.265 (what QO-100 nets use at 333 kS/s [S4]).

Frame sizes: 64 800 bits (normal) or 16 200 bits (short). At low symbol rates a frame takes long
(125 kS/s QPSK: 0.26 s per normal frame), so latency is noticeable [S6].

## 4. Where the limits are

### 4.1 Analog (both directions)

- **The 1 MHz IF window sets the ceiling.** [V] the cut-offs, [?] the slopes and the group delay.
  A 333 kS/s signal (400..450 kHz) fits with margin, 500 kS/s (600..675 kHz) probably, 1 MS/s does
  not. **[E]**
- With today's 1 MHz LO steps the signal can sit on a filter edge. For DATV the sub CPU must
  **centre the IF** (LO in fine steps; the LMX2571 is a fractional-N synthesizer and the sub firmware
  is ours). `docs/VHF_SINAD.md` already proposes 0.5 MHz steps; DATV needs finer. [V] the proposal,
  [E] that fine steps are clean enough.
- Unknown filter shape means unknown inter-symbol interference. It must be measured once (sweep
  through the IF, both directions) before promising 333 or 500 kS/s. A fixed equalizer in the FPGA
  can correct a known shape. **[E]**
- Receiver quality is not the problem: SINAD of 40..58 dB was measured at 432 MHz
  (`docs/VHF_SINAD.md`); QPSK needs single-digit dB.
- **Transmit linearity:** IMD3 of -29 dBc (HF, any power) means spectral shoulders of roughly
  -25..-30 dBc on a DVB-S2 signal **[E]**. QPSK decodes fine with that; the neighbours see the
  shoulders. `docs/STATUS.md` suspects the APC loop follows the envelope; if so, a 100..400 kHz wide
  envelope behaves differently from a voice envelope and must be measured on VHF / UHF. **[?]**
- **Power and heat:** DVB-S2 is a continuous signal with 3..5 dB peak-to-average ratio **[E]**. From a
  10 W PEP amplifier expect about 2..4 W average for clean shoulders, and the IC-705 is not built
  for long key-down periods at full power. Start at the lowest power into the Siglent, watch THML.

### 4.2 Digital paths

- **Receive:** the only continuous path to the DSP today is 48 kS/s complex. That carries at most
  about 33 kS/s. Everything faster needs a **new DDC output in the FPGA** and a new packing on the
  three DSP lines (9.2 Mbit/s in total: for example 2 samples per symbol at 333 kS/s with 6+6 bit =
  8 Mbit/s, or 1 soft symbol per symbol = 4 Mbit/s). **[E]** on the packing, [V] on the capacity.
- **Out of the radio:** USB is 12 Mbit/s full speed (about 6..8 Mbit/s usable **[E]**), WLAN realistic
  2..5 Mbit/s **[E]** from [S8], DSP to CPU 9.2 Mbit/s. So **raw IQ leaves the radio only for
  125 kS/s and below** (2 samples per symbol, 8+8 bit = 4 Mbit/s). For 250..333 kS/s send
  **soft symbols** (one per symbol, 4..6 bit per axis: 2..4 Mbit/s) or the finished transport stream.
- **Transmit:** symbols need at most 3 bit each (QPSK, 8PSK, header and pilots all lie on the 8PSK
  circle), so 333 kS/s is 1 Mbit/s. That fits CPU to SSIF0 to DSP to DFX_TXIF (3.07 Mbit/s), or the
  RSPI3 words the FPGA already listens to if the clock is raised. [V] capacities, [E] design.
- 64.512 MHz is **not** an integer multiple of 125 / 250 / 333 kS/s (64.512 MHz / 250 kS/s = 258.048).
  leandvb tolerates 5 ppm symbol-rate error for DVB-S2 [S3], so the FPGA needs a **fractional
  resampler** in both directions. Standard technique, a few multipliers. **[E]**

### 4.3 Who can do what

| Job | FPGA 10CL025 | SHARC 245.76 MHz | Cortex-A9 384 MHz |
|---|---|---|---|
| DDC to 2 samples per symbol, matched filter, resampler | **yes**, about 2-4 k LE [E] | possible up to about 125 kS/s (about 20 % load) [E] | no path |
| Timing, carrier, frame sync, descrambling | yes, about 3-5 k LE [E] | **yes**, about 10 % at 125 kS/s [E] | no path for samples |
| LDPC decode, **normal** frames (64 800) | **no**: needs about 390 kbit for the LLRs plus 0.6..1.5 Mbit of messages; the device has 608 kbit [E] | **borderline, up to about 125 kS/s** (see below) | possible but it eats the CPU that the video decoder needs |
| LDPC decode, short frames (16 200) | possible, serial min-sum, about 2-4 k LE + 370 kbit, about 450 kbit/s coded [E] | yes | yes |
| BCH decode, TS sync | yes | yes | **yes**, cheap |
| BCH + LDPC **encode**, framing | yes (small) | yes | **yes**, under 5 % [E] |
| RRC shaping, resampler, DUC | **yes**, about 1.5-3 k LE on top of the existing DUC [E] | no (48 kS/s link) | no |
| H.264 decode QVGA / CIF | no | no | **marginal yes** (below) |
| H.265 decode 720p | no | no | **no** |

LDPC in the SHARC, the arithmetic **[E]**: a normal frame has about 220 000 edges (rate 1/2: 226 800,
from the degree profile in [S1]). At about 12 core cycles per edge an iteration costs 2.7 M cycles;
10..20 iterations cost 27..54 M cycles per frame.

| Symbol rate (QPSK) | Frames / s | SHARC load for LDPC alone |
|---|---|---|
| 66 kS/s | 2.0 | 22..44 % |
| 125 kS/s | 3.9 | 42..85 % |
| 250 kS/s | 7.7 | 85..170 % - does not fit |
| 333 kS/s | 10.3 | no |

Memory for a normal frame: about 0.5..1.0 Mbit of LLRs plus 1.0..1.6 Mbit of compressed check-node
state, out of 3 Mbit that also hold the program. It needs a **dedicated DATV DSP program** (no normal
receiver beside it), and rate 1/4..2/5 may not fit. These figures are estimates; nobody has run an
LDPC decoder on this SHARC.

FPGA room: 3.9 k LE are free in the normal bitstream. A DATV bitstream without the wide-FM chain and
the scope DDC should have roughly 8-10 k LE free **[E]**; enough for the receive front end and
demodulator, or for the transmit shaper, and probably for a short-frame LDPC decoder, but not for all
of it without trimming. No published low-rate DVB-S2 LDPC decoder with Cyclone figures was found; the
published FPGA decoders are high-throughput designs (for example 56 122 slices and 135 block RAMs on
a Virtex-5 [S10]), which says nothing about a slow serial one.

### 4.4 Video and audio on the radio itself

- **H.264:** one report gives 720p at about 15 fps on a dual-core Cortex-A9 at 950 MHz with NEON
  [S11]. Scaled to one core at 384 MHz that is about 3..5 Mpixel/s **[E]**. QVGA at 15 fps is
  1.2 Mpixel/s, CIF at 25 fps is 2.5 Mpixel/s. So **QVGA / CIF H.264 at 10..25 fps is plausible at
  30..70 % CPU**, with the MMU and caches on and a NEON decoder. It must be benchmarked before any
  promise.
- **H.265:** about twice the cost of H.264 at the same size, and the pictures on the air are 720p
  [S4][S5]. **Not possible** on this CPU.
- **RAM:** QVGA / CIF reference frames (4 x 115..152 kB), decoder state and code: about 1.5..2.5 MiB
  **[E]** of the 10 MiB. It fits only if the digital-mode arena (2 MiB) is shared, i.e. DATV and
  FT8 / Q65 decoding never run together.
- **Software:** a bare-metal port of a decoder (libavcodec's H.264, GPL / LGPL, or a baseline-only
  decoder). GPL-3 is already accepted for the project. This is the largest single software item.
- **Audio:** MP2 or AAC-LC decode is light (a few percent); playback goes CPU to SSIF0 to DSP to
  codec, a path that exists.
- **Display:** scaling 320x240 to the 480x272 screen and YUV to RGB565 is cheap.

Consequence: a picture on the radio's screen works for **streams we define ourselves** (H.264
baseline, QVGA / CIF, at most about 125 kS/s if the radio also does the LDPC). It will not show what
other DATV stations normally send.

## 5. Receive: three ways, in order of cost

| Way | What the radio does | What runs outside | Reach | Effort [E] |
|---|---|---|---|---|
| **R1. IQ front end** | new FPGA DDC output (for example 250 kS/s complex 8+8 bit), DSP passes it on, CPU sends it by USB or TCP. An `rtl_tcp`-style server would let existing programs connect [?] | SDRangel DATV demodulator (25..2000 kS/s, DVB-S2 QPSK all rates [S2]) or leandvb (u8 / f32 IQ, from 1.2 samples per symbol, DVB-S2 work in progress [S3]) | up to about 125 kS/s over USB / WLAN; more only if the link holds 6+ Mbit/s | 3-5 weeks |
| **R2. Demodulator in the radio, FEC outside** | FPGA: DDC, matched filter, resampler; FPGA or SHARC: timing, carrier, frame sync; soft symbols to the CPU and out | our own small program (PC, Android) with an existing LDPC library, then VLC / ffmpeg for the picture | 333 kS/s, perhaps 500 | 2-3 months |
| **R3. Whole receiver in the radio** | R2 + LDPC / BCH in the SHARC + TS to the CPU; the CPU sends the **TS over UDP** to VLC on a phone / PC (as Longmynd / Ryde do) and, for our own low-rate H.264 format, decodes it to the screen | nothing, or just a player | about 125 kS/s normal frames; short frames faster with the LDPC in the FPGA | 4-6 months, plus 1-2 months for video on the screen |

A phone or PC plays any codec (H.265 included), so "the phone shows the video" is the realistic way to
watch ordinary DATV stations. In the browser an MPEG-TS needs a JavaScript demultiplexer in front of
Media Source Extensions; VLC with a UDP stream is simpler.

## 6. Transmit

Chain: TS in (from WLAN / USB) -> rate adaptation (null packets, PCR correction) -> base-band frame,
scrambler, BCH, LDPC, interleaver (8PSK) -> physical-layer framing and scrambling -> **3-bit symbol
index** -> FPGA: RRC shaping + fractional resampler -> existing CIC, NCO mixer, DAC -> IF -> PA.

- Encoding on the CPU: LDPC encoding is about 160 000 XOR steps per frame, a few frames per second;
  BCH is a 192-bit shift register over 32 400..58 000 bits. Under 5 % of the CPU **[E]**. Tables go in
  flash.
- FPGA: about 1.5-3 k LE **[E]**; the DUC, NCO and the TX gate (`docs/TX_OWN.md` 2.2) stay.
- The IF-DSP must hold TXFS and pass the symbols (or the CPU feeds the FPGA through RSPI3 words).
- Open points: IF centring by the sub CPU; behaviour of the APC loop with a wide envelope; average
  power and heat; IMD on VHF / UHF. All need measurements into the Siglent through the pad, as the
  standing TX-test permission describes.
- A transmit-only first version can be verified without any receiver work: any MiniTiouner / Ryde /
  SDRangel station (or an RTL-SDR with SDRangel on the bench) decodes it.

Effort **[E]**: 6-10 weeks for QPSK / 8PSK, normal and short frames, 33..333 kS/s, with a TS coming in
over TCP / UDP.

## 7. The web page with camera and microphone

### 7.1 The secure-context problem

- `getUserMedia()` works only in secure contexts; in an insecure one `navigator.mediaDevices` is
  undefined. Secure means HTTPS, `file://` or `localhost` [S12].
- WebCodecs (`VideoEncoder`) is also exposed only in secure contexts [S13].
- So a page loaded from `http://192.168.59.1/` **cannot open the camera**.

### 7.2 Ways round it

| Way | How | Works on | Cost / catch |
|---|---|---|---|
| **A. HTTPS from the CC3120** | the module has its own HTTPS server and TLS server sockets (certificate + key as files in the module's flash) [S7][S8b]. The page and the stream socket (`wss://`) both go through it | laptop and phone, after accepting the self-signed certificate warning once | certificate handling on the module is fiddly; forum reports of HTTPS set-ups failing on this chip family [S8b]. Whether every phone browser treats a click-through certificate as secure enough for the camera is **[?]** - test early |
| **B. Page on `localhost`** | a one-file page opened from a tiny local web server on the laptop; it talks plain `ws://` to the radio | laptops | not phones. Simple and robust |
| **C. Browser flag** | Chrome's "treat insecure origin as secure" setting for `http://192.168.59.1` | Chrome on desktop / Android | a developer setting, not for users; no iOS |
| **D. No browser** | `ffmpeg` on a laptop (camera -> H.264 / H.265 + AAC -> MPEG-TS -> UDP / TCP to the radio), or a small phone app | everything | not "a page on the radio", but it is what the DATV community does and it gives the best pictures |

Recommended order: D for the first transmission tests (no browser work at all), then B, then A.

### 7.3 What the page does

- Capture: `getUserMedia`. Encode: WebCodecs H.264 (Chrome / Edge desktop and Android, Safari;
  Firefox desktop) or H.265 where the platform has an encoder - HEVC support outside Apple platforms
  has "significant gaps" [S13]. `MediaRecorder` is the fallback but gives WebM / MP4 fragments with
  little rate control; WebCodecs is the right tool **[E]**.
- Multiplex to MPEG-TS in JavaScript (a few hundred lines) or send the raw encoded frames and let the
  radio build the TS. Audio: AAC from WebCodecs where available **[?]** per browser; MP2 / Opus as
  alternatives (Opus in a TS is not understood by every DATV receiver).
- The encoder must be held to a **constant bit rate a little below the TS rate** of section 3 [S5];
  the radio fills the rest with null packets and corrects the PCR.
- Bit rates of 0.1..0.7 Mbit/s are no load for the CC3120 (2+ Mbit/s measured by others [S8]). Our
  WLAN service handles one TCP client on one port today (`wlansvc.c`); it needs a second service
  (HTTP / WebSocket or UDP).
- The reverse direction (radio receives, the phone shows) is way R3 with the TS sent to a player, or
  to the same page through Media Source Extensions.

Effort **[E]**: 2-3 weeks for way B on top of a working transmitter; 2-4 more weeks for way A.

## 8. Band plans and rules

**IARU Region 1, VHF Handbook 10.03 (February 2026) [S14]:**

- **2 m:** the maximum bandwidths in the plan are 500 Hz, 2700 Hz, 12 kHz and, widest,
  **20 kHz in 144.500-144.794 MHz ("All mode")**. 144.750 MHz is listed as "ATV talk back". There is no
  DATV segment. The handbook itself notes that classic ATV "cannot be carried out in the 144 MHz
  allocation". **Even 33 kS/s (40..45 kHz) is outside the plan.** DATV on 2 m is therefore a bench /
  dummy-load matter, or needs a national exception.
- **70 cm:**
  - 434.000-434.5875 MHz: "ALL MODES, ATV (c)", no bandwidth limit stated.
  - 435-436 MHz: satellite service.
  - **436-438 MHz: "Satellite service and digital television", 437.000 MHz = "DATV/Data centre of
    activity".**
  - Footnote: since 1 January 2021 analogue ATV is no longer permitted in 430-440 MHz; operators "may
    use narrower bandwidth DATV modes in the 436-438 MHz band"; satellites have priority.
  - Section 1.5.4 (VGC 2020): DATV **simplex is permitted**, repeater outputs and internet gateways are
    not, transmissions "as short as possible", and the "maximum bandwidth" of the Region 1 technical
    recommendations applies. The handbook points to a "Section-9.4" for that number; **I could not
    find the number in the text [?]**. An older Region 1 committee paper proposed 437.0 MHz with at
    most 2 MS/s [S15]; 333 kS/s and below is well inside any such limit.
- The band plan is a recommendation of the societies, not law.

**Poland:** the regulation of the Minister of Digital Affairs of 19 March 2026 on amateur radio
permits (Dz.U. 2026 poz. 406) [S16] lists 144-146 MHz and 430-440 MHz and sets power limits per permit
category. In its text I found **no limit on emission bandwidth or emission type** (searched for the
terms; the full annexes and the national frequency allocation table were not checked) **[?]**. The
primary / secondary status of 430-440 MHz in Poland was not verified here. Check with UKE / PZK before
regular use.

**Practical reading:** 70 cm at 437 MHz with 125..333 kS/s is the place; 2 m is not available for
this.

## 9. Alternatives that cost less

| Alternative | What it gives | Needs |
|---|---|---|
| Radio as IQ source for a laptop (way R1) + as exciter driven by a laptop | full DATV station with existing software doing the heavy work | FPGA DDC output, fractional resampler, stream service |
| Receive only, 33..66 kS/s | fits today's 48 kS/s path up to 33 kS/s; LDPC load in the SHARC is modest | few stations use these rates outside QO-100's "very narrow" section [S4] |
| SSTV, HamDRM / EasyPal-style digital SSTV | still pictures in 2.4..3 kHz, **legal on 2 m** (144.500 image-mode centre) and HF, fits the existing SSB / audio paths and the screen | decoders on the CPU, small |
| Narrow-band TV, slow-scan moving pictures in 12..20 kHz | moving but crude pictures inside the 2 m plan | own format, experimental |
| FreeDV-style data modes for pictures | robust still images | modem port |

## 10. Suggested order and rough effort

Person-weeks of focused work, estimates only; each step ends with a measurement.

| Step | Content | Effort |
|---|---|---|
| 0 | Measure the IF window (amplitude, group delay) in both directions on 70 cm; two-tone IMD and a wide-band noise-like test signal on 2 m / 70 cm at low power | 1 week |
| 1 | **Transmit**: CPU encoder + FPGA shaper / resampler, TS from `ffmpeg` on a laptop (way D); check with SDRangel or a MiniTiouner | 6-10 weeks |
| 2 | Web page way B (localhost), then way A (HTTPS from the CC3120) | 2-3 + 2-4 weeks |
| 3 | **Receive R1**: IQ out to SDRangel / leandvb | 3-5 weeks |
| 4 | Receive R2 / R3: demodulator in the radio, LDPC in the SHARC up to about 125 kS/s, TS over UDP to a player | 4-6 months |
| 5 | Picture on the radio's screen for our own low-rate H.264 format | 1-2 months after step 4, after a decoder benchmark |

Go / no-go checks: step 0 decides the maximum symbol rate; a one-day benchmark of an H.264 decoder on
the emulator or radio decides step 5; a SHARC LDPC prototype in the DSP simulator decides whether
step 4 reaches 125 kS/s.

## 11. What is not known

- Slopes and group delay of the 38.85 MHz IF filters; behaviour of the APC loop with a wide envelope;
  IMD and safe average power on 2 m / 70 cm.
- Real CC3120 throughput in our firmware (the service polls from the main loop).
- SHARC LDPC speed and memory fit (estimated from edge counts only); the ADSP-21478 RAM size was taken
  from a third-party listing.
- Cost of a slow serial LDPC decoder in a Cyclone 10 LP (no published figure found).
- H.264 decoding speed on this CPU (scaled from one forum report).
- Whether phone browsers accept a self-signed certificate from the radio for camera access; AAC and
  HEVC encoder availability per browser.
- The IARU maximum DATV bandwidth figure for 436-438 MHz; Polish allocation status of 430-440 MHz.
- The DVB-S2 efficiency and threshold figures in section 3 were written from memory of the standard.

## Sources

- [S1] ETSI EN 302 307 (DVB-S2): https://www.etsi.org/deliver/etsi_EN/302300_302399/302307/01.03.01_20/en_302307v010301a.pdf
- [S2] SDRangel DATV demodulator readme (LeanSDR based; 25..2000 kS/s; DVB-S2 code rates): https://github.com/f4exb/sdrangel/blob/master/plugins/channelrx/demoddatv/readme.md
- [S3] leandvb documentation (formats, 1.2+ samples per symbol, `--ldpc-helper`, 5 ppm symbol-rate tolerance; page marked work in progress): http://www.pabr.org/radio/leandvb/leandvb.en.html
- [S4] BATC wiki, QO-100 wide-band band plan (333 kS/s nets; 125 / 66 / 33 kS/s "very narrow"): https://wiki.batc.org.uk/QO-100_WB_Bandplan
- [S5] BATC forum, "333KS Image Parameters" and low-bit-rate threads (picture size against bit rate; TS rate a little below the calculated one): https://forum.batc.org.uk/viewtopic.php?p=18343 , https://forum.batc.org.uk/viewtopic.php?p=19773
- [S6] GNU Radio Conference paper on low symbol-rate DVB-S2 (frame latency): https://pubs.gnuradio.org/index.php/grcon/article/download/42/30
- [S7] TI CC3120 / CC3120MOD data sheets (UDP 16 Mbit/s, TCP 13 Mbit/s, HTTPS server, 6 TLS sockets): https://www.ti.com/product/cc3120 , https://ti.com/lit/gpn/cc3120mod
- [S8] TI E2E, measured CC3120 throughput 2.3..2.7 Mbit/s: https://e2e.ti.com/support/wireless-connectivity/wifi/f/968/t/721359
- [S8b] TI E2E, self-signed certificate and HTTPS server on the CC3120: https://e2e.ti.com/support/wireless-connectivity/wi-fi-group/wifi/f/wi-fi-forum/1099802/cc3120-how-to-use-selfsigned-certificate-for-simplelink-cc3120-wifi-chip , https://e2e.ti.com/support/wireless-connectivity/wi-fi-group/wifi/f/wi-fi-forum/1134230/cc3120-not-able-to-host-https-server-on-cc3120
- [S9] Analog Devices ADSP-21477/21478/21479 data sheet: https://analog.com/media/en/technical-documentation/data-sheets/adsp-21477_21478_21479.pdf
- [S10] DVB-S2 LDPC decoder on a Virtex-5 (56 122 slices, 135 block RAMs): https://koreascience.kr/article/CFKO201131748034184.pdf ; MathWorks HDL DVB-S2 LDPC decoder: https://it.mathworks.com/help/wireless-hdl/ref/dvbs2ldpcdecoder.html
- [S11] libav-user, H.264 720p at about 15 fps on a dual-core Cortex-A9 at 950 MHz: https://ffmpeg.org/pipermail/libav-user/2016-September/009563.html
- [S12] MDN, `getUserMedia()` (secure contexts only): https://developer.mozilla.org/docs/Web/API/MediaDevices/getUserMedia
- [S13] MDN, `VideoEncoder` and WebCodecs (secure context; HEVC support gaps): https://developer.mozilla.org/docs/Web/API/VideoEncoder , https://developer.mozilla.org/docs/Web/API/WebCodecs_API
- [S14] IARU Region 1 VHF Handbook 10.03: https://www.iaru-r1.org/wp-content/uploads/2026/02/VHF_Handbook_V10_03_final.pdf (2 m plan p.38, 70 cm plan p.41-44)
- [S15] IARU Region 1 C5 paper, Vienna 2013 (DATV at 437 MHz, 2 MS/s proposal): https://thf.r-e-f.org/c5_iaru_r1/13vienne/vie13_c5_05.pdf
- [S16] Rozporządzenie Ministra Cyfryzacji z 19 marca 2026 r., Dz.U. 2026 poz. 406: https://eli.gov.pl/api/acts/DU/2026/406/text/I/D20260406.pdf

Repository files read: `docs/HW_FACTS.md`, `docs/HW_INVENTORY.md`, `docs/DATASHEETS.md`,
`docs/ARCH_LINUX_SPLIT.md`, `docs/WIDE_SCOPE.md`, `docs/TX_OWN.md`, `docs/VHF_SINAD.md`,
`docs/M3_PLAN.md`, `docs/API.md` (14, 16), `docs/STATUS.md` (IMD, WLAN), `fpga/README.md`,
`fpga/SPEC.md` (2, 3, 7, 9), `fpga/STATUS.md`, `fpga/quartus/build.sh`, `dsp/STATUS.md`,
`dsp/CONTRACT.md`, `dsp/src/iqout.inc`, `sub/PARITY.md`, `main/firmware/rtcore/wlan.h`,
`wlancfg.c`, `wlansvc.c`, `main/diag/m_wlan.c`.
