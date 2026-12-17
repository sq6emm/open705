# M_TX - the transmit chain as ICOM's stock firmware operates it, and the `tx` module

Module files: `main/diag/m_tx.c` (engine, console, protections, LCD page), `main/diag/m_tx_tab.c` (stock band table and
stock default calibration block, generated), `main/diag/m_tx_dsp.c` (raw IF-DSP word sender), `main/diag/m_tx.h`,
tests `emu/diag/test_m_tx.py` (group `m_tx`).

Everything here was worked out and tested in emulation only (Unicorn harness of this tree; the stock firmware
run in the same harness for the reference traces). Nothing was run on a radio. Source of each statement:

- **[T]** = seen in a trace of the stock firmware keying in the harness (adjust-mode RTTY carrier, 100 %, 13.8 V);
- **[D]** = read from the stock firmware's code (decompile), reproduced numerically against [T];
- **[S]** = measured on the real ICOM sub-CPU image in the sub-CPU emulator;
- **[own]** = a choice of this module, not stock.

"Replicated from stock" marks things done only because stock does them.

## 1. Signals

| Signal | Pin / device | Meaning |
|---|---|---|
| PWRS | rail interlock (`rails_get`) | switched supply of RF and DSP boards |
| RESL | P10_6 | high = the RF/PA shift-register outputs and the D/A converters are enabled |
| RXS / VRXS / URXS | P3_13 / P3_14 / P3_15 | receive supplies: HF-50-70 / VHF / UHF |
| SCTXS | P4_9 | transmit request to the sub-CPU, which gates TXS (PC6), VTXS (PC7), UTXS (PC8) |
| RFSTB / PASTB | P6_2 / P6_5 | latch strobes of the RF chain (40 bits) and the PA chain (24 bits) |
| DMSTB | P6_3 | select of IC111 (BH2226): ch1 POCV, ch2 DRIV, ch3 ICCV, ch4 MICBS |
| DPSTB | P6_6 | select of IC131 (BH2226): ch1 FIDV, ch2 DIDV, ch3 VUT1V, ch4 VUT2V, ch5 TRAPV |
| UNLK | P0_4 (input only) | high = PLL locked |
| FORL / REFL / IDL | A/D AN2 / AN3 / AN1 | forward, reflected detector; PA drain current |
| ALC, VDL, THML | sub-CPU analog report (offsets 0x27, 0x29, 0x2B) | ALC voltage, PA supply (53 counts / V), PA thermistor |

PA chain byte 0: `HF_VURS 0x02`, `HF_VUSS 0x04`, band-pass selects (`VUF2S 0x40`, `VUF3S 0x20`); byte 1:
`HTXRS 0x01`, `HTXSS 0x02`, L7..L5 coils; byte 2: L4..L1 coils (reset coil, set coil = next bit up).
All relays are latching: a coil is pulsed, then released.

## 2. The stock sequence

Times are from the stock trace [T]; the right column is what the module does (measured in the harness with
0.25 us timer resolution, 14.1 MHz).

### 2.1 Initialisation (once after power-up in stock; at every `tx on` here)

| Step | Stock | Module |
|---|---|---|
| both chains shifted to zero with RESL low, then RESL high | [D] | same |
| BH2226 set-up words on IC111 then IC131: address 9 data 0, 12 data 255, 15 data 255 (replicated from stock) | [D] | same |
| all 8 channels of both converters = 0 | [D] | same |
| PA `02 55 55`: every relay reset coil (HF_VU to V/UHF, HTX to receive, all low-pass filters out) | 30 ms [T] | 30.7 ms |
| PA `00 00 00` | [T] | same |

### 2.2 Band set-up (receive state on the band)

