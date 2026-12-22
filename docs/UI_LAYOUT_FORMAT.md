# RADIO screen layouts and themes: the file format (diag 0.8I)

The RADIO screens are not hard-coded. Each screen is a text file of widgets. The firmware draws the widgets
(`main/diag/m_radio_view.c`) and the parser lives in `main/diag/m_ui_lay.c`. Colours come from theme files. You can change a screen
by editing a file on the SD card: no recompiling.

## Files

| File on the card | Screen | Template it follows (docs/ui_ref/, drawn at 2x, halved here) |
|---|---|---|
| `\OPEN705\UI\MAIN.LAY` | home screen (default) | 01 Main (`Main.dc.html`) |
| `\OPEN705\UI\SCOPE.LAY` | scope first (M.SCOPE key); 20261222v95: home's header (status row, frequency, mode / filter chips), the S-meter and the value chips AGC / P.AMP / span / 2D-3D, no key row | S1 Scope first (`ScopeMain.dc.html`) |
| `\OPEN705\UI\METER.LAY` | 20261222v95: the analog moving-needle meter under home's header (MODE sheet tile METER, or the home screen) | own design, `app/ameter.c` |
| `\OPEN705\UI\ANALOG.LAY` | home screen, needle meter | L1 Analog (`AnalogMain.dc.html`) |
| `\OPEN705\UI\DUAL.LAY` | home screen, dual watch (SUB = VFO B until dual receive exists) | 02 Dual (`Dual.dc.html`) |
| `\OPEN705\UI\BAND.LAY` | band select | 03 Band (`Band.dc.html`) |
| `\OPEN705\UI\MODE.LAY`, `FILTER.LAY` | 20261218: the mode and filter pickers of home screen B (MAIN.LAY is variant B since 20261218; BAND.LAY is its BAND sheet) | docs/ui_proposal/png/sheet_mode.png, sheet_filter.png |
| `\OPEN705\UI\MENU.LAY` | menu: the setting groups as tiles | 04 Menu (`Menu.dc.html`) |
| `\OPEN705\UI\GROUP.LAY` | the items of one group (list) | (0.8J) |
| `\OPEN705\UI\EDIT.LAY` | the value editor of one item | (0.8J) |
| `\OPEN705\UI\XVTR.LAY` | transverter profiles | 05 Xvtr (`Xvtr.dc.html`) |
| `\OPEN705\UI\FREQ.LAY` | direct frequency entry | 06 FreqEntry (`FreqEntry.dc.html`) |
| `\OPEN705\UI\THEME_DAY.PAL`, `_NIGHT`, `_PHOSPHOR`, `_AMBER` | the four themes | Main / N1 Night red; Phosphor and Amber colours are estimates (their designs are not in docs/ui_ref yet) |

