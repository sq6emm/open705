# FreeDV digital voice

open705 runs FreeDV on the main CPU (RZ/A1H Cortex-A9, VFPv3 + NEON): the modem, the FEC and the Codec 2 speech codec of codec2
1.3.0, ported to the firmware (`main/codec2/`, provenance in `main/codec2/PROVENANCE.md`), behind a small engine
(`main/modules/fdv/fdv_eng.c`), the firmware glue (`main/firmware/fdv/fdv.c`) and the FDV screen (`main/firmware/app/fdview.c`,
`main/firmware/ui/FDV.LAY`). Status 2026-12-18: receive complete in the firmware (emulator); transmit complete up to the PCM-path
interface (`main/firmware/rtcore/apath.h`), whose real implementation (CPU PCM into the modulator, CPU PCM to the speaker) is
another work package. Until it is merged the firmware links a stub: FreeDV decodes but its speech is not heard, and it makes
modem samples that are not sent.

## Use

- **MODE** chip -> the **FreeDV** tile (12th tile of the MODE sheet): the FDV screen opens, the receiver goes to **USB**, FreeDV
  starts (700D the first time, then the last submode). The mode chip says `FDV` while FreeDV runs.
- Tune to the FreeDV frequency (the dial, USB, as freedv-gui: 14.236, 7.177, 3.643 MHz ...). The modem is centred 1500 Hz above the dial.
- Header: the submode (tap = the next one: 700D -> 700E -> 1600 -> RADE V2; 20261225, docs/FREEDV_RADE.md section 12), the dial, `SYNC` / `no sync` / `TX n frames`, UTC, the TX key.
- The big line: the received text (FreeDV's text channel; senders put their call there).
- Status lines: SNR (3 kHz), squelch, frequency offset, frames (in sync, FEC failed) or with TEST the bit error rate, the text we
  send (`<CALL> open705`: the call from MENU > Spots, else `open705`), the CPU per frame.
- Keys: BACK (home, FreeDV off), MODE (the MODE sheet; another mode = FreeDV off), SUB (the next submode), SQL (tap: squelch on /
  off; hold: threshold +1 dB, -5 .. +10 dB, then round), TEST (test frames instead of speech: BER measurement against another
  station sending test frames, both ways), MENU.
- Transmit: the TX key of the header (= the SCOPE screen's, the normal transmit path: TX enabled, TX_ARM / PTT through the RT-core's
  gates, the lease heartbeat, the time-out), the microphone PTT or the Bluetooth headset's. While the RT-core reports TX ON the
  glue encodes the microphone's speech and hands the modem signal to the transmitter (SSB, USB). Transmit power as set; FreeDV
  700D / 700E are sent with the clipper and the TX band-pass filter (as freedv-gui), 1600 without.
- Squelch defaults: 700D -2 dB, 700E 0 dB, 1600 +2 dB SNR.
- Service console: `fdv` (status), `fdv on 700D|700E|1600|RADEV2`, `fdv off`, `fdv sql on|off|<dB>`, `fdv text <text>`,
  `fdv test on|off`, `fdv clip on|off`.

## Modes

| Mode | Modem | Codec | FEC | RF bandwidth | Here |
|---|---|---|---|---|---|
| 700D | OFDM, 17 carriers, 160 ms frames | Codec 2 700C | LDPC (224,112) | ~1.1 kHz | yes (default) |
| 700E | OFDM, 21 carriers, 80 ms frames, for fast fading | Codec 2 700C | LDPC (112,56) | ~1.5 kHz | yes |
| 1600 | FDMDV, 16 + 1 DQPSK carriers, 20 ms frames | Codec 2 1300 | Golay on part of the bits | ~1.25 kHz | yes |
| 2020 / 2020B | OFDM + LPCNet | LPCNet (neural vocoder, 16 kS/s) | LDPC | ~1.6 kHz | **no** |
| RADE V2 | OFDM (14 carriers) + neural encoder / decoder | the mini-FARGAN of ezDV PR #62 (RX; 16 kS/s speech both ways) | none (the autoencoder) | ~0.9 kHz | **yes** (20261225, emulator; module RADE, docs/FREEDV_RADE.md sections 11-13: ~57 % CPU RX, ~35 % TX by the estimate; the radio's `fdv bench rade` decides) |
| RADE V1 | OFDM (30 carriers) + neural encoder / decoder + FARGAN | FARGAN (Opus 1.6.1) | none | ~1.5 kHz | **no**: its acquisition search alone is ~664 % of the CPU (docs/FREEDV_RADE.md) |

2020 is not possible on this CPU: LPCNet's synthesis takes about 3 GFLOPS (Valin and Skoglund, ICASSP 2019, the figure for the
16 kHz model FreeDV 2020 uses), while the A9's NEON peaks at 4 single-precision FLOPs a cycle, 1.5 GFLOPS at 384 MHz; and codec2 1.1+
no longer carries LPCNet (an external library). Not measured on the target, therefore: the gap is a factor of two before any
other code runs. 700C, 800XA, 2400A/B and the data modes are not taken (no operator asked; upstream's switches compile them out).

## RX input path

FreeDV demodulates from the IQ stream, not from the speaker audio, so the radio's SSB filter, AGC, NB and NR do not touch it:

    IF-DSP stream mode 2 (12 kS/s complex, IQ centre = the dial; rtcore/iq.c fills the IQ ring at O705_IQ_AREA, 50 ms a set)
      -> digi_dfr_feed      the word deframer of main/digi (losses, restarts)
      -> digi_fe_run32      DIGI_IN_IQ32_12K, centre 0 = USB: 8 kS/s real audio of the USB pass band, flat 300 .. 3700 Hz,
                            automatic gain (RMS 1024 .. 2048 LSB) - the DIGI decoders' front end, unchanged
      -> fdv_eng_rx         freedv_rx once per nin samples (upstream's call sequence)
      -> speech 8 kS/s      -> apath_rx_play (rtcore/apath.h); the receiver's own audio muted (apath_rx_mute) while FreeDV runs

FreeDV and the DIGI decoders (and the long-wave time decoders) exclude each other: one IQ ring consumer, one arena (the FreeDV
heap is the start of the decoder arena, 1 MiB of it). Starting one stops the other.

## CPU and memory (the target)

Measured on the emulated Cortex-A9 (Unicorn, svc705-tools:1) with the firmware's build flags, the project's convention of 2 cycles an
instruction at 384 MHz = 192 MIPS (main/digi/INTEGRATION.md 4); an estimate, not a measurement on the radio. Per freedv_rx /
freedv_tx call, 10 s of signal (`main/codec2/tools/ref.sh`, `build/c2ref/arm_perf.txt`):

| Case | frame | CPU per frame avg / max | share of real time |
|---|---|---|---|
| 700D RX, clean | 160 ms | 14.8 / 21.4 ms | 9.3 % |
| 700D RX, hard (-0.9 dB SNR) | 160 ms | 25.2 / 49.6 ms | 15.8 % |
| 700D RX, no signal (acquisition) | 160 ms | 21.4 / 21.4 ms | 13.3 % |
| 700D TX | 160 ms | 43.7 / 44.0 ms (split in 4 encodes + 1 modulation) | 27.1 % |
| 700E RX, clean | 80 ms | 8.4 / 11.4 ms | 10.6 % |
| 700E RX, hard (+0.9 dB SNR) | 80 ms | 22.6 / 27.9 ms | 28.3 % |
| 700E RX, no signal | 80 ms | 11.4 / 11.4 ms | 14.2 % |
| 700E TX | 80 ms | 21.7 / 22.0 ms | 27.1 % |
| 1600 RX, clean | 20 ms | 4.1 / 6.2 ms | 20.4 % |
| 1600 RX, no signal | 20 ms | 2.9 / 6.2 ms | 14.7 % |
| 1600 TX | 40 ms | 9.3 / 9.5 ms | 23.3 % |

In the firmware (fw-fdv, the image at 2 cycles an instruction, the glue's own microsecond clock; one call = one 50 ms IQ set):
700D RX 15.4 ms average, 20.9 ms longest call; 700E 9.3 / 11.5 ms; 1600 9.2 / 13.6 ms (2.5 frames a call). TX: see fw-fdv's tx
results (`fdv` status `tx us`).

The main loop is not blocked longer than one call: the glue takes at most 2 IQ sets and encodes at most 2 codec frames a pass, and
`fdv_eng_tx` splits upstream's `freedv_tx()` at its codec frames (bit-identical, ref.sh): 700D's 44 ms of one freedv_tx call become
4 encodes of ~7 ms and one modulation of ~15 ms. The longest single call is the 700D LDPC decoder failing on a hard frame (100
iterations): 50 ms.

What made it fit: GCC 12 for ARMv7 lowers codec2's GCC-vector-extension dot product to scalar VFP (NEON is not IEEE for
denormals); that function was 97 % of 700D's acquisition, 108 ms a frame - 67 % of the CPU with no signal at all. A NEON version of
the same arithmetic (`main/codec2/PROVENANCE.md` change 1) brought it to 21 ms with the same results bit for bit.

Memory: the codec2 heap peaks at 254 KB (700D RX + TX), 218 KB (700E), 220 KB (1600), inside a 1 MiB heap at the start of the decoder
arena (cached); stack 18 KB (700D / 700E RX), 21 KB (1600 RX), 18 KB (TX) on the 44 KiB SVC stack; image: codec2 + the maths 134 KB
of code + 85 KB of data (codec2's codebooks are not `const` outside `__EMBEDDED__`), the glue and the screen ~9 KB; BSS: the PCM-path
stub's three 8192-sample rings (48 KB, gone with the real paths). Firmware 20261218v36: IMAGE 80 %, BSS 80 % of their regions.

## Reference comparison

`main/codec2/tools/ref.sh` (Docker only: `o705-c2ref:1` = gcc 13 + cmake, Dockerfile `tools/codec2ref/`, and `svc705-tools:1`):

1. builds upstream codec2 1.3.0 from the pinned tarball (sha256 checked) as upstream builds it (cmake Release): freedv_tx,
   freedv_rx, ch;
2. makes 29 cases with upstream's tools and speech file (`raw/ve9qrp_10s.raw`): per mode TX speech / test frames / clipper; RX clean,
   through `ch` at a hard SNR (700D -0.9 dB, 700E +0.9 dB, 1600 -0.4 dB SNR3k: near each mode's limit), 6 dB better, 6 dB better +
   20 Hz offset, noise only; speech and test frames;
3. runs them on three variants of our port: `sys` (host, glibc's libm), `tlm` (host, the target's maths library), `arm` (the target
   build under Unicorn, FPSCR FZ + DN as the firmware runs);
4. compares with upstream: the modem samples, the speech samples, every freedv_rx call's sync / nin / SNR / bit errors / clock /
   foff line, the BER / coded BER / PER summary and the received text.

Result 2026-12-18: **all 29 cases identical to upstream on all three variants**, including the target: the same modem samples bit
for bit (TX), the same speech samples, sync, SNR, BER and text (RX) at clean and at hard SNR. Upstream at the hard points: 700D raw
BER 5.95 %, coded 0.43 %; 700E raw 12.3 %, coded 5.65 %; 1600 11.9 %.

Getting the target bit-identical took the maths library of the host: codec2 calls sinf / cosf (which the host's GCC merges into
glibc's sincosf), exp10f (codec2 uses it when built with `_GNU_SOURCE`, as upstream's cmake does), log10f, atan2f, acosf. musl's
versions of those differ from glibc's in the last bit now and then, and that showed (1600's modulator, 700D / 700E speech); the port
takes glibc 2.36's own (`main/codec2/port/glibc/`) and musl's where the two share the code (`main/codec2/port/libm/`).

In the firmware (`emu/fw/test_fw_fdv.py`, fixtures from upstream's tools by `emu/fw/fdvgen.sh`), through the IQ ring, the deframer
and the DIGI front end: test frames 0 bit errors in all three modes (700D 3744 bits, as upstream; 700E 4216; 1600 4224, as upstream);
700D and 700E speech handed to the PCM path = upstream's decode of the same signal sample for sample (20480 / 22400 samples
compared); 1600 the same speech (energy envelope r >= 0.95) but not the same samples (its decoder runs on every unsquelched frame,
so its phase memory starts differently); the text "cq cq cq ..." received. TX: the modem samples handed to apath_tx_write ==
upstream freedv_tx's output for the same speech, bit for bit, keyed by the application's TX key through the RT-core's gates;
with TX not enabled nothing is handed over.

## PCM paths (phase 2)

`main/firmware/rtcore/apath.h` is all FreeDV needs from the PCM-path work; `rtcore/apath_stub.c` implements it until then (rings in
BSS the emulator suite reads and fills):

- `apath_rx_play(s, n, 8000)` - speech to the speaker / phones (int16, 8 kS/s; the path resamples if it runs at another rate),
  returns what it took; the AF gain and MUTE of the radio apply.
- `apath_rx_mute(on)` - the receiver's own (SSB demodulator) audio off at the speaker while FreeDV plays, back on after.
- `apath_tx_write(s, n, 8000)`, `apath_tx_space(8000)` - modem samples into the USB modulator in place of the microphone,
  real time, backpressure (the stub models a 256 ms buffer drained at 8 kS/s). Only while the RT-core reports TX ON; the path keys
  nothing. Level: int16 full scale = the modulator's full drive; upstream's modem output peaks at -6 dBFS (700D / 700E with the
  clipper: RMS -12.7 dBFS; 1600: peak -7, RMS -19 dBFS), so the path needs about 6 dB of gain (or a scale) to reach full power.
- `apath_mic_read(s, max, 8000)` - **also needed and not in the original list:** the microphone's (and the BT headset's) speech
  to the CPU at 8 kS/s while TX is ON. Without it FreeDV has nothing to encode on the radio.

What phase 2 must add when the real paths arrive: link them instead of the stub (Makefile `RT += rtcore/apath_stub.c`), then on the
emulator the same fw-fdv cases against the IF-DSP model; on the radio (owner present, into the Siglent through the pad): receive a
FreeDV station / the radio's own signal from a second radio, transmit into the analyser and decode it with freedv-gui.

## Limits

- No audio yet (the PCM paths): the screen shows sync, SNR, BER and text; the speech goes to the stub.
- 2020 / 2020B: not possible (CPU, above).
- The DIGI front end's automatic gain: half a second of digital silence before a signal (only in a test - a receiver always has
  noise) winds the gain up, the signal's first 8 ms clip and the first synced frame has bit errors.
- No reliable text (upstream's `reliable_text`, freedv-gui's callsign protocol): the plain varicode text channel only.
- FreeDV runs while the FDV screen (or an overlay above it) is shown; the home screens stop it.
- Not tested on the radio (owner asleep, TX ban, 2026-12-18).

## Licence

codec2 is LGPL-2.1 (`main/codec2/COPYING`); the glibc maths files LGPL-2.1-or-later (`main/codec2/port/glibc/COPYING.LIB`); the musl
maths files MIT (`main/codec2/port/libm/COPYRIGHT.musl`). All may be combined into the GPL-3.0-or-later firmware image; the
sources are in this repository. NOTICE lists them.
