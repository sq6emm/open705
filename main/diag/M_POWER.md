# Module POWER (m_power)

Files: `main/diag/m_power.h` (API), `main/diag/m_power.c` (sensing, charger, state machine, power-off, console),
`main/diag/m_power_ui.c` (LCD page POWER, tests of group `m_power`), `main/diag/m_power_rows.h` (test table rows),
`emu/diag/test_m_power.py` (emulation suite).

Everything here was developed and run **in emulation only** (Unicorn rig `emu/diag/rig.py`). Nothing was run on
a radio. Numbers marked *stock* are read out of ICOM's main firmware 705E 1.40
(the stock main firmware 1.40 image, a local copy, load base 0x20005000; function / table addresses given).

Confidence words used below: **RE** = read from the stock code, **SCH** = schematic / pin inventory,
**EMU** = behaviour seen in the rig only, **assumed** = my interpretation, not proven.

## 1. Rules of the module

1. The charger is **not written** unless the charge manager is on. It is off after a normal start. It goes on by
   `power charge on`, by the CHARGE button of page POWER, or after a deep-standby wake by a supply source.
2. Every charger write passes `power_charger_write_allowed()` inside `i2c_write()`. Only ICOM's values pass
   (table in section 4). There is no command that can raise a limit.
3. HIZS (P10_4), BAT_TX / BAT_RX (P8_12 / P8_13), PSVS (P7_3) are never driven by this module. FRQCR is never written.
4. The MAX14656 is only read.
5. With the manager off, the background work is: sense pins and AN7 once a second. The sub-CPU and the I2C bus are
   used only while the manager is on, page POWER is shown, the radio is in charge-while-off, or for a `power` command.

## 2. Pins

| Net | Pin | Dir | Meaning | Source |
|---|---|---|---|---|
| POWER key | P8_7 | in | low = pressed; deep-standby wake source 0x0400 | SCH, RE FUN_20078278 |
| PWRS | P7_15 | out | switched rails (RF, FPGA, DSPs); needs the watchdog | SCH, RE; owned by fw.c, listed only |
| PSVS | P7_3 | out | IF-DSP / FPGA power-save net; stock sets it high together with PWRS at init and never moves it | RE; **not** a CPU power-save control |
| UPWS | P7_13 | out | USB3R3V (hub, codec) | SCH; listed only |
| SDPWS | P11_3 | out | SD card supply | SCH; listed only |
| LCD_PWS / LCD_ON | P8_15 / P6_7 | out | LCD rail / panel on | SCH; owned by lcd.c |
| DCIN | P7_8 | in | low = DC jack powered; wake source 0x0008 | SCH, RE |
| /VBUS | P3_9 | in | low = USB VBUS present; wake source 0x2000 | SCH, RE |
| BTDET | P5_9 | in | low = pack fitted; wake source 0x0010 | SCH, RE |
| CHG_OK | P9_0 | in | charger: input source good | SCH, RE |
| PROCHOT | P9_1 | in | charger PROCHOT, low = active | SCH |
| USB_INT | P5_10 | in | MAX14656 INT, open drain, low = pending. **Stock never reads the pin** (it polls the register) | SCH; level only reported |
| HIZS | P10_4 | out | high = USB VBUS disconnected from the charger input (Q51/Q52/Q54). Stock FUN_2001a21c: high only when a USB data host is enumerated AND "USB power input" is off AND a pack is present AND AN7 >= 0x2ab | RE; never driven here (reset state = low = USB input connected) |
| BAT_TX / BAT_RX | P8_12 / P8_13 | - | no fuel gauge: stock never enables these pins, BAT_RX is not connected | RE + SCH; nothing to drive |
| BTVIN | AN7 | adc | pack voltage, 8.986 mV per 10-bit count (FUN_2000df34) | RE |
| PWRDS / STBYDS / BATTDS | P10_3 / P10_2 / P10_5 | out | green power LED / orange standby LED / charge LED | SCH, RE FUN_200613c0 |

Sub-CPU analog report (stock sub firmware, request `FC 0C 3F FE`, 10-bit values): VDL, THML, **BTSENC** (second
pack sense), **VIN** (DC jack, 18.876 mV per count = 330k/68k divider, assumed from the stock factor 75.7 mV per
8-bit count), **TEMP**.

## 3. Sensing and battery estimate