The built-in copies are `main/diag/ui/*.LAY` / `*.PAL`. They are compiled into the firmware unchanged (`tools/lay2c.py`).
`ui export` writes them to `\OPEN705\UI\` as a starting point for editing.

**Fallback.** A file that is missing is replaced by its built-in copy. So is a file with any error. The UI therefore always
works:
- the error ("MAIN.LAY line 3: unknown bind 'xx': built-in used") is shown on the screen's info line and in `ui list`;
- `ui check MAIN.LAY` names the line and the reason without changing anything;
- a theme file with an error is refused the same way.

Limits: 6 KB a file, 56 widgets a screen, 199 characters a line, 39 characters of `text=`.

## Layout lines

```
# comment (also after the fields)
screen MAIN                                   (optional; the file name decides the screen)
<type> <id> <x> <y> <w> <h> [key=value ...]
```

- `x y w h` are pixels on the 480 x 272 screen. The rectangle must lie on the screen.
- Widgets are drawn in file order: a later widget covers an earlier one. A touch goes to the topmost widget that does
  something.
- `id` is a free name for your own reference.

### Widget types

| type | draws | notes |
|---|---|---|
| `box` | a filled rectangle (`bg=`) and/or a frame (`bd=`) | backgrounds, panels |
| `sep` | a line in `fg=` (default `line`) | use h=1 or w=1 |
| `label` | text: `text=` then the bind's text | `align=l/c/r`; turns `accent` when its `on=` bind is set |
| `freq` | 7-segment frequency (`bind=freq.main` / `freq.sub`) | `font=dig_l/dig_m/dig_s`. The main one is coloured MHz amber, kHz text, Hz grey and has the step bar. A tap on a digit makes it the step, unless `tap=` is given. |
| `vfotag` | framed VFO name (`bind=vfo` / `vfo.sub`) | filled in NIGHT |
| `meter` | the shown meter: its VALUE as the left label (08L: "S9+20" / "-53 dBm" with the dBm setting / "Po 5.0W", fixed 62 px), segmented bar, peak marker, scale labels (h >= 20) | BAR/NEEDLE style (menu, `meterstyle=`) turns it into a needle; defaults tap=`meter.next`, hold=`meter.style` |
| `needle` | the shown meter as a needle on an arc | always a needle; the arc angle follows the rectangle's shape |
| `scope` | panorama: spectrum `spec=` px high, the waterfall below; or the 3D waterfall in the whole rectangle | takes strokes: tap = tune, double tap = zoom, hold then drag = zoom |
| `key` | a touch key: `text=`, `tap=`, `hold=` | `style=ctx` = the accent-framed context key; `on=` fills it |
| `tile` | a key with lines split at `\|` (`bind=band.tile:N`) | band tiles: the band in use is highlighted, the MULTI selection too |
| `list` | the open setting group: `rows=` rows of `name ... value >`; in CHOICE the choices | a tap opens the item (its editor, or runs its action) / takes the choice; MULTI selects, MULTI push opens / OK |
| `bar` | a level bar: rounded track and fill, the bind's state in per mille (`pop.level`) | the knob popup |
| `level`, `axes`, `trace` | 20261220, the MOTION screen (app/motion.c): the bubble level over an artificial horizon (rings 2 / 5 / 10 deg, 15 deg at the edge); the X / Y / Z bars (+-2 g); the last 5 s of X / Y / Z (+-1.25 g) | binds `accel:N`, actions `accel:N` (ui.h motion_bind / motion_action) |
| `ameter` | 20261222v95, the METER screen (app/ameter.c): the analog meter - a lit face with the S / Po / SWR / ALC scales (a meter with no printed scale: on the ALC arc), the needle with its own ballistics, the peak-hold ghost needle, the value top left, the meter's name top right | defaults tap=`meter.next`, hold=`meter.peak`; at most 464 x 174 (its face cache) |
| `sky`, `snr` | 20261220, the GPS screen (app/gnssview.c): the polar sky plot (elevation rings 0 / 30 / 60, north up, colour = the system, filled = used; `tap=gnss:9` selects the nearest satellite); the SNR bars with the systems' legend | binds `gnss:N`, actions `gnss:N` (ui.h gnssv_bind / gnssv_action) |

### Keys

| key | value |
|---|---|
| `text=` | fixed text; `"quoted"` keeps spaces |
| `bind=` | what the widget shows (table below); `name:N` passes N (e.g. `band.tile:6`) |
| `on=` | a state bind that highlights the widget (`mute`, `nb`, `nr`, `pre`, `att`, `scope.on`, `3d`, `night`, `on`) |
| `tap=`, `hold=` | an action (table below); `name:N` or `screen:NAME`. Hold = held 0.6 s; without `hold=`, holding does the tap action |
| `font=` | 0.8K, Nunito anti-aliased (below): `small` 11 px, `label` 14 px, `big` 19 px, `huge` 34 px, `dig_l` / `dig_m` / `dig_s` frequency digits 62 / 30 / 20 px (aliases `digits_xl` / `digits_m` / `digits_s`); `seg_l` / `seg_m` / `seg_s` = the 7-segment digits of 0.8I (optional) |
| `fg=`, `bg=`, `bd=` | a theme colour name, `#RRGGBB`, or `none` |
| `align=` | `l`, `c`, `r` |
| `rows=` | list: rows (1..301; a `deco` with rows=300 is the SSTV / WEFAX picture, rows=301 the DATV picture, 20261219); `spec=` scope: spectrum height |
| `style=ctx` | key: the context key |
| `style=chip` / `groups` / `stack` / `3d` / `fil` | 20261218, home screen B: `chip` a value chip (key) or sheet tile (tile), radius 6, the selected one accent on shade; `groups` a `freq` at 1 Hz in groups of three, 52 px below 1 GHz / 44 px from 1 GHz, Hz group 34 / 28 px dim, the digits left of the kHz group amber - its `tap=` acts there, the kHz / Hz digits set the step; `stack` a `meter` as its value (S units only) over a 72 px bar; `3d` a `scope` that is always the 3D surface, the tuned frequency a marked column; `fil` a filter tile with its pass band to scale |