| t (ms) | Step |
|---|---|
| 0 | RXS high (VRXS / URXS in addition on the bands whose table flags ask for them) |
| +0.7 | RF chain: receive frame of the band (section 4) |
| +0.5 | PA byte 0 = receive value |
| +0.2 | ICCV |
| +0.2 .. | VUT1V, VUT2V, TRAPV (section 6) |
| +0.4 | HF bands (up to 74.8 MHz): PA byte 0 + HF_VUSS (relay to HF) |
| +0.2 | POCV (stock writes it here already, in receive) |
| +1.5 (2.0) | PA + HF_VUSS + LnSS (set coil of the band's low-pass filter) |
| +12 | LnSS released |
| 32 ms after HF_VUSS was set | HF_VUSS released |

On 144 and 430 MHz there is no relay pulse: HF_VU stays on V/UHF from the all-reset, no low-pass relay.

### 2.3 Key-up (RX -> TX)

Stock runs a sequencer in a 500 us tick: state 1 (neither RX nor TX) -> state 2 (transmit, no modulation) ->
state 3 (modulation on).

| Step | Stock [T] | Module |
|---|---|---|
| sub-CPU: frequency frame with TX bit 1, then `FC 02 06 FE` (TX LED) | before the pins | same |
| RXS (VRXS, URXS) low: state 1 | t0 | t0 |
| stay in state 1 at least 7 ticks; from 25 MHz up also until UNLK is high | [D] | 3.5 ms; waits up to 300 ms for UNLK, then gives up [own limit] |
| RF chain: transmit frame | | t0 + 4.3 ms |
| HF: PA + HTXSS (HTX relay set coil); V/UHF: PA byte 0 transmit value if it differs | +1.5 / +0.8 ms | +1.25 ms |
| V/UHF: VUT1V = VUT2V = 255 | +0.9 ms | same order |
| DRIV (FIDV, DIDV if not 0) | +0.4 (HF) / +1.3 ms | +0.6 ms |
| SCTXS high (PSR3 written, then PSR4): state 2; sub-CPU raises TXS (+VTXS / UTXS) | +0.6 .. 1.9 ms | +0.6 ms |
| IF-DSP word `00800902` | with state 2 | same |
| IF-DSP word `00800912` (modulation bit 4): state 3, the carrier | about 4 ms later | 4.1 ms |
| HTXSS released | about 11 ms after it was set | 11.4 ms |

### 2.4 Key-down (TX -> RX)

| Step | Stock [T] | Module |
|---|---|---|
| IF-DSP `00800902` (modulation off) | first | first, 3.5 ms before the pins (protection path: after SCTXS) |
| RXS (VRXS / URXS) high, SCTXS low; the sub-CPU drops the gates | t1 | t1 |
| RF chain: receive frame | +0.3 .. 1.5 ms | +1.0 ms |
| HF: PA + HTXRS; V/UHF: PA byte 0 receive value | +0.8 ms | +1.25 ms |
| VUT1V / VUT2V back to the receive values (V/UHF) | | same |
| DRIV = 0 (FIDV / DIDV = 0) | | +3.3 ms |
| HTXRS released | 12 ms | 11.8 ms |
| IF-DSP `00400902`; sub-CPU frequency frame with TX bit 0 | | same |

After that the module shuts everything down (stock stays in receive): all D/A channels 0, IF-DSP off, RXS
low, RESL low, selects released, sub-CPU `FC 02` zero frame + `FC 0D 00` + back to mode 2, PWRS released.
The latching low-pass and HF_VU relays stay where they are (the next `tx on` starts with the all-reset).

## 3. Per band (stock default calibration, 100 %, 13.8 V)

| f (MHz) | LPF | HF_VU | HTX | TX drive filter | sub-CPU gates | POCV | DRIV | ICCV | VUT1V / VUT2V in RX | TRAPV | RF frame TX | PA byte 0 RX / TX |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1.9 | L1 | HF | set | TXF3S | TXS | 215 | 175 | 102 | 255 / 255 | 255 | 00478c4832 | 40 / 40 |
| 3.7 | L2 | HF | set | TXF3S | TXS | 215 | 149 | 102 | 255 / 255 | 255 | 00638c4832 | 40 / 40 |
| 5.35 | L3 | HF | set | TXF3S | TXS | 215 | 133 | 102 | 255 / 255 | 255 | 00638c4832 | 40 / 40 |
| 7.1 | L3 | HF | set | TXF3S | TXS | 215 | 122 | 102 | 255 / 255 | 255 | 001d8c4832 | 40 / 40 |
| 10.12 | L4 | HF | set | TXF3S | TXS | 215 | 110 | 102 | 255 / 255 | 255 | 001d8c4832 | 40 / 40 |
| 14.1 | L4 | HF | set | TXF3S | TXS | 215 | 153 | 102 | 255 / 255 | 255 | 00558c4832 | 40 / 40 |
| 18.1 | L5 | HF | set | TXF3S | TXS | 215 | 108 | 102 | 255 / 255 | 255 | 00558c4832 | 40 / 40 |
| 21.2 | L5 | HF | set | TXF3S | TXS | 215 | 111 | 102 | 255 / 255 | 255 | 00398c4832 | 40 / 40 |
| 24.9 | L6 | HF | set | TXF3S | TXS | 215 | 110 | 102 | 255 / 255 | 255 | 00398c4832 | 40 / 40 |
| 28.5 | L6 | HF | set | TXF1S | TXS | 215 | 112 | 102 | 255 / 255 | 163 | 00398ca191 | 40 / 40 |
| 50.1 | L7 | HF | set | TXF2S | TXS | 215 | 175 | 102 | 255 / 255 | 189 | 00f1a29181 | 40 / 40 |
| 70.2 | L7 | HF | set | TXF2S | TXS | 215 | 153 | 102 | 255 / 255 | 182 | 00f1a19181 | 40 / 40 |
| 145 | - | VU | - | VTXFS TXF2S | TXS VTXS | 215 | 164 | 102 | 184 / 116 | 255 | 10f121148c | 40 / 40 |
| 433 | - | VU | - | UTXFS TXF2S | TXS UTXS | 215 | 162 | 102 | 182 / 136 | 255 | 10f12112bc | 20 / 40 |

The rows 14.1, 28.5, 50.1, 70.2, 145 and 433 are equal to stock traces [T] (all frames and D/A words); the
other rows come from the same stock tables and formulas [D] and have no trace of their own.
`tx calc <Hz> <percent>` prints these values for any frequency and drives nothing.

No frequency from 30 kHz to 470 MHz is refused: the stock band table has 29 entries covering all of it
(general-coverage entries use the neighbouring filters), and the module uses the entry stock would use.

## 4. Frames (stock routine FUN_2011b1a4, pre-amplifiers and attenuator off) [D], [T]

`bt[x]` = byte at offset x of the band's 24-byte entry of the stock band table (`mtx_band[]`,
`b[k]` = offset 4 + k).

