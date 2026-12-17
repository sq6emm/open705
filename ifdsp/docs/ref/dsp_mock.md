# IF-DSP mock (IC-705 fw 1.40): what the emulated DSP sends and does

Date 2026-11-22. Code: `qemu-machine/src/fake_dsp.c/.h` (DSP state, status words),
`rspi2.c` (RSPI3 "705-dsp" link, `/machine/dsp` QOM properties), `ssif.c` (speaker stage),
`scripts/live_view.py` (receiver row). Builds on `dsp_squelch_audio.md`.
Tags: [C] = proven by code, a schematic, or a live experiment; [G] = inference.

The real IF-DSP cannot run (no code, no RF), so the mock plays its part on the CPU <-> DSP
links. It models what the DSP would send and do. The main firmware is not patched and guest RAM
is not written. All verification below reads guest RAM only with QMP `pmemsave` while the VM is
stopped, and uses CI-V and the front-panel inputs.

## 1. Hardware: what is wired where (IC-705 Service Manual)

| Item | SM page | What it shows |
|---|---|---|
| Block diagram | p.77 | IC202 IF-DSP, IC602 DV-DSP, IC521 FPGA. Two buses from the CPU go to **IC202**: `DSPCK/DSPR/DCSR`, `DCX_REC/DCX_LAN/DCX_FMT/DSPX/RTD/HSK0/HSK1` and `DRESD/DCR_PLAY/DSPCK/DCSX/DCSR/DSPR`. The `DSP_CK/DSP_STB/DSP_SO/DSP_SI/DSP_DEMP/DSP_REQ` and `DRESDD/DSP_PD` bus goes to **IC602 (DV-DSP)**, not to the IF-DSP. |
| Main CPU sheet | p.85 | RZ/A1H port 7: `HSK1` = P7_7 (ball K2), **`HSK0` = P7_6 (K3)**, `DRESD` = P7_5 (J1), `DCX_FMT` = P7_10, `DSP_PD` = P7_14. `DCIN` = P7_8 sits on the same column, which is known from earlier work, so it anchors the reading. The IF-DSP serial port is `DSPCK/DSPCS/DSPR/DSPX`. |
| IF-DSP sheet | p.81 | IC202 pins `HSK0`/`HSK1` (via R217/R218, 22 Ω), `RTD` (R219), `DRESD`, and `PDN_CODEC1`. **`AFOS` is an IC202 pin.** It drives the AF amplifier's shutdown. IC251 AK4951 (codec) takes `SCL/SDA` from the DSP's I2C, `DAX_DET1` (I2S from the DSP) → `SPP/SPN` → IC271 TLV9002 (buffer) → IC273 TPA0211 (AF power amp, SHUTDOWN pin) → speaker. |
| DV-DSP sheet | p.84 | IC602 with `DSP_SO/SI/DEMP/REQ/PD`, `DRESDD`. |

Consequences [C, schematic]:
- The RSPI3 link the firmware drives in `FUN_20118e68`/`FUN_2011913c` is the **IF-DSP** port
  (`DSPCK/DSPCS/DSPR/DSPX`). Its data-ready line, PPR7 bit6 (P7_6), is **HSK0** from IC202. The
  `DSP_REQ`/`DSP_DEMP` lines belong to the DV-DSP and are not part of this mock.
- Speaker volume and muting are **IF-DSP outputs**: the DSP sets the codec volume over its own I2C
  and switches the amp with AFOS. The CPU only sends control words (section 4). So the mute and AF
  gating belong in the mock's speaker stage, not in a CPU-pin model.

## 2. Status-word handshake (goal 1) [C]

The CPU-side FSM (state byte `0x20380b26`):
- **State 1 (write a command):** sent only while HSK0 is low.
- **State 3 (read):** if HSK0 is already high, it flushes directly (`FFFFFFFF`, state 6).
  Otherwise it sends `80000000` (request, state 4), arms timer 0x209, and in state 5 checks
  HSK0. If HSK0 is high it flushes; if not, it gives up.
- **State 6:** the word clocked in during the `FFFFFFFF` frame goes to `FUN_20118fa4` (the
  classifier). Classes 1, 2 and 8 end the read and set the fresh flag `0x204987b0`, after which
  `FUN_2011e024` unpacks the table at `0x20498770`.

Before this work HSK0 was raised only for a pending class-F identity reply, so every status read
timed out and the table stayed zero.

Model (`fake_dsp_frame_word` / `fake_dsp_frame_done` / `fake_dsp_ready`):
- A `80000000` frame sets `req`, which means the DSP loads its next slot word and raises HSK0.
- The `FFFFFFFF` frame shifts that word out and drops `req`.
- HSK0 = `req` OR (identity reply pending).
- Frames that carry no requested word (command writes, the request frame itself) repeat the
  last word and consume nothing, so a C0/C3 change is never lost in a frame the CPU discards.
- Command latency (2 frames) and slot priorities are unchanged.

Result: the class table holds `1:10xx0000` and `f:f0303030`, the fresh flag toggles, the
S-meter field (+0x376) and the noise value (+0x2fe) follow the DSP, and the identity check still
passes (no "wrong version" modal). Regression (`p5`, same script on the old and new build):
- boot to main in ~11 s;
- 7 `0x44` beep words for MENU/EXIT;
- CI-V band changes 7.000 / 145.500 / 433.500 / 14.000 MHz read back correctly;
- power-off by POWER hold: LEDs off after ~1 s.

All of these behave the same before and after the change. All Reset uses the same shutdown routine
and was not driven separately.

**Identity / version replies (0xE0) [C].** The CPU asks six halves, `0xE0000000 | rec<<1 | half`
(rec 0 DSP Program, 1 FPGA, 2 DSP Data). Each answer is class F: three ASCII chars in bytes 2..0
and the hex value of the 4th char in the low nibble of byte 3; the CPU stores it as "x.yz" + two
digits in the slab 0x203e1b30 (record at +0x10 / +0x1d / +0x2a, even half first, odd half at +6).
The mock now sends exactly the words Icom's DSP Program 3.06 sends on the SHARC model
(`RZA1H_IFDSP=sharc`, docs/research/sharc_core.md), i.e. the stock `dsp.image.bin` region tags:

| Record | Tag | Even (checked: FUN_200799d8, SD updater) | Odd (shown on SET > Others > Information > Version) |
|---|---|---|---|
| DSP Program | `30601120` | f0333036 → 3.06 | f0313132 → **1.12** |
| FPGA | `30001010` | f0333030 → 3.00 | f0313031 → **1.01** |
| DSP Data | `30001000` | f0333030 → 3.00 | f0313030 → **1.00** |

The Version screen (screen 0x114) copies slab +0x16, +0x23, +0x30, i.e. the odd halves; the old
mock sent "0000" there, so the screen showed 0.00. `tools/tests/versions.py` checks the slab and the
screen with the mock and with `IFDSP=sharc` (both give the same slab bytes).

## 3. Class-1 word: S-meter and noise squelch (goals 2, 3)

Layout, as unpacked by the CPU [C]:

