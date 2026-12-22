# MENU > Calibration: an ICOM-style adjustment menu (proposal, 2026-12-22)

Status: PROPOSAL for the owner's review. Nothing implemented. Owner request 2026-12-22: "instead of showing all the
raw data directly, build something like ICOM's service menu, with the same logic".
SM = IC-705 service manual S-15707XZ-C1; page numbers are PDF pages, SM page in brackets (SM 5-N = PDF 18+N).

## 1. ICOM's adjustment mode

- **Equipment (p.19 [5-1]):** 13.8 V / 5 A PSU + ammeter 500 mA..5 A; SSG 0.1 uV..32 mV (-127..-17 dBm); RF power meter
  0.1..20 W; SWR 2.0:1 dummy load; frequency counter +-1 ppm; AG 1.5 kHz / 30 mV into the JIG plug; AC millivoltmeter.
  "NEVER transmit while the SSG is connected" (p.19); 40..50 dB attenuator before test equipment, never > +20 dBm into ANT (p.2).
- **Entry (p.20 [5-2]):** JIG plug in [MIC], hold [MENU]+[FUNC] at power-on -> Adjust Mode main menu.
- **Keys (p.20):** up/down = previous/next item; MAIN DIAL = value (TX/ID items with [QUICK] held); [SET] = start the automatic
  adjustment or store the value, then select the next item; [EXIT] = back. The screen shows item name and value.
- **Menus (p.21 [5-3]):** RX (HF/50, VHF, UHF), REF, TX/ID (ID, HF, 50M, VHF, UHF), FRONT (keys, dial, LEDs, touch, p.22 [5-4]).
- **Sequences:** each sub-menu is a fixed numbered sequence starting with a "Preparation" item (what to connect). Each item names its
  condition (SSG frequency and level, load, receive, or "automatically transmits").
  - Automatic items: [SET] (1 beep) -> the radio measures -> 2 beeps -> next item.
  - Manual items: turn the dial until the external meter reads the target, [SET] stores and steps on.
- **Items (p.23-37):** idling (VDL IDL, FINAL ID/IDV, DRIVER IDV per band group; all 70M items skipped, p.23); HF / 50 / VHF / UHF TX
  (power set, total gain, Po points 0.1 W..10 W and TUNE, power balance points, AM ratio, ALC, drive gain, ID-APC; SWR2 with a 2:1
  load, p.24-31); REF OSC at 435.000000 MHz +-30 Hz by TX (p.32); RX: total gain PRE off / PRE1 at -73 dBm, S0 / S9 / S9+60 per
  HF / 50 / VHF / UHF, IF traps, tuned BPFs (p.33-37). No squelch, voltage or Id-meter item in the SM.

## 2. Today's MENU > Calibration

- A read-only list: the source row plus 61 built-in S-meter rows (app/menu.c, app/meter.c `smcal[]`), about 13 pages. Nothing can be
  changed or stored there.
- Other calibration data, none of it on the menu: ICOM's block 0x3FD00..0x3FE93 read only (rtcore/cal.c); `pocorr[]` Po display factor
  (rtcore/tx.c); `tx bias` / `tx idle` RAM only; `reftrim` (rtcore/ref.c, the only stored calibration key); fixed VIN / pack scales
  (rtcore/power.c); PAVG self-calibration in RAM (rtcore/rx.c).
- Block S budget: with the owner's settings 669 B compact + header = 3 pages, 10 hot ring slots; 83 B left before a 4th page
  (8 slots, still within the v87 design).