- RF receive: `[hat, bt[0x11]|1, bt[0x10], (bt[0xe]&0x3f) | bt[0xc]<<7 | bt[0xd]<<6, bt[0xb]]`
- RF transmit: `[hat, bt[0x11]|1, (bt[0x10]&0x3f) | (bt[0xf]&0xc0), same, bt[0xa] | (bt[0xb]&0x39)]`
- `hat` = 0x10 (HATONS) on the V/UHF entries, else 0
- PA byte 0: receive `bt[0x13]`, transmit `bt[0x12] | (bt[0x13]&0x1f)`
- `bt[8]` = low-pass mask (bit k = L(k+1)), `bt[9]`: 0x10 HF_VU on HF, 0x08 HTX relay, 0x02 VRXS, 0x01 URXS

## 5. Sub-CPU [S]

ICOM's sub firmware raises TXS only when all of these hold: mode 0 (`FB A1 A1 FE`), command byte `FC 0D` with
bit 0 (`07` below 25 MHz, `03` above), a frequency frame
`FC 02 04 00 00 00 <5 BCD bytes of Hz> <TX bit> FE` with the TX bit 1, and SCTXS high. Gates: up to 74.8 MHz
TXS; 144 MHz TXS + VTXS; 430 MHz TXS + UTXS. A frame `FC 1A` (assumed by the older test `txcarrier`) does not
exist in this role. The stock frame sent at un-key was not captured; the module sends the frequency frame with
the TX bit 0 [own].

