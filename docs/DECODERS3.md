# Decoders, group 3 (2026-12-18/19)

Receive only. Owner request 2026-12-18 night: "add everything that can be done". Group 1 (RTTY ... WEFAX) and group 2
(Olivia ... JT65 family) are separate work; this file lists group 3.

| Item | State | Where |
|---|---|---|
| JS8 (JS8Call) Normal / Fast / Turbo / Slow | done, RX only | `main/digi/src/modes/js8dec.c`, `js8msg.c`, `digi_js8.c`; DIGI picker tile 20 "JS8" (page 2), header label tap = next submode |
| stream-decoder interface for the rest | done (empty registry) | `main/digi/include/digi_x.h`, `main/digi/src/modes/dec_x.c` |
| M17, radiosondes (RS41 / DFM / M10), HFDL, ALE 2G, SELCAL, DMR / YSF / NXDN / dPMR / P25 metadata, ISM 433, COSPAS-SARSAT, Hell / MT63 / DominoEX / THOR, ARDOP, DRM | not done (time) | - |

## JS8

- Air interface from JS8Call a7ff1be0 (GPL-3; `main/digi/PROVENANCE.md`): 79 symbols 8-FSK, Costas 7x7 x3 (Normal: the
  original set, the others the "modified" set), (174,87) LDPC, CRC-12, 12 x 6-bit characters + 3 frame bits.
- Decoder: STFT (Hann over two symbols, half-symbol hop, half-tone bins, 5^a 2^b FFT), Costas sync search, waterfall LLRs and
  BP; candidates that fail get a fine stage (baseband sums over 1/16 symbol, time +-1/4 symbol, frequency +-1/4 tone, one-symbol
  orthogonal DFTs) and BP again. No subtraction, no OSD.
- Texts: as JS8Call's DecodedText per frame (heartbeat / CQ, compound, directed, Huffman data, JSC data). Multi-frame messages
  are shown frame by frame (not joined). JSC dictionary: the first 8192 of 262 144 words are in the image (66 KB); a rarer word
  prints as `#` (all 8192: about 0.5 MB, not affordable in the 2 MB image).
- Sensitivity (2500 Hz, generated signals, 50 % points): Normal -18.6, Fast -16.5, Turbo -13.5, Slow -22 dB. JS8Call's own decoder
  on the same captures (`main/digi/tools/js8_xcheck.sh`): about 1 dB better on Normal / Slow, the same on Fast / Turbo.
- CPU (emulator at 192 MIPS, decode of a period with three signals): Normal 2.7 s per 15 s, Turbo 2.5 s per 6 s, Slow 1.4 s
  per 30 s. Main-loop pass max 40 ms (watchdog late tick 80 ms).
- The spot reporter ignores JS8 lines (`rtcore/spot.c` mode_name() has no JS8). No transmitter: the DIGI screen does not
  transmit FT8 either.
- Tests: `main/digi/test/test_js8.c` (JS8Call reference vectors: tones, texts; BP; end to end per submode; noise; hard SNR),
  `emu/fw/test_fw_dec3.py` (suite fw-dec3: firmware decodes == host decodes == the frames JS8Call's decoder found).

## Digital voice

AMBE / AMBE+2 / IMBE voice is proprietary (patents / licence) and out of scope by project policy: DMR, System Fusion, NXDN,
dPMR, P25 would be metadata only (IDs, talkgroups, headers, data / SMS), never voice.

## IQ bandwidth (today)

IF-DSP stream mode 2 (`dsp/CONTRACT.md` 6.3.2): 12 000 complex pairs/s, flat to +-4.5 kHz, -3 dB at 5.6 kHz. HF audio decoders
(JS8, SELCAL, ALE, HFDL, Hell, MT63 ...) need only the 8 kS/s audio of it. M17 / DMR / RS41 (4800 sym/s, about 9-10 kHz wide) are at
the edge: 2.5 samples per symbol, edge attenuation; M10 (9600 Bd), ISM 433 OOK, DRM (10 kHz OFDM) need the wider IQ of the
bandwidth agent. `digi_x.h` takes the IQ rate as a parameter for that.