- Screen 480 x 272 (docs/UI_DESIGN.md), layout files ui/*.LAY.

## 3. Proposed design

### 3.1 Principles
- **Overlay only:** never write 0x3FD00..0x3FE93, chip-ID 0x3FF80.., touch cal 0x3FF30. Each item stores a correction in block S;
  absent key = default; RESET deletes the key.
- **ICOM's structure, our names:** groups, each an ordered sequence with a Preparation page; one SET key (SET 1 measures / keys,
  SET 2 stores and moves on); START runs a group's sequence.
- **TX safety:** TX items refuse unless TX is enabled, the frequency is allowed, the operator confirmed "dummy load / power meter
  (or analyser through the 50 dB pad) connected, NO signal generator on ANT", DC input 12.5..14.5 V for 100 % items, no SWR fault;
  key-down <= 5 s per capture; every PA guard stays active. While an RX item page is open all TX is inhibited.
- **The radio sets itself** for each item (frequency, mode, filter, AGC, P.AMP/ATT, NB/NR off ...) and restores the operator's state on exit.
- **Status per item:** default / adjusted / check only; ICOM-owned groups: ICOM aligned / never aligned (read only).
- Raw tables only under "Raw data". No ICOM code: item structure, conditions and RE facts only.

### 3.2 Items
- **G0 Test set-up:** pad / cable loss (default 50.5 dB), key `Ya`.
- **G1 Reference (p.32):** R1 TX method (435.000000 MHz, low power, counter) and R2 RX method (SSG / GPSDO, zero beat, no TX); key `reftrim`.
- **G2 Receive / S-meter (p.33-37):** one point per front-end class: LF 0.475, HF 14.0755, 50.3145, 70.1555, VHF-low 100.0015,
  144.1755, 432.1755 MHz; tone at f + 1.5 kHz, default -73 dBm; captures OFF / PRE1 / PRE2 / ATT deltas (0.1 dB, +-12 dB);
  keys `Y0`..`Y6`. Check-only items S9+40/+60 and S0 / floor.
- **G3 Transmit (TX):** T1 Po per point (ICOM's balance frequencies + 50..70, 145, 435 MHz; dial while keyed until the radio equals the
  external meter, or type the reading), display factor only, key `Yp`; T2 Po check 10/25/50 %; T3 SWR meter with a 2:1 load, key `Yw`;
  T4 PA idling: measure and show only; T5 ICOM alignment status (read only).
- **G4 Meters (own):** DC input voltage `Yv`, battery voltage `Yc`, drain current `Yi` (display factors from a DMM / ammeter reading).
- **G5 Front end, advanced (phase 3):** VHF/UHF tuned BPF and IF trap overrides (`Yf`, `Yt`) - change sensitivity, owner decision.
- **G6 Raw data:** the effective S-meter table, Po factors, SWR k, ICOM block summary, REF word, the stored key text.

### 3.3 Storage
Block S text only, `Y` key codes (none in use). Typical set ~75 B (still 3 pages, 10 slots); everything adjusted ~330 B
(4 pages, 8 slots, never fewer). Alternative (rejected unless the owner wants it): a binary page at memory 0xFC00.

### 3.4 Screens (480 x 272)
```
A  MENU > Calibration                      B  MENU > CAL > Receive
+----------------------------------------+   +----------------------------------------+
|MENU > Calibration              1/2     |   |MENU > CAL > Receive            1/2     |
|Test set-up        pad 50.5 dB          |   |LF 0.475 MHz            default         |
|Reference          adjusted (-12)       |   |HF 14.075 MHz           adjusted  -0.4  |
|Receive (S-meter)  3 of 7 adjusted      |   |50 MHz                  default         |
|Transmit (Po, SWR) TX - 4 adjusted      |   |70 MHz                  default         |
|Meters (Vin, Id)   default              |   |VHF 144 MHz             adjusted  +1.2  |
|[BACK][<PAGE][PAGE>][     ][  MENU    ] |   |[BACK][<PAGE][PAGE>][START][ RESET ALL ]|
+----------------------------------------+   +----------------------------------------+
C  item page
+----------------------------------------+
|MENU > CAL > RX > HF S-meter   2/7  ADJ |
|Connect  SSG to ANT: 14.075500 MHz      |
|         level [-73.0 dBm]  (tap: edit) |
|Radio    14.074000 USB 2.4k PRE off  TX LOCKED |
|Live     raw 197   -72.6 dBm   S9       |
|Stored   OFF -0.4 dB  (default 0.0)     |
|Message  SET: measure (2 s)             |
|[BACK][<ITEM][ITEM>][ SET ][RESET][STEP]|
+----------------------------------------+
```

## 4. Implementation and tests
1. rtcore/calusr.c: key table, check / load / apply, getters hooked into rx.c (S-meter), tx.c (Po, SWR display), power.c
   (meters); console `cal`.
2. eepcfg_keys.h codes, empty = default; budget test (all keys at extremes <= 4 pages, >= 8 slots).
3. Capture service in the RT-core (applies the item's settings, TX conditions and time limit, returns the proposed value; storing is the second SET).
4. Application: G_CAL sub-groups, SC_CAL screen with ui/CAL.LAY, the 61 read-only rows moved to Raw data.
5. Tests (emu/fw): S-meter capture / reset, TX refusals and timeout, Po factor applied to the meter only, SWR, compact round-trip and
   budget, an EEPROM write trace (zero writes outside block S), UI goldens.
Phase 1: G0, G1, G2, G3 T1/T2/T5, G6. Phase 2: T3, G4. Phase 3: G5, T4 store (if approved).

## 5. Owner decisions (2026-12-22, owner: "Tak" to every recommendation)
1. Po: a display correction only; the true output is not trimmed.
2. S-meter: one point per front-end class (7 points).
3. SWR: a display correction only; the protection uses the more pessimistic of raw / corrected.
4. Bias: measure and show only, never stored.
5. Reference: both methods (TX with a counter, RX with an SSG / GPSDO) plus a GPS check.
6. Storage: text keys in block S.
7. Access: entry with a confirm dialog, plus RESET ALL.
8. Tuned-BPF / IF-trap overrides: deferred (not in phases 1-2).
9. Front-panel test and our own touch calibration: added as items.
Implementation: fw 20261222v95 or later, after v94; phase 1 = G0, G1, G2, G3 T1/T2/T5, G6, Q7, Q9; phase 2 = T3, G4.

## 5a. The questions as asked
1. Po: display correction only, or also trim the true output (APC target scaled <= 1.0)?
2. S-meter: one point per front-end class (7), or HF per band?
3. SWR: display only, or also protection (guards use the more pessimistic value)?
4. Bias: may PA idling ever be stored?
5. Reference: TX method, RX method (GPSDO / SSG), both; GPS check?
6. Storage: block S text keys, or a separate binary page?
7. Access: open, or guarded (confirm dialog / long press, RESET ALL)?
8. Tuned-BPF / IF-trap overrides: wanted?
9. Front-panel test and our own touch calibration as items?