- Pack type (FUN_2000b770): AN7 < 0x216 none, < 0x28b "low", else pack. A sub-CPU BTSENC value >= 0x4d (8 bit)
  forces "pack" (FUN_2000c8f0).
- Level 1..10 (FUN_2000ccb0) from ICOM's tables: BP-272 (0x202d7e20) 785, 799, 809, 815, 822, 834, 848, 862, 879
  for levels 2..10; second table (0x202d7e38) 736, 749, 762, 782, 800, 818, 835, 855, 879 - **assumed** to be the
  BP-307, selected by `power pack bp307`.
- Percent: own linear interpolation over that table (level 2 = 20 % ... 879 = 100 %; 683 = 0 %). It is an
  estimate from the terminal voltage, not a gauge; while charging it reads high (flagged in `power status`).
- Low battery (FUN_2000c9b4 / FUN_2000d448): on the pack alone, AN7 < 0x2ab (683 = 6.14 V); released above 0x30a
  or when a source appears. Stock shuts down after 300 ticks (30 s); here `power lowbat <s>` (default 30 s),
  `power lowbat off` keeps the flag and logs only.
- Temperature (FUN_2000bbcc, 8-bit TEMP): stop below 0x58 or above 0xe7, back inside 0x69..0xde. Which end is
  hot is **assumed** (low count = hot, NTC to ground); the names "hot"/"cold" in the output follow that assumption,
  the limits themselves are stock.
- DC window (FUN_2000c6cc, 8-bit VIN): valid inside 0x84..0xd2 (9.97 .. 15.86 V), lost below 0x7a or above 0xd2.
- Pack sense cross-check (FUN_2000bf5c): BTSENC x 0.9615 against AN7; fault if AN7 is higher by >= 0x69 or lower by >= 0x1bd.
- USB source class: MAX14656 @0x35, as FUN_2001a344: 1.5 s after VBUS read INT_1, 1 s later read it again, if
  `(INT_1 & 0x61) == 0` read STATUS_1; class = table 0x202da1d8 `00 01 03 03 01 02 04 01 00 00 00 00 04 00 00 00`
  indexed by STATUS_1 & 15; up to two retries. Class 0 = not usable, no charge.

## 4. Charger BQ25703A (0x6B on RIIC1) - ICOM's values

Written set and order as stock FUN_20019da0 / FUN_20019e40, only when a value changes:

| Reg | Name | Value | Note |
|---|---|---|---|
| 00h | ChargeOption0 | 0x060E charging / 0x060F inhibited; 0x860F with no source | bit0 CHRG_INHIBIT, bit15 EN_LWPWR; watchdog off. Replicated from stock |
| 02h | ChargeCurrent | table below, never above 960 mA | stock |
| 04h | MaxChargeVoltage | 0x20C0 = 8384 mV, the only value the gate lets through | stock |
| 0Ah | InputVoltage | 0x0000 | replicated from stock |
| 0Ch | MinSystemVoltage | 0x1800 = 6144 mV | stock |
| 0Eh | IIN_HOST | high byte = mA / 50, never above 2800 mA | stock |
| 30h | ChargeOption1 | 0x0210 | replicated from stock |
| 32h | ChargeOption2 | 0x02B7 | replicated from stock |
| 34h | ChargeOption3 | 0x0000 (EN_HIZ never) | stock sets bit 15 in a transmit-related case: not replicated |
| 36h | ProchotOption0 | 0x4A54 | replicated from stock |
| 38h | ProchotOption1 | 0x190C | replicated from stock |
| 3Ah | ADCOption | 0x205F, 0x605F to start a conversion | **deviation**: stock enables 0x0D (IDCHG, ICHG, VBAT); here VBUS, IIN, VSYS too. Measurement only |

Table 0x202d7cf2 (per source):

| Source | Input limit | first phase | operate (radio on) | off (charge while off) | mid |
|---|---|---|---|---|---|
| none | 500 mA | - | - | - | - |
| USB1 | 500 mA | 64 mA | 64 mA | 192 mA | 128 mA |
| USB2 | 1000 mA | 64 mA | 64 mA | 448 mA | 384 mA |
| USB3 | 1500 mA | 64 mA | 192 mA | 704 mA | 640 mA |
| USB4 | 2000 mA | 64 mA | 192 mA | 960 mA | 896 mA |
| DC | 2800 mA | 64 mA | 192 mA | 960 mA | 960 mA |