Open sub firmware (`open705_sub`, protocol `subfw/PROTOCOL.md` there), told from ICOM's by the identity (`O705..`)
and its version (`FD 01`):

- 2.00 and later: `tx on` works. The firmware tunes the PLL and the FPGA from the same stock frames in mode 0, but
  the stock request alone opens nothing: after the frames above (and the PLL lock wait) the module sends
  `FD 30 'T' 'X' 'H' 'D' <limit s>` (limit = time-out + 5 s, at most 660), which enables the "hold"; the gates then
  follow SCTXS. While transmitting the module sends `FD 31` every 100 ms in place of the stock analog request: it is
  the keep-alive (the sub-CPU closes the gates 250 ms after the last one) and its answer carries ALC / VDL / THML.
  If the answer says the sub-CPU closed the gate (thermistor, temperature, supply, its time limit, ...) the module
  shuts down at once with that reason (`sub-CPU closed the gate: ...`). At the end `FD 22` is sent before the
  stock clearing frames. `FD 30` / `FD 31` pass the allow-list only while the module is armed and active.
- 1.00 (gate `FD 20` + `FD 21`, at most 1 s per arm; test `txgate` covers it): `tx on` is refused with
  `open sub firmware 1.00 has no hold gate: subflash diag` - `subflash diag REPLACE-SUB-FIRMWARE` installs the
  embedded 2.00 image.