| bits | meaning |
|---|---|
| 31..28 | class 1; **9** = class 1 with the ADC-overload (OVF) bit 31 set (see `fpga_scope.md`) |
| 27..26 | 0 = plain; **2 = noise-sample word** |
| 25..16 | S-meter (also read from noise-sample words) |
| 15..8 | (noise words) sample sequence: one measurement per 2 ms (500/s, Icom's program). The CPU pushes `(seq - last)` samples, at most 9, into its noise IIR |
| 7..0 | (noise words) noise measurement: pure noise 81 on average, spread 35..123 (about ±18 rms), 0 when quieted (Icom's program, `fmnoise_probe.py`; was 0..0x40 in the first model, see §8.1) |

**S-meter calibration** (measured: `smeter-raw` swept, read back with CI-V `15 02`, HF band,
shipped cal data) [C]:

| field | 0..32 | 64 | 96 | 128 | 192 | 256 | 320 | 384 | 448 | 512 | 576 | ≥608 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| CI-V 15 02 | 0 | 1 | 22 | 42 | 82 | 122 | 147 | 172 | 198 | 223 | 248 | 255 |

The CI-V scale is 0 = S0, 120 = S9, 241 = S9+60. Inverting it gives the DSP's reading per dB:
3.55 steps/dB below S9 and 5.08 above, with S9 (−73 dBm) at field 253. The mock uses that law, so
a given `signal-dbm` shows the right S-units on screen and over CI-V on HF.

The VHF/UHF calibration rows were not measured. The same law is used there, so S9 = −73 dBm on
every band [G]. **Superseded by section 8**: the S-meter now goes through the front end and the
RX total-gain byte (opcode 0x27), the law below −83 dBm changed, and V/UHF S9 is −97 dBm.

**Noise.** The band noise floor is `noise-dbm`, default −130 dBm, which reads S0 with ±1 dB
jitter (the field wanders by about 50..64). The squelch sample follows the FM quieting law:
0x40 at SNR ≤ 0 dB, falling linearly to 0 at SNR ≥ 20 dB. It is sent only while the demodulator
(opcode `0x22` bits 23..16) is AM 0x0a, 0x0b, FM 0x0c or DV 0x10. These are the codes the CPU's
`FUN_20118d10` accepts. Other modes send plain words, and the CPU uses its fixed value.

**RF gain** (opcode `0x23` bits 15..8, see below) lifts the S-meter floor to about S9+6 at RF = 0,
like the real radio's gain-reduction indication [G for the exact amount].

Verified (`p4`; LED = sub `led-state` bit0):

| Condition | squelch / LED |
|---|---|
| FM, SQL 77 (noise squelch), no signal | **closed, LED off** |
| FM, SQL 77, −110 dBm | open |
| FM, SQL 77, −125 dBm (SNR 5 dB) | open |
| FM, SQL 150 (S-meter squelch), −110 dBm | closed |
| FM, SQL 150, −90 dBm | open |
| AM / LSB / CW, SQL 77 | open (stock: noise squelch applies only to FM/DV/AM-AIR) |
| LSB, SQL 150 | closed without signal, opens at −60 dBm |

The S-meter bar on the LCD tracks `signal-dbm` (S9 at −73 dBm, +20 dB at −53 dBm).

## 4. Control words found (CPU → DSP) [C, by stepping each control over CI-V, `p6`]

| word | meaning |
|---|---|
| `01xxxxxx` bit 11 | **AF unmute / squelch open**: `01845e50` open, `01845650` closed. It follows every squelch decision, in all modes. Bit 0 is the receiver hold: the CPU sets it around every band / mode / gain change (`..51`, the words, `..50` about 5 ms later) and for as long as the synthesizer is out of lock (UNLK, main P0_4 low at 25 MHz and above: `vu_tx.md` 2.4), and clears it once the change is done and the PLL is locked. While it is set Icom's DSP program reports level 0 and noise 0 and its class-1 sequence byte stands still (`1800xx00`). It is NOT a V/UHF band flag: tuned and locked on 145.0 / 433.0 MHz the stock word is `01845e50` / `01845650` [C, 2026-12-06, `tools/tests/sharc_unlock_mute.py`, `tools/diag/vurx_probe.py`: `/machine/synth force-unlock` makes stock send only `01845e51` and CI-V 15 02 reads 0000; lock back: `01845e50`, the level returns]. (The earlier reading "1 whenever the receiver is tuned to V/UHF" came from runs before the LMX2571 lock model, when UNLK always read unlocked above 25 MHz.) On the real board this is what drives AFOS / the DSP mute [G for the pin, C for the word]. |
| `50 aa bb cc` | **AF level.** cc = AF setting 0..255 (CI-V 14 01). aa/bb = per-channel attenuation: 0x80 for AF ≤ ~90, 0x65 at 128, 0x61 at 131, 0x5f at 133, 0x2e at 200. Examples: AF 0 = `50808000`, AF 200 = `502e2ec8`. The knob (knob-afrf) sends the same words. `51808064` and `52808033` are probably the other outputs (USB/BT, line); not traced. |
| `23 00 rr xx` | **RF gain** rr (CI-V 14 02): `2300ff..` max, `23006400` = 100. The low byte changes with mode (07 in SSB, 00 in FM). |
| `22 mm mm 13` | demodulator: 00 USB, 01 LSB, 02 CW, 0a AM, 0c FM |
| `43 00 pp 00` | CW sidetone, pp = pitch/10 Hz (`43003c00` = 600 Hz at boot) |
| `44 tt 00 00` | key beep, tt = pitch/10 Hz, `44000000` = off |
| `45 c0 XX 80` | SPEECH phrase XX, one word about every 96 ms; `45800000` = stop |

## 5. Speaker stage (goal 4) and DX_REC

`ssif.c` `ssif_rx_audio()` makes the receiver output from the `/machine/dsp` stimulus:
- **SSB/CW:** band noise shaped to 300..2700 Hz, plus the carrier as a beat note. The pitch is
  `tone-hz`, or 1 kHz in SSB, or the sidetone pitch from 0x43 in CW. AGC limits the total at
  0.25 rms. RF gain attenuates before the AGC.
- **AM:** like SSB, but the carrier is silent unless `tone-hz` modulates it (50 %).
- **FM/DV:** a limiter. The noise level follows the same quieting law as the squelch samples, and
  `tone-hz` is the modulation.
- **Gating and level:** the output is gated by 0x01 bit 11 (squelch open), with a 4 ms ramp
  (bit 0 was used as a mute before and silenced every V/UHF mode; see `dv_dsp.md`). It is scaled by AF: `AF/255 × 10^((6 − 0.25·att)/20)`. The real codec law is unknown
  [G]. This model keeps the knob continuous: AF 0 is silent, AF 128 ≈ −25 dB, AF 200 ≈ −14 dB.
- The squelched, pre-volume demodulator output also feeds **DCX_REC L** (SSIF0 RX). The CPU's RX
  ring 0x204014a2 (voice recorder, audio scope) therefore sees the received audio: peak 11616
  with a CW beat note, 0 with the squelch closed. With the speaker chardev present, the 7300-era
  default `af-tone` (1 kHz) is off on the 705. An explicit `RZA1H_AF_TONE` or `af-tone` still
  adds to it.
- **CW sidetone:** a sine at the 0x43 pitch while 0x43 bits 23..16 ≠ 0. The keying word was not
  observed because the key/PTT path is another session's work, so the gate bit is [G].
- **SPEECH stand-in:** each `45 c0 XX 80` plays an 80 ms tone at 300 + 20·(XX & 0x3f) Hz. The
  real clips are in the DSP's flash, coded with an unknown codec. Verified: the SPEECH key gives
  9 phrase tones (`9c 14 11 15 18 39 15 3a 02`), and beeps still sound.

Measured on the speaker stream (`p7`; dBFS rms, 1.5 s windows):

| condition | level | content |
|---|---|---|
| USB AF 200, no signal | −33.5 | hiss |
| USB AF 200, S9 / S9+53 | −19.7 | 1 kHz (AGC) |
| USB AF 128, no signal | −51 | |
| USB AF 0 | silent | |
| USB RF 50 | −74 | hiss; meter floor ~S8, CI-V 107 |
| SQL 150, no signal | silent | LED off |
| SQL 150, −60 dBm | −19.7 | LED on |
| FM SQL 77, no signal | silent | LED off |
| FM SQL 0 | −21 | white noise |
| FM −120 dBm + 1 kHz | −23 | partial quieting |
| FM −100 dBm + 1 kHz | −19.7 | clean tone |
| AM −80 dBm + 1 kHz | −25.7 | tone |
| CW −80 dBm | −19.7 | 600 Hz |

## 6. Properties (`/machine/dsp`, the RSPI3 device)

| property | type | meaning |
|---|---|---|
| `signal-dbm` | int32 rw | carrier at the antenna; ≤ −200 = none (default) |
| `noise-dbm` | int32 rw | band noise floor, default −130 (S0) |
| `tone-hz` | uint32 rw | audio on the carrier (AM/FM modulation, SSB beat pitch); 0 = default |
| `smeter-raw` | int32 rw | ≥ 0 forces the S-meter field (calibration), −1 = model |
| `noise-raw` | int32 rw | ≥ 0 forces the noise sample (0..255), −1 = model |
| `smeter`, `noise` | uint32 ro | last values sent |
| `demod` | uint8 ro | DSP demodulator code (0x22) |
| `status-reqs` | uint64 ro | `80000000` requests answered |
| `rx-status` | str ro | FP705_RXDSP receiver state: decoded mode/BFO/passband/shape/taps, AGC, notch, ANF/NR/NB, in-band level, noise sample, guest time, host µs per guest second (§10) |

`/machine/fpga` (RF scene, §10.2): `signals` (scene spec), `noise-dbm` (band noise in 2.4 kHz,
the scene's own floor; `/machine/dsp noise-dbm` writes it too), `iq-file`, `iq`, `iq-rate`,
`iq-centre-hz`, `iq-fs-dbm`; chardev `rfiq` = live IQ stream.

The live view no longer uses this mock (2026-11-23): it always runs Icom's DSP program on the
SHARC model (`RZA1H_IFDSP=sharc`, thread mode). Its "Station at the antenna" row (on/off, level
with S-units, modulation carrier / CW / USB / LSB / AM / FM, offset from the dial, AM/FM tone,
band noise) writes the RF scene: the station as a relative scene signal in front of the free
signal list (`/machine/fpga signals`) and `/machine/fpga noise-dbm`. It does not touch
`/machine/dsp`. Saved in `livestate/rx.json`, applied at every QEMU start.

## 7. What remains (see also §9.6, §10.5)
- Class 0/2/7/8 status words still hold their init values. Their meanings are partly known from
  the unpacker (C0 bit15/8/5/4 flags, C2 bits 23..16 → +0x34c, C7 → +0x3af/+0x3b0) but not their
  sources. C4 (class 8, "burst") is never sent.
- TX meters (Po/SWR/ALC) and PTT were dropped from this task; the main session models the TX
  analog chain.
- CW sidetone keying word, and the AF law for the 0x50 attenuation bytes.
- Real speech clips (DSP Data blob codec).
- ~~VHF/UHF S-meter calibration rows; DV mode not exercised.~~ Done in section 8. Still open:
  the HF/50M S0 default rows, the real P.AMP2 gain, and the third gain byte per band (+0x10e,
  +0x111, +0x114, +0x117: never sent as 0x27 in USB with any preamp; probably another mode/path).
- The band scope / waterfall (SSIF3 R packets) and OVF are in `fpga_scope.md` (fake_fpga.c FP705_SCOPE).

## 8. S-meter fidelity: front end + RX total gain (opcode 0x27) — FP705_SMTR [C]/[G]

Date 2026-11-22. Code: `fake_dsp.c` (`rx_total_gain_db`, `rx_internal_dbm`, `smeter_raw`,
`rxcal_command` target), `rz_a1h.c` (`adjhw_frontend_db`). Test: `tools/tests/smeter.py`.

**What the CPU sends [C, live, `RZA1H_DEBUG=dsp`]**: on every band/preamp change the stored RX
total-gain byte (adjust block +0x10c…) goes to the IF-DSP as `27 00 gg 00`:

| tuned | PRE OFF | P.AMP1 / PRE | P.AMP2 |
|---|---|---|---|
| 7.1 / 21.1 / 24.9 MHz | `27004a00` | `27003700` | `27003700` (same byte as P.AMP1) |
| 25.1 / 28.5 / 50.1 / 70.2 MHz | `27003800` | `27003100` | `27003100` |
| 90 / 118 / 146 MHz (also FM, DV) | `27007200` | `27003700` | – |
| 435 MHz | `27006800` | `27004100` | – |

So 25…75 MHz use the 50M bytes: the IF-sampling range of the SM spec ("25 ~ 199.999999 MHz down
conversion IF sampling") rather than the HF direct-sampling bytes. The firmware's default block
(0x202d78f4, = `settings_705_off.bin`) holds S-meter rows HF 61/252/558, 50M 57/249/552,
VHF 117/213/519, UHF 111/195/500 (S0/S9/S9+60 raw) and gain bytes 4a 37 20 / 38 31 26 /
72 37 2d / 68 41 2d.

**The SM procedure (5-9…5-11)** sets the byte so that the SSG reference gives a fixed reading:
HF and 50M PRE OFF and PRE1 both at −73 dBm; VHF PRE OFF and PRE both at −97 dBm; UHF PRE OFF at
−87 dBm (the level left from Tuned-BPF 1) and PRE at −97 dBm. Then the S-meter rows are taken at
S0/S9/S9+60 = HF −97/−73/−13, 50M −95/−73/−13, V/UHF −120/−97/−37 dBm. The receiver spec
(SSB 0.11 µV on 144/430 with the preamp) is consistent with V/UHF reading S9 at −97 dBm.

**Superseded 2026-11-22 (review fable_review.md #5, section 6 there):** Icom's program applies
0x27 as a LINEAR factor (sharc_core.md 7.6). Now: internal level = DSP input + per-band DDC gain
(`rx_ddc_cal_db`, fitted to the stock preamp-off bytes) + 20 log10(byte/74) (byte 0 = mute, the
program's power-on value); calibration byte = 74 x 10^((target − ref)/20); front end 50M preamp
+1.2 dB, VHF LNA +6.3 dB, UHF LNA +14.1 dB; HF P.AMP1/2 stay +10/+16 dB, so the default block
reads S9+7.4 / S9+13.4 at −73 dBm with P.AMP1/2 (Icom's DSP: +7.9 / +13.9). The tables below are
the old model's.

**Old model** [G: the IF-DSP code is not available; every constant is fitted to the default block]:
- DSP input = antenna level + analog front end (`adjhw_frontend_db`): HF ATT −20, P.AMP1 +10,
  P.AMP2 +16 dB (unchanged); 25…75 MHz conversion gain +9 dB and P.AMP1/2 +3.5 dB there; V/UHF
  path VHF −6 dB, UHF −11 dB, LNA (VPRES/UPRES) +29.5 dB; plus `rx-gain-error-db`.
- Internal level = DSP input + (byte − 74)/2 dB (0x4a = 0 dB, 0.5 dB steps). Before the first
  0x27 the gain is 0 dB.
- Calibration (opcode 0x6b): the path field bits 7..2 (0x1f HF/50M, 0x0b V/UHF) is read as the
  target in 0.5 dB steps: −73 dBm-equivalent on HF/50M, −83 on V/UHF; byte = 74 − 2·(ref − target).
  Why −83: the default S9 rows of VHF/UHF (213/195) and of HF/50M (252/249) are 9…11 dB apart on
  the DSP scale, and 0x1f − 0x0b = 20 half-dB steps.
- Raw field (`smeter_raw`): 253 + 5.08·(L + 73) for L ≥ −83 (unchanged above S9), and
  202 + 3.9·(L + 83) below. The V/UHF default rows fit this exactly (S9+60 at −23, S0 23 dB below
  S9). The HF/50M S0 rows (61/57 at −97/−95 dBm) would need 8 steps/dB below S9, which no single
  monotonic law can do together with V/UHF; with the default rows HF −97 dBm reads about S4 (the
  SM's S0 adjustment fixes it, as on a real unit whose rows are measured).

**Consistency check — ADJUST MODE on a nominal emulated unit** (`adjsweep.py rxhf rxv rxu`):

| item | result | default |
|---|---|---|
| HF Total Gain PRE OFF / PRE1 | 4a / 36 | 4a / 37 |
| 50M Total Gain PRE OFF / PRE1 | 38 / 31 | 38 / 31 |
| VHF Total Gain PRE OFF / PRE | 74 / 39 (after the BPF items) | 72 / 37 |
| UHF Total Gain PRE OFF / PRE | 68 / 41 | 68 / 41 |
| HF S0 / S9 / S9+60 | 147 / 254 / 562 | 61 / 252 / 558 |
| 50M S0 / S9 / S9+60 | 158 / 249 / 562 | 57 / 249 / 552 |
| VHF S0 / S9 / S9+60 | 113 / 208 / 510 | 117 / 213 / 519 |
| UHF S0 / S9 / S9+60 | 111 / 205 / 502 | 111 / 195 / 500 |

Before this change the 50M byte came out 0x4a (default 0x38), VHF 0x7b, UHF 0x66/0x42, and the
V/UHF S-meter rows 134/219/506 and 137/215/505.

**Superseded 2026-11-22 (fix pass 3): the raw law below S9.** Icom's program on the SHARC model
(`tools/diag/sharc_smeter_sweep.py`, preamp off, stock block) has one slope, 5.08 raw steps per
dB, from the noise floor to S9+60: HF 14.1515 MHz −110/−97/−87/−83/−73/−53/−37 dBm =
71/132/182/202/253/355/436; 50M the same within 2; VHF 146.0215 −110/−97/−73/−37 = 150/212/333/517;
UHF 435.0215 PRE OFF −110/−97/−87 = 81/142/192. The 3.9 steps/dB below −83 dBm below was wrong;
`smeter_raw` now uses 5.08 everywhere. Consequence for the rows: the default S9 and S9+60 rows and
the V/UHF S0 rows (on the noise floor at −120 dBm) fit Icom's law, the HF/50M S0 rows 61/57 do not
(they sit near −111 dBm). With the default block HF −97 dBm therefore reads CI-V ~44 with Icom's
DSP too (mock 45); the SM's S0 adjustment stores the unit's own reading (HF 131, 50M 141) and then
−97 / −95 dBm read S0. `smeter.py` checks both: the default block against Icom's law through the
default rows, then runs the SM's twelve S-meter items in ADJUST MODE and checks every SM point.
(The SHARC model clips its IF at −23/−13 dBm on HF/VHF: raw 873/902 there, a model artefact of
the IF level, not Icom's law.)

**Old normal operation, default block** (`smeter.py`, USB, CI-V 15 02; expected = SM levels):

| | −110 | −97 | −87 | −73 | −53 | −37 | −13 dBm |
|---|---|---|---|---|---|---|---|
| HF 14.15 PRE OFF | 24 | 54 | 77 | **118** | 161 | 194 | 239 |
| HF P.AMP1 | 23 | 56 | 77 | **122** | 161 | 194 | 243 |
| HF P.AMP2 | 36 | 68 | 99 | 135 | 173 | 208 | 254 |
| 50M PRE OFF / P.AMP1 | 25 / 27 | 57 / 55 | 81 / 79 | **123 / 121** | 161 | 193 / 195 | 245 |
| VHF PRE OFF / PRE | 46 / 42 | **111 / 104** | 134 | 163 / 166 | 204 | 236 / 235 | 255 |
| UHF PRE OFF | 2 | 69 | **125** | 152 | 190 | 224 | 255 |
| UHF PRE | 58 | **122** | 142 | 171 | 211 | 245 | 255 |

S9 (120) is within ±3 dB on every band and preamp: −73 dBm on HF/50M, −97 dBm on VHF/UHF, −87 dBm on
UHF with the preamp off (the 10 dB lower SM reference). Before: VHF/UHF −97 dBm read 0060…0079
(about S5), −73 dBm read S9+7…S9+12 against the V/UHF rows. P.AMP2 reads its extra gain (+6 dB in
the model) because the firmware sends the P.AMP1 byte for it. ATT now lowers the reading by 20 dB.

**DV / squelch** (`dvsm.py`, 145.5 MHz, old → new build): FM noise squelch (SQL 77) closed with
no signal, open at −125 dBm (unchanged; SNR-based). S-meter squelch SQL 180: −97 dBm closed →
**open** (now S9), −110 dBm closed (both). DV station (`/machine/dvdsp rx-dbm`) −80 / −97 / −110 dBm:
CI-V 15 02 = 0126 / 0062 / 0002 → **0151 / 0103 / 0041**, RX LED on and the call decoded in all
cases; idle 0000, LED off. (dv_dsp.md quoted 0127 at −80 dBm; that is now S9+17.)
`merged.py` (14.1 MHz, P.AMP1 on by default): −73 dBm → 0123, −53 → 0160 (before about 0120 / 0160),
FM RX LED as before.

## 9. Transmit chain on sample streams — FP705_TXDSP [C]/[G]

Date 2026-11-22. Code: `qemu-machine/src/fake_dsp_tx.c/.h` (new file, own 48 kHz virtual-time
timer, 10 ms blocks), hooks in `fake_dsp.c` (class-0/class-2 status), `ssif.c` (USB MOD / BT /
DR_AF L inputs, monitor into the speaker, anti-VOX level), `rz_a1h.c` `pa_update` (PA driven by
the envelope). Probes: `tools/tests/dspmap.py` (every 1A 05 item and the 14/16 levels and
switches, RX or `TXSWEEP=1` in TX), `tools/tests/txprobe.py` (per-mode TX words, CW keying with
timestamps). Test: `tools/tests/txdsp.py`.

### 9.1 What the CPU sends for TX [C]
The 705's command-word builder is **FUN_2011b120** (27-word table set up by FUN_2011af08: opcodes
00 01 02 11 13 20 22 23 24 25 27 40 41 42 43 44 45 46 50 51 52 57 58 59 61 62 71), struct
0x203e1b30. Each line below was confirmed by stepping the setting over CI-V; most TX words are
only (re)sent while transmitting.

| word | field | meaning, how found |
|---|---|---|
| `00` ctrl | bit 23 | TX (also makes the DSP answer class-2 instead of class-1 status words) |
| | bit 21 | **carrier on**: CW key down from the CPU's keyer (`00a10516`/`00800516` at the dot rate: 60 ms at keyer 20 WPM, 25 ms at 48 WPM), or the tuner tune carrier (+0x368) |
| | bit 16 | CW key (0x20380b39, FUN_2011b7e4) |
| | bit 15 | **RTTY FSK space** (0x20380b3a = RTTY TX bit +0x265 XOR polarity +0x71, or +0x72) |
| | bit 20 / 19 | TX CTCSS tone encode / TX DTCS encode (FM, `00900510` / `00880510`) |
| | bit 11 | RTTY; bits 10 + 4 TX audio/RF path (`00800510` in SSB/AM/FM TX) |
| | bit 2 / bit 1 | **MIC input muted / USB MOD muted**: RX `..06`, SSB TX with DATA OFF MOD = MIC,USB `..10`, MOD = USB (1A 05 0118 = 01) or DATA mode `..14`, CW/RTTY `..16` |
| `22` | 23..16, 15..8 | modulator: 00 USB, 01 LSB, 02 CW, 03 CW-R, 04 RTTY, 05 RTTY-R, 0a AM, **0b FM-N**, 0c FM, 10 DV |
| | 3..2 / 1..0 | **SSB TX bandwidth**: low cut 100/200/300/500 Hz, high cut 2500/2700/2800/2900 Hz (CI-V 16 58: WIDE `..13` = 100–2900, MID `..19` = 300–2700; 1A 05 0019/0020/0021 hold the WIDE/MID/NAR pairs as nibbles 0x30/0x12/0x03); 5..4 = 1A 05 0253 |
| `40` | 23..20 | **speech compressor level** 1..10, 0 = off (CI-V 16 44 on; 14 0E 30 → 1, 128 → 5, 200 → 8) |
| | 19..15 / 14..10 | **SSB TX tone bass / treble** (1A 05 0017 / 0018), 3 × setting, 15 = flat; 9..5 / 4..0 RX tone (0002/0003) |
| `42` | 17..9 / 8..0 | RTTY mark (f − 1000)/5 Hz, shift /5 Hz (1A 05 0050 / 0051: `4201c222` = 2125/170) |
| `43` | 14..8 | CW pitch (f − 300)/5 Hz (bits 23..16 are never set by the builder) |
| `57` | 23..16 / 15..8 | **VOX gain / anti-VOX gain** as a threshold byte (14 16 / 14 17: setting 128 → 0x2b, 30 → 0xce) |
| `58` | 7..0 | **mic gain** = the 0..255 setting; **0 when the MIC is not a MOD source** (DATA mode, MOD = USB) |
| | 23..16 | **USB MOD level** (1A 05 0116: 128 → 0x64, 30 → 0x17, i.e. the setting × 200/255) |
| `59` | 7..0 | **monitor level** (16 45 on: `59000080`, 14 15 30 → 0x1e; 0 = off); with MONI on the CPU also keeps 0x01 bit 11 (speaker unmute) set in TX |
| `61` | 23..16 | **CTCSS tone index** in the 50-tone list (88.5 Hz = 8, 100.0 Hz = 12) |
| | 9 / 8..0 | DTCS polarity / code as octal digits (023 → 0x013) |

Not found: the CW rise-time and sidetone-level settings (no word in RX or SSB TX), the meaning of
0x58 bits 15..8 (0 so far), 0x02 (`020001a2..a6`, mode-dependent), 0x62/0x71.

### 9.2 What the DSP reports for TX [C]
- **VOX is detected by the DSP.** Class-0 bit 5 → +0x338 (voice), bit 4 → +0x339 (anti-VOX)
  (FUN_2011e024). FUN_20115ae4 turns them into 0x20380af0 bit 5 (voice and no anti-VOX trip,
  the anti-VOX trip held for 0x13 passes); FUN_20115bb8 returns it to the TX-source arbiter
  FUN_201095f8, which raises TX source 0x4000 while VOX is on and keeps it for the VOX delay
  (+0x6ed × 10 + 2 passes). The VOX on/off switch sends nothing to the DSP: the detector always
  runs. **In a VOX transmission the CPU opens only the MIC path** (ctrl `00800512`: bit 1 = USB
  MOD muted, `58000080`: USB MOD level 0, with DATA OFF MOD = MIC,USB), so VOX is a microphone
  function: USB MOD audio is not transmitted under VOX, and the model's detector listens to the
  MIC (or the BT headset) only.
- **COMP meter** = class-2 bits 23..16 (→ +0x34c, FUN_200b5b5c, ~8.5 counts/dB). In TX the CPU
  reads class-2 words because ctrl bit 23 selects them.

### 9.3 Model [G for every constant]
Per 48 kHz sample:
1. **Sources.** MIC = `/machine/pa mic-level` tone at `mic-hz` (default 1500 Hz) plus an
   optional second tone `mic2-level`/`mic2-hz`, plus chardev **`micin`** (s16le 48 kHz mono,
   full scale = 4.0 mic units); mic units: 1.0 = 15 mVrms at the jack, the SM's 30 mVrms JIG tone
   = 2.0, and a tone of level L has peak L. A connected BT headset replaces the MIC (BTMOD).
   USB MOD = chardev `usbmod` samples, BT = `btmod`, **DR_AF L** = the CPU's SSIF0 TX left words
   while ctrl bit 23 is set (voice TX memory, WLAN remote TX audio), reconstructed like the
   speaker path's 3.6 kHz FIR, gain 9.28 (the CPU zero-stuffs 8/16 kHz sources and scales them by the rate, so one gain fits both; level from Icom's program, fable_review.md fix pass 3 follow-up).
2. **MOD selection and levels:** `MIC × mic gain/128 (if ctrl bit 2 clear) + USB × level/100 (if
   bit 1 clear) + DR_AF L`.
3. TX tone (low shelf 300 Hz, high shelf 2 kHz, 2 dB per step), **compressor** (fast-attack /
   ~100 ms release level follower, up to 2 dB × level of gain, peaks levelled to 0.55, soft clip),
   **TX band-pass** (4th-order HP/LP: SSB per TBW; AM 200–2800 Hz; FM 300–3000 Hz).
4. **Modulator → complex baseband z** (ring of 4096 samples, chardev **`txiq`**): SSB = analytic
   signal (63-tap Hilbert, LSB conjugated), scaled so 0.7 = full drive at DRIV 153 (the FP705_ALC
   law); AM = carrier × (1 + m), 0.7 = 100 %; FM = exp(jφ), peak deviation 5 kHz (FM-N 2.5 kHz)
   with a 0.9 × limiter, CTCSS at 10 % of peak deviation, DTCS as the 23-bit Golay word at
   134.4 bit/s; CW = raised-cosine keying envelope (4 ms edges, 10–90 % = 2.4 ms) on ctrl bit 21;
   RTTY = FSK with the mark on the displayed frequency (0 Hz) and the space one shift below
   (ctrl bit 15; above for RTTY-R), as the advanced manual's RTTY figure and Icom's DSP (idle
   mark at 0.0 Hz of DFX_TXIF, `tools/diag/tx_apc_probe.py`) have it (was ±shift/2, review E9); DV/tune =
   carrier.
5. **Monitor**: the processed TX audio × 0x59 level into the speaker mix; the CW sidetone is made by the
   speaker stage (ssif.c, FP705_FEAT) on the same keying bit 21; DR_AF L + R (voice recorder / Voice TX memory on R, WLAN on L) both feed the TX chain.
6. **Status**: VOX = peak of the MIC / BT headset input (as it arrives, before the CPU's TX
   levels) above 10^((byte × 0.25 − 60)/20), 100 ms release; anti-VOX = speaker level above the anti-VOX
   threshold and above the VOX level; COMP meter = smoothed gain reduction × 8.5.

**PA** (`pa_update`, every 20 ms in TX): `fake_dsp_tx_envelope()` gives the peak and the mean
|z|² of the last 20 ms. SSB: available PEP = 10 W × (peak × DRIV/153)², the ALC holds the PEP at
the POCV set point (ALCL 220 counts per dB of excess, as before), mean power = PEP × mean/peak².
Carrier modes: P = POCV carrier × |z|². Supply limit, SWR fold-back and ID-APC as before; Id from
the mean power. **FORL/REFL go through a peak detector** (instant attack, 150 ms decay), so the
Po meter reads near PEP on voice while `po-mw` is the mean (a thermal wattmeter) and the new
`pep-mw` the peak envelope power.

### 9.4 API and properties
- C: `fake_dsp_tx_iq(float *iq, size_t n)` = the last n (≤ 4096) baseband samples, interleaved
  I/Q, |z| in drive units (SSB) or relative to the carrier; `fake_dsp_tx_envelope()`;
  `fake_dsp_tx_c0_bits()` / `fake_dsp_tx_c2_word()`; `fake_dsp_tx_push(src, x)` for inputs.
- Chardevs: `micin` (in, s16le 48 kHz mono), `txiq` (out, s16le I/Q pairs at 48 kHz, full scale
  = |z| 2.0).
- `/machine/pa`: `mic-level`, `mic-hz`, `mic2-level`, `mic2-hz` (rw), `pep-mw`, `dsp-tx` (state
  line: mode, keyed, peak, mean², compression, VOX bits, input levels) (ro).

### 9.5 Results (`txdsp.py`, 14.1 MHz USB unless stated)
| check | result |
|---|---|
| two-tone 700 + 1900 Hz, 0.5 + 0.5, RF power 100 % | PEP 10.0 W, mean 4.5 W (0.45), Po meter 226, ALC 53; envelope beats to 0.02 of peak |
| same at RF power 50 % | PEP 4.7 W |
| 1.5 kHz tone 0.6, mic gain 30 / 128 / 200 / 255 | ALC 0 / 0 / 44 / 81, PEP 0.4 / 7.4 / 10 / 10 W |
| syllabic two-formant USB MOD audio, COMP off → level 200 (8) | mean 209 → 1465 mW, COMP meter 42 |
| VOX on, 1 kHz MIC tone 0.4, no PTT | TX keyed by VOX in ~0.3 s, released ~3 s after the tone stops (VOX delay); USB MOD audio alone does not key it |
| FM 29.6 MHz, repeater tone 100.0 Hz | demodulated txiq: 500 Hz deviation at 100 Hz, nothing at 88.5 Hz / 1 kHz |
| CW, semi break-in, dot paddle held 1.2 s | keyer 20 WPM: 60 ms dots; speed 255: 25.5 ms = 47 WPM; rise 2.4 ms |
| RTTY TX (idle) | carrier at 0 Hz = mark on the displayed frequency (was +85 Hz until 2026-11-23) |

### 9.6 What remains
- RTTY space keying (ctrl bit 15) is modelled but not exercised end to end: the firmware sends
  it from its RTTY TX memory / USB keying, which no test drives yet.
- CW rise time and sidetone level (settings not found in the words), the real compressor and
  VOX curves, the FM limiter and pre-emphasis, the AM modulation law: all [G].
- 0x58 bits 15..8, the BT/WLAN MOD level words, DATA MOD with other sources.

## 10. Sample-based receiver: RF scene + IF-DSP chain — FP705_RXDSP

Date 2026-11-22. Code: `rfscene.c/.h` (what is on the air), `rxdsp.c/.h` (the IF-DSP receive
chain), hooks in `fake_dsp.c` (class-1 S-meter / noise sample), `ssif.c` (speaker, USB AF, BT,
LAN, DX_REC and DCX_FMT get the demodulated audio), `fake_fpga.c` (band scope and OVF read the
scene), `rspi2.c` (`/machine/dsp rx-status`). Test: `tools/tests/rxdsp.py`; opcode probe:
`tools/tests/dspops.py`.

The list-based model of §3/§5 (a power sum per passband and a synthesised beat tone) is replaced
by a receiver that works on samples: the RF scene is rendered as complex baseband around the
tuned frequency and goes through the filter, notch, AGC and demodulator that the CPU's command
words select. The CPU interface is unchanged (same status words, same opcodes, no firmware or
RAM changes); everything behind it is free modelling [G].

### 10.1 How the receiver settings reach the IF-DSP [C, `dspops.py`, RZA1H_DEBUG=dsp]

Each RX control was stepped over CI-V (USB A) with the DSP command words logged after each step
(14.100 MHz unless noted). The firmware computes the passband itself (filter width, PBT, IF
shift, CW pitch are all folded into one word); the DSP gets edges, not knob positions.

| opcode | layout | evidence |
|---|---|---|
| `0x20` **IF passband** | bit 23 = shape SOFT (0 = SHARP), bit 22 = lower-side (inverted) passband, bits 17..8 = low edge L: `lo = (L − 640) × 12.5 Hz`, bits 7..0 = high edge H: `hi = H × 25 Hz`. Edges are audio frequencies from the BFO carrier point. | USB FIL1/2/3 `20828078` / `2082986c` / `2082b060` = 0..3000, 300..2700, 600..2400 Hz; width index 10/20/31/40 (600/1600/2700/3600 Hz) = 1200..1800, 700..2300, 150..2850, −300..3300 (always centred on 1500 Hz). SHARP `20026884`. PBT inner 0/64/192/255 → `2002683c`, `20026860`, `2002b084`, `2002f884`: PBT moves one edge each (CCW lowers hi by up to W/2, CW raises lo by up to W/2); outer likewise. LSB `2042..`, CW `2042983c`, CW-R `2002983c`, RTTY `2042d088`, RTTY-R `2002d088`. AM FIL1/2/3 `200118b4` / `20019078` / `2002083c` = ±4500 / ±3000 / ±1500 Hz. |
| `0x21` **narrow / FM preset** | bits 19..8 = passband centre × 1.6 (0.625 Hz units), bits 5..0 = width / 50 Hz (1..10 = 50..500 Hz); FM: bits 5..0 = 0x27 / 0x1d / 0x17 for FIL1/2/3 (15 / 10 / 7 kHz). The last of 0x20/0x21 sent is in force. | SSB idx 0 / 9 = `21096001` / `2109600a` (centre 0x960/1.6 = 1500, 50 / 500 Hz); CW idx 0 = `2103c001` (centre 600 = pitch); RTTY FIL2 `210dd20a` (centre 2211 = 2125 + 85, 500 Hz); FM `21000027` / `2100001d` / `21000017`. |
| `0x11` **BFO offset** | bits 12..0, 13-bit two's complement, Hz | CW `11000258` (+600), CW-R `11001da8` (−600), CW pitch 300/900 → ∓300/∓900; RTTY `1100084d` (+2125 = mark), RTTY-R `11001709` (−2295 = −(mark + shift)); AM `11000000`. |
| `0x00` **function bits** | bit 6 manual notch, bit 8 AGC on (0 = AGC OFF, time constant 0), bit 11 RTTY, bit 12 auto notch, bit 13 NR, bit 14 NB | base `00400106`; ANF `00401106`, MN `00400146`, NR `00402106`, NB `00404106`, AGC OFF `00400006`, RTTY `00400906`. |
| `0x23` **AGC + RF gain** | bits 15..8 RF gain, bits 7..0 AGC time-constant index 0..12 = 0.1, 0.2, 0.3, 0.5, 0.8, 1.2, 1.6, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0 s | SSB FAST/MID/SLOW `2300ff02` / `..07` / `..0c` (0.3 / 2.0 / 6.0 s); CI-V time constant 5 → `..04`; CW MID `..03` (0.5 s), AM MID `..0b` (5 s), FM `..00`; RF gain 128 → `23008002`. |
| `0x25` **manual notch** | bits 17..16 width (2 WIDE, 1 MID, 0 NAR), bit 23 sign, bits 15..0 frequency / 5 Hz (audio, from the BFO point) | position 0/64/128/255 → −1040 / 220 / 1500 / 4040 Hz (`258100d0`, `2501002c`, `2501012c`, `25010328`); width `2502..`/`2501..`/`2500..`. |
| `0x46` **NR level** | bits 3..0 = level 0..15 | CI-V 0/128/255 → `46000000` / `..08` / `..0f`. |
| `0x24` **NB** | bits 7..0 level, 15..8 width, 19..16 depth | level 0/128/255 → `24078000` / `..80` / `..ff` (depth 7, width 0x80 = menu defaults). |
| `0x43` | CW sidetone pitch (§4) | follows the CW pitch (`43003c00`). |
| `0x22` | demodulator (§4); byte 0 = 0x13, 0x19 with DATA on; FM FIL2 = mode 0x0b | `22000019` USB-D. |

Not found: RTTY mark/shift as separate words (the mark comes as the 0x11 BFO, the shift only
implicitly through RTTY-R's 0x11 = −(mark + shift)); `0x42` (`4221c222` RTTY, `4201c222` AM) and
`0x02` (`020001a4..a6` on mode changes) are not decoded. Twin PBT and IF shift never reach the
DSP as positions.

### 10.2 RF scene (`rfscene.c`)

Signals at the antenna: `FREQ:DBM[:BW][:KIND/key=val...]` separated by `;` or `,` (QOM
`/machine/fpga signals`, env `RZA1H_RFSCENE`; the old `F:L[:B]` list is the same syntax: a bare
`BW` is band noise). Kinds: `carrier`, `cw/wpm=/text=` (Morse, 5 ms raised-cosine edges, `_` =
space), `usb`/`lsb` (synthetic voiced speech: syllables, gliding pitch `f0=`, two formants; or
`wav=` a WAV/.au file), `am/tone=/m=`, `fm/tone=/dev=/ctcss=`, `rtty/text=/baud=/shift=` (ITA2,
1.5 stop bits, continuous-phase FSK, mark = FREQ), `noise` (band noise of BW), `pulse/rate=`
(impulse noise for the NB), `dcf77`, `eczas` (time signals, below). Signed FREQ = offset from the dial. All modulation is a closed-form
function of guest time (or a precomputed loop), so any consumer renders the same air:
`rfscene_render(tap, centre_hz, fs, t0, n, iq, noise)` gives `|iq|² = mW`.
- Time signals (2026-12-06; `tools/tests/timesig.py`, `timesig_rx.py`):
  - `77500:-60:dcf77[/pm=1]`: DCF77. Carrier at 15 % for 100 ms (0) / 200 ms (1) from each second,
    none in second 59; the 59-bit frame of the minute that follows in German legal time (EU
    summer-time rule; Z1/Z2, A1 in the hour before a change, A2 in the hour before `leap=`,
    weather bits and the call bit 0, BCD fields with P1–P3). `pm=1`: PTB's phase code, ±13°
    (`pm=15.6` for PTB's present figure), 512 chips of 120 carrier cycles from 200 ms, register
    x⁹+x⁵+1 from zero (first chips 0000 0100 0110 0001), inverted in seconds 0–9 and for a 1 in
    seconds 15–58 [G: second 59 not inverted, a 0 chip = phase lead, 0.5 ms amplitude edges].
  - `225000:-40:eczas[/am=1]`: e-CzasPL as in GUM's frame description v1.0: a 96-bit frame at
    50 bit/s from the start of every 3 s slot (`every=9` etc.: only slots whose count is a
    multiple of every/3): 0x5555, 0x60, 101, the count of 3 s periods since 2000-01-01 UTC (the
    slot's start, most significant bit first), TZ (1 = CET, 2 = CEST), LS/LSS (`leap=`, `lss=1`,
    in the 7 days before), TZC (in the 6 days before a change), SK (`sk=`), scrambling with
    0x0A47554D2B, RS(15,9) over GF(16), CRC-8. A 0 bit = carrier phase −32° (`deg=`) from the
    idle / 1 phase, linear 18.6 ms slews (`ramp=`) starting at the bit edge; the second is the
    start of the first slew. `am=1` adds the broadcast programme as AM (voice stand-in, or
    `tone=`; depth `m=`). The bit order of the count and the RS parameters are not in GUM's
    paper; they are the reference receiver's (sq6emm/eCzasPL-TimeReceiver225kHz
    `Firmware/src/core/frame.c`), whose host build decodes the scene's output (test item 5).
    Not generated: the "start sequence 0x680C" the paper mentions, other services' frames.
  - Time base: UTC = guest time + an offset fixed when the list is set: the host's UTC at that
    moment, or `utc=2026-03-29T00:58:50Z` (also `20260329T005850Z`, POSIX seconds) = the time on
    the air at that moment; `err_ms=N` makes the signal N ms late. The seconds are exact at the
    antenna; a receiver's audio is later by its own filter delay (mock IF-DSP, USB AF, measured by
    `timesig_rx.py`: 43.5 ms in CW FIL1, 8.3 ms in USB FIL1). The signal runs on guest time:
    a machine that runs slower than real time falls behind the host clock by the time it lost
    (the code and the audio stay consistent with each other); setting the list again re-anchors
    a host-time signal, while a `utc=` signal keeps running across a new list (set `none` in
    between to restart it). A leap second is only announced; the 61-second minute is not sent.
  - `/machine/fpga iq-dump` = `path,centre=HZ,fs=HZ,t0=S,n=N` writes N rendered samples (f32le
    I/Q, no band noise) from guest time t0: the test's access to the scene without a receiver.
- Band noise: `/machine/dsp noise-dbm` (dBm in 2.4 kHz, default −130) is the 14.15 MHz value;
  it rises 28.6 dB/decade towards LF (ITU-R P.372 quiet rural slope; 80 m ≈ +17 dB) and stays at
  the reference above (a first version dropped 12 dB towards V/UHF, below kTB at 2 m: unphysical,
  and it made a −128 dBm FM station quiet enough for TSQL in `feat_tone.py`) [G]. The receiver adds its own noise, −133 dBm in 2.4 kHz
  at the DSP input, referred to the antenna through the front end (ATT raises it 20 dB, the
  preamps/LNA lower it) [G].
- External IQ: `iq-file` = `path[,rate=R][,centre=HZ][,fs-dbm=D][,f32]` (s16le or f32le I/Q,
  looped, follows guest time) or a live stream on chardev `rfiq` (e.g. TCP; format from
  `RZA1H_RFIQ="rate,centre[,fs-dbm][,f32]"` or the `iq-rate` / `iq-centre-hz` / `iq-fs-dbm`
  properties); shifted and windowed-sinc resampled to the consumer's centre and rate. Status:
  `/machine/fpga iq`.
- Compatibility: `/machine/dsp signal-dbm` / `tone-hz` become a scene carrier at the old
  position (USB +tone, LSB −tone, else on the dial; AM/FM modulated by tone-hz), through the
  V/UHF BPF / IF-trap gain as before; the DV station (`/machine/dvdsp`) is an FM stand-in on the
  dial. The band scope (fake_fpga.c) and OVF read the scene.

### 10.3 Receive chain (`rxdsp.c`)

48 kHz complex baseband at the dial → NB (blank samples above a threshold set by the NB level
over the running mean magnitude; width/depth from 0x24) → mix to the passband centre and
decimate to 12 kHz (128-tap FIR) → channel low-pass = the 0x20/0x21 passband (Blackman with a
4 % transition for SHARP, Hann with 15 % for SOFT; up to 1023 taps; redesigned on change) →
manual notch (complex pole-zero at the 0x25 frequency, 40/80/160 Hz) → S-meter detector (20 ms
power average with peak hold decaying per the AGC time constant) → AGC (instant attack, recovery
20 dB per time constant, max gain = the old hiss level −130 dBm → 0.06 rms reduced by the RF
gain; AGC OFF = max gain and clipping) → product detector at the BFO offset (SSB/CW/RTTY), AM
envelope (carrier-referenced AGC) → auto notch (NLMS line enhancer, error output) / NR (NLMS
enhancer output mixed by the 0x46 level) → 4× polyphase interpolation to 48 kHz. FM (0x0b/0x0c)
and DV: channel filter at 48 kHz (15/10/7 kHz), arctangent discriminator, 3 kHz de-emphasis-like
low-pass, 300 Hz high-pass (CTCSS), 3 kHz deviation = the old 0.25 rms level. Noise squelch: the
discriminator power above the 3 kHz low-pass against the same measured on pure noise through the
current filter (self-calibrated on every filter change); 12 dB of quieting → sample 0. AM keeps
the old SNR law, computed from the measured in-band power.

Outputs: the audio replaces `ssif_rx_audio`'s synthesis (gating by 0x01 bit 11, AF volume, BT
routing, USB AF / LAN / DX_REC line levels unchanged), and also feeds DCX_FMT L (SSIF3, the
per-mode demodulator output). RTTY / RTTY-R: an FSK demodulator on the demodulated audio (mark
tone = the 0x11 BFO offset, space 170 Hz above; two mixers with 60 Hz low-passes; squelch: tones
≥ 50 % of the audio power, in-band SNR ≥ 10 dB, 3 dB hysteresis held 4 ms [G]) gives the RTD decision; `dsp_feat.c`
drives P0_5 from it (`rxdsp_rtty_level(now)`: the decision's transitions are time-stamped in guest time, because the block-wise DSP can run a few ms ahead of the CPU and an early edge garbles the CPU's mid-bit UART sampling; the first version without this printed `JEEJSED STATUON` for `REVERSED STATION`). Its scripted station (`/machine/dspfeat rtty-text`,
`rtty-dbm`, `rtty-offset-hz`, `rtty-reverse`) is a live-keyed continuous-phase FSK signal in the
scene (`rfscene_set_live_fsk`: mark at the offset from the dial, space 170 Hz below), so a
mistuned, weak or reversed station fails the way it would on the air, and a scene `rtty` signal
prints on the decode screen too. (ssif.c's 7300-era FSK detector on P8_7 is ignored on the 705,
where P8_7 is the POWER key.) The class-1 S-meter field is the
detector's antenna-referred power through the unchanged §8 law (front end, 0x27 byte, RF-gain
floor; the old ±1 dB random jitter is dropped, the measured power carries real noise). The DSP runs lazily on the QEMU main loop in 2.5 ms blocks up to the
current guest time, pulled by the speaker tick and the status-word reads (no per-sample timers).

### 10.3a Receive frequency, DCX_FMT and the FM station's signalling (after merging RIT / TSQL)

- **Receive frequency**: the chain is centred on `fake_fpga705_rx_hz()`, the FPGA DDC tuning word
  over the FP link (HF: the RF itself; V/UHF: the IF anchored to the dial), because RIT travels
  only there, not in the IF-DSP's 0x13 dial word. Relative scene signals and the `/machine/dsp`
  carrier stay referred to the dial, so RIT moves the passband over the air (`feat_ritsplit.py`:
  a station 3.6 kHz up comes in with RIT +2.5 kHz, 1.1 kHz beat).
  `fake_fpga705_rx_hz()` now also re-anchors its IF anchor when the DDC word jumps by more than
  20 kHz: the CPU's 0x13 can reach the DSP before the sub-CPU's FP-link frame, and an anchor
  taken on that edge kept the previous band's DDC word (`smeter.py`: after HF 14.15 → 52.02 MHz
  the receiver sat ~11 MHz off, S-meter 0 on the whole 50 MHz band).
- **DCX_FMT L in FM**: the discriminator output in the sub-audible band (2 × 1-pole 250 Hz, 500 Hz
  deviation = 0.1 FS, the level dsp_feat.c verified against the CPU's decoders), queued at most
  2048 samples (~40 ms) behind the air. The CPU's own CTCSS resonator and DCS slicer
  (features.md §5) decode the station from it; dsp_feat.c's synthetic DCX_FMT generator is only
  used without this receiver. In the other modes DCX_FMT carries the demodulated audio. (With the
  full 0..3 kHz discriminator output, i.e. the 1 kHz modulation 6× stronger than the tone, the CPU
  decoded neither CTCSS nor DCS.)
- **The station's tone / DCS** (`/machine/dspfeat ctcss-dhz`, `dtcs-code`, `dtcs-reverse`) are
  attributes of the `/machine/dsp` carrier in the scene (`dsp_feat_station_tones()` →
  `rfscene_set_compat()`): the CTCSS sine and the DCS NRZ (134.4 bit/s, 23-bit Golay word,
  continuous phase) deviate the FM carrier by ±500 Hz. Scene FM signals take `ctcss=88.5`,
  `dcs=023`, `dcsinv=1`. Below quieting the tone drowns in discriminator noise by itself.

### 10.4 Verification (`tools/tests/rxdsp.py`, USB AF :50708, 14.100 MHz, preamp off)

| item | result |
|---|---|
| CW FIL2 (500 Hz): carrier on the dial / 400 Hz off | 600 Hz pitch at −3 dBFS / 200 Hz tone −56 dB |
| CW-R: dial carrier / +200 Hz | 600 / 800 Hz (USB side; CW normal is LSB side, firmware default) |
| CW keyed text (30 WPM) | 10 ms rms spread 58 dB (clean keying, 5 ms edges) |
| USB: +1 kHz / −1 kHz carrier | −3.0 / −88 dB; LSB the reverse −3.0 / −71 dB |
| +2.8 kHz carrier: FIL1 3.0k / FIL3 1.8k SOFT / SHARP | −3.0 / −65 / −108 dB |
| twin PBT inner fully CCW, +2.6 kHz carrier | −86 dB (centre −3.0) |
| manual notch (pos 128 = 1500 Hz) on a +1500 Hz carrier | −6.5 → −98 dB; a weaker +700 Hz carrier stays (AGC raises it) |
| auto notch, steady +1200 Hz over SSB voice | −10 → −43 dB |
| NB, impulse noise (−45 dBm clicks, 80/s) over a −100 dBm carrier | tone-to-total −9 → +3 dB |
| AGC (FAST): −100 / −40 dBm carrier | −3.3 / −3.0 dB; AGC OFF: −125 / −95 dBm = −11 / −0.4 dBFS rms (clipping) |
| AGC FAST recovery −50 → −110 dBm | −44 dB just after, −4 dB after 0.6 s (20 dB per time constant) |
| FM 1 kHz tone, 3 kHz deviation, −90 dBm | 1 kHz −4.5 dB, 2.5 kHz −71 dB; noise sample 0 with signal / 63 without |
| RTTY RYRY on the mark frequency | 2125 Hz −24 dB, 2295 Hz −20 dB, 1500 Hz −88 dB; RTD (P0_5) 71 edges in 2 s |
| SSB voice stand-in | syllabic envelope (20 ms rms spread 54 dB vs 4 dB for noise) |
| S-meter, −73 dBm scene carrier (not the compat carrier) | CI-V 118..121 |
| IQ file (96 kHz, tone 11.234 kHz above 14.090 MHz) / TCP `rfiq` stream (12 kHz above) | 1234 Hz / 2000 Hz tone at −3 dB, spurs < −100 dB |

Regressions (final build, after merging main's dsp_feat.c), against the pre-change build where
it printed values: `smeter.py` PASS, worst diff at/above S9 14 units (HF/50M S9 within +1..+2,
V/UHF −4..+3 as before; VHF −97 dBm reads 106 on both preamp settings = the §8 law without the
old random jitter, base 104..111), `merged.py` −73/−53 dBm = 0119..0123/0160..0162
(base 0121/0160), FM RX LED off/on as before; `usbaud.py` hiss 0.12 / S9 0.50 rms (base 0.10 /
0.50); `scope.py` PASS; `tx.py`, `dvtx.py`, `dv14.py`, `adj.py` identical; `t_btaudio.py` (now `tools/netmock/t_bt_audio.py`) BT AF
rms 0.50, BT PTT (its final log copy fails the same way on the base build); `feat_rtty.py` 9/9
(RTD now from this demodulator, station in the scene), `feat_cw.py` 7/7, `feat_recorder.py` 5/5,
`rxdsp.py` 23/23.
After merging main's RIT / tone-squelch work (ef1add3): `feat_tone.py` 13/13 (TSQL from the
station's CTCSS on the scene carrier, DTCS 023, T-SCAN 123.0 Hz, no opening without quieting),
`feat_ritsplit.py` 10/10, `feat_recorder.py` 5/5, `feat_rtty.py` 9/9, `feat_cw.py` 7/7,
`rxdsp.py` 23/23, `smeter.py` PASS (14), `merged.py` 0121/0162, `scope.py` PASS when run alone
(0.74 / 0.82 s; it measures a layout time and failed at 1.8–2.3 s while 4–9 emulators ran in
parallel on a loaded host).

**Cost** (`tools/tests/rxperf.py`, busy scene: SSB voice, CW, RTTY, FM, a noise band; speaker and
USB AF drained): the receiver takes 6–9 ms host time per guest second on a quiet host, ~13 ms
under heavy load (< 1.5 % of a core; `rx-status host_us_per_s`). Free-running
(`-icount shift=3,sleep=off`), started together with the pre-change build: **1.88× real time**
vs the base's 3107 / 3006 DSP status words per second (new ≈ 0.97 × base). On a host loaded by
~60 other containers a lone run gave 1.38×, so compare only concurrent A/B runs. `align=on` (as
the live view): guest/wall 1.00 at 68 % of one core (FINDINGS "Performance": 70 % before).

### 10.5 Open
- AGC hang, the real AGC/meter time laws, filter shape factors (SHARP/SOFT), NB/NR/ANF
  algorithms and the receiver noise figure per path are modelled, not measured [G].
- The 0x42 and 0x02 words; RTTY mark/shift menu items (only seen through 0x11); the 0x21 bits
  23..20; the DSP's CTCSS-detect report bit (dsp_feat.c `tsql-bit`, not found).
- (Done, FP705_SCOPEFFT) the band scope renders the scene with `rfscene_render()` and FFTs it,
  and OVF uses the rendered composite: fpga_scope.md §9.

## Probe scripts
`p1`..`p8` (boot/table, S-meter sweep, squelch matrix, control-word stepping, regression, audio
measurements, SPEECH) were run from a local work tree (not published) in `q705dsp-*` containers. The base
build used for the A/B regression was a local checkout of the emulator.

### 8.1 FM noise measurement (fix pass 3, 2026-11-22)

Icom's program on the SHARC model (`tools/diag/fmnoise_probe.py`, 145.5 MHz FM, SQL 0x77) sends
one noise measurement per 2 ms (sequence +500/s) and on pure noise a mean of 81 with a wide spread
(35..123); with a carrier: −125 / −121 / −119 / −117 / −115 / −112 dBm = 73 / 54 / 33 / 17.5 / 5.3 /
0.1 on average (RX LED from −121 dBm). The mock sent 0..0x40 (pure noise 0x40, ±1) and advanced
the sequence on every class-1 word (~1600/s). With that, feat_memscan.py's
ΔF check failed then ("stays at 145.490 MHz"); that check read the frequency over CI-V, which
aliases with the scan's 50 ms steps (see fable_review.md, follow-up of 2026-11-23), so it did not
prove the old byte stopped the scan. The noise statistics match Icom's DSP at full rate
(`tools/diag/c1seq_probe.py`: mean 82.8, sd 18.1, lag-1 correlation 0.02). Now: `fake_dsp_fm_noise_mean()` maps
the receiver's quieting (dB) to Icom's mean, `rx_update_c1` draws one measurement per 2 ms of guest
time (gaussian, ~18 rms on noise, less as the mean falls) and advances the sequence by the number
of 2 ms periods. The AM noise sample uses the same scale [G].

### 8.2 Speaker: AF GAIN law and recorder playback (2026-11-23)

Measured with Icom's program on the SHARC model (`tools/diag/spk_probe.py`, 14.2 MHz USB, S9
carrier, 1 kHz beat on the speaker = DAX_DET1 L through the AK4951 D/A gain the program sets;
the USB AF line level stays fixed):

| AF | 16 | 32 | 64 | 96 | 128 | 160 | 192 | 224 | 255 |
|---|---|---|---|---|---|---|---|---|---|
| Icom's DSP | 0.0034 | 0.0108 | 0.053 | 0.158 | 0.358 | 0.683 | 0.836 | 0.870 | 0.879 |
| old mock | 0.0011 | 0.0022 | 0.0044 | 0.0067 | 0.0193 | 0.068 | 0.137 | 0.180 | 0.223 |
| mock now | 0.0034 | 0.0108 | 0.053 | 0.158 | 0.357 | 0.682 | ~0.87 | ~0.87 | ~0.87 |

About AF^2.8 in the middle of the travel, then an output ceiling near 0.88 with an almost
sinusoidal waveform (a gain reduction, not clipping). The old mock (AF/255 x a 0.25 dB/step
attenuator from the 0x50 attenuation byte) read 25 dB low at AF 128. `ssif.c` `spk_af_gain`
(table over the mock's 0.354 pre-volume S9 level, log-log interpolated, AF^2.9 above 160) and
`spk_limit` (peak envelope, soft ceiling) now follow it.

Recorder playback (DR_AF -> DSP -> speaker) follows the AF GAIN too; the old mock played it at a
fixed level whatever the AF. Icom's DSP, 1 kHz on the speaker over 1 kHz in the WAV:
`feat_recorder.py` at AF 128 0.755 (WAV 0.490 -> 0.370), slope AF 64 / 128 / 255 = 1 : 3.8 : 15
(about AF^1.9, shallower than the receiver's law) [coarse, +-2 dB: the played tone is slightly
off 1000.0 Hz in both DSPs (the 8 kHz file replayed into the 48 kHz link), so a long Goertzel
at exactly 1 kHz reads a "drifting" level; `feat_recorder.py` now searches 900..1100 Hz on
0.2 s]; at the default AF it plays at ~0.003, so the old `feat_recorder` check
(> 0.05 at the default AF) failed with Icom's DSP as well: the test now sets AF 128 and checks
the ratio. Not changed: the WAV level itself (the CPU's recorder: WAV 0.35 from the mock, 0.49
from Icom's DSP for the same S9 beat).

### 8.3 Line outputs, the squelch, the 0x50/0x51 words, the recorder race (2026-11-23)

Measured with Icom's program on the SHARC model (`tools/diag/usbaf_probe.py`, 14.2 MHz USB, S9
beat; `RZA1H_DEBUG=ssif` now prints a once-a-second L-slot level line for SSIF0/3/5 RX and
`RZA1H_DEBUG=sharc` the AK4951 register writes):

| output | Icom's DSP | old mock | mock now |
|---|---|---|---|
| DCX_REC L (recorder, audio scope), peak | 0.493 | 0.354 | 0.494 |
| DCX_LAN L (RS-BA1 / network), peak | 0.495 | 0.708 | 0.494 |
| USB AF, USB AF Output Level 0 / 128 / 255 (1 kHz) | 0.0011 / 0.1117 / 0.3532 | 0.708 fixed | 0.0000 / 0.1116 / 0.3531 |
| SQL 255, no signal: speaker / USB AF / DCX_REC rms | 0 / 0.0068 / 0.023 | 0 / 0 / 0 | 0 / 0.0067 / hiss |
| recorder WAV 1 kHz (same beat) | 0.492 | 0.354 | 0.494 |

- **USB AF Output Level** = `1A 05 0110` (default 0128), sent as **opcode 0x51** `51 80 80 LL`
  with LL = 0 / 0x64 / 0x96 for the setting 0 / 128 / 255. Icom's DSP: about (LL/100)^2.84 x the
  default level; the AF GAIN does not move it (`usb_af_gain`).
- **Squelch:** Icom's DSP squelches only the speaker. DCX_REC, DCX_LAN and the USB AF carry the
  receiver audio (hiss with the squelch closed); the CPU decides for the recorder and the network
  (WLAN AF SQL). USB AF follows the squelch only with "USB AF SQL" ON (`1A 05 0112`, default OFF =
  Open, Basic manual 8-15), which the CPU sends as 0x01 bit 15 [C: CPU; G: that the DSP gates on
  it]. The mock squelched all four before.
- **0x50 = `50 LL RR AF`** [C: Icom's program]. Handler 0x125B75 (jump table DM 0xB2AFA) stores
  the word at DM 0xB2C1E. The AF byte (7..0) goes into the receive-audio parameter block
  (DM 0xB3F3A, FUN 0x1292bc); the two channel bytes (15..8, 23..16) are scaled by 0.7 in
  FUN_sw_0012a7cb together with the 0x51 (IC301) and 0x52 bytes. The program does not write the
  AK4951 volume registers after init (DVL/DVR stay 0x18 = 0 dB): the volume is digital. The CPU
  sends the channel bytes as a function of the AF alone (0x80 for AF <= 96, 0x65 @ 128, 0x41 @
  160, 0x2F @ 192, 0x2B @ 224, 0x28 @ 255, both channels equal; Phones Level and the other
  1A 05 0100..0109 items do not change them), so the measured end-to-end AF law (8.2) already
  contains them; they are not modelled separately.
- **Recorder race (feat_recorder intermittent 0.08 instead of 0.35), root cause in the MTU2 model:**
  the WAV's level was right but its phase jumped by pi (4 or 12 samples at 8 kHz) at random
  moments, in the mock and with Icom's DSP alike. The CPU's SSIF stream buffers (DMAC ch0/3/4,
  750 us each) are polled from the 250 us TGI4A tick (`FUN_20005c48`, TGRA_4 += 8000); the
  DMAC logged pairs of buffer overruns (`RZA1H_DEBUG=dmac`, now with the main CPU's PC: idle in
  WFE) with no CHSTAT read in between, and the tick's TGRA writes showed 2.3 ms gaps (one 16-bit
  wrap of TCNT_4 at 32 MHz). The tick's ISR clears TGFC/TGFD of TSR_4 by read-modify-write
  (`TSR = 0xD2`); when TGFA rose between that read and the write, the model cleared it too,
  because it cleared every flag written as 0. The hardware clears a flag only when 0 is written
  after reading it as 1, so that TGFA stays set. With the lost TGFA the next match came a wrap
  later, two or three stream buffers were dropped and the recording slipped. `mtu2.c` now
  tracks the flags each TSR read returned as 1 and clears only those. A DCX_REC dump at the SSIF
  (`RZA1H_SSIF_REC_DUMP`) is phase-continuous; `feat_recorder.py` checks the WAV for phase jumps:
  20 of 20 mock runs clean after the fix (4 of 5 slipped before; a faster emulated CPU,
  icount shift 2, did not help). Also new, defensive: DCX_REC / DCX_LAN / DR_AF playback queues
  start draining at one block + 96 frames and refill after running dry (`LINEQ_PRIME`, count in
  the ssif level line); this alone did not remove the slips.
- Not changed: BT AF (no headset comparison with Icom's DSP); the mock's no-signal hiss relative
  to the S9 tone (USB AF -21 dB on both, DCX_REC -23.6 dB Icom).

