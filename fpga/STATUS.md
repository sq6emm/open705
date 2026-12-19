# open705 FPGA design: status (2026-12-07)

Own design for IC521 of the IC-705 (Cyclone 10 LP 10CL025ZU256I8G). Brought in from
a local FPGA work tree on 2026-12-07. **Simulated and fitted only: nothing of it
has ever been loaded into a radio** (neither RAM configuration nor flash). Interface contract:
`SPEC.md`.

Updated 2026-12-07 (second pass) after the schematic audit `SCHEMATIC_AUDIT.md`: every audit
statement that led to a change was re-checked on a crop of the service manual first; the crops are
cited in the changed files as `pNN x y w h` (PDF page, region in points, `tools/smview.sh crop`).
Tags: [C] seen on a crop (or, for firmware facts, in the firmware documents), [L] read from the
board layout p.61, [G] guess, [D] read in a manufacturer's document saved in `docs/datasheets/`,
[R] data-sheet fact recalled from memory and still not checked (the document is missing).

Updated 2026-12-07 (third pass) after the data-sheet check `DATASHEET_CHECK.md`: the 19 [R]
facts were looked up (12 confirmed, 6 partly, 1 still unverified); the discovery bitstream is
revision 3 (AMS a plain input); the full design no longer drives 3.072 MHz on the DC-DC sync
nets (`rtl/dcsync.v`, static low after reset); the M3 procedure has the configuration timing and
two more abort conditions.

## 2026-12-08: first loads on the radio, and the fix they called for

**Radio results** (owner, `out/radio2/fpga_disc.txt`, `fpga_own.txt`):

- M3 discovery (ic705_disc.rbf, c60f3269): link ok, abort criteria PASS, 7 of 27 hidden balls
  toggle. Interpretation in **M2_DISCOVERY 11**: T9 = the 64.5 MHz clock, T8 = the same clock (DCO);
  R3 / R6 / T6 / R7 / T7 are ADC data lines carrying noise (the 58.43 / 34.37 / 31.32 MHz are edge
  counts of data, not clocks of other parts); **the ADC bit order is reversed** against our guess
  (R3 = D15_D14 .. T7 = D1_D0); the -0.07 % on 64.466 MHz is the probe's 1 ms gate resolution, not a
  time-base error; internal oscillator 61.83 MHz. Hardware facts recorded in SCHEMATIC_AUDIT 8 and
  SPEC 1. DISC.BIN decoded later (M2_DISCOVERY 11.3a): the ADC sits just above mid-scale; J2 / J1 /
  P2 and all 12 DAC balls read high with no pull (something holds them), P1 / N1 low; the pair
  sampler was not run (DDR phase still open).
- Full design (d76c4648) configured, but `run ifdsp` with ICOM's IF-DSP 3.06: "IF-DSP started (HSK1
  high) but identity word 1 of 6: HSK0 stays high"; ICOM's bitstream: 6 / 6.

**Cause (found, reproduced, fixed):** the CPU's RSPI3 sends each command word as four 8-bit frames
with DSPCS negated between the bytes (SPCMD0 0xE70C, SSLKP = 0). `cmd_snoop.v` cleared its bit
counter whenever DSPCS was high, so on the radio it never decoded a single word: the routing mode
stayed 0, the boot stream never reached the SHARC, HSK0 / HSK1 stayed at their pull-ups (HSK1
"high" after boot select 2, HSK0 "stays high"), and the reads returned the DSPX pull-up. Every
earlier bench drove DSPCS low for all 32 bits. (Predicted log lines of that run, for the owner to
check on the SD log: `sharc: 40000 bytes clocked ... stream complete, HSK1 stayed high`, `ifdsp:
reply word ffffffff`.)

