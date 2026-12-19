# Continuous receive decoders (main/firmware/dg/dg_dec.c, dg/dec_*.c)

These decoders run beside the WSJT-family period decoders of main/digi (one at a time, same IQ ring and arena). They work on
the receiver's 8 kS/s USB audio from the digi front end, or on the 12 kS/s complex baseband itself (FM channels). Every
decoder is plain C99 with `dg/dg_dec.h` only, so the host tests build the same files.

| mode (dg.h) | sub | input | radio mode set by DIGI | lines |
|---|---|---|---|---|
| DG_OLIVIA | 0..4 = 8/250, 16/500, 32/1000, 8/500, 16/1000 | audio, centre 1500 Hz +- 200 Hz searched | USB-D | text |
| DG_CONTESTIA | same | audio | USB-D | text |
| DG_MFSK | 0 = MFSK16, 1 = MFSK32 | audio, centre 1500 Hz +- 200 Hz | USB-D | text |
| DG_DSC | 0 = MF/HF (100 Bd, 1615/1785 Hz), 1 = VHF ch 70 (1200 Bd AFSK on FM) | 0 audio, 1 IQ | 0 USB-D, 1 FM | call: format, address, category, MMSI, content, ECC |
| DG_POCSAG | 0 = 512 + 1200 + 2400 Bd at once, 1..3 one rate | IQ (FM discriminator) | FM | address, function, numeric / alpha text |
| DG_AX25 | 0 | IQ (FM discriminator), AFSK 1200 | FM; BAND: 144.800 / 145.825 MHz | "SRC>DST,PATH: df+1234" (df = measured carrier offset = Doppler, not tracked) + the information field |

UI: the DIGI decoder picker (ui/DGMODE.LAY) is paged, 10 tiles a page, MORE = the next page. The header label tapped = the
next submode, held = the previous (as Q65). DSC: BAND = the next calling frequency (2187.5, 4207.5, 6312, 8414.5, 12577,
16804.5 kHz with the USB dial 1.7 kHz below; VHF: 156.525 MHz FM), `dg_dec_dial()`.

The spot reporter (rtcore/spot.c) reports none of these modes: its `mode_name()` names only FT8 / FT4 / WSPR / JT4 / PI4 / Q65
(checked by emu/fw/test_fw_dec.py `nospot`).

## Tests

- Host: `docker run --rm -v $PWD:/work -w /work gcc:13 sh main/firmware/dg/test/run.sh` (suite `fw-dechost` of
  scripts/test_all.sh): generators of known content (main/firmware/dg/test/gen.c), clean, hard SNR, frequency offsets,
  noise only (no lines). `run.sh wav <dir>` writes the signals as WAV for the reference decoders.
- Emulator: `scripts/dk.sh t-fw-dec python3 -u emu/fw/test_fw_dec.py` (suite `fw-dec`): fixtures emu/fw/fixtures/dec/
  (made by `run.sh fix`) through the IQ ring into the firmware at the radio's CPU speed; text, faults, CPU, longest call.
- Reference cross-check (tools/dec2ref, image o705-dec2ref:1: fldigi 4.1.23, multimon-ng 1.2.0, direwolf 1.6, minimodem):
  `tools/dec2ref/xcheck_text.sh` - our generators decoded by fldigi and fldigi's transmissions decoded by ours.