Time limits (minutes, chosen at the charge start by AN7 band < 0x338 / < 0x35a / < 0x37b / else) are the stock
ones, see `stock[]` in m_power.c. First phase limit 10 min. Profile "mid" is stock mode 2 (FUN_2000d5b0(2)); when
stock selects it is **not understood**; it is offered, never chosen automatically.

Not replicated: the stock special mode that sets MaxChargeVoltage to 0x1800 (6144 mV), the PWM_FREQ switch by
operating frequency (left at the init value), EN_HIZ during transmit.

Chip check as FUN_2001a1c0: 0Ah / 0Eh are read back every 5 s; a mismatch = the charger lost its registers, the
whole set is written again (event). Five times in a row, or three failed writes: the manager stops (hold `chip`,
CHARGE LED blinks 1 Hz).

## 5. Charge state machine (stock states, power struct +0x39)

```
IDLE --all conditions met--> PRE (64 mA) --AN7 >= 0x28b--> FAST (table current)
PRE  --10 min--------------> TIMEOUT
FAST --VBAT(adc) >= 8320 mV and ICHG <= 64 mA, after the first minute--> FULL
FAST --time limit----------> TIMEOUT          (latched until the source changes or the manager restarts)
FULL --AN7 < 0x36f (879)---> IDLE (charge again)
any charging state --hold--> WAIT --hold gone--> PRE
```