Tests: `test_m_tx.py` `opensub` (the real 2.00 image in co-simulation: 14.1 / 145 / 433 MHz, 2.5 s each, gates, PLL
lock from the sub-CPU's own tuning, FPGA word, values), `opensub_drop` (the sub-CPU closes the gate; allow-list),
`opensub_old` (1.00 refused).

## 6. D/A values and where they come from [D]

All per-band and per-power numbers come from the **calibration block**: settings EEPROM, logical address
0x3FD00, 0x194 bytes (devices 0x50.., 64-byte pages; read only by the module, never written). `tx cal` reads
it and says what is used. If the block is not readable or not plausible (monotonic Po points, power table,
SWR coefficients), the **stock default block** is used (ROM of the stock firmware at 0x202d78f4, copied to
`mtx_cal_default[]`); the console says so and `tx status` shows `cal=defaults`. The emulator's EEPROM seed is
byte-for-byte this default block, and the Unicorn rig's EEPROM is blank, so every number in this document is
a stock default, not this radio's own alignment.

`g` = band group (`bt[5]`: 0 HF, 1 50 MHz, 2 70 MHz, 3 144, 4 430), `d[i] = cal[0x5e + 8g + i]`.

- **POCV** (FUN_200626f4): `p = itp(percent*255/100, [0,3,13,26,64,128,255], d[0..6])`, limited by the supply
  rule below, then `POCV = p * corr / d[6]`; `corr`: HF `cal[0x13e + subband]`, 70 MHz `d[6]`, others
  interpolated over frequency (`cal[0x148..]`, `[0x14b..]`, `[0x14e..]`).
- **Supply limit** (FUN_200625a8): thresholds from `cal[0x133]`, `[0x134]`, `[0x18d]`, `[0x18e]` (defaults:
  VDL 614, 561, 323, 259 = 11.6, 10.6, 6.1, 4.9 V). Above 614 no limit; 561..614 ramp from the mean of
  the 5 W and 10 W levels; 323..561 the 5 W level `d[5]`; 259..323 ramp `d[4]`..`d[5]`; at or below 259: 0.
  VDL passes the stock filter FUN_20062574 first.
- **DRIV** (FUN_20062a18): three calibration bytes per sub-band (HF: `cal[0xcd..]`; others interpolated over
  frequency), two straight segments over p (0 .. 5 W level .. 10 W level).
- **ICCV** `cal[0x12e+g]` (102); **FIDV** `cal[0x124+g]`, **DIDV** `cal[0x129+g]` (0 in the default block,
  transmit only).
- **VUT1V / VUT2V**: 255 on HF and in transmit; in receive on 144 / 430 MHz interpolated over frequency
  from `cal[0x17a..0x189]`.
- **TRAPV**: 255, except 25..30 MHz and 50..74.8 MHz: interpolated over the position inside the MHz from
  `cal[0x18a..0x18c]`.
- **MICBS** stays 0 (no microphone path in this module).

Power setting at 14.1 MHz, defaults:

| percent | POCV | DRIV | Po in the QEMU PA model (10 W x (POCV/215)^2) |
|---|---|---|---|
| 0 | 0 | 55 | 0 |
| 5 | 27 | 62 | 0.16 W |
| 10 | 60 | 72 | 0.78 W |
| 25 | 100 | 83 | 2.2 W |
| 50 | 146 | 96 | 4.6 W |
| 100 | 215 | 153 | 10 W |

(The power figures are the emulator's model, not the stock scale: on a radio the APC loop and the
calibration decide.)

## 7. Signal source: what makes a carrier, and why `txcarrier` gave none

The carrier is made by the IF-DSP; the main CPU only sends 32-bit words on the command link (RSPI3). Stock
adjust-mode RTTY [T]:

- after the DSP boot: a default block of 30 words;
- receive set-up: `020001a6` (below 25 MHz) / `020001a2`, `13000000 | Hz/100`, `210dd20a`, `22040413`,
  `4221c222`, `58000000`, `01841650`, `00400902`;
- key: `00800902` (word 00 bit 23 = transmit), about 4 ms later `00800912` (bit 4 = modulation: RTTY mark);
- un-key: `00800902`, `00400902`.

`txcarrier` produced no RF because: POCV / ICCV / DRIV were all 0; the IF-DSP was not booted and got no
transmit words; the RF chain was not put into transmit (no HFTXFS / TXFnS); no low-pass, HF_VU or HTX relay
was set; the BH2226 set-up words were missing; and the sub-CPU never raised TXS (the frame it sent is not the
one that gates TXS, section 5).

## 8. Meters [D]

- Forward power: stock keeps 7 FORL points per group (`cal[0x18 + 14g ..]`, u16, point 0 forced to 0) for
  0, 0.1, 0.5, 1, 2.5, 5, 10 W; the module interpolates linearly between them (`Po=`). The stock Po meter
  is `FORL * 100 / (point6 * 19 / 20)` percent (`meter=`).
- SWR: coefficients `c0..c3 = cal[0xa5 + 8g ..]` (u16). `thr = F*c1/c0`; if `F <= 20` or `R <= thr`: 0, else
  `rho = min(1023, (((R-thr) * k / 256) >> 2) * 1023 / (64*F))` with `k = 85*c2*256*c0 / (c3*c0 - c2*c1)`.
  Meter scale rho -> SWR: 0 = 1.0, 204 = 1.5, 341 = 2.0, 438 = 2.5, 511 = 3.0, 613 = 4, 682 = 5, 837 = 10.
- PA current: 12-bit IDL / 780 = A [scale taken from the emulator model, not found in stock]. Supply: VDL / 53 = V.

## 9. Protections

Stock, found in the main firmware [D] and replicated:

| Rule | Module |
|---|---|
| thermistor value outside 7..982: no transmit | refused / off, "thermistor" |
| temperature levels at THML 371, 531, 598: level 3 = no transmit | refused / off, "temperature" |
| level 2 = power reduced | held at the 5 W level `d[5]`: the AMOUNT is [own], stock's was not found |
| supply limit (section 6); at or below `cal[0x18e]` drive 0 | same; `tx on` refused, "supply" |
| PLL unlock from 25 MHz up: no key while unlocked, transmit ends when UNLK is low about 3 ms; ignored below 25 MHz | same, "PLL" |

No software cut-off on reflected power or PA current was found in the stock main firmware: ALC / APC and the
drain-current limit (ICCV) are analog loops. Because the brief asks for them, the module ADDS [own]:

| Added cut-off | Threshold |
|---|---|
| reflected power | rho >= 511 (SWR 3.0) or REFL >= 900, three samples 2 ms apart |
| PA current | IDL >= 2340 (3.0 A), three samples |
| sub-CPU silent | three analog reports (100 ms apart) missed |

Automatic off also on: time-out (default 10 s, `tx timeout <1..600>`), any console line other than `tx ...`,
RE-RUN ALL, LCD page change, console gone, PWRS dropped by someone else, CPU fault (`safe_state()` drops the
pins and rails; the next poll clears the sub-CPU). ALC is read and shown, not acted on.

## 10. Console and LCD

```
tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR     once per session; without it `tx on` is refused
tx freq 14100000        tx power 100        tx timeout 10
tx freq                 the frequency `tx on` will use and where it comes from (section 14: the receiver's while it is on)
tx calc 14100000 100    frames and D/A values, nothing driven (works unarmed)
tx cal                  read the calibration block, say what is used
tx on                   -> "tx: ON f=14100000 band=10 power=100 POCV=215 DRIV=153 ICCV=102 ..."
tx status               state, Po, FORL, REFL, SWR, Id, Vd, ALC, THML, D/A values, frames, relays, pins
tx off                  -> "tx: OFF (tx off)"; from receive a second line: "tx: back in receive: receiver 14100000 Hz USB FIL2 restored; receive path restored (rfpath)"
tx page                 LCD page TX (page number INPUTS + 3, outside the NEXT PAGE cycle; NEXT PAGE leaves it to the first page): state, frequency, power bar, SWR bar, Id / Vd / ALC / THML
```

## 11. What the shared QEMU emulator should show while `tx on` (NOT run there by this module)

Derived from reading the model's source (`qemu-machine/src/rz_a1h.c`), not observed:
`/machine/pa`: `tx` true, `tx-path` "ok", `sub-txs` non-zero (with the open sub firmware 2.00 as with ICOM's: 1 on HF /
50 / 70 MHz, 3 on 144 MHz, 5 on 430 MHz), `po-mw` about `10000 * (POCV/215)^2`
(10000 at 100 %, about 780 at the default 10 %); `/machine/rfbus`: the RF frame and PA byte 0 of the table
in section 3, D/A POCV / DRIV / ICCV of that row, HF_VU / HTX / LPF relay as in the row. A `tx-path` other
than "ok" names the missing element ("LPF", "TX drive filter", "TXS off", ...). After `tx off`: `tx` false,
`po-mw` 0, all D/A 0.

## 12. Changes to existing files (registration only)

For the open sub firmware 2.00: `main/drivers/subcpu.c` (allow-list: FD 15, 33..35 free, FD 30 / 31 armed only, `FC 02 04`
to the open firmware; `sub_open_version()`), `main/drivers/sub_diag.h` (command numbers), `main/diag/m_ifdsp.c` (FD 15),
`main/diag/m_power.c` (analog report of the open firmware), `main/diag/sub_diag_image.bin` (the 2.00 image),
`emu/diag/subemu/couple.py` + `stm32l0.py`.

- `main/diag/main.c`: `#include "m_tx.h"`; `else if (streq(line, "tx")) m_tx_cmd(arg);`;
  `m_tx_before_cmd(lbuf);` before `exec_line(lbuf);`; `m_tx_poll();` after `ui_poll();`; one help line.
- `main/diag/fw.c`: prototype `void m_tx_abort(void);` and the call `m_tx_abort();` in `safe_state()`.
- `main/diag/t_tx.c`: `#include "m_tx.h"`; `if (m_tx_frame_ok(f, n)) return 1;` at the top of `diag_tx_frame_ok()`.
- `main/diag/ui.c`: `#include "m_tx.h"`; `&& ui_page != m_tx_page()` in the page wrap test; the branch for the page TX (7 lines).
  The page is kept out of the NEXT PAGE cycle (results, SUB-CPU, INPUTS, GPS, first page); its number is INPUTS + 3 (GPS + 1, POWER + 2,
  AUDIO + 4): `ui_out_of_cycle()` in ui.c.
- Module AUDIO (merge): `m_tx_active()` (new, m_tx.c / m_tx.h); `start()` calls `m_audio_suspend()` before anything else, so an audio
  session (page AUDIO) is closed before the first transmit step; `audio_open()` refuses while this module is on. An `audio ...` console
  line typed while transmit is on ends transmit like every other line and is itself refused (M_AUDIO.md section 10).
- `main/diag/t_dsp.c`: appended `m_tx_dsp_boot()` / `m_tx_dsp_quit()` (they use that file's static boot helpers).
- Transmit from receive (section 14): `main/diag/m_ifdsp.c` / `.h` (`mif_lend`, `mif_return`, `mif_lend_abort`, `mif_freq`, `mif_describe`,
  `MIF_E_BUSY`), `main/diag/rf_path.c` + `main/diag/diag.h` (`rfp_lend`, `rfp_resume`, `rfp_lent_moved`, `rfp_row`), `main/diag/m_audio_dsp.c` (text for
  `MIF_E_BUSY`).

## 13. Not known / not verified

- Nothing was run on the shared QEMU emulator or on a radio.
- Stock frames and D/A words are trace-verified on six frequencies only; the other bands follow the tables.
- Calibration: the stock DEFAULT block was used throughout; a radio's own block was never read.
- Not reversed: the relay sequencer FUN_2011e9e8 in full, the state-3 delay table, the meaning of the three
  BH2226 set-up words, bit 1 of table byte 0x0B in receive, a mode-6 scaling of POCV and a flag
  (FUN_2000e478) that caps the power at `d[2]`; neither of the last two is replicated.
- TRAS is never driven by the stock traces seen; the module leaves it alone.
- The power reduction at temperature level 2 and the un-key sub-CPU frame are own choices (sections 9, 5).
- The pre-amplifiers and attenuator are off while transmitting (the traced transmit frames); from receive they are put back after.
  Only the RTTY-mark carrier of the adjust mode is produced, whatever mode the receiver is in.
- Transmit from receive (section 14) is verified in the rig only. The order of words is ICOM's key-up / key-down order, but the
  step "receiver in USB / FM -> adjust-mode block" has no stock trace of its own: the words sent are the difference between the two
  blocks, in table order. With ICOM's sub-CPU firmware the FPGA tuning word after `tx off` is whatever that firmware leaves (its
  frequency frame 0 -> word 0, seen with the real image in the STM32 model); the diagnostics cannot set it there (M_IFDSP.md 6).
- "Console disconnect" is only seen as USB unplug / bus loss (`con_connected()`); a terminal program that
  just closes is not noticed. The time-out covers that case.
- Open sub firmware 2.00: verified in co-simulation only (the STM32L051 model of the sub project); the lock detector
  there is a model of the QEMU machine's rule (R0 write with the calibration bit, chip enabled, not powered down).
- IDL scale (780 counts / A) and the REFL >= 900 limit are taken from the emulator model.

## 14. Transmit from receive, and back

(Since module TXMOD - `M_TXMOD.md` - the IF-DSP block and the key words of this section are the adjust-mode carrier's only
with `tx mode carrier`, or with the default `tx mode auto` while no receiver is on. With the receiver on, `auto` transmits
in the receiver's mode: its own block stays, the words 00 / 58 / 59 / 61 are that module's. Sequence, bus hand-over,
protections and the way back are unchanged.)

Until this section `tx on` only worked from idle: it booted FPGA + DSP (which killed a running `ifdsp on` receiver) and
its bus set-up refused a bus the receive path (`band ...`, rf_path.c) had open ("RESL (P10_6) is not driven low").
ICOM's firmware goes from receive to transmit in the running system (section 2.3: no boot, no RESL edge, no relay
reset). `tx on` now does the same when something of receive is up; from idle nothing changed.

