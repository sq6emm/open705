# WFM broadcast reception and RDS (fw 20261218v33, FPGA OWN19T)

## 1. What WFM did before this release

- Receiver mode table (`main/firmware/rtcore/rx.c` MD[]): WFM = IF-DSP code 0x0F, class 5, no filter choice.
- The FM demodulation is in **our FPGA**, not in the IF-DSP (`fpga/rtl/wfm_rx.v`): WFM DDC (CIC5 /42 + FIR 128 /4 = 384 kS/s
  complex, 120 kHz pass band), CORDIC discriminator (+-75 kHz = +-0.5 FS), FIR 256 /8 with a 15 kHz low pass to 48 kS/s, on
  DFR_WFM L (SPORT4 B) with a level byte; the smoothed magnitude goes to the IF-DSP as the status nibbles on DFR_RXIF (the WFM
  S-meter).
- Our IF-DSP program (`dsp/src/wfm.inc`) takes DFR_WFM slot 0 through ICOM's three filter sections (the de-emphasis, 4 + 2 + 1
  biquads) x 2 into the speaker mixer; the IF chain is not used in WFM. Checked by `dsp/tools/wfmcheck.py` (check.sh 8c).
- Mono only. The **MPX (19 kHz pilot, L-R at 38 kHz, RDS at 57 kHz) reached no processor**: the FPGA's audio filter stops at 15 kHz
  and every link to the IF-DSP runs at 48 kHz frames.

## 2. The path chosen for RDS

Constraints: the FPGA -> IF-DSP links carry 2 x 32 bit per 48 kHz frame each (no fast link); the IF-DSP -> CPU IQ stream carries
12 kS/s complex (mode 2) to the CPU; in WFM the receiver IQ on DFR_RXIF is unused (the audio comes on DFR_WFM).

**The FPGA moves the RDS subcarrier to 0 Hz and sends it instead of the receiver IQ** (OWN19T, `fpga/rtl/wfm_rx.v`,
`ic705_core.v`):

    MPX (discriminator, 384 kS/s, 18 bit) x exp(-j 2 pi 19 n / 128)      (57 / 384 = 19 / 128: one 128-entry cosine table)
      -> FIR 256 taps /8 (2.5 kHz pass, 8 kHz stop, 66.8 dB) x 2^8        (coef_rd.hex)
      -> 48 kS/s complex 24 bit on DFR_RXIF (L = Q, R = I, the status nibbles stay) while opcode 22 byte 2 = 0x0F

Level: an RDS injection of 3 kHz deviation gives -28 dBFS (7.5 kHz, the largest the standard allows: -20 dBFS).

**The IF-DSP is unchanged** (image 25U). Its IQ stream mode 2 (81-tap FIR, 12 kS/s, `dsp/src/iqout.inc`) carries the RDS
baseband to the CPU like any receiver IQ. The narrow scope spans show the RDS spectrum in WFM.

**The CPU decodes RDS** (`main/digi/src/modes/digi_rds.c`, design in its head): low pass 2.6 kHz, bi-phase matched filter, symbol
timing from the energy over 16 phases of the 1187.5 bit/s clock, differential detection (no carrier recovery), block sync on
the (26, 16) code with offsets A / B / C / C' / D, groups: PI, PTY, TP, TA, MS, PS (0A / 0B), RadioText (2A / 2B), clock time
(4A). Only blocks without an error are used (no correction, so no wrong characters). Glue: `main/firmware/dg/dg_rds.c` (the IQ
ring consumer in WFM; it pauses while the DIGI decoders or a long-wave time sync use the ring), started by
`app/radio.c rad_ui_poll` whenever the mode is WFM and the receiver runs. A new dial forgets the station.

**Display**: home screen B, the two rows right of the S-meter (`main/firmware/ui/MAIN.LAY`: binds `rds:0` / `rds:1` on the
rows that show SPLIT / RIT / XFC and the messages): row 1 "PS  PTY  PI  hh:mm" (local time of the last 4A group), row 2 the
RadioText. Their own content (SPLIT ..., messages) has priority. Console: `rds` (status, all fields, the two home rows).

Stereo: not done. L-R would need a second baseband (38 kHz, locked to the pilot) and the audio path to the codec is one channel
today (DAX_DET1 L, R = 0 in our IF-DSP program and in ICOM's, `fpga/SPEC.md` 4.2a) [V repo; the phones wiring of IC251 was not
looked up in the service manual]. The FPGA has 1 474 LE left after OWN19T.

## 3. Evidence (simulation / emulation only; nothing ran on the radio)

| Level | Test | Result 2026-12-18 |
|---|---|---|
| FPGA chain, bit-exact | `fpga/sim/test_chains.py` wfm_rds: RTL = `ic705model.wfm_rds` for 639 outputs; a 58 kHz test subcarrier at +1 kHz, -28.29 dBFS (want -28.0), mono / pilot / images 71.2 dB below | PASS (19/19 in the file) |
| FPGA top | `fpga/sim/test_rds.py` (tb_top): with 22 0F 0F 13 DFR_RXIF = the RDS baseband, status nibbles kept, DFR_WFM L audio unchanged; without it the receiver IQ | PASS 6/6; `run_all.sh` all files 0 failed |
| Quartus | OWN19T (IC705_TX): 391 842 B, CRC-32 de6d816b, 23 150 LE (94 %), 84 multipliers, 265 504 bits, setup slack +2.0 ns, pin check PASS | built |
| Decoder (host) | `main/digi/test/test_rds.c`: check-word KAT against gr-rds's syndrome table; clean / Eb/N0 12 dB + 0.4 Hz + 120 ppm + mirrored spectrum / 4 kHz interferer +6 dB / 2B text / noise only (no characters) / a gap / a new PI | 36/36; sweep: PS and RT complete from Eb/N0 7 dB (3 cycles, 4.2 s) |
| IF-DSP | `dsp/tools/rdscheck.py` (check.sh 8d): own Python encoder -> DFR_RXIF -> our IF-DSP in WFM + IQ mode 2 -> deframer -> the firmware's decoder: PI 3201, PTY 10, PS, RT, CT, 150 good / 0 bad blocks. Budget WFM 859 instructions per frame (16.8 %), WFM + IQ stream 1055 (20.6 %), limit 1280 | PASS |
| Firmware | `emu/fw/test_fw_rds.py` (suite fw-rds): `freq 98500000 wfm` -> stream opened, PI / PTY / PS / RT / CT, home rows "OPEN705  Pop Music  PI 3201  22:45" / RadioText; DIGI decoder takes the ring and gives it back; retune forgets; USB / FM: off, rows = vfo.ind / msg | PASS 2/2 |

## 4. Open / risks

- **OWN19T has not run on a radio.** It is OWN18T plus the RDS path (same sources otherwise, same VERSION scheme); the first upload
  should check HF and 2 m receive, WFM audio and, with the owner, the transmitter into the dummy load as after every FPGA change.
- **IF position**: with the 1 MHz LO steps a broadcast station at x.90 .. x.99 MHz sits at an IF of 38.36 .. 38.45 MHz, so the
  lower part of its +-100 kHz spectrum is on the 38.35 MHz high-pass edge (SM p.76): distortion of the MPX, RDS errors. Fix in
  the sub-CPU (LO in 0.5 MHz steps, `docs/VHF_SINAD.md` "IF centring"), not done here.
- The WFM DDC's pass band (120 kHz) and the discriminator scale are our design, not measured against a real broadcast signal.
- No error correction of RDS blocks (deliberate); no AF list, EON, TMC, RT+ or PTYN.
