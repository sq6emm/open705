# open705 sub firmware - link protocol, version 2.12

Firmware for the IC-705 sub-CPU IC901 (STM32L051R8), application region 0x08002000..0x0800FFFF, started by
ICOM's boot block (which stays). Sources `subfw/*.c`, tests `emu/test_diagfw.py` (protocol of 1.00),
`emu/test_operate.py` (what 2.00 added), `emu/test_stock_compare.py` (same answers as ICOM's application).

Everything here was run in emulation only (the STM32L051 model `emu/stm32l0.py`, with ICOM's boot block and,
for the comparisons, ICOM's application on the same model). Nothing was run on a radio.

Marks: **[stock]** = the frame and its effect are those of ICOM's application 1.20 (compared in emulation);
**[open]** = defined by this firmware.

## 1. Identity and versions

| | 1.00 | 2.00 | 2.10 |
|---|---|---|---|
| report bytes 0x03..0x0E (identity) | `O705D1` `100D01` | `O705D1` `200D01` | `O705D1` `210D01` |
| `FD 01` version bytes | `01 00` | `02 00` | `02 10` |
| text at `*(0x0800FFF8)` | `D1.00-O7` | `D2.00-O7` | `D2.10-O7` |
| console banner | `open705 sub diag O705D1 v1.00` | `... v2.00` | `... v2.10` |

2.10: IWDG + link watchdog (section 10); command bytes 03..05 and 0D bits 0, 2, 4, 5 as ICOM's application
(section 4); FP_STB 40 us (ICOM ~30 us; 2.00: 2 us); report slots 0x1F..0x32 = `07 7F` at each run-mode entry.

2.12 (identity `212D01`, FD 01 `02 12`, `D2.12-O7`): **centred IF plan.** FD 15 takes an optional fifth byte, the first-LO plan:
`00` (or four bytes) = ICOM's (LO = floor(f / 1 MHz) x 1 MHz + 39.35 MHz), `01` = centred (LO = round(f / 100 kHz) x 100 kHz +
38.85 MHz, +- 50 kHz away from LMX2571 integer-boundary / fractional spurs; `subfw/ifplan.h`, reference `emu/ifplan.py`): the IF of
the tuned frequency lies at 38.85 MHz +- 100 kHz, the middle of the 38.35..39.35 MHz IF window (SM p.76), instead of anywhere in
it (on its edge for a whole MHz). Tuning word = f + 64.512 MHz - LO in both plans (exact: the centred LO is a multiple of
50 kHz, the VCO step 2 kHz). The plan of the last FD 15 stays for the stock frames (the transmitter's key-up) until the next
FD 15 or a reset; after a reset it is ICOM's, so ICOM's main CPU firmware (no FD 15) and older open main firmware (four bytes)
see 2.11's behaviour. FD 34 answers 24 bytes (byte 23 = the plan); the console `o` line says the plan.

2.11 (identity `211D01`, FD 01 `02 11`, `D2.11-O7`): FD 15 TUNE from 25 MHz up with the PLL powered down or never started
RESTARTS it (RESET, start-up set left powered up, LO registers, `R0 = 0043`) - the word sequence ICOM's application
sends on the radio for every tune (main: `FC 0D 03` + frequency; `test_operate.TuneLock`). 2.00/2.10 powered up from
`R0 = 1042` with `R23 = 0344`, `R0 = 0042`, LO registers, `R0 = 0043`: on the radio (2026-12-08, DIAG06W) the LMX2571
never locked (UNLK low) at 28 / 50 / 144 / 432 MHz. A retune while it is up stays incremental (as ICOM's).

2.12 rebuilt (2026-12-21, version unchanged): the FIRST FD 15 from 25 MHz up after the chip enable (never started since the
run mode began) is PRIMED: the start 2.12 sent (RESET `R0 = 2000`, start-up set, LO registers, `R0 = 0043`), 5 ms, powered
down (`R23 = 0304`, `R0 = 1042`), then the restart (RESET `R0 = 3042`, start-up set, LO registers, `R0 = 0043`) - word for word
what main's v84 relock (FD 15 7.074 MHz, FD 15 f) sends, the sequence that locked on the radio after every boot on 50..70 MHz
where the plain first start did not. FD 15 flags bit 3 = primed; console `o` counts them. FD 15 below 25 MHz first is not
primed (it already leaves the PLL powered down, so the next start is the restart). Stock frames: unchanged (ICOM's words).

A main CPU tells the open firmware by identity bytes 0..3 = `O705`, and what it can do by the `FD 01` version:
below 2.00 only the commands 01..07, 10..14, 20..22 exist and no stock frame tunes anything. ICOM's
application reports `120E00` `101E00`; ICOM's main firmware replaces any sub image that reports something
else (that is the way back to ICOM's image, and it stays possible: the word at 0x0800FFF4 parses to 0).

## 2. Physical layer and framing [stock]

Lines: SCSCK (PB3), SCTXD main -> sub (PB5), SCRXD sub -> main (PB4), SCTRG (PC13), SCACK (PB7), SCTXS (PB6).
SPI1 slave, 2 Mbit/s from the main CPU, LSB first, clock idle high, data taken on the second edge.

- main -> sub: the main CPU waits for SCACK high, pulls SCTRG low; the sub answers SCACK low (within 200 us in
  run modes, after its wake-up from STOP in standby); the main CPU clocks one frame and raises SCTRG; the sub
  raises SCACK when it has taken the frame. One frame per SCTRG transaction, at most 63 bytes on the wire.
- sub -> main: the sub pulls SCRXD low while SCTXD and SCTRG are high ("frame ready"); the main CPU answers
  SCTXD low and clocks bytes until `FE`, then raises SCTXD. If the main CPU does not answer within 100 ms, or
  starts a frame of its own, the sub takes the offer back and repeats it later (reports; an FD answer is
  offered up to 5 times, then dropped).
- Frames: `FB cc cc FE` mode; `FC <offset> <data..> FE` command struct (main -> sub) / report image
  (sub -> main); `FD <cmd> <data..> FE` open commands and their answers. Inside a frame every byte >= `FB`
  travels as `FF`, `byte & 0x0F`.
- Errors: a frame without `FE`, with an unknown first byte, a mode frame other than `FB A1..A4` twice, an
  `FC` offset above 0x15, an overrun or more than 63 bytes is dropped and counted (console `l`); nothing is
  answered. An `FD` frame that arrives while the previous one is still being executed is dropped the same way.

## 3. Modes [stock]

| Frame | Mode | What runs |
|---|---|---|
| (reset) | 1 standby | STOP, every output low, woken by SCTRG. `FC` frames are stored, requests are not answered. `FD` commands are answered: those of the column "Modes: all" in section 6 normally, the others with status `E2` |
| `FB A4 A4 FE` | 2 panel | backlight, LEDs, switched outputs, keys, reports, console, FD commands. The stock tuning frames are ignored |
| `FB A1 A1 FE` | 0 operate | as mode 2, plus PLL and FPGA tuning from the stock frames (section 4) and the transmit gates (section 7) |
| `FB A3 A3 FE` | 1 standby | command struct cleared, PLL and FPGA link off, gates low |
| `FB A2 A2 FE` | - | hands the CPU to the boot block's updater (any mode), every output low first |

After a mode frame the sub sends the whole report image unasked (`FC 00` + 0x36 bytes). Allow 10 ms.
Any CPU fault or unexpected interrupt ends in the boot block's updater with every output low.

## 4. Command struct: `FC <offset> <bytes>` main -> sub [stock]

| Offset | Meaning | Mode |
|---|---|---|
| 00..01 | backlight level, big-endian, 0..415 (TIM2 PWM on PA15, 38.5 kHz, duty level/416; above 414 = full) | 0, 2 |
| 02 | outputs: bit 0 RX LED (PA11), bit 1 TX LED (PA12), bit 2 TEMP_PWS (PB2: feeds the TEMP divider), bit 3 PH0, bit 4 PH1 (BT module lines) | 0, 2 |
| 03..05 | offset on the FPGA tuning word (2.10, ICOM 0x08002502): 04..05 = 4 BCD digits (Hz); 03 bit 0 = in receive, bit 1 = with a TX bit (0B bit 0 or 1), bit 2 = subtract. The LO does not change | 0 |
| 06..0A | operating frequency, 10 BCD digits of Hz | 0 |
| 0B | bit 0 TX bit (stock transmit request); bit 2 = request the status byte, bit 3 = request the key bytes (answered once each) | 0, 2 |
| 0C | bits 0..5: request one conversion of ALC, VDL, THML, BTSENC, VIN, TEMP (answered once each) | 0, 2 |
| 0D | bit 0 start (restart) the PLL, one-shot: every frame with it set (2.00: only a 0 -> 1 change); bit 1 request the identity; bit 2 PLL power-down (level; on a change: down if set or below 25 MHz, else up; cleared at a start); bit 3 request the raw key-ladder values; bit 4 rewrite every LMX2571 register from the shadow (one-shot, PLL up); bit 5 send the tuning word again (one-shot). Bits 0, 4, 5 left from the mode before are dropped at a mode change (ICOM) | 0 (0, 2, 4, 5), 0 + 2 |
| 0E..15 | key-ladder thresholds (0E = 0: the stock set `E6 CC B9 8D 74 48 35 19`) | 0, 2 |

The usual stock frequency frame is `FC 02 <outputs> 00 00 00 <5 BCD bytes> <TX bit> FE`.

Tuning in mode 0 (same serial words as ICOM's application for the same frames, `test_operate.StockTuning`):

- **PLL start** (0D bit 0, one-shot): chip enable (PC12) high, register reset, the 44 start-up registers,
  then powered down (`R23 = 0304`, `R0 = 1042`): 47 words - unless a frequency is already known: then it stays
  up and that frequency is applied at once (from 25 MHz: the LO registers that differ, `R0 = 0043`, word; below:
  `R0 = 0043`, word), as ICOM's restart. The RESET word is `R0 | 2000` with R0 = the last power word.
- **Frequency** (bytes 06..0A or the TX bit changed, PLL started; digits that are not BCD, 0 Hz and 1 GHz or
  more are ignored):
  - below 25 MHz: PLL powered down if it was on; tuning word = frequency;
  - from 25 MHz: PLL powered up if it was down (`R23 = 0344`, `R0 = 0042`); LO = floor(f / 1 MHz) x 1 MHz +
    39.35 MHz (ICOM's plan; after an FD 15 with plan byte 1 the centred plan of section 1, 2.12); of R22, R21, R20, R19, R18, R17 the ones that changed; `R0 = 0043` (VCO calibration) when the
    LO changed; tuning word = f mod 1 MHz + 25 162 000;
  - the tuning word goes to the FPGA on PA8 (clock) / PA9 (data), 4 bytes, most significant first, top two
    bits 0, then a pulse on PA10.
- **Lock**: the LMX2571's lock output (UNLK) is wired to the main CPU (P0_4), not to the sub-CPU. The sub
  starts a calibration at every LO change; the main CPU has to wait for UNLK (stock: transmit from 25 MHz up
  only while it is high).
- Timing: a frame is acted on within 10 ms; the PLL start takes about 1.5 ms, a retune under 1 ms.
- The TX bit alone does not open a gate (section 7).

## 5. Report image: `FC <offset> <bytes>` sub -> main [stock]

0x36 bytes; a frame carries the range that covers everything asked for.

| Offset | Content | Sent |
|---|---|---|
| 00..02 | region diode matrix rows (scanned at wake-up and at `FB A4`) | with the identity |
| 03..0E | identity (section 1) | request 0D bit 1 |
| 0F..1E | zeros | with the identity |
| 1F..26 | raw key ladders KI0..KI3 | request 0D bit 3 |
| 27..32 | ALC, VDL, THML, BTSENC, VIN, TEMP (`07 7F` = 1023 at each run-mode entry until measured) | request 0C bits 0..5; `FD 35` |
| 33..34 | 16 keys, 1 = pressed (bit 15 = XFC) | on change; request 0B bit 3 |
| 35 | bit 0 = external speaker plugged (PC14) | on change; request 0B bit 2 |

Analog and ladder values: two bytes, `(hi & 7) << 7 | (lo & 0x7F)` = the upper 10 bits of the 12-bit
conversion. TEMP reads FULL SCALE (1023) while TEMP_PWS is off: service manual p86 (crop x420..680 y560..700 pt),
H3R3V - R948 NTC - node - R949 100k - Q921 (gate TEMP_PWS via R908, R947 100k pull-down) - GND; node - R951 1k -
PA5. Q921 open = no current = the node at H3R3V. Fed, the value rises with the temperature (NTC on the supply side;
~705 at room temperature on the radio) and needs a few ms (RC) to settle. FB A3 clears byte 02 (as ICOM's
application: after A3 + A4 TEMP_PWS is low and the backlight dark): a main CPU sends `FC 02 04` again. Keys are scanned every 4 ms, a key counts after two equal
scans.

## 6. Open commands: `FD <cmd> <args> FE` -> `FD <cmd> <status> <data> FE` [open]

Status: `00` ok, `E0` unknown command, `E1` bad length / argument, `E2` not in this mode, `E3` refused (the
first data byte says why). Multi-byte values are big-endian. One command at a time; the answer is offered
within 10 ms (self-test: up to 0.5 s).

| Cmd | Name, arguments | Answer data | Modes | Since |
|---|---|---|---|---|
| 01 | IDENT | `O705D1`, version hi lo, mode, reset flags (RCC_CSR >> 24 at start: 0x04 PIN, 0x08 POR, 0x10 software, 0x20 IWDG), link-watchdog resets since start, IWDG running (2.10: 12 bytes) | all | 1.00 |
| 02 | SELFTEST [flags: bit 0 = EEPROM write test] | 26 bytes: result bits (clock, RAM, flash CRC, EEPROM, VREFINT, temperature sensor, timers), values | 0, 2 | 1.00 |
| 03 | GPIO | IDR of ports A B C D H, then ODR of A B C D H (16 bit each) | all | 1.00 |
| 04 | LED mask half count | - (blinks: mask bit 0 RX, bit 1 TX; half period x 10 ms; count toggles, 0 = stop) | 0, 2 | 1.00 |
| 05 | ADC channel (0..18) | 12-bit value | 0, 2 | 1.00 |
| 06 | EEPROM | word at 0x08080000 | all | 1.00 |
| 07 | INPUTS | IN0 IN1 IN14 IN15 IN4..IN9 (12 bit each), key word, bytes 34 and 35 of the report | 0, 2 | 1.00 |
| 10 | PLL_INIT | number of words (46): reset, start-up set, `R0 = 0043` (stays powered) | 0, 2 | 1.00 |
| 11 | PLL_WRITE reg hi lo | port C IDR afterwards | 0, 2 | 1.00 |
| 12 | PLL_OFF | - (chip enable and serial lines low; the PLL state and the R0 shadow are forgotten, so the next FD 15 is a fresh, primed start - 2.12 rebuilt 2026-12-21; open main sends it before the first FD 15 of every link) | all | 1.00 |
| 13 | FPGA_WORD b3 b2 b1 b0 | the word sent (30 bits) | 0, 2 | 1.00 |
| 14 | FPGA_FREQ f3 f2 f1 f0 (Hz) | the word sent (f, or f mod 1 MHz + 25 162 000 from 25 MHz). No PLL | 0, 2 | 1.00 |
| 15 | TUNE f3 f2 f1 f0 (Hz, 30 000..470 000 000) [plan: 0 ICOM's, 1 centred IF (2.12)] | tuning word (4), LO in Hz (4, 0 = PLL down), flags (bit 0 PLL on, bit 1 PLL started by this command, bit 2 PLL power state or registers changed, bit 3 the first start after the chip enable was primed - 2.12 rebuilt 2026-12-21, section 1), PLL words written | 0, 2 | 2.00 |
| 20 | TX_ARM `54 58 4F 4E` | - (arms one TX_KEY within 5 s) | all | 1.00 |
| 21 | TX_KEY band (0..2) duration (1..100, x 10 ms) | `00`; refused: 1 not armed, 2 SCTXS low, 3 a gate is in use | 0 | 1.00 |
| 22 | TX_OFF | gate bits before, ms left (2) | all | 1.00 |
| 30 | TX_HOLD `54 58 48 44` [limit in s, 2 bytes, 1..660] | band (0 up to 74.8 MHz, 1 up to 400 MHz, 2 above), gate bits it will raise; refused: cause (section 7) | 0 | 2.00 |
| 31 | TX_ALIVE | gate bits, `00`, ALC VDL THML BTSENC VIN TEMP (6 x 2 bytes, 10 bit), seconds since TX_HOLD (2). Refused (no hold): gate bits, reason of the last drop | all | 2.00 |
| 33 | TX_STATUS | gate bits, kind (0 none, 1 test gate, 2 hold), reason of the last drop, ms left (2), seconds (2), SCTXS level, number of drops | all | 2.00 |
| 34 | OP_STATUS | mode, flags (bit 0 PLL started, 1 PLL on, 2 TX bit, 3 FPGA link up), band, frequency (4), LO (4), tuning word (4), R22, R20, R18 (2 each), PLL words since reset (2), IF plan (2.12) | all | 2.00 |
| 35 | AUTO_REPORT period mask | period, mask (the analog values of the mask bits, as request byte 0C, are sent unasked every period x 10 ms; period 0 = off, 1 is refused; off after `FB A3`) | 0, 2 | 2.00 |

Commands 10..15 are refused (`E3`) while a gate is open or the hold is enabled. Gate bits: bit 0 TXS (PC6),
bit 1 VTXS (PC7), bit 2 UTXS (PC8).

TUNE does what the stock frames do in mode 0 (PLL start if needed, PLL, tuning word) in mode 0 and in mode 2,
and does not change the command struct. A later stock frequency frame in mode 0 tunes again.

## 7. The transmit gates [open]

PC6 TXS, PC7 VTXS, PC8 UTXS switch the transmit supplies. They are pulled down on the board and are low
after reset, in standby, in mode 2 and in the updater. Two ways open them, both only in mode 0, both judged
every millisecond in the SysTick interrupt (nothing in the main loop keeps a gate open):

**Test gate** (1.00, unchanged): `FD 20` arms one `FD 21` within 5 s; `FD 21` opens the gates of the given
band for at most 1 s if SCTXS is high. Closed by: time over, SCTXS low, mode change, `FD 22`.

**Hold** (2.00): the continuous gate.

1. Before: mode 0, `FC 0D` bit 0 (PLL started), the frequency, the stock frame with the TX bit.
2. `FD 30 54 58 48 44 [limit]` enables the hold. Refused with status `E3` and a cause: 1 PLL not started,
   2 no frequency, 3 TX bit not set, 4 PA thermistor value outside 7..982 (sensor fault), 5 PA thermistor
   value 598 or more (hot), 6 PA supply value 259 or less (4.9 V), 7 a gate is open or the hold is already
   enabled. The band, and with it VTXS / UTXS, follows the frequency: up to 74.8 MHz TXS; up to 400 MHz TXS +
   VTXS; above TXS + UTXS (ICOM's table).
3. The gates open within 1 ms of SCTXS (main CPU P4_9) being high.
4. `FD 31` at least every 250 ms keeps the hold alive (send it every 100 ms). Its answer carries the analog
   values, so one exchange is keep-alive and metering.
5. The gates close and the hold ENDS - a new `FD 30` is needed, nothing reopens by itself - when:

| Reason code | Condition | Latency |
|---|---|---|
| 1 | `FD 22` | when the command is executed (<= 10 ms) |
| 2 | no `FD 31` for 250 ms (also: enabled but never kept alive) | 250 ms after the last keep-alive |
| 3 | SCTXS low while the gates are open | <= 1 ms |
| 4 | mode other than 0 (`FB A2`, `A3`, `A4`) | <= 1 ms |
| 5 | TX bit cleared, or the frequency bytes changed | <= 1 ms after the frame |
| 6, 7, 8 | at a keep-alive: thermistor outside 7..982 / 598 or more / supply 259 or less (ADC failure counts as a fault) | at the keep-alive |
| 9 | the time limit given with `FD 30` (default and maximum 660 s) since `FD 30` | 1 ms |
| 10 | (test gate) its time is over | 1 ms |
| - | CPU reset (SCRES, power), fault, updater | pins released / driven low |

The limits 7, 982, 598 and 259 are the stock main firmware's own (its thermistor range, its temperature
level 3 and the supply value under which it drives nothing with the default calibration). The sub-CPU sees
no other supply or temperature that bears on transmit: VIN and TEMP are reported, not judged.

The stock transmit request (TX bit + SCTXS) alone never opens a gate.

Sequence for a main CPU (all of the stock frames, plus two):

```
FB A1 A1 FE                              mode 0
FC 0D 03 FE                              PLL start (+ identity)
FC 02 04 00 00 00 <bcd> 00 FE            frequency, receive
...                                      receive state, relays
FC 02 04 00 00 00 <bcd> 01 FE            TX bit;  FC 02 06 FE  TX LED
FD 30 54 58 48 44 <limit> FE             hold enabled      -> 00 <band> <bits>
SCTXS high                               gates open
FD 31 FE   every 100 ms                  -> 00 <bits> 00 <ALC VDL THML BTSENC VIN TEMP> <s>
SCTXS low                                gates closed, hold ended
FD 22 FE                                 (says so explicitly; also closes a hold that never opened)
FC 02 04 00 00 00 <bcd> 00 FE            TX bit off
```

## 10. Safety nets (2.10) [open]

So that a silent or hung application never needs SWD (`emu/test_safety.py`):

- **IWDG**: started at the first run mode (A1 / A4), LSI / 16, reload 4095 = 1.2 .. 2.5 s (LSI 26 .. 56 kHz),
  fed ONLY at the top of the main loop. A hung main loop (with or without interrupts) resets the CPU; the
  application starts again in standby (FD 01 reset flags bit 0x20). The SysTick guards of section 7 still close
  the gates within their latencies during such a hang.
- The IWDG cannot be stopped, and neither STOP nor the boot block's updater feeds it, so while it runs:
  `FB A3` = every output low, system reset, standby (STOP) without it (~5 ms; the command struct is cleared by A3
  anyway); `FB A2`, a fault and the link watchdog's last step = every output low, keep words at RAM 0x20001C00
  (magic, complement, backlight level - the boot block clears only 0x20000000..0x20001BFF, the start-up RAM test
  stops below 0x20001C00), system reset, then the start-up code goes straight to the boot block's updater with
  the backlight as it was. The main CPU's updater entry waits 300 ms for the 0x55 after A2: enough.
- **Link watchdog**: no parsable frame for 2 s while the main CPU starts transactions (3 or more SCTRG edges)
  -> link reset (receive / offer ended, SPI1 reset, SCACK high; counted in FD 01). Three in a row without a good
  frame in between (6 s) -> the boot block's updater (as above). A quiet link is never judged.

## 8. Console (USART2, PA2 / PA3 on CP901, 115200 8N1, run modes only)

`i` identity, `s` self-test, `g` ports, `a` inputs, `e` EEPROM word, `m` region matrix, `l` link counters,
`o` operate state (frequency, LO, tuning word, PLL), `t` transmit gate (kind, time left, last drop).

## 9. What ICOM's application does and this firmware does not

- (2.10: command bytes 03..05 and 0D bits 0, 2, 4, 5 now as ICOM's; `test_operate.StockParity`.)
- ICOM's application sends a tuning word 0 before the first real one after the PLL start: not sent.
- A1 in mode 2 / A4 in mode 0: ICOM leaves and re-enters the run mode (command struct cleared, backlight dark,
  PLL chip enable low); this firmware only switches the mode (keeps the command struct and the backlight).
  A1 / A4 in the mode it is in: ICOM sends nothing; this firmware sends the report image again.
- Key thresholds 0E..15 all 0: ICOM decodes no key; this firmware uses the stock set.
- Report 0x35 bit 1 (PD2, CP903 pad): ICOM reports a change of it (the byte still carries bit 0 only): not done.
- ICOM drops frames longer than 34 bytes; this firmware takes up to 63.
- ICOM's application opens TXS on the stock request alone: deliberately not (section 7).
- Whether a second 0 -> 1 change of 0D bit 0 restarts the PLL in ICOM's application was not looked at; here
  it does.
- TIM6 / TIM21 / TIM22 of ICOM's application (timing of its own loops) have no counterpart.
- Not on the sub-CPU at all (main CPU pins): the three encoders, the POWER key, PTT / SEND / key jacks,
  touch, the lock detector UNLK, the forward / reflected detectors and the PA current.
