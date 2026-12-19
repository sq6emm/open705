# ifdsp status (2026-12-08)

Offline only. Nothing has run on a radio. Details: `README.md` (tools, results), `CONTRACT.md`
(firmware-main against the programs, hardware unknowns).

## 2026-12-19: one program for the session firmware 20261219v07, images 25W / 25X

- 25W (dsp_trxconv, built into fw 20261219v07: 131 424 bytes, crc32 c6861a06) / 25X (dsp_trx: 131 424 bytes, crc32 f2b43d7d) =
  25U / 25V + `src/wide.inc` (the wide IQ routes 7E 57 / 7E 58, docs/BANDWIDTH.md; the wide branch had built them under the
  names 25U / 25V) + the receive tone squelch 7E 0B (below; 25Y / 25Z on the PMR446 branch, whose app part is not merged here).
  One dispatch: `ext_cmd` jumps to `wd_cmd` for every 7E sub-function other than 00 / 04, `wd_cmd` goes on to `tn_cmd` for the rest.
- `check.sh` cosim txpoll, case span0+stall60 (red on the wide branch "as soon as wide.inc is linked"): the case drew ONE stall
  sequence and wanted the transmit ring never empty. Measured over 8 stall seeds (new runner option `--stall-seed`): main's 25U
  reached 0 words left with seed 2, 25W with seeds 0 and 2; all 16 runs had DFX_TXIF word for word and E0000067 bit 31 (SPORT2 A
  DERR) clear. The boot stream's length (+606 words) moves the frame clock against the fixed stall sequence; nothing of wide.inc
  runs in the case. The case now runs four seeds and checks what its own comment says it is for ("other SPORTs may underflow;
  DFX_TXIF must not"): word-for-word output and DERR_A clear; the ring figures are reported. The ring margin stays required in the
  30 % stall cases and in txw00's slow130 / slow60j (the modelled chip margin). `tools/cosim.py` g_txpoll.
- `check.sh`: 127 / 127 steps PASS (incl. cosim_txpoll, bt_same, widecheck, tone tsql / dcs / tsqlbudget, rdscheck).

## 2026-12-18: the receive tone squelch (PMR446, FM repeaters), images 25Y / 25Z

- 25Y (dsp_trxconv, the product image) / 25Z (dsp_trx) = 25U / 25V + extension word `7E 0B hh ll` (CONTRACT.md section 7): in FM the
  speaker and headset receive gates open only on the selected CTCSS tone (ICOM's tone index 0..50) or DCS code (normal / inverted);
  class-A bits 8 / 9 = active / matched. `src/tone.inc` (tn_cmd, the detector in tone_rx, tn_gate / tn_btg); two call sites in
  dsp_rx.asm, one in board.inc bt_out. Kind 0 = 25U's audio bit for bit (tonecheck tsql).
- Model only (`tools/tonecheck.py` tsql / dcs / tsqlbudget, new runner stimuli `f2:` and `dcs:` in src/iq_hook.h): CTCSS open 170..335 ms,
  close 340..525 ms; DCS open ~435 ms, close ~450 ms; adjacent EIA tones, the other DCS polarity / code, voice, noise stay closed;
  +20 instructions a frame. Not verified on a radio; the DCS receive polarity follows our encoder's sign (tx_dtcs), not checked
  against another make's radio.
- 7E 0B is decoded inside ext_cmd's own sub-function branch (no extra instruction for any other command word): a CALL for every
  word moved when words took effect in dsp_trxconv and broke btcheck same (25M vs the sources, net 2, 1-LSB USB AF). 25Y 130928 bytes
  crc32 13d561be, 25Z 130928 bytes crc32 2c67f8fe.

## 2026-12-18: the 0x18 codec board variant, images 25U / 25V

- A friend's IC-705 on release v0.3 (IF-DSP 25S) had no sound at all from the speaker; everything else worked. ICOM's program
  supports a second board variant: straps FLAG11 / FLAG12 (PDN_CODEC1 / 2) read low select a codec at TWI 0x18 (by its registers
  a TI TLV320AIC3x-family part) with their own register lists (ICOM_FINDINGS 12.3a). 25S only knew the AK4951 at 0x12.
- 25U (dsp_trxconv, the product image) / 25V (dsp_trx) = 25S / 25T + board_init reads the straps before FLAGS_INIT drives the pins
  (BRDV, debug word E0000073) and programs, per codec, ICOM's 0x18 lists where its strap reads low (TITAB2, TITAB1 after page 0 /
  software reset + ~1 ms, TITABS = ICOM's route 1); the AK4951 path is unchanged (pin audio 0 changes). Codec log 48 entries
  (E74..7B for 40..47). ADC PGA +12 dB on the 0x18 IC251 (as our AK list) instead of ICOM's +21 dB.
- Model: `qemu-machine/src/ak4951.c` `ti18` stub (acknowledges 0x18, logs the writes, no audio), runner `--straps 0..3`;
  `tools/pincheck.py --group audio18`: straps 0 / 1 / 2 on all four programs get ICOM's lists in order, acknowledged, AFOS after the
  last write. (PROVENANCE.sha256 now reports ak4951.c / .h and sharc_run.c as changed.)
- Not verified on a radio of that variant (we have none): the audio level of its speaker / mic / USB paths and whether its data
  format matches ours (ICOM's lists set I2S 24 bit, as the AK4951's) are open until the friend's radio runs it.

## 2026-12-16: Bluetooth headset audio, images 25O / 25P (simulation only)

- 25O (dsp_trxconv, for the product firmware) / 25P (dsp_trx) = 25M / 25N + `docs/BT_HEADSET_PLAN.md` 8 step 1 (CONTRACT.md 7.1):
  DAX_DET2 slot 0 = ICOM's word-52 mixer (word 01 bit 21 gate, bit 22 tones, word 52 law B x 4.11; every variant), BT MOD (SPORT0 A
  L) in the transmit mic mix x (word 01 bit 10 ? 0 : 1), word 00 bit 5 = BT MOD replaces MIC1 in the mix and in VOX, readbacks
  E000006E / 6F / 70. Memory: block 0xB3390..0xB33AF (tx.inc BTD).
- Default unchanged: with word 01 bits 21 / 22 and word 00 bit 5 clear and bit 10 set, DAX_DET2, the speaker and DFX_TXIF are bit for
  bit those of 25N / 25M (`tools/btcheck.py` group `same`; transmit with codec inputs: equal levels, see the group's note). SPORT0 A
  in receive only with word 00 bit 5.
- Decisions: the PTT-step mute (25D) is skipped while BT MOD is THE source (bit 5); the blank, the delay line, the release mute, the
  gate and the EQ apply to the summed mic term; word 00 bit 2 mutes MIC1 only; bit 5 counts BT MOD once whatever bit 10 says.
- Open [?]: the analogue levels (module mic pre-amp and speaker DAC, the -21 dB pad R1131 / R1137 on BT_AF, BT_MOD at LIN1) - measure
  on the radio with E6E / E6F; word 01 bit 23 (ICOM's voice source into the word-52 mixer) not implemented.
- 25M / 25N stay as delivered (build.sh no longer writes them; sha256 checked before and after the build).

## 2026-12-08 (later): radio images A / B, review fixes

`check.sh`: **1871 PASS lines, 0 FAIL, 95 CHECK steps** (before: 1829 / 0 / 94). Simulation only. Radio images
(`RADIO_TEST.md`: A first, B only if A does not receive); O705RX01 / 02 moved to `out/ifdsp/radio/stale/`:

| Image | Variant | Size | CRC-32 |
|---|---|---|---|
| `out/ifdsp/radio/O705RX03A.LDR` | dsp_rx (CONV_ENABLE = 0) | 47120 | `a8412002` |
| `out/ifdsp/radio/O705RX03B.LDR` | dsp_conv (CONV_ENABLE = 1: ICOM's AD9266 / AD9706 / attenuator words, bit-banged) | 47120 | `ffb0d69d` |

- A and B: same sources, top files differ only in `.equ CONV_ENABLE` (11 stream words differ; `cosim.py` boot).
- Every word B writes re-verified in the AD9266 / AD970x data sheets; the AD9266 read-back (chip ID) is NOT implemented: the
  ADC block of the schematic is blanked, SCS_ADC goes through the FPGA, the nets have FPGA ports - not provably safe (CONVERTERS.md 10).
- HSK1 with CONV_ENABLE = 1: bounded 0.5 s wait (core timer), state 3; new query `7E 04` -> `FE 43 hh cc` (CONTRACT.md 7).
- Attenuator job held back while transmitting (`conv.inc` cv_att_tx; pincheck conv).
- `trx_overrun` fixed (link_poll bounded per call: 2 frames always, more within 2500 cycles) and in check.sh step 14.
- Review (ecc:code-reviewer, opus): no CRITICAL / HIGH. Open: MEDIUM - if the frame clock stops after the core timer switched
  itself off, nothing polls the link any more; LOW - the TX hold-back test does not isolate the DM(TXF) half; two frames with
  word 00 bit 9 in one poll still exceed the frame budget.

## 2026-12-08: ICOM's facts applied, co-simulation with firmware-main's sequences, command fuzz

`check.sh`: **1829 PASS lines, 0 FAIL, 94 CHECK steps** (before: 1171 / 66). Simulation only; nothing ran on a radio,
nothing ran on the live emulator. Radio candidate: `out/ifdsp/radio/O705RX02.LDR`, 46592 bytes, CRC-32 `8e9645e0`
(the name was bumped: O705RX01 is obsolete and must not be loaded).

| Item | State | Where |
|---|---|---|
| 1 ICOM's facts where ours differed | done: TX I on slot 0 x 0.70795, CW key bit 16 / side tone bit 21, RF gain = step attenuator (digital fall-back and capability bit 6 when the converter routine is disabled), S-meter 5.185 steps / dB, beep and side tone before the AF law, ICOM's speaker mixer, AGC loop A, NB / notch / NR fields, gate / hold ramps, low-byte mask, WFM on DFR_WFM, AFOS by route. TX side-band sign stays [G] | CONTRACT.md 9; `src/dsp_rx.asm`, `rxfeat.inc`, `tx.inc`, `wfm.inc`, `conv.inc` |
| 2 HSK1 / readiness | done: first word 02 with boot select 2; after the converter list when CONV_ENABLE = 1, at once otherwise; link alive without the frame clock (core timer) | `src/board.inc`, CONTRACT.md 9.1 |
| 3 Transmit items | done in simulation: FM pre-emphasis, CTCSS / DTCS encode, DAC power word in `conv_tick`. ICOM's DSP has NO tone detector and takes NO VOX decision: it publishes class A (FM loop value) and class-0 bits 5 / 4; squelch and keying are the CPU's. Not done: the tone filter bank for the CPU stream | `src/tx.inc`, `src/tone.inc`, `tools/tonecheck.py` |
| 4 Review leftovers | done: SPIDMAC and the SPI DMA registers in step 7; fuzz step 14 (rx / trx / conv / trxconv + 16 negative self-tests) | `tools/fuzzcheck.py`, `src/fz_hook.h` |
| 5 Co-simulation | done inside ifdsp/: 67 scripts in 8 groups replay firmware-main's sequences with file:line citations; mismatches found were all ours and are fixed (HSK1 by poll count, link dead without frame clock, reply block order). Not done: comparison with an emulator capture | `tools/cosim.py`, `tools/cosim_seq.py`, step 13 |
| 6 Documents, image | done | this file, CONTRACT.md 9, RADIO_TEST.md |

Found by the fuzz and fixed: a filter-class change under signal let the old filter state ring through the new
coefficients (10 ms at full scale on the IQ stream): the states are cleared on a class change, as ICOM does.
Open from the fuzz: dsp_trx repeats DFX_TXIF words when frames arrive 40..100 times faster than the wire allows
(group `trx_overrun`, not in check.sh; simulation only).

Review (independent agent, 2026-12-08, after the merge): no CRITICAL; one HIGH fixed (`build.sh` could keep stale
tables or a stale radio file when a generator failed). Open, MEDIUM: with CONV_ENABLE = 1 (dsp_conv / dsp_trxconv,
not the radio candidate) HSK1 waits for the converter list, which runs from the frame interrupt, so it stays low
if the FPGA frame clock never starts; a pending attenuator job is not held back during transmit (dsp_trxconv).
Dead code left: `rxf_ovf` (replaced by `wfm_ovf`), `HSK1_TICKS`.

## Night of 2026-12-07 / 08: transmit, receive completion, IQ stream, converters, C, ICOM's code

`check.sh`: **1171 PASS lines, 0 FAIL, 66 CHECK steps** (before: 547 / 25). Simulation only; nothing ran on a radio.
The program is now modular: `src/dsp_rx.asm` (hook contract at its head) + `src/rxfeat.inc`, `tx.inc`, `iqout.inc`,
`conv.inc`; `build.sh` makes variants from one source with run-time constants: **dsp_rx** (radio candidate: TX and
converter code present but inert, no compiled C), dsp_trx, dsp_conv, dsp_trxconv, dsp_rx_c / dsp_rx_c0 (simulation only).

| Item | State | Numbers | Where |
|---|---|---|---|
| 1 Transmit | done in simulation (dsp_trx) | SSB unwanted side band >= 63.9 dB, carrier -93 dB; CW rise 2.35 ms, clicks -47.0 / -56.6 dB outside +-300 / +-500 Hz; FM 5000 / 2500 Hz; limiter 0.6993 max at +21.5 dB; switch: 1.02 ms zero + 4.2 ms ramp; load 5.3..10.6 % | `src/tx.inc`, `tools/txcheck.py`, CONTRACT.md 8 |
| 2 Receive completion | done | AGC decay 0.100 / 0.300 / 1.199 / 2.002 / 6.006 s for 0.1 / 0.3 / 1.2 / 2.0 / 6.0 s, hang T/5, attack 3..5 ms; NB +22.6 dB; NR +5.1 dB; manual notch -89 dB, auto notch 15 ms; FM noise detector 76..81 -> 0; load: base 7.5 %, AGC +0.7, NB +0.4, NR +11.4, auto notch +14.8, all 35.4 % | `src/rxfeat.inc`, `tools/rxfcheck.py` |
| 3 IQ to the CPU | done (DSP side) | mode 1 raw 48 kS/s bit-exact; mode 2 12 kS/s: +-0.0104 dB over +-4.5 kHz, alias >= 84.1 dB; load +0.6 / +4.1 (peak 7.5) / +4.8 % | `src/iqout.inc`, `tools/iqcheck.py`, CONTRACT.md 6 |
| 4 Converters | data sheets obtained; AD9266 and AD9704..07 both fit ICOM's words completely; routine implemented, disabled | 69 pin-log checks; 8 bits per frame, about 2 MHz clock | CONVERTERS.md 8, 9; `src/conv.inc`, `tools/pincheck.py` group conv |
| 5 C compiler | wired in; `recalc` in C bit-exact (1195 cases), 166 against 116 instructions | variant dsp_rx_c only | `cc/README.md` 8-10, `src/c/`, `tools/ccheck.py` |
| 6 Ambiguities | 7 of 7 of CONTRACT.md 5 settled from ICOM's code | | `ICOM_FINDINGS.md`, CONTRACT.md 5 |
| 7 Radio test | prepared, not run | then `O705RX01.LDR`, 33980 bytes, CRC-32 `7237c06d`; OBSOLETE, now `O705RX02.LDR` (top section) | `RADIO_TEST.md` |

Review (independent agent, 2026-12-08): no CRITICAL / HIGH; fixed: `link_poll` ring index now masked (a possible
endless loop on silicon when the DMA pointer is read at the ring end), capability bit of the C test variant.
Open from the review: SPIDMAC is not in check step 7; no command-word fuzz step in check.sh; `tx_safety` compares
against a run with the same words less the transmit bits (the receive features react to words 00 / 22 / 50).

The differences to ICOM's code listed here on 2026-12-08 as "not yet applied" (RF gain as step attenuator, S-meter
law, beep before the AF law, gate ramps, AGC table and 40 ms hang, low-byte side channels, WFM on DFR_WFM, transmit
slot order and key bits) ARE applied now: see the section at the top and CONTRACT.md 9.

Safety rule 3 below ("receive only") now reads: the transmit path exists but only in variant dsp_trx; `dsp_rx`
(TX_ENABLE = 0) is the only variant for a radio, and `tx_safety` proves it inert there.

## What runs today, in emulation

From `ifdsp/` alone, in Docker (`./docker.sh build sh build.sh`, `./docker.sh check sh check.sh`):

- `dsp_min` and `dsp_radio` assemble (`sasm.py`), become loader streams (`mkldr.py`: 1409 and
  2206 words) and IC553 region-1 files (`tools/mkic553.py`, ICOM's storage format, read back).
- Both boot in the standalone runner through the modelled SPI-slave boot ROM and our own boot
  kernel: every stream word by DMA, none lost, entry 0x8C100.
- Both answer the main CPU's link (model of ICOM firmware 1.40's master): status poll, six
  identity requests, class-F replies.
- `dsp_radio` demodulates USB, LSB, CW, CW-R (8/8 tone cases); AM and FM exist but have no check
  here. Fixed AGC, AF level from word 50, squelch gate from word 01 bit 11, S-meter word every 10 ms.
  With the codec model it puts 0.33 V rms on the speaker codec's line output.
- `dsp_rx` (`src/dsp_rx.asm`, 1409 -> 3329 stream words; successor of dsp_radio for RECEIVE): obeys the
  command words firmware-main sends (mode table incl. 0B = FM and RTTY, gate and hold, AF / beep levels,
  RF gain, RX total gain, BFO, pass band from words 20 / 21 in 11 filter classes, S-meter law). 31 mode
  cases, 22 AM / FM / SSB cases, 13 gate, 35 level, 21 filter, 11 S-meter, 5 budget cases pass;
  342 .. 365 instructions per frame (dsp_radio 333). Laws and decisions: CONTRACT.md sections 1.5, 4, 5.
- Checks: 547 PASS lines (508 before the pin work), 25 `CHECK` steps, 28/28 core tests, round trip 0
  mismatches, 0 failures (`check.sh`: steps 1-7 as before with dsp_rx added to 2, 3, 7; step 8 = seven
  `rx_*` groups from `tools/rxcheck.py`; step 9 = five `pin_*` groups from `tools/pincheck.py`).

## Schematic audit applied (2026-12-07, later): `SCHEMATIC_AUDIT.md` -> `CONVERTERS.md`

Every audit statement used was re-read on a crop and in the hardware reference / data sheet first;
evidence and addresses are in `CONVERTERS.md` (sections 1, 2, 5) and in the heads of the two files.

- **`src/board.inc`** (own copy of `ic705_dsp.inc`, used by dsp_rx): DPI_P01..P04 are inputs with no SPI
  or flag signal routed to them (was ICOM's master set-up: P01 and P04 driven); SRU2_PIN2 sources LOW
  for the open-drain TWI pins; `RBT_CS_IF` (FLAG8) is an input until a command word 02 selects FPGA
  route 2, then driven high, never low, released by any other route; `SCS_ATT` stays low because that
  is ICOM's idle level of a latch strobe (ICOM's code, `12d0be`), `SCS_DAC` / `SCS_ADC` high, `DACTLS` low;
  HSK1 stays an input until the link listens.
- **`src/boot_kernel.asm`** (own copy, used for all three programs by `build.sh --kernel`): SYSCTL =
  0x600000 before the first FLAGS write, as ICOM's kernel does, so that HSK0 is really driven on ball
  DATA2 (the FLAG2 ball is not connected).
- **Codecs and amplifier**: PDN low, PDN_CODEC2 high, dummy command, IC301's 14 registers; PDN_CODEC1
  high, dummy, IC251's registers; speaker-on writes; only then AFOS high (TPA0211 SHUTDOWN: low = shut
  down, TI SLOS275E p.3). The TWI transmit FIFO is flushed before each write (the old code lost the
  write after the unacknowledged one).
- **Checks** (`check.sh` step 9, `tools/pincheck.py`, runner option `--pinlog` from `src/pin_hook.h` in
  the patched runner copy): `pin_kernel` (3 programs), `pin_static` (driven DPI / DAI pins, SPI off),
  `pin_flags` (level and direction of every flag net in every FLAGS state), `pin_handover`, `pin_audio`
  (AFOS low until the last codec write). Each fails on the old kernel / the old set-up (tried).
- **Not changed, on purpose**: the copied examples `ic705_dsp.inc` / `boot_kernel.asm` (provenance);
  dsp_min and dsp_radio therefore still have the old pin set-up and are NOT for a radio. The same two
  defects exist upstream in the emulator repository (`tools/sharc/examples/`).
- **Documents corrected**: `docs/ref/sharc.md`, `sharc_core.md`, `ak4951.md` (so `sha256sum -c
  PROVENANCE.sha256` now reports these three as changed), `CONTRACT.md`.
- **Could not be done**: the AD9266 and AD9704..07 data sheets could not be downloaded (analog.com reset
  / timed out); everything depending on them is tagged unverified in `CONVERTERS.md`. NJG1650 truth
  table, AK4951 PDN timing: not looked up; the waits in `board.inc` are [G].

Not done here: a run against open705's own firmware-main (needs the emulator; other agents work
there), and the DSP debugger (lives in QEMU only).

## Gaps to a program that could replace ICOM's for RECEIVE

1. **Codec and amplifier bring-up.** Done in dsp_rx (ICOM's order, both codecs, AFOS last; AFOS pin and
   polarity settled). Open: the waits around PDN are guesses; no audio path to IC301; AFOS is not
   switched with the speaker route (word 02 bits 9..8) as ICOM does.
2. **Converters.** The ADC / DAC / attenuator control lines are only held at ICOM's idle levels and
   nothing is sent. What ICOM sends is now known (`CONVERTERS.md` section 2: 12 words to the "ADC" and 2
   to the "DAC" once per boot, power words on receive / transmit changes, an attenuator byte at run
   time). Whether reception works without them is still unknown; `CONVERTERS.md` sections 4, 6, 7 give
   the options (recommended: bit-banged, SPI peripheral never enabled) and the measurements.
3. **AGC.** One fixed time constant; word 23 byte 0 (time-constant index) and word 00 bit 8 (AGC off)
   ignored. (RF gain, word 23 byte 1: done in dsp_rx as the AGC's maximum gain.)
4. **Filters per mode.** dsp_radio: one 1.5 kHz low pass for everything. dsp_rx: done per words 20 / 21
   and 11 (11 classes); open: shape bit, PBT, notch (25), NB (24), NR (46), de-emphasis, 43 (CW pitch).
5. **S-meter level reply.** dsp_rx: 5.08 steps per dB, word 27 and hold honoured, in-band power; open:
   noise word only in FM and not measured, no overload flag, S0 row (61) not reproduced, HW calibration.
6. **Command-word set.** dsp_radio acts on three opcodes of about thirty; dsp_rx on 01, 11, 20, 21, 22,
   23 (byte 1), 27, 44, 50. Open: route (word 02), 00 function bits (AGC off, NB, NR, notch), 24, 25,
   46, 51 / 52 (stored only), WFM audio, side tone.
7. **Delivery.** No writer / backup / restore for IC553 region 1 in firmware-main.
8. **Start-up robustness.** HSK1 release depends on the FPGA frame clock; PLL written without
   the bypass sequence. (SRU2 pin routing: fixed in dsp_rx, see above.) Between the FPGA's switch to
   route 2 and our FLAG8 drive, `RBT_CS_IF` is held high only by internal pull-ups (`CONVERTERS.md` 5).

## Proposed next three work items

Each is small and has a pass / fail check in the standalone runner. New sources go to
`ifdsp/src/`; the copied examples stay as they are (provenance).

1. **`rx0`: safe skeleton with codec bring-up.** Copy dsp_radio into `src/rx0.asm` +
   `src/board.inc`. Changes: no SPI signal on DPI P01-P04 (decode `SRU2_*` against the hardware
   reference, keep `RBT_CS_IF` high by FLAG8); HSK1 released from the core timer; PLL with the
   bypass / wait sequence; ICOM's codec order for IC251 and IC301 with an explicit dummy command;
   FLAGS mirrored to a memory word after every change.
   Checks: ROM boot and identity as today; check 7 (SPI never a master); `--ak`: both codecs log
   the full register set, pin 20 shows the tone; the FLAGS mirror (`--dw`) shows TXFS low and
   the chip selects high for the whole run; HSK1 goes high with no frame clock.
2. **Command words and S-meter.** (Done in `src/dsp_rx.asm` except the items named in section 1.5 of
   CONTRACT.md; the checks are `tools/rxcheck.py`, not `--cmds` replays alone.) Replay the exact `ifdsp on` sequence of M_IFDSP.md section 3
   with `--cmds`. Implement: hold (bit 0: audio off, level 0, noise 0), gate, mode table of
   firmware-main (0B = FM, 04 / 05 RTTY as SSB with word 11, 0F muted), word 27 as a gain before
   the meter, words 50 / 52, a noise measurement for FM / AM (power above the audio band).
   Checks: with `--tone` at the level of S9 the reply field is 252 +/- 3 with `27004A00` and 0
   with `2700..00` or hold; +60 dB gives 558 +/- 10; no reply class other than 1 and F; every
   word of the sequence leaves the link answering.
3. **Filters and AGC.** (Filters done in dsp_rx, `gen_rx_tables.py`; AGC time constants and AGC off are
   open.) Pass band from words 20 / 21 (coefficient sets generated by
   `gen_tables.py` for the widths firmware-main sends: SSB 3.0 / 2.4 / 1.8 k, CW 1200 / 500 /
   250, AM 9 / 6 / 3 k, FM 15 / 10 / 7 k), BFO from word 11, AGC time constant from word 23 and
   off by word 00 bit 8.
   Checks: `demod_check.py` extended with out-of-band cases (tone 500 Hz outside the edge at
   least 40 dB down), AM and FM cases, AGC: output within 3 dB for -100 .. -40 dBFS input,
   decay time within 20 % of the table value, AGC off = linear.

Before item 2 can be trusted on hardware, item 1's guesses need the measurements of CONTRACT.md
section 3; those are a firmware-main / hardware session, not work in this directory.

## Safety rules for any program of ours

1. **Never enable the SHARC's primary SPI as a master** (`SPICTL` master bit, `SPIFLG`,
   `SPIBAUD` stay untouched; the boot kernel uses the slave receiver only), and never drive
   DPI_P01..P04 or pull `RBT_CS_IF` low (`check.sh` step 9). ICOM's image contains flash program and
   erase routines on this bus (`CONVERTERS.md` 2.2): never copy its SPI code. firmware-main keeps
   the FPGA in boot select 2 during operation (word 02, field `A0`), which is the route ICOM's
   program uses to reach flash IC553 with that SPI: a bug there could erase or overwrite the
   FPGA bitstream and both DSP programs. `check.sh` step 7 tests this on every run; keep it
   passing and extend it to every new program. If a measurement shows that the ADC needs this
   SPI, stop and review the design first (chip selects, FPGA route), do not just enable it.
2. **Start from ICOM's FLAGS value** (`0x2FEBFEE9`: ICOM's steady value with HSK0 and HSK1 low) and
   change single bits with a stated reason. dsp_rx starts with `0x2AA9FEE1` (`src/board.inc`): HSK1 and
   `RBT_CS_IF` inputs, PDN_CODEC1 / 2 and AFOS low; TXFS low, `SCS_DAC` / `SCS_ADC` high, `SCS_ATT` and
   `DACTLS` low throughout. FLAG0 and FLAG15 stay inputs.
3. **Receive only** until the transmit path is reviewed: SPORT2 A (DFX_TXIF) is not enabled, TXFS
   is not raised, the DAC lines are not touched, words 58 / 59 and the transmit bits of words
   00 / 22 are ignored even if they arrive.
4. No write to IC553 from the DSP side, ever; region 1 is written only by a reviewed
   firmware-main tool that first saves ICOM's region and can put it back (project rule: ICOM's
   firmware must be restorable in full).
5. Emulator first: a program goes to a radio only after `check.sh` passes and it has run with
   firmware-main on the main live emulator; the first upload to a radio only with the owner watching.