**What is taken over** (`start()`; the arm word, the sub-CPU checks and every refusal come first, unchanged):

| receive state | `tx on` | `tx off` and every automatic off |
|---|---|---|
| receiver on (`ifdsp on ...`) | `mif_lend()`: AF gate closed (word 01 = `01841650`), no boot. The words in which the receiver's block differs from the adjust-mode block (default block + the eight set-up words of 2.2) are sent in table order, word 00 `00400902` last; then key-up as in 2.3 | `mif_return()`: word 01 with bit 0, the receiver's 26 block words again (each through the receive guard), FPGA tuning word (open sub firmware: FD 15), then - at 25 MHz and above only once UNLK reads locked (wait up to 300 ms) - gate words by squelch / mute as before. Not locked (ICOM's sub firmware is back in mode 2 and the diagnostics cannot tune the FPGA / PLL): the hold word stays and the console says `receiver ... restored but HELD: PLL not locked`; the receiver's poll takes the hold back when the line shows lock (M_IFDSP.md 4, test `icom_vhf_unlocked`) |
| receive path up (`band ...`) | `rfp_lend()`: RESL stays high, selects stay high, no zero frames, no all-relay reset `025555`. Low-pass / HF_VU relays are moved (receive pulses of rf_path.c) only if the path stands on another band. The D/A converters get the three set-up words and 16 zeros, then the receive values of 2.2 | un-key as in 2.4, D/A zeros, then `rfp_resume()`: RXS / VRXS / URXS, the path's RF frame (band-pass, pre-amplifier, attenuator), PA byte 0, relays back if they were moved; RESL high, selects high |
| neither | as before (sections 2.1 - 2.3) | as before: everything off |

Both can be up, or one alone (the other part then runs as from idle and ends off, as before).

**Frequency rule.** While the receiver is on, transmit is on the receiver's frequency: `tx on` says so, `tx freq`
(no number) shows it, `tx freq <Hz>` with another value is refused with the hint `ifdsp freq <Hz>` (moves both), the
same value is accepted. Without a receiver `tx freq <Hz>` sets the stored value as before. If the receive path stands
on another band than the receiver, transmit uses the receiver's band, says so on the console and restores the path's
relays afterwards.

**While it is lent** every `mif_*` call answers `MIF_E_BUSY` and sends nothing; from the console this cannot be
reached, because any line other than `tx ...` ends transmit first (rule of section 9) - the command then finds the
receiver back. The audio exclusion is unchanged: `m_audio_suspend()` before the first step, no session during
transmit, the transmit-modulation slot zero; the receiver's own audio (AF gate) is closed for the whole transmission
and opens again only by the receiver's gate decision (a mute set with `ifdsp mute` or `audio mute on` stays).

**Ends.** `tx off`, time-out, protection, sub-CPU gate closed, another console line, page change: receive is back as
it was (test compares the latest word per IF-DSP slot, `ifdsp status`, the S-meter, `rfpath`, chains, relays, pins,
D/A, rails, sub-CPU mode). If giving back fails (link, bus) that part goes OFF / idle and the second console line
says so. A `tx on` that ends before the bus or the DSP was taken leaves both with their owner. CPU fault and dropped rails (`m_tx_abort()`, `safe_state()`): everything off as before - fail closed, receive
is NOT restored.

Tests: `emu/diag/test_m_rxtx.py` (group `m_rxtx`, 13 tests): 14.1 MHz USB and 145 MHz FM with the model of ICOM's sub
firmware and with the real open 2.00 image in co-simulation, two cycles each, key-up / key-down events against the
stock order; time-out, protection (reflected power; open: PA temperature gate), console line, page change; path only,
receiver only, path on another band, frequency rule, mute kept, CPU fault, and a `tx on` that ends in its own checks
(sensor fault) with receive on: no bus event, receive untouched.