Holds (shown as `hold=`): `nosrc`, `nobat`, `hot`, `cold`, `notemp` (no sub-CPU values: link down, no answer, or the
open sub firmware reporting TEMP = 0 because its TEMP divider is not fed yet - **no temperature, no charge**; the open
firmware answers the same request `FC 0C 3F` as ICOM's, after `FC 02 04` = TEMP_PWS on, which the module sends to it), `vin`, `sense`, `chip`, `chgok`, `usbin` (`power usbin off` and the
console's USB host connected; software inhibit only, HIZS is not driven).

In every state other than PRE / FAST the charger has CHRG_INHIBIT set.

## 6. Power state machine

```
RUN --`power off` / POWER 2 s (any page, main loop free; main.c power_key_long) / touch OFF twice--> manager on + source + pack + not full ?
        yes -> CHARGE-OFF   (ICOM's charge-while-off: profile "off", display dark after 10 s, CHARGE LED on,
                             power LED off; POWER short = display on, POWER 2 s or `power on` = watchdog reset
                             = restart through the bootloader; source gone / pack gone / full / timeout -> OFF)
        no  -> OFF (deep standby)
RUN --low battery for the set time--> OFF
OFF --wake pin--> reset through the boot ROM -> bootloader -> this firmware:
        DSFR shows DC / USB / pack and not the key -> CHARGE-OFF (manager on, no automatic test run)
        else -> RUN
```

Power-off sequence (`deep_standby()`): console told; `safe_state()` (transmitter, PWRS, watchdog, GPS / WLAN / BT
off); with the manager on the charger is left inhibited (0x860F without a source); backlight 0 and sub-CPU to
standby (`FB A3`); touch, LCD, LCD rail off; SD dropped; LED off; every port-mode pin of ports 1..11 becomes an
input (alternate-function pins are left); then as stock FUN_20078278: DSCTR bits 7,6 cleared, DSSSR = wake
sources, DSESR = falling edges, DSFR flags cleared, STBCR1 bit 7 then bit 6, WFI loop.

Wake sources: manager off -> 0x0400 (POWER key only; own choice so that a radio switched off with the charger
unmanaged does not start by itself). Manager on -> 0x2418 (stock: /VBUS, POWER, BTDET, DCIN).

POWER key (PWRK, P8_7, low = pressed; service manual p85) - since 2026-12-08 on every page, not only on page POWER
(before, a long press outside page POWER started RE-RUN ALL; the owner found that the key did not switch the radio off):
short (< 1.5 s) = next page; held 2 s (fires while held, `plat.c`) = `power_key_long()` in main.c: console line
`power: POWER key held 2 s - switching off`, time-signal decoding / audio session / transmit ended as for a console
line, receiver stopped, RF front end idle, then `power_off("POWER key", 0)` (the rules above). The hold time is the
2 s this firmware already used for page POWER and for "on" in CHARGE-OFF; ICOM's own hold time was not traced in the
stock firmware [own choice]. The event is acted on only from the main loop: when the long press fires while a job
blocks it (`diag_job` in plat.c: any console command - `subflash`, `ic553`, `fpga` / `dsp load`, watch views - or the
LCD SUB-CPU buttons) the radio is NOT switched off and the console says `POWER key held while console command `x` ran:
NOT switched off ... hold POWER 2 s again`. During a test run (automatic, RE-RUN ALL, `run ...`) the press asks the run
to end like Ctrl-C (`run aborted`), then the radio goes off. In CHARGE-OFF the 2 s press keeps its meaning "on".
`dbg wait <ms>` is a do-nothing blocking command for the emulator test (test_m_power.py `key_off`).

## 7. Console

```
power status                      everything measured, as key=value words
power events                      the last 24 events (also in the RAM log, prefix "power:")
power rails                       the supply enables and their present state (read only)
power page                        show LCD page POWER
power charge on | off             charge manager (off = charge inhibited, then the charger is left alone)
power charge profile operate|off|mid
power off [deep]                  off; `deep` skips charge-while-off
power on                          from charge-while-off: restart
power pack bp272|bp307            level table
power usbin on|off                charging from a USB data port while the console host is connected
power lowbat on|off|<seconds>     low-battery shutdown
power save on [seconds] | off     backlight to level 10 after the idle time; POWER key, touch or a power command = back to 60
power dim <0..100>                backlight level now
power bltime <seconds>            display time in charge-while-off
power tick <minutes>              emulation aid: charge clock ahead
power poke <reg hex> <value hex>  shows the gate: a value that is not ICOM's is refused
```

Tests: `run m_power` = `pwsense`, `pwchip`, `pwusbint` (read only, part of `run all`).

LCD page POWER: page number INPUTS + 2, its own (before the merge it shared INPUTS + 1 with page GPS and an `entered` flag told
the two apart; the flag is gone). It is **outside the NEXT PAGE cycle** (results, SUB-CPU, INPUTS, GPS, first page). `power page`
shows it; charge-while-off shows it by itself; NEXT PAGE / POWER short leaves it to page 1. Putting it into the cycle means
changing `ui_next_page()` / the page count in `ui_redraw()` (ui.c) and the tests `lcd` (test_subdiag), `pages` (test_m_audio).

Fault guard: a CPU fault inside `power_poll()` (seen in the rig when the ADC is unmapped) stops the background
sensing and switches the manager off (charge inhibited) instead of faulting on every pass.

## 8. API (m_power.h)

`power_init()`, `power_poll()`, `power_cmd()`, `power_off(why, deep)`, `power_refresh(full)`, `power_event()`,
`power_boot_charge_only()`, `power_charger_write_allowed()`, `struct pw_status pw` (all measured values and states),
page hooks `ui_power_page()`, `power_page_redraw()`, `power_page_touch()`, `power_page_poll()`.

## 9. Power save

Implemented: backlight dimming through the sub-CPU (`power save`), display off in charge-while-off, sub-CPU standby
and deep standby at power-off. **Not implemented:** CPU clock modes (the rig forbids FRQCR writes and stock's use
of them was not traced), any sleep mode other than deep standby, PSVS.

## 10. Not verified / open questions

1. Nothing was run on hardware or on the shared QEMU model. The QEMU model is expected to enter deep standby on
   the WFI with STBCR1 = 0xC0 and to reset on an enabled DSSSR pin edge; not tried by me.
2. Whether DSFR wake flags survive the boot ROM and the bootloader until `power_init()` reads them. If the
   bootloader clears them, a wake by a source starts normally (RUN, manager off) and charge-while-off after a wake
   does not happen.
3. Pin state in deep standby: stock's pin preparation before FUN_20078278 was not traced. Here all port-mode pins
   become inputs and the board's pull resistors are relied on for the enables.
4. The bootloader's POWER-key handling after a wake (3 s = menu) applies; a short press must start the firmware -
   not tried.
5. Hot / cold direction of TEMP, the BP-307 table assignment, profile "mid", the 6144 mV special mode.
6. ICHG reads 0 in both emulators, so "full" is decided there by VBAT alone.
7. `usbin` uses the console connection as "data host present"; stock uses the USB enumeration state plus HIZS.
8. Console commands other than `power` still work in CHARGE-OFF (for example `run all` would raise PWRS).
9. The percent estimate is not calibrated against a real pack.