- RED: new `sim/tb_link.sv` + `sim/test_link.py`: the RZ/A1 RSPI3 timing, IC553, a behavioural
  SHARC (boot slave, HSK lines with pull-ups, SPIB byte-wise, command work once per 4 FPGA frames,
  identity built from the flash tags read through route 2) and the diag's t_ifdsp sequence. With
  the old RTL it printed the radio's line word for word: `FAIL IF-DSP started (HSK1 high) but
  identity word 1 of 6: HSK0 stays high`, `rt_mode after 02000090: 0, after 020000a0: 0`; the same
  sequence with one 32-bit CS frame per word passed.
- GREEN: `cmd_snoop.v` counts bits across the byte frames and commits a word only if exactly 32
  bits came between two idle gaps (DSPCS high >= 2.48 us, `P_SNOOP_IDLE`) with every frame ending on
  a byte boundary; anything else is dropped (a word split by a CPU stall can no longer load
  `rt_mode` or the DC-DC word `dc_cfg`). `test_link.py` 30 / 30: byte frames at 5 us and 20 us,
  after a stray partial byte, a stray whole byte, an `A7 55 | 40 15` word split by a 4 us stall
  (dropped: dc_cfg stays 0, DCCLK static low), and one 32-bit frame per word.
- **Transmit ban made structural**: once words decode, word 00 bit 23 would have driven the DAC
  with the DUC output and AMS (RED in test_link: 4000 / 4000 cycles). `ic705_core` has a parameter
  `TX_EN`, default 0 = DAC constant 0x800, AMS low; only `tb_top` sets 1 for the DUC tests. The
  check requires TX and AM to be decoded (positive control) and DAC / AMS unmoved.
- `.qsf`: ADC_D order reversed (T7 = ADC_D[0] .. R3 = ADC_D[7]), inputs only.
- Review (ECC code-reviewer): no CRITICAL / HIGH; both MEDIUM findings applied (commit only
  32-bit words between idle gaps; non-vacuous transmit-ban check), LOW applied (more resync cases).

**Simulation** (`sim/run_all.sh`, image q705fpga-dev:1): tables / gen_m2 PASS, units 11, DDC 14,
chains 15, DUC 7, top 23, **link 30 (new)**, dcsync 10, disc 100: all pass. Bench changes that came
with the commit-after-idle snooper: `tb_top` / `tb_dcsync` leave >= 2.6 us of DSPCS idle after a
word (they had 0.5 us; the CPU leaves >= 5 us); `test_top`'s trigger-spacing tolerance is one frame
(2 pairs) instead of 1 pair (853.33 scope samples per period, so the burst trigger moves by a frame;
the old timing only hid it).

**Second pass the same day: no net driven by two parts** (3252d414 was withdrawn before loading).

- **RBT_*_IF in route 1.** ICOM's program drives RBT_DO_IF / CK_IF / CS_IF as SPI master early in
  its init (12cde1, before HSK1 low), while the CPU keeps clocking in route 1 until it sees HSK1 low
  (stock: ~20 ms). What ICOM's FPGA does then is in no document or trace; HSK1 does not reach the
  FPGA and RBT_CS rises only after HSK1 low, so neither can be the release. `boot_ctrl.v` now
  follows the ADI loader stream (kernel 384 words, TAG / COUNT / ADDRESS blocks, FINAL_INIT last)
  and lets go at the first RBT_CK low after the last FINAL_INIT word, before the kernel jumps to the
  program. It lets go at once on anything it cannot follow (unknown tag, COUNT >= 2^18, 64 Ki words,
  RBT_CS released) and drives only after RBT_CS has gone low in route 1.
  RED: 21 113 clk of overlap with the SHARC's master pins (~330 us in the bench).
  GREEN: 0 in every scenario, the stream intact at 16 MHz and 1 MHz, the unknown-tag
  fail-safe, and route 1 without a stream driving nothing (a mutant without the RBT_CS guard gives
  6 853 clk and is caught).
- **Snooper commit rule refined.** The commit-after-idle delayed the routing word by 2.48 us,
  enough for ICOM's first flash READ to start before route 2 (the bench caught it: `READ cmd 0c
  addr 100000`). Stock opcodes act again at their 32nd bit (word started after an idle gap,
  byte-aligned frames). Only our own A7 word needs exactly 32 bits between two idle gaps.
- **Other shared nets checked.**
  - RBT_DI_DV goes to C5517 P6 (SPI_RX, muxed with UHPI_HD[0] I/O [D]) and is now driven only in
    route 3.
  - RBT_DI_IF: the SHARC never drives it (slave boot DMISO [D HWR table 24-9], MISO input as
    master).
  - Flash side in routes 2 / 3: the CPU's P4_0..3 are port inputs by then [C DSP_FPGA_BOOT 3.2 / 3.4
    step 8].
  - PSVS, HSK0, SCS_ADC, DSPCS / CK / R, DFX_TXIF, RBT_*_DV inputs: input only.
  - DCCLK x 4: static low into SYNC inputs. AMS / NASBS: low (stuck at GND in the fit).
  - **Bank 2 (J2 J1 P2) and the 12 DAC balls are now plain INPUTS in the top.** DISC.BIN shows
    J2 / J1 high and all DAC balls high with no pull on either side (M2_DISCOVERY 11.3a), so
    something holds them. The old design drove J2 low as "SCLK". Receive needs neither: the AD9266
    stays in pin mode.
- `test_link.py` 50 / 50; full suite green (units 11, DDC 14, chains 15, DUC 7, top 23, link 50,
  dcsync 10, disc 100).

**Build** (Quartus Lite 25.1std, `quartus/build.sh`, Docker, no network): 0 errors.

- **.rbf 322 315 bytes, CRC-32 da4ccd7c** (`out/fpga/qbuild/quartus/output_files/ic705_fpga.rbf`).
- Resources: 14 710 LE (60 %), 11 931 registers, 52 / 132 multipliers (no DUC), 214 816 memory
  bits, 1 PLL (MCLK 12.288 MHz).
- Configuration: passive serial, DCLK / DATA0 as input tri-stated.
- Fit report directions: DAC_D[*], ADC_CSB / SCLK / SDIO "input"; RBT_DI_DV a tri-state;
  RBT_*_IF bidirectional.
- Pin check PASS 66, self-test 19 / 19.
- Timing met at every corner:
  - setup clk64 +1.697 ns (slow 100 C), adc_dco +5.498 ns;
  - hold clk64 +0.246 ns (fast -40 C), adc_dco +0.272 ns;
  - Fmax clk64 72.45 MHz at slow 100 C (need 64.512).
- DCCLK1_P/N, DCCLK2_P/N static low after reset.

## Third pass (2026-12-08, after the radio run of da4ccd7c)

**Radio** (`out/radio2/fpga_own2.txt`, `log_fpga_own2.txt` 347-366): configures, but in `run
ifdsp` the SHARC never sees the boot stream. The log shows `40000 bytes clocked ..., 0 HSK0
pauses, stream complete, HSK1 stayed high`, then `reply word ffffffff`, then "HSK0 stays high".
ICOM's FPGA gives 25 pauses and HSK1 low at 0x2d240. (ICOM's own .rbf loaded from RAM passes:
`fpga_ram2.txt`. So the RAM path is fine.)

**Checked and ruled out in simulation.**
- The command decoder and the stream follower on ICOM's real region 1 (705E 1.40
  `dsp.image.bin`, 36 087 words, 231 blocks, every header plain). `out/fpga/r1_headers.py` replays
  the follower's rules in Python; the RTL bench boots the whole stream and releases after exactly
  the last FINAL_INIT word.
- The 100 ms the diag waits after CONF_DONE (our POR is 1 ms). The PLL input: the PLL is fed from
  T9, with no fitter error.

**The cause found** (a hypothesis until the read-out confirms it on the radio).
- ADSP-214xx HWR 24-14 [D]: "for SPI slave boot SPI_DS_I should only be asserted after RESETOUT
  has deasserted". RESETOUT is 333 us after DRESD [D DS tCORERST].
- da4ccd7c passed RBT_CS straight to RBT_CS_IF. The CPU holds RBT_CS low from its READ command
  on, i.e. before it releases DRESD.
- With that rule enforced, the bench reproduces the radio log line for line.

**Fix.** RBT_CS_IF is held high through the command and the reset wait. It is asserted only after
RBT_CK has been quiet 420 us after the command: between RESETOUT (333 us) and the CPU's first data
clock (500 us after DRESD, stock / diag / RAM boot). Option word `A8 00 00 01` restores the
pass-through, for an experiment only.

**Debug read-out.** A9 frames, the DISC framing on DSPCK / DSPCS / DSPR with the answer on FRM:
16 words covering the decoder, the route, the follower state with the release reason, the CPU's
command as seen on RBT_DO, the first stream word, CS / CK edge counts, MCLK edges, PLL lock and
live pin levels. Register map in SPEC 4.5. The diag reads it in `t_ifdsp` before `dsp_end()`.

**Tests.** `test_link.py` 61 / 61. All scenarios now run with the HWR rule enforced.
- ICOM's real stream:
  - pass-through reproduces the radio failure;
  - the default gives t_ifdsp PASS with identity "3.06";
  - the stream arrives whole with no overlap;
  - the read-out shows 03040008 / 000000A5 / released at FINAL_INIT.
- Full suite green: units 11, DDC 14, chains 15, DUC 7, top 23 (tb_top now waits the 500 us
  reset), link 61, dcsync 10, disc 100.

**Build.** **.rbf 326 946 bytes, CRC-32 a2e0b362**.
- Resources: 15 425 LE (63 %), 52 multipliers, 1 PLL.
- Timing met everywhere:
  - setup clk64 +1.660 ns, adc_dco +5.458 ns, dspck +41.0 ns;
  - hold clk64 +0.192 ns (fast -40 C), adc_dco +0.271 ns, dspck +0.285 ns;
  - Fmax clk64 72.25 MHz.
- Unconstrained clocks: 0. Pin check PASS 66, self-test 19 / 19.
- `check_pins.py` now ignores the one read-only debug tap on dc_cfg.
- DCCLK static low. DAC and bank-2 balls are inputs.

**Next radio run** (owner): `fpga load` **a2e0b362**, then `run ifdsp` (expect PASS), with the A9
read-out logged before `dsp_end()`.
- If it still fails, the read-out says which candidate it is:
  - route 0 = the command decoder;
  - phase / words / release reason = the follower;
  - bit 20 = SPI_DS_I;
  - MCLK count = CLKIN.
- Then the receiver and the 3.072 MHz spur comparison. Watch the supply current at the boot.

## Fourth pass (2026-12-08, receive path)

**Radio.**
- a2e0b362 (`out/radio2/fpga_own3.txt`): `run ifdsp` **PASS**, 6 / 6 identity words, 0x2d244 boot
  bytes. The SPI_DS_I fix was right.
- Receive (`rx_ownfpga.txt`), ICOM DSP 3.06 + ICOM sub, 7.074 MHz USB, carrier about -50 dBm:
  - S-meter raw 0 (ICOM's FPGA: raw 317, S9+23, tone 1029 Hz, SINAD 63 dB);
  - USB audio -64.8 dBFS with no tone;
  - 3.072 / 6.144 MHz all 0.

**Diagnosis so far.** The DSP gets nothing inside its passband; a scale error alone would still
give a tone under AGC.
- In simulation the format and levels match what ICOM's program reads (test_top; the emulator
  runs with 3.06).
- The radio picture is reproduced exactly when **no FP-link tuning frame arrives**: the old design
  then leaves the NCO at 0 Hz. Bench result: increment 0, peak |I| 1458 against 2 042 050, Q 0, I a
  constant DC.
- The other way to get it is no ADC samples.
- Which one happened is not known from the console. The new read-out words 16..31 answer it
  directly: FP frames good / bad, last word, ADC / DCO / DDC rates, ADC min / max, I / Q peaks.

**Changes.**
- **Tuning fallback.** While no FP frame has arrived since configuration, the NCO takes the dial
  from word 13 (dial / 100 Hz), on HF direct sampling only (30 kHz .. 30 MHz). The first FP frame
  takes over. RED (the mutant without it) / GREEN in `test_top.py`.
- **ADC FIFO re-centre.** It re-centres when seen full and counts it.
  - `test_adcfifo.py`: the old FIFO recovered after a short glitch (its 4-bit fill wraps), so this
    was **not** the radio's cause.
- **Read-out.** 32 words (SPEC 4.5); `test_top.py` checks the receive words against a known
  stimulus.

**Simulation.** test_top 28 / 28, test_link 61 / 61, test_adcfifo 2 / 2.

**Build.** **.rbf 335 575 bytes, CRC-32 c9309792**.
- Resources: 16 339 LE (66 %), 52 multipliers, 1 PLL.
- Timing:
  - setup clk64 +1.949 ns, adc_dco +4.692 ns, dspck +39.8 ns;
  - hold clk64 +0.192 ns, adc_dco +0.273 ns, dspck +0.286 ns;
  - Fmax clk64 73.8 MHz.
- No unconstrained clock; pin check PASS 66, self-test 19 / 19. DCCLK static low.

**Next radio run.**
1. `fpga load` **c9309792**.
2. `ifdsp on 7074000 usb 2`, then `band 7.074000`.
3. Read the A9 block (all 32 words), carrier on.
4. Read the S-meter and the audio.

What each outcome means:
- Words 17 / 31: FP frames 0 = the sub never sends them to our FPGA; then the fallback tunes, and
  31 bit 31 shows it.
- Word 19 / 22 = 0: no ADC / DCO.
- Word 20: the ADC range with the carrier.
- Words 24 / 25: the DDC level.

## Fifth pass (2026-12-08): DFR_RXIF test pattern

**Radio.** c9309792 (`out/radio2/rx_ownfpga4.txt`): `run ifdsp` PASS, but the receiver is still
deaf (S0, no tone; USB -64.7 dBFS). The 32-word read-out (`fpga dbg`) is not yet available on the
radio.

**Change.** Word A8 bits 1..3 put an internal 1 kHz complex tone on DFR_RXIF in place of the DDC
output (SPEC 4.5). It is independent of ADC, DDC and tuning, so one run separates "FPGA -> SHARC
format" from "ADC / DDC / tuning".

**Tests.**
- `test_top.py` 30 / 30: the pattern decodes as +1000.0 Hz at -20.00 dBFS and -1000.0 Hz at
  -62.14 dBFS.
- `test_link.py` 61 / 61.

**Build.** **.rbf 335 311 bytes, CRC-32 4a943104**.
- 16 611 LE (67 %).
- Timing: setup clk64 +1.512 ns, hold clk64 +0.238 ns, Fmax clk64 71.49 MHz.
- No unconstrained clock; pin check PASS 66, self-test 19 / 19.

**Run.**
1. `fpga load` 4a943104, then `ifdsp on 7074000 usb 2`.
2. Send `A8 00 00 02` on RSPI3 (only to our bitstream).
3. Expect a 1000 Hz tone and a large S-meter reading. Then try `A8 00 00 0A`: about S9.

What the outcome means:
- If the tone arrives, the FPGA -> SHARC format is right and the fault is in ADC / DDC / tuning
  (read the 32 debug words).
- If S0 and no tone stay, our DFR_RXIF / BCLK / FRM is not what ICOM's program reads.

## Sixth pass (2026-12-08): ADC format, frame hold during read-out, ADC snapshot

**Radio** (4a943104, `out/radio2/fpga_own5_*.txt`): ICOM's DSP 3.06 booted, FP link and tuning right,
but (a) word 20 ADC max / min -32577 / -32640 (later -32723, -32760), no OR, no re-sync; DDC peaks
of a few hundred LSB; (b) `fpga opt 02` / `0a`: S0, no tone.

**Cause 1, ADC output format (found, fixed).** While ICOM's program runs, the AD9266 delivers two's
complement: ICOM writes register 0x14 = 0x81 (1.8 V CMOS, twos complement) [I, ifdsp/CONVERTERS.md
8.3]; on the radio the data were 0x0080..0x00BF = +128..+191 (D15 = D14 = 0). Our fixed offset-
binary conversion flipped bit 15: -32640..-32577. With the DSP in reset (M3, DISC.BIN) the same
ADC showed offset binary (D15 != D14), so the format depends on the state. `adc_capture.v` now
detects it per 4096 samples (D15 != D14 in > 3/4: offset binary, < 1/4: two's complement, else
keep) and outputs 0 until the first decision; A8 bits 5 / 6 force it.
- The flipped bit alone is only a DC of -32768 and the DDC removes it: `test_top` with the old RTL
  still shows a 90-LSB carrier on DFR_RXIF. The radio's DDC peaks (|I| 152, |Q| 118 at 24 bit,
  against ~11 000 expected for the ~90 LSB the min / max suggest) say the samples did not carry a
  coherent carrier. **Open: the DDR capture phase.** ICOM leaves the DCO delay at 0 (0x17 = 00),
  so the DCO edges sit on the data transitions; our .sdc still models a centre-aligned bus. The
  new raw snapshot (words 64..95) and the pair modes (A8 bits 9..8) let the radio run decide.

**Cause 2, the read-out broke the frame for the DSP (found, fixed).** FRM is shared by the SHARC
DAI_P14 (via R244, p.81), both AK4951 LRCK, the DV-DSP and the CPU (SCHEMATIC_AUDIT 3.1), and the
A9 read-out drives its data bits onto it. Per ADSP-214xx HWR (chapter 11, I2S: FS required, an FS
during a word is an error and the word goes on; an FS edge while idle starts a word) the SHARC's
SPORT4 takes extra words during a read, so the L / R order of the DMA buffer can stay swapped:
Q <-> I = a conjugation, the +1 kHz pattern lands at -1 kHz, outside the USB filter: S0, no tone.
Every pattern test of the run came after a `fpga dbg`. (The "2 dropped word frames" are the two A9
frames themselves.) Now the frame counters stop (`timing.v` hold) from the 8th DSPCK bit of an A9
frame until DSPCS rises: BCLK and FRM stand still, no slave sees an FS edge. The new A8 bit 4
pattern (real tone) is heard whatever the slot order.

**Simulation** (all in `sim/run_all.sh`):
- `test_adcfifo.py` 10 / 10: new `tb_adcfmt.sv`: two's complement and offset binary both give
  +8..+191, forced offset binary gives the 4a943104 reading (-32757..-32661), pair modes on a ramp.
- `test_top.py` 41 / 41 (11 new): `+adcfmt=1` (two's complement, +100 +- 90 LSB, the radio state):
  word 20 = +10..+190, word 34 = format 0; a SHARC-like FS-edge receiver with an A9 read in the
  middle: 0 FS errors and the pattern still at +1000 Hz; words 32..40 and the snapshot 64..95.
- RED against the 4a943104 RTL (`out/fpga/rtl_4a943104`, `IC705_RTL=`): 8 of the new checks
  fail, among them word 20 max -32570 min -32768 (the radio's reading) and "1 FS error during
  the read" (`out/fpga/sim/test_top_red_4a943104.log`).

**Cause 3, the ADC inputs were never timed (found, fixed).** The .sdc's virtual clock used
`-waveform {-3.875 3.875}`, which Quartus rejects (Warning 332049 "Invalid waveform definition"):
adc_virt did not exist, all ADC input delays were ignored, and ADC_D / ADC_OR are listed as
"Unconstrained Input Ports" in every build up to 4a943104. Re-timed under the true edge-aligned
bus (0x17 = 00): r_pos (an I/O register by FAST_INPUT_REGISTER) sampled 0.1..0.2 ns after the data
transition, i.e. on it; r_neg ~4 ns before. That fits the radio: values move in all low bits but
the DDC finds no carrier. Now: FAST_INPUT_REGISTER removed; each register captures the half
launched at the opposite edge (setup rise->fall, fall->rise; hold against the transition at the
capture edge). Met at all corners: setup slack r_neg 2.2 / 0.7 ns, r_pos 2.5 / 4.2 ns (slow 100 C /
fast -40 C), hold met (`out/fpga/sta/adc_paths_*.txt`, `adc_paths.tcl`). Pairing changed to
registered copies only (pins feed nothing else). Which half is odd is still open: A8 bits 9..8.

**Build** (revision 4, VERSION 0x46440408): **.rbf 358 936 bytes, CRC-32 81897710**
(`out/fpga/qbuild/quartus/output_files/ic705_fpga.rbf`, copy `out/fpga/ic705_fpga_81897710.rbf`;
the previous one kept as `out/fpga/ic705_fpga_4a943104.rbf`, its RTL / .sdc / .qsf in
`out/fpga/rtl_4a943104`, `out/fpga/ic705_fpga_4a943104.sdc / .qsf`). 19 009 LE (77 %). Timing met
everywhere: setup clk64 +1.896, adc_dco +2.289 ns; hold clk64 +0.226, adc_dco +0.271 ns (fast).
No unconstrained clock; ADC inputs constrained; pin check PASS 66, self-test 19 / 19.
Suite: units 11, adcfifo 10, DDC 14, chains 15, DUC 7, top 41, link 61, dcsync 10, disc 100.

## Seventh pass (2026-12-08, revision 5, 749775f4): after the first receiving run (81897710)

- Snapshot fit (`out/fpga/ana/fit_snap.py`): pair mode 0 is right (residual 4.5 LSB rms, 7.09 MHz,
  42.6 LSB); modes 1..3 rebuilt from the same data give SNR < 0 dB. The radio's "mode" rows in
  `fpga_own6_modes_nodbg.txt` were all mode 0 in fact: `ifdsp off/on` reconfigures the FPGA and
  clears A8 (`fpga_own6_dbg_m0100.txt`, adc_opt 01, shows the scrambled snapshot). Default kept.
- `fpga dbg` kills the audio: the A9 frame is also clocked into the IF-DSP's SPIB (DSPCS / DSPCK /
  DSPR go straight to IC202 L4 / K3 / L3, p.81), which takes 4-byte records. An A9 frame is 4n + 2
  bytes (byte misalignment for good) and its data phase sends 00000000 records = command word 00
  with bit 22 (receive on) = 0: the DSP mutes (its ADC power-down word cannot reach the ADC, so
  the S-meter goes on). Fix in the diag: pad each A9 frame to a multiple of 32 bits and send
  A9 00 00 00 records on DSPR after the header (tb_top's dbg_read does exactly that).
- Level: DFR_RXIF = DDC x 4 (+12.04 dB, A8 bits 11..10 = gain XOR 2), saturated; S-meter was 12 dB
  under ICOM's.
- Build 360 006 B, CRC-32 749775f4, VERSION 0x46440508; timing met incl. ADC inputs; suite green.

## Eighth pass (2026-12-08, revision 6, 2bc151b0): SINAD 32 dB also with the digital pattern

Radio (749775f4, `out/radio2/fpga_own7_level.txt`): S9+21 (ICOM S9+23); SINAD 31.8 dB on the carrier
and 31.8 / 32.0 dB with the A8 patterns, so the limit is at or after DFR_RXIF. Our link matches
every documented requirement: 48 kHz, 64 BCLK / frame, 24 bit MSB-first in 31..8, I2S one-BCLK
delay, FRM / data change on BCLK falling (LRCK-BICK 155 / 170 ns, AK4951 needs >= 50 ns; FRM duty
50 %), MCLK = 256 x FRM exactly. ICOM's own BCLK / FRM / MCLK were never measured (no capture
exists), so a direct comparison is not possible. Unverified link field: the L low byte (status
nibbles; we send the WFM level). New run-time discriminators (A8 bits 15..12):
- bits 13..12 status byte: 0 nibble cycle of the WFM level, 1 nibble cycle of 0, 2 always 00, 3 always F0;
- bits 15..14 pattern frequency: 0 1 kHz, 1 2 kHz, 2 3 kHz, 3 DC (I = Q = 0.1 FS).
Build 359 298 B, CRC-32 2bc151b0, VERSION 0x46440608; timing met incl. ADC inputs; suite green
(top 44).

## Ninth pass (2026-12-08, revision 7, 74be1b85): sidebands at +-478.5 Hz

Radio (2bc151b0, `out/radio2/fpga_own8_sinad.txt`): the status byte is not the cause; the same
sideband set (+-478.5, +-521.5, +-418.5, +-358.5, +-299 Hz; 59.75 Hz spacing) shows on the 1 kHz
and 2 kHz digital patterns and on the carrier, plus a 478 Hz line with no signal. The pattern is
made per frame from the frame counter (one sample per FRM, never the DDC), so no rate mismatch can
reach it: the ADC runs on the TCXO itself (64.512 MHz; the 64.466 reading was the M3 gate artefact,
M2_DISCOVERY 11.4), 64.512 MHz / 1344 = 48 000 Hz exactly, and DDC and FRM share that clock. The
disturbance therefore enters at or after the SHARC: the AF path (DSP -> AK4951 DAC -> analog ->
PCM2901) multiplies the signal. Prime suspect: the DC-DC converters, which our design leaves
in automatic PWM / power-save mode (DCCLK static low): power-save burst frequencies of a few
hundred Hz, frequency-modulated, on rails of the codec / reference. Second: the DSP's scope work
(our trigger period is 30 Hz; the lines are even multiples of 29.9 Hz).
New: word 41 = [31:16] DFR_RXIF frames with no new sample, [15:0] with >= 2 (frames touched by a
debug hold are not counted); 0 in simulation. Build 360 410 B, CRC-32 74be1b85, VERSION
0x46440708; timing met; suite green (top 45).

## Tenth pass (2026-12-08, revision 8, 1364aedf): DC-DC sync on from reset

Radio (`out/radio2/fpga_own8_dcdc.txt`): SINAD 31.8 dB with DCCLK static low, 57.5 dB with A7 AA 00 00
(forced PWM) and with A7 55 36 15 (sync); ICOM 62 dB. The power-save bursts of the converters
were the sidebands. Default after reset now `P_DC_DEFAULT` = 55 36 15 (DCCLK1 clk / 54 = 1.1947
MHz, DCCLK2 clk / 21 = 3.072 MHz, N = not P), active from the 1 ms POR, before any boot. Evidence
for "sync" over "static high": only the net names (clock pairs DCCLKx_P / _N with 22 ohm series
resistors); what ICOM sends was never measured. check_pins.py and test_dcsync / test_link expect
the new default. Build 359 465 B, CRC-32 1364aedf, VERSION 0x46440808; timing met; suite green.

## Eleventh pass (2026-12-09): ADC SPI capture / replay (0d3e9980, 4125958d) and the OR counts

- Words 42..60: bank-2 levels (J2 1, J1 1, N1 0, P2 1, P1 0 in every run), the DSP's 14 AD9266
  words (ICOM: 08=00 09=01 0B=00 0D=00 10=00 14=81 15=00 16=00 17=00 2A=01 101=01 FF=01 08=00
  FF=01), replay counter. A8 bit 23 replays on candidate k (CSB J2/J1/P2, SCLK/SDIO N1/P1), bit 22
  only the test pair 001480 / 00FF01. Bank-2 balls 2 mA, released except during a replay.
- Radio (`out/radio2/adcreplay_k45.txt`): the ADC was already configured (two's complement,
  174 / 0) before the replay, so no baseline; afterwards "OR" 3264 (k = 4) and 14016 (k = 5).
- **The OR counts are our own drive read back:** "OR" is ball P1 (our ADC_OR input, a guess).
  k = 4 drives SDIO on P1: the list has 49 one-bits x 1 us = 49 us = 3160 samples (seen 3264);
  k = 5 drives SCLK on P1: high 0.5 us per bit, 336 bits = 168 us = 10 800 samples plus the
  edges (seen 14016). So the counts say nothing about the ADC; P1's role is still open.
- Next (daytime, owner present): get a true cold ADC (radio power off, no ICOM priming), check
  word 34 (format) and word 20 (level) as the baseline, then `A8 C4 00 00` / `A8 C5 00 00`
  (test pair 14 = 80): the right k flips word 34 to offset binary at once; `A8 84 / 85 00 00`
  restores the list. Ignore OR counts during a replay.

## OWN15 / OWN16 (2026-12-09): wide scope; ADC set-up by our FPGA; transmit gates

- OWN15 (3a1d3870, VERSION 0x46440e08): FPGA scope path driven by our DSP's word 6C (span codes
  4..8, code 8 = CIC5/10 at 6.4512 MS/s). Design and evidence: `docs/WIDE_SCOPE.md`; birdie
  analysis: `docs/BIRDIES.md`.
- OWN16 (f6434f05, 370 287 B) and the TX image OWN16T (102c39cc, 387 217 B, macro IC705_TX), both
  VERSION 0x46440f08, timing met, pin check PASS, suite green (top 46, own16 11):
  - A8 bits 23..16 now carry the ADC write as diag's `fpga adcreplay` sends it (a88k0000 list,
    a8ck0000 probe); the r13 fine-gain override there is gone (-5 dB fixed).
  - DUC input shift 4 -> 6: link 1.0 FS = 18-bit FS (carrier 0.2645 FS, AM peaks 0.70 FS fit).
  - DAC_D[i] = i-th ball along R491..R493; order forward / reversed by word AA (bit 13 write, 14 value).
  - `rtl/adc_spi.v`: writes ICOM's 14-word AD9266 list on candidate k (CSB J2/J1/P2, SCLK/SDIO
    N1/P1) on the word `AA 00 cc kk` (cc bit 7 go, bit 0 probe only, bit 1 probe 14 = 81) or at
    start-up if `P_ADC_SPI_BOOT_K` < 6 (default 7 = never). Bank-2 balls bidir, 2 mA, released
    except during a write. Word 60 = status.
  - TX gate: word 00 bit 23 AND route 2 AND key word re-sent within 1.0 s (`P_TX_TMAX`) AND
    TX_EN. TX_EN stays 0 in the image; DAC balls are inputs (order unproven). Word 61 = status.
  - Radio test plan for k, the open slot-order / level questions with the IF-DSP agent, and the
    steps before a TX-capable image: `docs/TX_OWN.md`.

## OWN17 / OWN17T (2026-12-09, VERSION 0x46441008): ADC set-up at start-up, k = 5

Radio probe (`out/radio2/adcprobe_run.txt`): k = 5 = CSB P2, SCLK P1, SDIO N1 flips the AD9266 from
offset binary to two's complement at once (twice, after reboots); k = 4 does nothing.
`P_ADC_SPI_BOOT_K` = 5: ICOM's 14-word list is written 10 ms after every configuration (the FPGA is
reconfigured after every PWRS cycle, so a rail cycle gets a fresh write), and again whenever the
format detector sees offset binary again (the ADC lost its set-up without an FPGA reload), at most
every 10 ms. Diag's `fpga adcreplay 5 icom CONFIRM` (a8850000) writes it on demand. Note: a probe
`fpga adcreplay <k> test` (14 = 80) is undone by the automatic rewrite.
OWN17 694b048f (370 067 B, TX_EN = 0), OWN17T b8ad1a72 (387 035 B, TX_EN = 1); timing met, pin
check PASS, suite green.

## OWN18 / OWN18T (2026-12-09, VERSION 0x46441108): DCCLK1 1.152 MHz

DC-DC default `A7 55 38 15` (DCCLK1 = clk / 56: no harmonic in 160..12 m or CB, data-sheet ranges in
docs/BIRDIES.md 4). OWN18 047e888d (370 173 B), OWN18T 618af177 (386 152 B); timing met, pin check
PASS, suite green. VHF SINAD analysis and measurement plan: docs/VHF_SINAD.md.

## OWN19T (2026-12-18, VERSION 0x46441208): the RDS baseband on DFR_RXIF in WFM

`wfm_rx.v` mixes the MPX with 57 kHz and decimates it (FIR 256 /8) to 48 kS/s complex; `ic705_core.v` sends it on DFR_RXIF while the
demodulator byte (opcode 22) is 0x0F. Model `ic705model.wfm_rds`, tests `sim/test_chains.py` (bit-exact) and `sim/test_rds.py` (top).
Built only as the transmit image (`IC705_TX=1 quartus/build.sh`): OWN19T de6d816b, 391 842 B, 23 150 LE (94 %), 84 multipliers,
265 504 memory bits, timing met, pin check PASS. Not run on a radio yet. `docs/WFM_RDS.md`, `docs/DAB_FEASIBILITY.md`.

## OWN20W / OWN20WT (2026-12-19, VERSION 0x46441308): OWN19 (RDS) + wide IQ - never loaded on a radio

The RDS change above merged with the wide IQ work (`docs/BANDWIDTH.md` 5.1):
- wide IQ receive, word `AB mm gg oo`: the scope DDC + `wide_rx.v`, 96 / 192 / 384 kS/s continuous on DFR_SCIF / DFR_WFM;
- wide transmit samples, word `AC 01 gg 3C` (3C is a key: any other AC word switches the path off): 192 kS/s 8 + 8 bit on
  DFX_TXIF, FIR x4 + CIC5 x84 in `duc.v`;
- the receiver gain stage (`rxg`: shift, then the -5 dB multiplier) in two clocks instead of one. It was the critical path:
  with both changes in the device (98 %) five fitter seeds missed timing by 0.2..1.2 ns there. Same values on DFR_RXIF, one
  clock later.

After reset the behaviour is OWN19's (every earlier suite passes, `sim/run_all.sh` incl. `test_rds.py` and `test_wide.py`).

| Image | Bytes | CRC-32 | Logic | Setup / hold slack (slow 100 C) |
|---|---|---|---|---|
| OWN20W | 383 003 | 30a0ce22 | 22 606 LE (92 %) | +1.442 / +0.224 ns |
| OWN20WT (IC705_TX) | 406 267 | 29ad8f59 | 23 986 LE (97 %), 94 / 132 multipliers, 284 512 memory bits (47 %) | +0.408 / +0.212 ns |

LE budget of the transmit image: OWN18T 22 602; + RDS 23 150 (the WFM / RDS branch's figure); + wide IQ alone 23 930;
both 23 986 (638 LE free). Pin check PASS. Copies: `main/firmware/images/OWN20W.RBF` / `OWN20WT.RBF` (MANIFEST; not built
in). Build: `fpga/quartus/build.sh`, `IC705_TX=1 fpga/quartus/build.sh` (`QSEED=n` for another fitter seed).
## OWN21E (2026-12-19, VERSION 0x46441608): DV-DSP boot buffer, addressed words, SPI diagnostics

After radio run 1 (docs/DVDSP.md 7.0): `AC 0a aa dd` = one byte at its own address (a word repeated by the receive link's
resend insurance is harmless; OWN21D's auto-incrementing `AC d0 d1 d2` was not); debug words 50..59 (bytes sent, address sum,
first / second / last SPI frame header, RBT_CS_DV falls / frames, written count + sum, state, last address, RBT_CK_DV edges).
OWN21E 743e58e1 (390 107 B): 23 209 LE (94 %, +607 against OWN18T), 36 / 66 M9K, timing met (clk64 setup 1.92 ns, hold
0.23 ns), pin check PASS; `sim/test_dvboot.py` 18 / 18.

## OWN21D (2026-12-19, VERSION 0x46441508): DV-DSP boot buffer (TX image)

`rtl/dvboot.v` (docs/DVDSP.md 3): the C5517 boots from a 4 KiB buffer the CPU fills with our words `AB 0f aa aa` /
`AC d0 d1 d2` (strict commit), answered like a serial flash on RBT_*_DV (READ 03 / FAST READ 0B / RDSR 05, clocked by
RBT_CK_DV itself, M9K instantiated under IC705_SYNTH). **Route 3 no longer connects IC553 to the C5517** (boot_ctrl.v): ICOM's
DV program cannot reach it. Debug words 56..58. `quartus/build.sh` takes `IC705_TX=1` for the TX image; `.sdc` clock
`rbt_ck_dv` 20 MHz.
OWN21D 74d1e4ca (390 193 B) = OWN18T (1b367ea5, rebuilt bit-identical from HEAD as the baseline) + this: **23 027 LE
(94 %) against 22 602 (92 %): +425 LE, +4 M9K (36 / 66), +32 768 memory bits**; timing met (clk64 setup slack 1.52 ns,
rbt_ck_dv 13.8 ns), pin check PASS. `sim/test_dvboot.py` 17 / 17, `sim/run_all.sh` all PASS. Merge note: OWN19T (RDS) and
OWN20W (wide IQ, 97 % LE) touch the same version word and need a refit with this module; the buffer could shrink to 2 KiB
(`P_DVB_AW` 11, 2 M9K) if M9K become short - the phase-1 program is 2702 bytes.

## OWN22A / OWN22AT (2026-12-19, VERSION 0x46441708): ONE image - RDS + wide IQ + the DV-DSP boot buffer

The session image of fw 20261219v07 (`docs/RADIO_SESSION_FPGA.md`): OWN20WT (OWN19 RDS in WFM + wide IQ receive / transmit
samples) merged with OWN21E's `dvboot.v`. Changes besides the merge:
- **The DV boot buffer's words moved from `AB` / `AC` to `AD` / `AE`** (`P_DVB_OPCODE` / `P_DVB_DATA`): OWN20W and OWN21E had
  both claimed AB / AC (wide IQ receive / transmit samples there). `rtcore/dvdsp.c`, `rx.c` (allow-list, `rx_fpga_word`),
  `sim/tb_dvboot.sv`, `emu/fw/test_fw_dvdsp.py` follow. Same format otherwise (`AD 0f 00 00`, `AE 0a aa dd`).
- **`cic_var.v` (the scope's variable CIC, 5 621 LE / 4 800 registers in the merged fit)**: its two rings (integrators and
  combs, 2 x 20 x 102 bits) lost their synchronous clear, so Quartus maps them to M9K shift registers (altshift_taps; 50 of 66 M9K in all);
  the clear is carried by a valid bit per entry (an entry not written since the clear reads 0, as the zeroed register did).
  Bit-exact (`test_scope_wide.py`, `test_top.py`, `test_chains.py` unchanged and green).
- Two clk64 critical paths of the 99 % fit cut: `cic_var` output (shift -> round -> clamp) gets one more register (the scope
  frame comes one clock later; values unchanged); `wfm_rx` RDS mixer: the negation of the Q product moved from the multiply
  stage into the rounding (`mq = (65536 - ps) >>> 17`, bit for bit the old `(-ps + 65536) >>> 17`).
- The DV buffer stays 4 KiB (4 M9K): program 1.2 (`O705DV12.BIN`) is 2 874 bytes, more than the 2 KiB once proposed; LE, not
  M9K, was the limit.

Before these changes the plain merge fitted at **24 476 LE (99.4 %)**, setup slack +0.344 ns with the default seed, but
seeds 2 / 3 / 4 missed timing (-0.783 / -0.154 / -0.114 ns at cic_var `ts -> i_out` and wfm_rx `rd_lut -> ps`). After:

| Image | Seed | Bytes | CRC-32 | Logic | M9K | clk64 setup / hold slack (slow 100 C) | worst hold (fast -40 C) |
|---|---|---|---|---|---|---|---|
| OWN22AT (IC705_TX) | default | 396 896 | 9565d86d | 21 495 LE (87 %) | 50 / 66 | +2.362 / +0.217 ns | +0.184 ns |
| OWN22AT | 2 | | | 21 508 LE | 50 / 66 | +1.872 / +0.259 ns | +0.217 ns |
| OWN22AT | 3 | | | 21 514 LE | 50 / 66 | +2.213 / +0.287 ns | +0.235 ns |
| OWN22AT | 4 | | | 21 525 LE | 50 / 66 | +2.101 / +0.293 ns | +0.239 ns |
| OWN22A (receive only) | default | 376 140 | 7a5eb902 | 19 363 LE (79 %) | 44 / 66 | +1.882 / +0.295 ns | |

All: 94 / 132 multipliers (TX), adc_dco setup >= +2.13 ns, rbt_ck_dv >= +12.1 ns, dspck >= +28.4 ns, pin check PASS (66 checks
+ self-test 19 / 19). The released file is the default seed (`main/firmware/images/OWN22AT.RBF`, built into fw 20261219v07;
`OWN22A.RBF` not built in). `sim/run_all.sh`: 14 suites, 361 checks, all PASS (incl. test_wide 41, test_dvboot 18, test_rds 6,
test_top 46, test_link 57). Never loaded on a radio before the 2026-12-19 session.

## Modules (`rtl/`)

| File | What |
|---|---|
| `ic705_params.vh` | every rate, width and constant (the one header) |
| `ic705_fpga_top.v` | pad-level top: SM net names, tri-states, power-on reset |
| `ic705_core.v` | the design without pads (simulation / co-simulation entry) |
| `adc_capture.v` | AD9266 interleaved DDR capture on DCO, gray-code FIFO into clk_sys |
| `nco.v` | 32-bit phase NCO, quarter-wave ROM + Taylor correction, 18-bit sin/cos |
| `cic_dec.v` | CIC5 decimator with rounded output |
| `fir_dec.v` | time-shared compensating decimating FIR |
| `ddc.v` | DDC = NCO mixer + CIC5 + FIR (RX /168 /8, WFM /42 /4) |
| `cic_var.v` | serial CIC10 with run-time decimation D and shift ROM |
| `scope_ddc.v` | scope DDC: NCO (FP + offset) -> CIC5 /21 -> CIC10 /D |
| `scope_link.v` | scope burst/stream sender with trigger and filler pairs, 2048 FIFO |
| `wide_rx.v` | wide IQ receive (OWN19): FIR /2 behind the scope DDC, gain, 16 / 8 bit packing, preamble, test pattern |
| `fm_disc.v` | serial CORDIC phase discriminator + magnitude |
| `wfm_rx.v` | wide-FM receiver: discriminator, 15 kHz audio FIR /8, level byte |
| `fir_int.v` | polyphase interpolating FIR x8 (TX) |
| `cic_int.v` | CIC5 interpolator x168 (TX) |
| `duc.v` | TX up-converter: FIR, CIC, NCO mixer (I cos - Q sin) -> 12-bit DAC word |
| `fplink_rx.v` | sub-CPU FP link (sync USART) receiver, 32-bit tuning word |
| `hz2inc.v` | Hz -> NCO phase increment, bit-serial multiply |
| `cmd_snoop.v` | listens to the CPU's RSPI3 command words (0x00/02/12/13/22/30/31; our own 0xA7 for `dcsync.v`) |
| `timing.v` | FRM 48 kHz, BCLK 3.072 MHz from clk_sys |
| `dcsync.v` | DC-DC sync outputs DCCLK1_P/N, DCCLK2_P/N: static low after reset; clock (divider inside each converter's range), high or low by command word 0xA7 |
| `mclk_gen.v` | MCLK 12.288 MHz = clk_sys x 4/21 (ALTPLL in synthesis, divider in sim) |
| `dsp_links.v` | I2S frames DFR_RXIF / DFR_SCIF / DFR_WFM out, DFX_TXIF in |
| `boot_ctrl.v` | SPI router for the DSP boots (CPU-selected mode) + AD9266 SPI bridge; route 3 routes nothing since OWN21D |
| `dvboot.v` | DV-DSP boot buffer: 4 KiB the CPU fills (words AB / AC), served to the C5517 boot ROM like a serial flash (OWN21D) |
| `*.hex` | ROMs (NCO, 4 FIR coefficient sets, scope shift), from `model/gen_tables.py` |

Also: `model/ic705model.py` (bit-accurate numpy reference), `model/gen_tables.py` (ROM
generator, `--check`), `sim/tb_*.sv` + `sim/test_*.py` + `simlib.py` (Verilator benches),
`quartus/` (.qpf/.qsf/.sdc), `cosim/ic705_cosim.h` (interface design only, no implementation).

## Checks of this run (2026-12-07, third pass, from `fpga/`)

Simulation, `sim/rsim.sh sim/run_all.sh`, image `q705fpga-dev:1`, no network:

| Test | Checks | Failed |
|---|---|---|
| `gen_tables.py --check` (ROMs + params) | PASS | |
| `gen_m2.py --check` | PASS | |
| `test_units.py` | 11 | 0 |
| `test_ddc.py` | 14 | 0 |
| `test_chains.py` | 15 | 0 |
| `test_duc.py` | 7 | 0 |
| `test_top.py` | 23 | 0 |
| **Full design, signal path** | **70 / 70 PASS** | 0 |
| `test_dcsync.py` (new: DC-DC sync outputs) | **10** | 0 |
| `test_disc.py` (M2 top) | **100** (96 in revision 2, 78 before the audit) | 0 |

The 70 result lines of the signal path are unchanged (`timing.v` lost its two sync outputs,
`cmd_snoop.v` gained the 0xA7 word; nothing else in the path was touched). `test_dcsync.py`:
the header windows against the data-sheet ranges; reset state low; stock words and a near-miss
opcode ignored; every divider value 0 .. 255 (a clock of exactly clk / N inside the window,
static low outside); the three modes per net; 1500 random words at four SPI speeds with no
period below the window and no short pulse; a self-check that the old 3.072 MHz on DCCLK1 is
caught. `test_disc.py`: +4 checks for revision 3 (AMS plain and expected low; abort / review
classification, per scenario and as a unit check). Logs: `out/fpga/sim/*.log`.

Quartus Prime Lite 25.1std.0 build 1129, `quartus/build.sh`, image `q705fpga-qbase:1` + volume
`q705fpga-quartus` read-only, no network; 0 errors. "Before" = the fit of the second pass
(passive serial stated, 3.072 MHz on all four sync nets):

| Item | Before | Now |
|---|---|---|
| Logic elements | 16 062 / 24 624 (65 %); 13 114 registers | **16 187 / 24 624 (66 %)**; 13 179 registers |
| Embedded multipliers (9-bit elements) | 68 / 132 | 68 / 132 |
| M9K / memory bits | 32 / 66; 240 160 | 32 / 66; 240 160 |
| PLLs | 1 / 4 (MCLK) | 1 / 4 |
| Pins | 61 / 151 | 61 / 151 |
| Worst setup slack (all corners) | clk64 +1.760 ns, adc_dco +5.362 ns | clk64 **+2.136 ns**, adc_dco +5.429 ns |
| Worst hold slack (all corners) | clk64 +0.223 ns, adc_dco +0.271 ns | clk64 +0.241 ns, adc_dco +0.272 ns |
| Fmax clk64 (slow 100 C) | 72.78 MHz | **74.83 MHz**; need 64.512 MHz |
| Compressed `.rbf` | 336 672 bytes, CRC-32 cc7b5535 | **337 627 bytes, CRC-32 d76c4648** (limit 524 280; stock 348 812) |
| Configuration scheme in the fit report | Passive Serial; DCLK, Data[0], Data[1]/ASDO, FLASH_nCE "As input tri-stated" | the same |
| Pin check (`check_pins.py --full`, part of `build.sh`) | PASS, 30 checks; self-test 7 of 7 | **PASS, 66 checks; self-test 19 of 19** (`out/fpga/reports/ic705_fpga.pincheck.txt`) |

The pin check of the full design now also checks statically that **no DC-DC sync output can
leave the range of a converter on its net**: the divider windows of `rtl/ic705_params.vh`
against the data-sheet ranges (5 % clear of each limit), the 3.3-V LVCMOS levels against the
thresholds, the balls, and the RTL structure that enforces the windows (only `dcsync.v` drives
the four nets, dividers outside the window give low, changes only at a period boundary, reset
value 0). Its self-test damages copies of the RTL as well (window reaching 3.072 MHz on
DCCLK1, BCLK wired to DCCLK1_N, and so on) and requires the undamaged build to pass first.
The DAC output-delay constraint was tightened to the data sheet's 1.6 ns setup (SPEC 3). The
timing figures are only as good as the guessed constraints (ADC DCO delay, DAC clock skew: SPEC
2, 3). Output: `out/fpga/qbuild/`, summaries in `out/fpga/reports/`.

## Interface facts: confirmed vs guessed (from SPEC.md)

Confirmed [C]:

- Device 10CL025ZU256I8G; bank voltages (banks 2/3 1.8 V, the rest 3.3 V); 1.0 V core.
- TCXO X411 = 64.512 MHz = 1344 x 48 kHz (printed on the p.77 block diagram only); a clock copy
  into the FPGA block is drawn on p.77 only (`p77 330 150 240 260`).
- **27 FPGA balls are drawn on p.83 as stubs with no net name and no cross**; only their existence
  and count are confirmed: bank 2: J2 J1 **N1** P2 P1 (5; `p83 590 195 80 70`); bank 3: R3 T3 R5
  T5 R6 T6 R7 T7 + T8 (9); bank 4: R11 T11 R12 T12 R13 T13 T14 T15 + T9 (9); bank 5: N15 N16 R16
  P16 (4) (banks 3..5 per the audit 1.3..1.5). That is 14 balls on the 1.8 V banks against the 13
  lines of the AD9266 guess: one is unexplained.
- All named balls of banks 1, 5, 6, 7, 8 (DSP links, RBT_* boot SPI, FP link, FRM/BCLK/MCLK,
  RSPI3 taps, HSK0, PSVS, DCCLK, configuration and JTAG pins): ball, net and bank agree with p.83
  for all 35 named and 13 configuration balls (audit section 1; banks 1, 6, 8 re-checked here).
- 100k pull-downs on DCCLK1_P (R7), DCCLK1_N (R2), DCCLK2_P (R45, R203), DCCLK2_N (R504, R507) and
  NASBS (R1086); DCCLK destinations: IC2 + IC3 / IC1 / IC41 + IC201 / IC501 + IC502 (crops in
  M2_DISCOVERY 2.3; re-read in the third pass, DATASHEET_CHECK 7.1).
- AMS: emitter of Q1056 (LDTA114EE, base lead on ground, collector through R1068 to Q1055) and
  gate of Q1054 (`p86 860 290 300 320`, `p86 890 530 150 90 1200`). The earlier "input of
  Q1056" was the wrong way round.
- MSEL0, MSEL1 on ground, **MSEL2 on the 1R8V rail** (`p83 540 590 220 180`), not on VCCA.
- FRM: six pins on five parts besides the FPGA, 22 ohm at each, no pull; DSPCK / DSPCS / DSPR =
  CPU P3_0 / P3_1 / P3_2; SCEN has R826 47k to 3R3V at the CPU (crops in SPEC 1).

Not in the service manual, from other sources (not [C] in the sense of a crop):

- RX ADC = AD9266 (from board photos), TX DAC = AD9706BCP (board marking read by the owner).
  Data-sheet facts used, now read in the documents [D, DATASHEET_CHECK 8]: AD9266 interleaved
  8-pin CMOS output + DCO, offset binary default, 30 k pulls on its three control pins; AD9706
  12-bit parallel, latches on the rising clock edge, unsigned binary default (SPI mode), data
  pins in bit order round the pin-1 corner, tS 1.6 ns / tH 0.6 ns.

Read from the board layout p.61 [L]:

- IC401 (32-pin QFN) takes the 12 balls of banks 4 / 5 through R491..R493, IC471 (32-pin QFN) the
  8 data balls of bank 3 through R478 / R479; R521..R525 sit at J2, J1, N1, P2, P1. Order of the
  12 DAC lines along the arrays: N16, N15, P16, R16, T15, T14, T13, R13, T12, R12, T11, R11
  (`p61 704 461 36 44 2200`, traced here).

Confirmed from firmware and emulator runs [C, not schematic]:

- FRM 48 kHz, BCLK 3.072 MHz, MCLK 12.288 MHz (from Icom's DSP and CPU code).
- Link framing: I2S, 2 x 32-bit slots; DFR_RXIF L = Q | status byte, R = I; scope pair layout and
  trigger/filler protocol; scope rate 3.072 MHz / D; DFX_TXIF L = Q, R = I (by emulator run).
- IF-DSP boot is CPU-driven (SHARC SPI slave), region 2 read by the SHARC as master; control
  words `02 00 00 30 / 10 / a0`.
- FP link: 4 bytes, LSB first per byte, sampled on the rising FP_CLK, latched on FP_STB;
  bits 29..0 = Hz.
- Configuration: passive serial from flash 0x180008, 512 KiB streamed, compressed bitstream
  required (by size: the uncompressed file is 718 569 bytes [D: HB Table 42]); MSEL wiring = 100
  = passive serial, fast POR (3 .. 9 ms), 3.3 / 3.0 / 2.5 V [D: HB Table 44, DS Table 3].

Guessed [G]:

- **Which hidden ball is which**, all 27 (N1: no guess at all, not assigned in the full design):
  - **clock ball: T9 = clk_sys** (that IC412 feeds the FPGA is confirmed, the ball is not);
  - **T8 = AD9266 DCO**;
  - **ADC bit order**: R3, T3, R5, T5, R6, T6, R7, T7 = D1_D0 .. D15_D14 in that order;
  - ADC control: J2 = SCLK, J1 = SDIO, P2 = CSB, P1 = OR;
  - **DAC bit order**: R11, T11, R12, T12, R13, T13, T14, T15 = DB0..DB7; N15, N16, R16, P16 =
    DB8..DB11 ("H-design", in the .qsf). The layout reading gives R16, P16, N15, N16 for
    DB8..DB11 or the whole word reversed ("H-layout"). Both are recorded in SPEC 3; **the .qsf was
    not changed**; M3 cannot decide between them (nothing drives the DAC inputs).
- AD9266 speed grade, DCO delay register 0x17 = 0x86 (and who writes it), use of offset binary.
- AD9706 pin vs SPI mode (DACTLS), clock mode, data format as wired on the board.
- IO standards per bank (voltage confirmed, standard chosen).
- Meaning of AMS, HF_FILS, NASBS, SCS_ADC; where SCEN comes from (possibly a hidden stub).
- SHARC DPI pin numbers for RBT_*_IF; per-mode wiring of the SPI router; AD9266 SPI bridge.
- **What Icom sends on the DC-DC sync nets**: frequency, duty, the phase of N against P, whether
  it depends on band or power save. No note and no firmware analysis says it (DATASHEET_CHECK
  7.3). The earlier guess "3.072 MHz on all four" was **wrong for DCCLK1** (TPS62110: 0.8 ..
  1.4 MHz only). The parts suggest about 1 MHz on DCCLK1 and about 3 MHz on DCCLK2.
- Status word content on DFR_RXIF (we send the WFM level); WFM audio scale and level-byte scale;
  de-emphasis.
- Scope decimator being a CIC10 (droop not matched to the DSP's equaliser table); scope sender
  timing (the emulator's scheme).
- Flash pins: IC553 CE# = RBT_CS and SO = RBT_DI (pins 1 and 2 are unnamed stubs on p.83); the
  direction of RBT_DI_IF (the two sheets disagree); where the JTAG buffers end (no pad drawn).
- What the commands 0x00 / 0x12 / 0x13 / 0x22 are used for inside the FPGA.

Consequence: the full design's bitstream drives 12 guessed DAC balls, 3 guessed ADC control balls and several
outputs of guessed meaning. It must not be loaded into a radio as it is.

## The full design's .qsf: configuration scheme fixed (2026-12-07), still not loadable

Found while building M2: `quartus/ic705_fpga.qsf` left the configuration scheme to Quartus'
default, and its fit report showed **"Active Serial" with "DCLK: As output driving ground"** (H1 =
RBT_CK, the net the CPU and the flash clock share, `p83 735 150 230 135`) and "Data[0]:
Unreserved".

Done now (no RTL change, no pin assignment change):

- `CYCLONEIII_CONFIGURATION_SCHEME "PASSIVE SERIAL"` (the `CYCLONEII_` name is ignored for this
  family), DCLK "use as programming pin", DATA0 / DATA1 / FLASH_nCE "as input tri-stated".
- Fit report after the change: Passive Serial; DCLK, Data[0], Data[1]/ASDO, FLASH_nCE/nCSO all
  "As input tri-stated"; INIT_DONE, DEV_OE, DEV_CLRn, CLKUSR, CRC error off.
- .pin file: H1 `~ALTERA_DCLK~ / RESERVED_INPUT` input; H2 `~ALTERA_DATA0~ / RESERVED_INPUT`
  input; C1, D2 inputs; F16 (nCEO), F15 (CLKUSR), G15 (CRC_ERROR), E7 (DATA5), E6 (DATA6) reserved
  inputs, not driven; G16 (INIT_DONE) = NASBS user output; E8 / F8 (DATA2 / DATA3) = DCCLK2_N /
  DCCLK2_P user outputs; B7 (DATA4) = RBT_CS_IF bidirectional; A5 (DATA7) = DSPCK input, as the
  design intends. The only non-user output entry is TDO.
- `quartus/check_pins.py --full` checks all of this after every `quartus/build.sh` and the build
  fails without its PASS line (30 checks; self-test: 7 of 7 damaged reports rejected).

### DC-DC sync outputs (third pass)

Read on the schematic and in the data sheets (DATASHEET_CHECK 7; `rtl/dcsync.v`):

| Net (ball) | Converters | Allowed sync range, duty, thresholds [D] | What the design drives now |
|---|---|---|---|
| DCCLK1_P (B6) | IC2, IC3 ADP2370ACPZ (FSEL high) | 0.8 .. 1.6 MHz; 20 .. 55 %; 1.2 V / 0.4 V | **static low after reset**; by word 0xA7: low, high, or clk / 49 .. 76 = 1.3166 .. 0.8488 MHz at 49 .. 50 % |
| DCCLK1_N (A6) | IC1 TPS62110RSAR | 0.8 .. 1.4 MHz; 30 .. 90 %; 1.5 V / 0.3 V | **static low after reset**; the inverse of DCCLK1_P when clocking (50 .. 51 %) |
| DCCLK2_P (F8) | IC41, IC201 TPS62300DRC | 2.65 .. 3.35 MHz; 20 .. 80 %; 1.3 V / 0.4 V | **static low after reset**; by word 0xA7: low, high, or clk / 21 .. 23 = 3.072 .. 2.805 MHz |
| DCCLK2_N (E8) | IC501, IC502 TPS62300DRC | 2.65 .. 3.35 MHz; 20 .. 80 %; 1.3 V / 0.4 V | **static low after reset**; the inverse of DCCLK2_P when clocking |

- Before: BCLK (3.072 MHz) and its inverse on all four nets: outside the range of IC1, IC2, IC3.
- Static low = every converter free-runs on its own oscillator with automatic power-save: the
  state the board's pull-downs give, documented for all three parts. It is the default because
  no frequency can be shown to be Icom's.
- Command word (CPU RSPI3, our own opcode): `A7 mm n1 n2`; mm bits 1:0 DCCLK1_P, 3:2 DCCLK1_N,
  5:4 DCCLK2_P, 7:6 DCCLK2_N (00 low, 01 clock, 10 high, 11 low); n1 / n2 = dividers of
  64.512 MHz. A divider outside its window gives low. `A7 55 40 15` = 1.008 MHz and 3.072 MHz.
- **To be measured on the radio under Icom's bitstream** (oscilloscope or counter; owner):
  frequency and duty on each net (R5 / R1 on p.80, R45, R504 / R507), phase of N against P,
  dependence on band / mode / TX / power save; and the voltage at L503 (IC502's input is drawn
  on the H5R3V wire but flagged 1R8V, DATASHEET_CHECK 7.1). **The discovery bitstream cannot
  measure it**: with it loaded Icom's bitstream is gone and nothing drives these nets
  (expected: low, count 0). Its counters would have the resolution (1 Hz at a 1 s gate).

Still open in the full design (not changed here, to be decided for M4):

- Unused balls are "input tri-stated **with weak pull-up**" (73 balls). That now includes **N1**,
  a routed ball of unknown function on a 1.8 V bank. The discovery bitstream uses plain
  tri-state. Recommended for M4: the same setting as M2.
- Whether the DCLK option has any effect when MSEL selects passive serial is not described in
  HB / DS / PCG (DCLK is an input in passive serial and cannot be a user pin there [D]); the
  setting no longer leaves it to chance.
- CRC error detection does not exist on the 1.0 V device (PCG): the option stays off.
- N1 and the two clock balls: T8 / T9 are dedicated clock inputs and have no weak pull-up in
  any setting [D: HB 5.6.3].
- It drives 12 guessed DAC balls (two order hypotheses), 3 guessed ADC control balls and
  several outputs of guessed meaning. **It must not be loaded into a radio.**

## M2: "listen-only pin-discovery" bitstream: done offline (2026-12-07, revised after the audit)

Second top level `rtl_m2/ic705_disc_top.v`, own project `quartus/ic705_disc.*`. Everything about
it (decisions, the table of every ball, protocol, analysis, limits): **`M2_DISCOVERY.md`**.

| Item | State |
|---|---|
| Clock | none needed: each ball clocks its own counter, the read-out runs on the CPU's DSPCK; the internal oscillator (`cyclone10lp_oscillator`) only feeds the optional correlator |
| Read-out | SPI slave on DSPCK / DSPCS / DSPR (A5 / A4 / B5), data out on FRM (A3 -> CPU P2_9); ID word 0x705D15C1, **VERSION 0x4D320340** (revision 3; revision 2 was 0x4D320240) |
| Balls | **27 hidden** (N1 = channel 60) + 34 named balls are inputs; of the 14 stock-output nets **8 have the weak pull-up, 6 are plain inputs** (DCCLK1_P/N, DCCLK2_P/N, NASBS: 100k pull-downs on the board; **AMS**: 20k to ground inside Q1056, new in revision 3); **1 driven: FRM, only inside a read frame**; 71 unused balls tri-stated |
| Simulation | `sim/run_all.sh`: full design 70 / 70 + 10 / 10 (sync outputs), M2 **100 / 100** (was 96 / 96) |
| Fit | 6 323 LE (26 %), 62 pins, **.rbf 257 835 bytes, CRC-32 c60f3269** (revision 2: 258 031, 166b9fe2), setup / hold met; one report item inside the oscillator atom (unchanged, -8.730 ns minimum pulse width) |
| Pin check | `quartus/check_pins.py` in the build: **PASS 279 checks, 27 / 27 hidden balls plain inputs**, the six pull-down nets without pull-up; self-test 15 / 15 |
| Analysis | `model/m2_analyze.py`: clock / DCO / data balls / pin order as before; new: expected levels of the stock-output nets, ADC order hypothesis, DAC premise check |
| Review (revision 3) | ECC code-reviewer on the revision 3 / dcsync changes: no CRITICAL or HIGH finding, no cfg sequence found that gives a short period or a clock outside the window. MEDIUM, fixed: a stale VERSION in the abort criteria. MEDIUM, open: the static check derives the duty from the formula floor(N / 2) and matches the RTL by text, so a changed phase expression in `dcsync.v` would be caught only by the simulation; the random-word test asserts minimum period and pulse only |
| Review | ECC code-reviewer on the first version: no CRITICAL / HIGH (M2_DISCOVERY 7). The audit changes were developed test-first (ECC tdd-workflow) and reviewed by ECC code-reviewer: no CRITICAL / HIGH; two MEDIUM findings applied (a self-test mutation counts as detected only if the check prints FAIL, not if it crashes; a failed pin check deletes the .rbf), one noted (`--full` does not constrain the full design's user outputs: it is not a release gate) |
| Not done | main-CPU side (M3 probe), emulator model of this bitstream, simulation of the fitted netlist |

## M3: first load from RAM on the radio, with the owner present

Passive-serial configuration of the M2 bitstream into the FPGA's RAM only. The flash keeps Icom's
region 3; a power cycle restores the stock FPGA.

### Ready for M3

- The bitstream: `out/fpga/qbuild_disc/quartus/output_files/ic705_disc.rbf`, **257 835 bytes,
  CRC-32 `c60f3269`**, ID 0x705D15C1, VERSION 0x4D320340, from `quartus/build_disc.sh` with
  pin check PASS (to be rebuilt and compared on the day).
- The schematic audit: nothing in the drawing makes this bitstream electrically unsafe; its two
  findings (N1, pull-ups against pull-downs) are applied. Its only driven ball, A3 = FRM, is an
  FPGA-sourced net on all four sheets.
- The data-sheet check: 18 of the 19 recalled facts read in the documents (list below); both
  owner decisions are answered by it (4(a): SYNC / MODE low is a documented mode of all seven
  converters, without time limit or minimum load; 4(b): AMS is a plain input now).
- The configuration timing the probe must keep: M2_DISCOVERY 2.7.
- The read-out protocol, the channel map (N1 = channel 60) and the reference analysis, including
  the expected-level check that implements the abort criterion below.
- The CPU pin set to hold (M2_DISCOVERY 2.6), with the three conditions for FRM spelled out.

### Not ready (must be done before the session)

1. ~~Read the data-sheet facts tagged [R]~~: done (`DATASHEET_CHECK.md`), except the AK4951
   (data sheet missing). It concerns FRM only: the codecs can drive LRCK only in master mode,
   which nobody can program while IC202 is in reset.
2. Write the M3 probe for the main CPU: `fpga_cfg` step 3 plus the bit-banged read-out of
   M2_DISCOVERY 5 on P3_0..2 / P2_9. It keeps the pin set of M2_DISCOVERY 2.6, never enables RSPI3,
   never releases DRESD / DRESDD (DRESD must be *driven* low: R325 pulls it up), sends only frames
   that start with 0xA7, prints raw words. **It keeps the configuration timing of M2_DISCOVERY
   2.7** (10 ms with nCONFIG low after PWRS; nCONFIG low at least 500 ns; nSTATUS high within
   1 ms or abort; first DCLK edge at least 230 µs after nCONFIG high; DCLK at most 66 MHz; LSB
   first; two more DCLK cycles after CONF_DONE; 2 ms before the first frame; abort if CONF_DONE
   is low after the last byte).
3. Emulator first (the main live emulator only): the FPGA model must accept this .rbf (by its new
   CRC `c60f3269`) and answer the read-out with VERSION 0x4D320340; the probe's trace must
   show no pin outside its set.
4. Owner decisions (a) and (b) of the earlier version are closed by the data-sheet check
   (above). Open for the owner: an oscilloscope on FPGA1R0V during step 3, if a probe point is
   reachable (IC502 runs in power-save mode for the whole session, M2_DISCOVERY 2.3).

### Session steps (dummy load, no antenna, supply with a current display, PWRS at most 60 s per run)

1. Stock steps first: `fpga_cfg` step 1 and 2 (IC553 ID, stock bitstream, CONF_DONE, hold): note
   the supply current. Power cycle: the radio must come back. This is the baseline.
2. Rebuild the .rbf, pin check PASS, CRC noted; `dspprobe.py mkimg`; upload the image; the probe's
   CRC line must equal the build's.
3. PWRS, IC553 check, configuration from RAM with the timing of M2_DISCOVERY 2.7: 10 ms with
   nCONFIG low; pulse; nSTATUS and CONF_DONE read low; nCONFIG high, nSTATUS high within 1 ms;
   data (LSB first, DCLK far below 66 MHz); CONF_DONE = 1 before or at the last byte; two more
   DCLK cycles; 2 ms wait. nSTATUS stays high throughout (the LED DS521 is lit while CONF_DONE
   is low and goes out when configured, audit 4.1). Note the current. From here on the 1.0 V
   and 1.8 V converters of the FPGA run in power-save mode (their sync input is low).
4. Read ID three times and VERSION (0x4D320340); scratch test; a frame with a wrong first byte
   must read FFFFFFFF.
5. 256 LEVEL polls: print all 64 channels. **Expected** (`check_expected_levels()`):
   **DCCLK1_P (56), DCCLK1_N (57), DCCLK2_P (58), DCCLK2_N (59), NASBS (35) low** (abort level);
   **AMS (33) low** (review level); DFR_WFM (26), DFR_RXIF (27), DFR_SCIF (28), RBT_DI_IF (37),
   RBT_DI_DV (45), MCLK (48), BCLK (49) high (review level); no expectation for HF_FILS (34).
6. Gates of 100 ms and 1 s: all counters. Expected: two hidden balls at 64.512 MHz; the six
   pull-down nets and the pulled-up nets count 0; N1 (channel 60) reported like the other hidden
   balls. (Channels 56 .. 59 will **not** show Icom's DC-DC sync frequency: nothing drives those
   nets while this bitstream is loaded. That needs an oscilloscope under the stock bitstream;
   "DC-DC sync outputs" above.)
7. STATUS bit 2 and CNT[61] (oscillator); correlator on the clock candidates.
8. Pair sampler per active 1.8 V ball against the DCO, without a signal; with B_DLY if the rates
   look alike. Result: ADC order hypothesis "design", "reversed" or "neither".
9. Only if the owner agrees and has the generator: an LF tone (some tens of kHz) into the antenna
   socket, starting low; repeat 6 and 8.
10. nCONFIG low, rails off, power cycle: the stock firmware must boot and show its versions.

### Abort (nCONFIG low, rails off, no retry before the cause is understood)

- SCTXS does not read low, or the watchdog is not running (the probe refuses).
- IC553 does not answer with its ID.
- **nSTATUS is not high 1 ms after nCONFIG was released** (tCF2ST1 is at most 230 µs): abort
  before any DCLK edge. (New.)
- nSTATUS falls during the data. Polling can miss it (the FPGA may release it again after
  45 µs), so also: **all bytes sent and CONF_DONE still low: abort** (new; HB 6.1.2.1), with
  nSTATUS read once more after the last byte. The 3 s limit stays as the outer bound.
- **CONF_DONE low, or the LED DS521 coming on, at any time after the configuration**: the core
  rail browned out or the FPGA reconfigured (IC502 is in power-save mode; HB 9.4). (New.)
- Supply current after configuration above the stock-bitstream value of step 1, or rising; any
  warmth or smell: the owner cuts the supply.
- ID not 0x705D15C1 in three reads, VERSION not 0x4D320340, or the scratch test fails: no further
  frames. An unknown link means an unknown design.
- Any RF on the dummy load.
- **A DCCLK channel or NASBS reading high in any LEVEL poll, or counting edges.** The FPGA does
  not drive or pull these nets (pin check), the board pulls them low, and the drawing shows no
  other driver: a high means the board is not what the drawing says. (This replaces the earlier
  rule "a DCCLK channel reading low", which rested on the wrong assumption that the pull-up wins.)
  The thresholds back it: the board's low is 0.02 .. 0.05 V against VIL 0.8 V [D].

Finish the read-out, then stop and review before any repeat (not emergencies):

- A pulled-up stock-output net (DFR_*, RBT_DI_IF, RBT_DI_DV, MCLK, BCLK) reading low or mixed: a
  load stronger than R_PU (7 .. 41 k [D]) that the drawing does not show.
- **AMS reading high or mixed**: its 20 k to ground is a data-sheet value of Q1056, the drawing
  shows no resistor (M2_DISCOVERY 2.3).
- FRM read-back errors that are not all-ones (a second driver on FRM): check the three conditions
  of M2_DISCOVERY 1.2 on the CPU side.

Not aborts, but results: no hidden ball toggles (TCXO or ADC not running in this state), the
oscillator is dead, no tone reaches the ADC, HF_FILS at any level, N1 static or active.
M2_DISCOVERY 9 says what each means.

### Data-sheet facts: result of the check (`DATASHEET_CHECK.md` has the quotations)

Documents in `docs/datasheets/`. HB = Cyclone 10 LP handbook 683777, DS = device data sheet
683251, PCG = pin connection guidelines. "Was" = the statement as it stood here tagged [R].

| # | Fact | Result | Tag now |
|---|---|---|---|
| 1 | I/O state from power-up to the end of configuration and while nCONFIG is low | Tri-stated with the weak pull-up on: true for user and dual-purpose I/O, **from the end of POR** (no pull-up before). **Not for dedicated clock inputs: T8, T9 never have a weak pull-up** (HB 6.3.2.2, 9.2.2, 5.6.3) | D, partly as stated |
| 2 | R_PU | 7 / 25 / 41 k at 3.3 V, 10 / 57 / 108 k at 1.8 V (DS Table 11) | D, confirmed |
| 3 | DCLK, DATA0 after passive-serial configuration | DCLK is an input and never a user pin in PS; DATA0 is tri-stated in user mode; both must be held by the board (R585 / R584). The effect of Quartus' DCLK option under PS is not described anywhere | D, partly |
| 4 | MSEL = 100 | passive serial, fast POR (3 .. 9 ms), 3.3 / 3.0 / 2.5 V (HB Table 44). **MSEL2 is tied to 1R8V, not to VCCA as the handbook asks**: a valid high (input powered from VCCINT, 9 k to ground), but only once 1R8V is up | D, confirmed |
| 5 | nSTATUS, CONF_DONE, INIT_DONE, nCEO, CRC_ERROR, CLKUSR, DEV_OE, DEV_CLRn | as stated; CRC error detection does not exist on the 1.0 V device; nCEO may drive during power-up (not connected) | D, confirmed |
| 6 | Input thresholds, mid level, clamp | 3.3-V LVCMOS VIL 0.8 V, VIH 1.7 V; 1.8 V: 0.35 / 0.65 x VCCIO; clamp diode required, 10 mA. **Between VIL and VIH the read-back is undefined** (no Schmitt trigger on user inputs) | D, partly |
| 7 | Internal oscillator | "80 MHz" nominal in the handbook; **no minimum / maximum, the user-mode primitive is not documented**: frequency not guaranteed (the earlier "about 80 MHz range" had no basis) | D, partly |
| 8 | TPS62300 MODE/SYNC | low < 0.4 V = automatic PWM / PFM, high > 1.3 V = forced PWM, sync 2.65 .. 3.35 MHz at 20 .. 80 % duty, no internal pull, limit VI + 0.3 V | D, confirmed |
| 9 | TPS62110 SYNC | low < 0.3 V = power save, high > 1.5 V = forced PWM, sync **0.8 .. 1.4 MHz** at 30 .. 90 %, 10 .. 20 µA pin current between 0.6 and 4 V | D, confirmed |
| 10 | ADP2370 SYNC, FSEL | low < 0.4 V = automatic PWM / PSM, high > 1.2 V = forced PWM, sync 0.8 .. 1.6 MHz with FSEL high (as on the board), duty 20 .. 55 %, FSEL has an internal pull-down | D, confirmed (archived copy of the ADI sheet) |
| 11 | SYNC / MODE low for minutes | a specified operating mode of all three parts, no minimum load, no time limit; more ripple at light load | D, confirmed |
| 12 | AD9266 control pins | CSB 30 k up, SCLK/DFS and SDIO/PDWN 30 k down; undriven = pin mode, running, offset binary; DCO and data without SPI | D, confirmed (archived copy) |
| 13 | AD9706 pins | DB11 = 27 .. DB6 = 32, DB5 = 1, DB4 = 2, DB3 .. DB0 = 4 .. 7; pin 1 top-left in the top view; no pull on the data inputs | D, confirmed (archived copy) |
| 14 | ADSP-21478 DAI / DPI in reset | High-Z with internal pull-ups of 26 .. 63 k. Behaviour with CLKIN static: not looked up | D, partly |
| 15 | TMS320C5517 pins in reset | all Hi-Z | D, confirmed |
| 16 | AK4951 slave mode after reset | **not checked: the AKM data sheet could not be fetched (404)** | **R** |
| 17 | LDTA114EE, RUM002N02 | R1 = R2 = 10 k, PNP; VGS(th) 0.3 .. 1.0 V. Our description of how Q1056 is connected was wrong (now: emitter on AMS) | D, partly (LRC sheet from a mirror) |
| 18 | IS25LP016D SO | high impedance while CE# is high | D, confirmed |
| 19 | RZ/A1H P2_9 thresholds | Schmitt, VT+ 0.66 x PVCC, VT- 0.8 V: met by the FPGA's output with more than 0.6 V margin | D, confirmed |

The four that were unverified after the first pass, and the document each needed: 10 (ADP2370 /
ADP2371 data sheet), 12 (AD9266 data sheet), 13 (AD9704/05/06/07 data sheet): obtained as
archived copies of the manufacturer's files and read; **16 (AKM AK4951EN data sheet): still
missing, still [R]**.

Still unverified after this pass (no document says it, or the document is missing):

1. AK4951 reset state (document missing).
2. What Icom drives on the four DC-DC sync nets (measurement needed, "DC-DC sync outputs").
3. IC502's input rail: wire H5R3V, flag 1R8V on the drawing (meter on L503).
4. ADSP-21478 with CLKIN static; the oscillator's real frequency (measured by M3, channel 61);
   the Quartus DCLK option under PS; an input held between VIL and VIH.
5. The LDTA114EE sheet and the three ADI sheets are not from the manufacturers' own servers
   (a distributor mirror; Internet Archive captures of the manufacturer URLs).

## After M3

- M4: pin map from the M3 data into `SPEC.md` and the full design's .qsf (N1, the ADC order, the
  unused-pin setting); the DAC order needs its own measurement (SPEC 3).
