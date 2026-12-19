# Decoders, group 3 (2026-12-18/19)

Receive only. Owner request 2026-12-18 night: "add everything that can be done". Group 1 (RTTY ... WEFAX) and group 2
(Olivia ... JT65 family) are separate work; this file lists group 3.

| Item | State | Where |
|---|---|---|
| JS8 (JS8Call) Normal / Fast / Turbo / Slow | done, RX only | `main/digi/src/modes/js8dec.c`, `js8msg.c`, `digi_js8.c`; DIGI picker tile 20 "JS8" (page 2), header label tap = next submode |
| JTTY (WSJT-X 3.2 keyboard mode) | done, RX only | `main/digi/src/modes/jttydec.c`, `jttytbcc.c`, `jttymsg.c`, `digi_jtty.c`; DIGI picker tile 21 "JTTY" |
| stream-decoder interface for the rest | done (empty registry) | `main/digi/include/digi_x.h`, `main/digi/src/modes/dec_x.c` |
| SELCAL, ALE 2G (checked against gr-ale), HFDL (to the ACARS text, checked against dumphfdl) | staged, host tests only (not in any build) | `main/digi/src/xstage/hf/` |
| M17, radiosondes (RS41 / DFM / M10), DMR / YSF / NXDN / dPMR / P25 metadata, ISM 433, COSPAS-SARSAT, Hell / MT63 / DominoEX / THOR, ARDOP, DRM | not done (time) | - |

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

## JTTY (2026-12-19)