| decoder | sensitivity measured (host, cer <= 3 %, 2500 Hz noise bandwidth) | reference cross-check | CPU on the radio (emulator, CYC_PER_INSN 2) |
|---|---|---|---|
| Olivia 8/250 | -9 dB clean decode (test), 32/1000 -12 dB | fldigi decodes our 8/250, 32/1000 (also at -9 dB); ours decodes fldigi's 8/250, 16/1000 | 12.4 % |
| Contestia 16/500 | 8/250 at -7 dB | fldigi decodes our 16/500; ours decodes fldigi's 8/250, 32/1000 | 16.6 % |
| MFSK16 / MFSK32 | -10 dB / -8 dB (first characters lost while acquiring) | fldigi decodes ours; ours decodes fldigi's MFSK16 / MFSK32 | 13.1 % |
| DSC MF/HF | -3 dB in 2500 Hz | none available (no open DSC decoder packaged); generator from ITU-R M.493-11 | 1.9 % |
| DSC VHF | CNR 6 dB in 12 kHz | as above | 4.2 % |
| POCSAG | CNR 10 dB (512), 12 dB (1200), 14 dB (2400) in 12 kHz | multimon-ng decodes our 512 / 1200 / 2400 transmissions identically | 2.9 % (all three rates) |
| AX.25 1200 | CNR 12 dB in 12 kHz, Doppler -900 / +1500 Hz measured within 10 Hz | direwolf atest decodes our frames; ours decodes direwolf gen_packets frames (FM-modulated in the host test) | 4.2 % |

CPU is the decoder's own time per second of signal (`digi stat` prints it: `decoder cpu`). The work is done when the audio /
IQ is fed (dg_poll's pump, at most 4 sets = 200 ms of signal a pass): the longest call seen was 23 ms (Olivia 8/250), well
inside the 80 ms watchdog margin. Olivia / MFSK use a plain radix-2 FFT on a real signal stored as complex: moving to the
library's NEON FFT (digi_fft) would roughly halve them.

## Not done / limits

- AIS (161.975 / 162.025 MHz, 9600 Bd GMSK) and AX.25 9600 (G3RUH): the API's IQ stream is mode 2 of the IF-DSP, 12 kS/s
  complex, flat +-4.5 kHz, -3 dB at +-5.6 kHz (dsp/CONTRACT.md 6.3.2; rtcore/iq.c; o705api.h O705_IQ_RATE 12000). That is
  1.25 samples a bit at 9600 Bd and less than half the channel: not decodable. What is needed: the IF-DSP's mode 1 (raw
  48 kS/s, +-24 kHz, CONTRACT 6.3.1 - the same 96 000 words/s as mode 2, so the SSIF3 DMA and the 16-set ring carry it
  unchanged) opened through the API (O705_IQ_FMT_MODE1 in o705api.h + rtcore/iq.c, which only accepts mode 2 today; mode 1
  cannot tell gaps longer than 5.3 ms), the deframer's mode-1 path in dg.c (it feeds only mode 2), and a GMSK / G3RUH
  demodulator at 48 kS/s (5 samples a bit). One AIS channel at a time (the two are 50 kHz apart). Whether the FPGA's own
  decimation passes +-12.5 kHz flat on VHF is to be measured on the radio. Alternatively a new IF-DSP mode at 24 kS/s
  (+-10 kHz) in dsp/src/iqout.inc.
- FM channels: the IQ is assumed centred on the dial in FM as in USB (CONTRACT: mode 2 is taken before the receiver's NCO) -
  to be confirmed on the radio with a carrier.
- Not done in this round (in the order of the plan): FUNcube-1 / AO-73 BPSK 1200 with the AO-40 FEC (frame decode);
  PACTOR-I listen (FEC / ARQ, 100 / 200 Bd, Huffman) - PACTOR-II / III / IV are proprietary (SCS) and will not be attempted;
  STANAG 4285 / MIL-STD-188-110 serial tone (mode / interleaver / rate identification, bits; payloads are usually encrypted)
  and Link 11 (CLEW / SLEW, 16-tone: frame structure and tone status only); JT65 / JT9 / FST4(W) / MSK144 through main/digi
  (the library implements FT8 / FT4 / WSPR / JT4 / PI4 / Q65 only: each needs a new mode in main/digi, not cheap).
- WSJT-X 3.2 JTTY: the v3.2.0-rc1 source exists (github WSJTX/wsjtx tag v3.2.0-rc1: Modulator/JttyTxStream.cpp, ...), but
  this session could not download it (the shell fetch of the tag was refused by the session's permission rules; SourceForge
  has no 3.2 files). Not ported.