**The common style (20261218, docs/UI_CONSISTENCY.md).**
- Every `key`, `tile` and `list` row is drawn as the home screen's chip: radius 6, `sel` fill (the default `bg=`), no frame unless
  `bd=` is given. A caption is bold: 19 px, or 14 px bold when it does not fit or `font=label`. The keys of one row share one size.
- One state mark everywhere:
  - in use / open / `on=`: `shade` fill, a 2 px accent ring, the caption in the accent;
  - MULTI selection: a 1 px dim ring;
  - `style=ctx`: the caption in the accent, no ring.
- A `label` with `bd=` is a field: rounded, the text inset 6 px.
- `style=chip` on a key now only means that the chip picks its own caption size (the home screen's value chips). On a tile it means
  the sheet-tile text layout.
- The grid: 8 px margins, 6 px gaps; header y 0..22 with a rule at y 22; key rows y 226..270 (44 px).

### Binds

| bind | shows |
|---|---|
| `mode`, `filter`, `agc`, `pamp`, `flags`, `vin`, `utc`, `rx` | the status bar items (UTC only when the RTC holds a valid time) |
| `vin`, `vd`, `iin` | 0.8L supply. `vin`: the DC jack voltage (was `vd` before 0.8L). `vd`: the PA supply VDL (SM p93 / p86; "Vd --" without a reading). `iin`: the charger's input current "Iin 0.40A", 50 mA steps, valid only while the gated charge manager runs the charger ADC and a DC / USB source is there. On the battery alone it shows the coarse discharge current "Ibat~0.3A" (256 mA steps); otherwise "Iin --". A total supply current is not measurable on this radio |
| `vfo`, `vfo.sub`, `mode.sub`, `filter.sub`, `step`, `rit`, `band` | VFO, the other VFO, step, RIT, band name |
| `freq.main`, `freq.sub` | frequencies (for `freq` widgets) |
| `info` | the other VFO + pass band, or a message for 5 s |
| `msg` | only the message |
| `meter.value` | the meter's value + the knob function (`S9+10 >AF`) |
| `smeter`, `meter.name` | the meter's value / name |
| `scope.lo`, `scope.hdr`, `scope.hi` | the frequency scale: left edge, SPAN . 2D/3D . REF, right edge |
| `page` | the menu page |
| `entry`, `entry.tune` | frequency entry: typed text, the frequency it gives in MHz |
| `xvtr.n`, `xvtr.name`, `xvtr.if`, `xvtr.rf`, `xvtr.lo`, `xvtr.err`, `xvtr.txd`, `xvtr.tx`, `xvtr.pwr` | the transverter profile shown (20261218v30: IF, the RF it stands for, the LO derived, LO error, TX delay, transmit state (on = TX inhibited by the power limit), power limit) |
| `band.tile:N` | band N's tile: name, frequency, mode and stack register |
| `theme`, `home` | theme name, home screen |
| `menu.tile:N`, `menu.path`, `saved` | group N's tile (name, summary; MULTI selection highlighted), "MENU > group", saved / changed |
| `edit.name`, `edit.value`, `edit.help` | the editor: item, its value (cursor digit / character), what the keys do |
| `kbd.key:N`, `kbd.text`, `kbd.count`, `kbd.shift`, `kbd.page`, `kbd.show` | 20261216v04, the keyboard of the text fields (KBD.LAY): the character of key slot N on the page shown (0..9 top row, 10..18, 19..25), the typed text ("*" for a password / PIN unless SHOW, a "_" cursor), "n/max", the SHIFT key ("SHIFT" / "CAPS"; "#+=" / "123" on the symbol pages; state: shift on), the page key ("123" / "ABC"), "SHOW" / "HIDE" (state: shown) or "CLR" for a field that is not secret |
| `filter.w`, `txpwr`, `batt`, `scope.tick:N` | 20261218: the filter width ("2.4k", "500"); the RF power setting ("RF 10%"); the battery ("87%" + a glyph from the RT-core's EV_POWER level, "DC" / "USB" without a pack); the 3D scale's label N (0..4, left edge .. right edge: MHz below 1 GHz, offsets "-12 kHz .. +12 kHz" from 1 GHz) |
| `band.sheet:N`, `mode.tile:N`, `fil.tile:N` | 20261218: the sheets' tiles: "40m\|7.074 USB"; "CW\|600 Hz pitch" (MODE.LAY order LSB USB CW CW-R RTTY RTTY-R AM FM WFM DV); "2.4k\|300 - 2700 Hz" (FIL1..3 of the mode in use); state 1 in use, 2 MULTI selection |
| `vfo.ind` | 20261218: home screen B - "SPLIT  RIT +0.12  XFC", each part only while on (rad_split, rad_rit_text(), rad_xfc); empty when all are off |
| `dsp.own` | "DSP own 21D" / "DSP ICOM" (state: our IF-DSP loaded) |
| `agc.v`, `pamp.v`, `span.v`, `view.v` | 20261222v95, SCOPE's value chips: "AGC F" / "AGC M" / "AGC S" / "AGC off"; "P.AMP1" / "P.AMP2" / "ATT" / "P1 ATT", off = "P.AMP" dimmed (state: either on); "48k" / "100k" / "1M"; "2D" / "3D" |
| `meter.line` | 20261222v95, METER's bottom line: transmitting = "Po 5.0W   SWR 1.3   ALC 30%   Id 1.45A   Vd 13.8V", else the message line (state 1, accent) or SPLIT / RIT / XFC / RDS |
| `knob` | the AF/RF-SQL knob: what it sets and the value ("AF 22", "RF 255", "SQL 0"); lit for 3 s after a turn or push (replaces ">AF") |
| `pop.name`, `pop.value`, `pop.level` | the knob popup (POPUP.LAY): "VOLUME" / "RF GAIN" / "SQUELCH" / "PBT SHIFT" / "PBT WIDTH", the value, its level per mille. Shown over the screen while a knob turns, gone 1.8 s after the last change; the screen under it is untouched (an overlay buffer) |

### Actions

| action | does |
|---|---|
| `menu`, `screen:NAME`, `back` | open the menu / a screen / go back |
| `mode.next`, `mode.prev`, `fil.next`, `fil.prev`, `agc.next`, `agc.off`, `pre`, `att`, `nb`, `nr`, `mute` | receiver settings |
| `knob.next` | AF -> RF -> SQL on the AF/RF/SQL knob |
| `vfo.swap`, `vfo.copy`, `step.next`, `step.prev` | VFO A/B, A=B, tuning step |
| `scope`, `scope.3d`, `span.next`, `ref.next` | home <-> SCOPE screen (starts the panorama), 2D <-> 3D, span, reference |
| `meter.next`, `meter.style`, `meter.sel:N` | next meter, BAR <-> NEEDLE, meter N (0 S, 1 Po, 2 SWR, 3 ALC, 4 COMP, 5 Id, 6 Vd) |
| `meter.peak` | 20261222v95: the METER screen's peak-hold ghost needle on / off (20261222v96: stored as `meterpeak`, default 0 = off; also MENU > Meters > Peak needle) |
| `home.next` | MAIN -> ANALOG -> DUAL -> METER -> MAIN (no built-in layout binds it; MENU > Display > Home screen is the choice) |
| `band.go:N`, `band.next`, `band.prev`, `band.stack` | bands (a tile's `band.go` takes its own band) |
| `entry.digit:N`, `entry.dot`, `entry.del`, `entry.clr`, `entry.unit:HZ`, `entry.enter`, `freq.entry` | frequency entry (`entry.unit:1000000` = MHz, `:1000` = kHz, enter = MHz) |
| `menu.prev`, `menu.next`, `xvtr.prev`, `xvtr.next`, `theme.next`, `home.next`, `radio` | pages, profiles, theme, home screen, receiver on/off |
| `group.open:N`, `edit.dec`, `edit.inc`, `edit.left`, `edit.right`, `edit.ok`, `edit.cancel`, `cfg.save`, `xvtr.edit:F` | the settings menu (below); `xvtr.edit:F` edits field F of the shown transverter profile on the keyboard (20261218v30: 0 name, 1 IF, 2 RF, 3 LO error, 4 TX delay, 5 power) |
| `kbd.key:N`, `kbd.shift`, `kbd.del`, `kbd.page`, `kbd.space`, `kbd.show` | the keyboard (20261216v04): type slot N, SHIFT (one capital; again = caps lock, `kbd.shift:1` = caps lock; on the symbol pages 123 <-> #+=), backspace (held: repeats), letters <-> symbols, a space, SHOW / HIDE (CLR for a field that is not secret). `edit.ok` checks the field's limits (refused: a message, the keyboard stays), `edit.cancel` (and EXIT) leaves it unchanged |
| `sheet:NAME`, `mode.set:N`, `fil.set:N` | 20261218, home screen B: open the sheet BAND / MODE / FILTER (the same again = closed, another = replaces it); take mode tile N / filter N (1..3) and close the sheet |
| `scope.speed` | the shown view's history speed (2D or 3D): 20 -> 10 -> 5 -> 2 -> 1 -> 0.5 lines a second (SCOPE.LAY: SPAN held) |
| `tx` | says "TX disabled" (this firmware never transmits) |
| `na` | says "<the key's text> not available yet" |

When the receiver is off, any receiver action starts it first.

## Physical keys

The physical keys are NOT part of the layouts. The firmware binds each key to the function printed on it
(`docs/UI_PHYSICAL_KEYS.md`, service manual p22):
- MENU = `menu`, EXIT = `back`, M.SCOPE = `scope`;
- AF/RF/SQL push = `knob.next`; TWIN PBT push = shift/width, held = PBT clear;
- MULTI turn/push = selection/apply in the BAND and MENU lists, elsewhere "MULTI menu not available yet";
- every other printed function says "<FUNC> not available yet", and VOX / BK-IN / dTX say "TX disabled".

A layout cannot rebind them. An advanced remap in the menu is not implemented (off by default).

## Themes (`THEME_<NAME>.PAL`)

One `name #RRGGBB` (or `name=#RRGGBB`) a line, `#` comments on their own lines. A name that is left out keeps the built-in
colour. Names: `bg text dim line accent cyan key keyb scope wf hz barbg fill shade sel wfhi keyon`. The waterfall runs
`wf` -> `cyan` -> `wfhi`; the meter bar is `cyan` on `barbg` with the peak in `accent`; the spectrum is `cyan` over `fill`
with the pass band in `shade`.

## The settings menu (0.8J, `main/diag/m_settings.c`)

Every setting can be changed on the screen; RADIO.CFG is only the storage (and a backup / import format).

- **MENU**: ten group tiles: Display, Audio, Receiver, Scope, Meters, Bands / Stacks, Transverters, Calibration (the S-meter
  table, read only), System (UTC time, IF-DSP / FPGA image, firmware, save), Diagnostics (pages, touch log, layouts).
- **GROUP**: the items with their values; tap = open.
- **The editor follows the item's type** (08L). Values apply at once; MULTI push = OK; CANCEL brings back the value before.
  - Enumerations, on/off and image choices: **CHOICE** (CHOICE.LAY), a window listing the choices with the current one marked
    "* now". Tap one to take it; MULTI moves through them.
  - Ranges: **EDIT** with big `-` / `+`, held = auto-repeat; MULTI turns the value.
  - Long numbers and names: `<` `>` move the cursor, digit by digit or character by character.
- **Image choice**: the card's `*.LDR` / `*.RBF` in `\DIAG` and `\OPEN705`, or ICOM's. With the receiver off, OK runs the same
  CRC-checked load as the autostart (allow-list); a refused image is not taken. With the receiver on it is checked at the next start.
- **Write-back**: on SAVE, or when the menu is left with a changed setting.
  - Sequence: `RADIO.TMP` is written and read back; the old file becomes `RADIO.BAK`; `RADIO.TMP` becomes `RADIO.CFG`.
  - Lines the menu does not manage (comments, `freq=`, unknown keys) stay as they are. A managed key is replaced in place, a
    later duplicate is dropped, and `night=` becomes `theme=`.
  - A card error never counts as "no file": the save stops instead of writing a file without the owner's lines.
- Managed keys: `bl theme home uiset keys af mute aflimit usbaf agc step dialdiv autostart runall adcprime restart scope3d
  meterstyle meterdyn meter pep smeterdbm dsp dspcrc fpga fpgacrc xvtr1..xvtr4`.
- Transverter profiles (20261218v30, docs/API.md 21): `xvtrN=v2,name,if_kHz,rf_kHz,lo_error_Hz,txdelay_ms,power_mW` (the old `xvtrN=name,rf_from_kHz,rf_to_kHz,if_kHz,lo_error_Hz,power_mW` still loads). The power limit caps TX on an active TRV band (0 = TX inhibited); the
  numbers are typed on the keyboard.

## Fonts, anti-aliasing, drawing (0.8K)

- **Fonts.** Nunito (SIL Open Font License 1.1, `main/fonts/nunito/OFL.txt`; rounded forms, a weight axis), rasterized at build
  time by FreeType (`tools/fontgen.py` in the `o705-fonttool` container) to 4-bit alpha glyphs.
  - The vertical metrics come from the font: ascent / descent and the cap height of "H". The descenders g j p q y hang below
    the common baseline (`ui fonts check`).
  - Digits are tabular: each digit is centred in a cell as wide as the widest digit, so the frequency does not move.
  - Glyph sheets: `ui fonts <n>` / `ui fonts`.
- **Anti-aliasing** (`ui aa on|off`, MENU > Display, `aa=`): Wu lines at 1/16 px for the spectrum trace, the meter arc, needle
  and ticks; rounded keys / tiles / rows (radius 3-4) with blended corners; a soft top on the spectrum fill and on the 3D
  traces. 16 blend levels; fonts always anti-aliased.
- **No flicker.** RADIO draws into a RAM back buffer and copies only finished rectangles to the visible frame buffer
  (`main/diag/m_gfx.c`).

## Scope settings (0.8J / 0.8K)

- The live trace follows every DSP frame, smoothed (`smooth=0..4`: 1/2^n of each new frame).
- The waterfall / 3D history take one line per SPEED period (`wfspeed=`, `speed3d=`: index 0..5 = 20 / 10 / 5 / 2 / 1 /
  0.5 lines a second; defaults 10 and 2). Each line is the average (`scopeacc=avg`) or peak (`peak`) of the frames since the
  last line.
- `scopeauto=1` (default): with our IF-DSP the home strip runs the scope from the start.
- Colour (08L): the waterfall and the 3D surface are coloured by strength. `wfmap=classic` (black, dark blue, blue, cyan,
  green, yellow, orange, red, white), `mono` or `theme`; the NIGHT theme uses a red map. The display range above REF is
  `range=30|45|60|75` dB (also the 2D trace height). Console: `radio scope map ...`, `radio scope range ...`.
- Spans: codes 0..3 = 48 / 24 / 12 / 6 kHz. Codes 4..8 use the wide path (FPGA OWN15 + IF-DSP 22A/B), whose 240 bins cover the
  whole sample rate: 204.8 kHz, 512 kHz, 1.024, 3.072, 6.4512 MHz, and the edges and labels use those widths. Above 25 MHz
  codes up to 5 only (SM p76).

## Console and settings

- `ui list` | `reload` | `check <file>` | `export` | `screen <NAME>` | `theme <NAME>` | `home MAIN|ANALOG|DUAL` | `set sd|builtin`
- MENU: Theme, Home screen, Layout set (SD card first / built-in only).
- RADIO.CFG keys: `theme=day|night|phosphor|amber` (`night=1` still works), `home=main|analog|dual|meter` (20261222v95: meter), `uiset=sd|builtin`,
  `scope3d=0|1`.

## Example: a minimal home screen

```
screen MAIN
box   bg   0   0   480 272 bg=bg
label mode 4   0   60  22  bind=mode tap=mode.next
freq  f    0   30  480 60  bind=freq.main font=dig_l align=r
meter m    0   100 480 30
scope sc   0   140 480 94  spec=50
key   k1   4   238 75  32  text=MENU tap=menu hold=radio
key   k2   83  238 75  32  text=BAND tap=screen:BAND
```