- WSJT-X 3.2 keyboard mode (receive only): frames of 13 sync + 46 data symbols, 4-GFSK (BT 2) at 31.25 Bd, 1.888 s, about 127 Hz;
  34 source bits + CRC-12, tail-biting rate-1/2 K = 10 code. Port of the WSJT-X v3.2.0-rc1 receiver (tag `v3.2.0-rc1`, commit
  567ad29c; `main/digi/PROVENANCE.md`): multi-signal search (channel 0 = 1500 +- 20 Hz with peak-up, channels 1 / 2 = 1200 .. 1800 Hz),
  list-WAVA TBCC ladder (coherent 1 / 2 / 4 symbols, half-symbol energies), CRC + reserved bit + full source grammar (calls, STRUCT30
  exchanges, CONTROL, GRID4, TEXT5), subtraction, retro sweeps, frames joined into messages. Files: `main/digi/src/modes/jttydec.c`,
  `jttytbcc.c`, `jttymsg.c`, `digi_jtty.c` (period engine: one 472 ms search step a "period"; missed steps are caught up from the
  receiver's own 8 s history).
- Firmware: dg mode 21 `jtty` (after JS8), DIGI picker tile 21 "JTTY" (page 3), dials = the WSJT-X 3.2 JTTY entries (1.838, 3.575,
  7.090, 10.140, 14.090, 18.100, 21.090, 24.920, 28.090 MHz). One line per message (on its end-of-message frame; a message that
  stops without one: quality 0); longer than 39 characters: continued on a second line (aux 1). Not spotted.
- Changes against WSJT-X (8 kS/s, an embedded CPU): the chunk is mixed down and decimated to 1 kS/s complex as it arrives; sync FFT
  1024 points (0.977 Hz bins, WSJT-X 0.732), sync time grid 4 ms (WSJT-X 2 ms; channel 0 is peaked up to 1 ms as WSJT-X); a candidate
  inside the span of a frame already decoded on the same frequency is not handed to the TBCC (WSJT-X tries and fails; here that
  saves a third of the TBCC runs and changes no decode in the cross-check).
- Cross-check (`main/digi/tools/jtty_xcheck.sh`, WSJT-X's own `sjtty` / `rjtty` built in a container, `tools/ref/jttyref/`): 48
  sjtty captures (8 clean messages of 1 .. 7 frames on channels 0 / 1 / 2, 10 each at -13 / -15 / -17 dB on channel 0 and -14 dB on
  channel 1): every one of the 40 messages rjtty decodes is decoded here with the same text; one more at -17 dB that rjtty misses.
  Encoder: the sync + data tones of `sjtty "CQ K1ABC CQ"` and the ten 34-bit vectors of WSJT-X's `jtty_source_encoding.txt`.
- Sensitivity (own transmitter, 2500 Hz, single frame on channel 0): -12 dB 20 / 20, -15 dB 17 / 20, -17 dB 8 / 20.
- CPU (instruction count on the emulated A9 at 192 MIPS, `tools/ref/jttyref/icount.sh`): noise only 14 % (88 ms a 472 ms step:
  sync surface 1024-point FFTs x 119 time steps); a dense test stream (4 messages in 16 s) 31 %; three weak WSJT-X captures in a row
  24 %. A frame that fails the whole TBCC ladder costs about 0.25 s; the main-loop pass stays under 30 ms (polls every few trellis
  blocks). Arena 472 K.
- Tests: `main/digi/test/test_jtty.c` (codec vectors, tones, TBCC, end to end, noise, hard SNR, the period engine incl. a starved
  engine, `ref` / `emufix` / `s16` modes), `emu/fw/test_fw_jtty.py` (suite fw-jtty: firmware decodes == host decodes == rjtty).

## Digital voice

AMBE / AMBE+2 / IMBE voice is proprietary (patents / licence) and out of scope by project policy: DMR, System Fusion, NXDN,
dPMR, P25 would be metadata only (IDs, talkgroups, headers, data / SMS), never voice.

## IQ bandwidth (today)

IF-DSP stream mode 2 (`dsp/CONTRACT.md` 6.3.2): 12 000 complex pairs/s, flat to +-4.5 kHz, -3 dB at 5.6 kHz. HF audio decoders
(JS8, SELCAL, ALE, HFDL, Hell, MT63 ...) need only the 8 kS/s audio of it. M17 / DMR / RS41 (4800 sym/s, about 9-10 kHz wide) are at
the edge: 2.5 samples per symbol, edge attenuation; M10 (9600 Bd), ISM 433 OOK, DRM (10 kHz OFDM) need the wider IQ of the
bandwidth agent. `digi_x.h` takes the IQ rate as a parameter for that.

## ALE cross-check (2026-12-19)

Reference: gr-ale (github.com/gat3way/gr-ale, commit e1dfcd9210d70028ead73d8e8c8a104acac27a6f, GPL-3-or-later, Milen Rangelov;
"significant portions based on LinuxALE", Charles Brain / Ilkka Toivanen, GNU GPL). LinuxALE itself is hosted on SourceForge only
(no GitHub repository), outside the owner's approval (github.com), so it was not fetched. gr-ale's `lib/decode_ff_impl.cc` is
compiled unchanged against stub GNU Radio headers (`tools/ref/ale/`: `build.sh <gr-ale dir>`, `run.sh dec | tones | enc`); no
gr-ale source is in this repository.

| Item | gr-ale | open705 before | Result |
|---|---|---|---|
| tone -> bits | Gray coded: 750 Hz 000, 1000 001, 1250 011, 1500 010, 1750 110, 2000 111, 2250 101, 2500 100 (`g_symbol_lookup`) | natural binary (tone index = bits) | **fixed** (`dec_ale.c` GRAY(); the test generator too) |
| bits per symbol | MSB first | MSB first | same |
| triple redundancy | majority of bits i, i+49, i+98 | soft sum of the same three | same |
| interleave / stuff bit | 48 bits: even -> word A (MSB first), odd -> B; bit 48 unused | same | same |
| second half | check bits of B inverted (`^ 0xFFF`) | same | same |
| Golay (24,12) | data << 12 \| `encode_table[data]` | same (all 10 vector words match) | same |
| word layout / preambles | preamble 3 + 3 x 7 bits; 0 DATA 1 THRU 2 TO 3 TWAS 4 FROM 5 TIS 6 CMD 7 REP | same | same |
| character sets | ASCII-38 (A-Z 0-9 @ ?), ASCII-64 0x20..0x5F | same | same |

Evidence: `test_hf ale_ref` (tone strings from `grale_ref tones`: RED before the Gray fix - 0/3 reference messages, and all ALE
message tests 0/15 once the generator followed gr-ale; GREEN after it); `test_hf ale_xcheck` (gr-ale's own audio from `grale_ref enc`
decoded: sounding, call, call with AMD); the reverse: our generator's files (`test_hf ale_files`) through gr-ale give
`[Sounding THIS WAS] [From: SQ6EMMSQ6EMM]` and `[Call] [From: XY12] [To: ABC]`; the AMD frame shows only as `[Sounding THIS IS]
[From: XYZ]` because gr-ale does not decode CMD / AMD (its README: "only sounding and call establishment are decoded").

## HFDL (staged, 2026-12-19)

- Receiver `main/digi/src/xstage/hf/dec_hfdl.c` (`digi_xmode_hfdl`, 8 kS/s USB audio, `DIGI_X_AUDIO`; not registered in
  `src/modes/dec_x.c`, not in any image yet). Own code after dumphfdl bb7234bd (GPL-3; `main/digi/PROVENANCE.md` "HFDL").
- Done: search on the double A (delay-and-correlate gate, then A in four 32-symbol pieces: +-28 Hz), M1 (rate / slot), all
  eight formats: 300 / 600 bit/s BPSK, 1200 QPSK, 1800 8PSK, single (72 segments) and double slot (168); descrambler, channel
  and frequency tracking on the 15-symbol T probes, max-log LLRs, deinterleaver (closed form), Viterbi (libfec polynomials),
  SPDU / MPDU up and down / LPDU (logon request / confirm / resume / denied, logoff, unnumbered data) / HFNPDU (performance
  data, frequency data, system table header, system table request, delayed echo, enveloped data = ACARS) with every FCS.
- Lines: `HFDL SQ GS7 Shannon, Ireland`, `HFDL SQ GS7 11384 8942 6532` (frequencies in use), `HFDL UP GS7>AC23`,
  `HFDL DN AC23>GS7`, `LOGON CONFIRM 4CA1B2 AC23`, `PERF BA0123 51.470N 0.461W 12:34:56`, `ACARS .G-EUPT H1 2 M01A BA0123` and
  the ACARS text in lines of 43.  snr_db (2500 Hz), freq_hz = the carrier (dial + 1440 Hz + error), aux = bit/s, flags = M1.
- Ground stations: dumphfdl's `etc/systable.conf` v52 (16 stations, `hfdl_gs_name`, `hfdl_gs_freq_khz`); `hfdl_dial_khz(i)`
  = every HFDL frequency ascending (2941 .. 21997 kHz): the USB dial is the assigned frequency.
- Not done: adaptive equalizer (dumphfdl has a 15-tap LMS; ours assumes a flat channel per 45-symbol interval: real multipath
  will cost), symbol-timing tracking, system-table reassembly, ACARS multi-block reassembly and BCS check, CPDLC / ADS-C
  decoding (libacars), the firmware glue (dg mode, picker tile, dials) and an emulator suite.
- Cross-check (`tools/ref/hfdl/xcheck.sh`): dumphfdl's own physical layer (hfdl.c, FFT channelizer, libfec, built unchanged in
  `tools/ref/hfdl/` with Debian's liquid-dsp; libacars is not packaged, so the harness prints dumphfdl's PDU octets and checks
  the FCS) decodes every frame of our transmitter (8 rates, 2 hard cases): octets identical to the sent ones, FCS ok; our
  receiver decodes the same signals (as USB audio) to the same octets.  Weak cases (reported only): 1800 S at 6 dB, 600 S at
  -1 dB, 300 S at -3 dB both decode; 1200 S at 2 dB: ours yes, dumphfdl FCS error.  No public recording was used (none found
  with a licence for test use): every signal is generated.
- Sensitivity (`test_hfdl hfdl_sweep`, AWGN, 2500 Hz, whole frame decoded, 50 % point): 300 bit/s about -5 dB, 600 -2.5 dB,
  1200 +1 dB, 1800 +4 dB (single and double slot alike); frequency error +-25 Hz tested.
- CPU (emulated A9, `tools/ref/hfdl/icount.sh`: 60 s with ten 1800 bit/s frames, S and D): 2.0e8 instructions = 3.4 M/s =
  about 1.8 % at the project's 192 MIPS; the longest step 5.1 ms at a 5 ms budget.  State 418 KB (4 s audio ring, Viterbi
  decisions of a double slot).  Host: 0.13 ms per s of audio.
- Tests: `main/digi/src/xstage/hf/test_hfdl.c` (`build_hfdl.sh`): tables vs `hfdlref --probe`, Viterbi, PDU lines (and a
  bad FCS), frames of all rates, hard SNR, false (180 s noise + keyed carrier on 1440 Hz), CPU; `hfdl_xcheck_gen` writes
  the cross-check files.
