# open705 operator UI: consistency audit and the common style (2026-12-18)

Owner, 2026-12-18: the whole user interface consistent, with the home screen as the model ("główny ekran to wzór").
Model: home screen B (`main/firmware/ui/MAIN.LAY`) and its sheets BAND / MODE / FILTER, which the owner approved.

Pictures (git-ignored, made by `emu/fw/ui_shots.py`):
- `out/ui_unify/before/*.png`, `out/ui_unify/after/*.png`: every screen, DAY and NIGHT;
- `out/ui_unify/contact_before.png`, `out/ui_unify/contact_after.png`: all screens on one sheet.

```
scripts/dk.sh ui-shots python3 -u emu/fw/ui_shots.py out/ui_unify/after
scripts/dk.sh ui-sheet python3 -u emu/fw/ui_shots.py --sheet out/ui_unify/after out/ui_unify/contact_after.png
```

## 1. The model: what the home screen does

| Element | Home screen B |
|---|---|
| Header | Status row y 0..22, 11 px (`small`), dim, no title, no rule. Items from x 4..8 to x 472. |
| Margins / grid | 8 px left and right. The sheets put their tiles on 6 px gaps (5 columns of 88 px, 4 of 111 px, 3 of 150 px). |
| Touch surface | The value chip: a rounded rectangle, radius 6, `sel` fill, no frame. Caption 19 px bold. |
| Touch size | Chips 64 x 44 px; sheet tiles 88 x 56 px and larger. |
| In use / open | `shade` fill, 2 px `accent` ring, caption in `accent`: the mode in use, the open sheet's chip. |
| MULTI selection | 1 px `dim` ring. |
| Message line | 11 px, `accent`, right of the S-meter. |
| Key row | None: the physical keys are just below the screen. |

## 2. Audit: what differed from the home screen (before)

| Screen | What differed |
|---|---|
| SCOPE, ANALOG, DUAL (other home screens) | Status row from x 4 to x 480 (no right margin). The 34 px mode label clipped "USB-D". UTC in text colour, not dim. Square TX frame and square VFO tag. Key row 36 px high on 4 px margins / gaps. Keys radius 4 with a 1 px frame and 19 px regular captions. The context key (SPAN, XVTR, M<>S) had an accent ring, which is the "in use" mark elsewhere. Scale labels 14 px on SCOPE, 11 px on the others. |
| MENU | Title 19 px in a 26 px header. Tiles 116 x 48 px on 2 px margins and 3 px gaps, radius 4, 1 px frame. MULTI selection shown as a lighter fill. Key row 75 x 32 px at y 238, smaller than the home chips. |
| GROUP | Title 19 px in a 30 px header. List rows radius 3 with a frame; MULTI selection shown as a fill. Key row 32 px. |
| CHOICE | A framed window over the whole screen. Title 19 px. List font 19 px (GROUP: 14 px). The current choice was marked only by a 19 px bold accent name, a mark used nowhere else. |
| EDIT | Header at x 0 (no margin). Value box with a square frame. Editing keys radius 4 with a frame. Hint in the label font. |
| KBD | Text field with a square frame. Message line dim (accent elsewhere). SHIFT / SHOW "on" shown as an accent fill with inverse text, unlike any other selected state. |
| FUNC | Tiles 92 x 98 px on 2 px margins, framed. A function that is on was shown as a `keyon` fill without a ring. MULTI selection shown as a fill. Key row 32 px. |
| POPUP, MPOP | Card in the `key` colour, not the chip colour. MPOP title 14 px. |
| DIGI | Header from x 4 (no margin). Message line at x 0. Key row 32 px. |
| DGMODE | Header as DIGI; tiles already in the chip style. The lone MODE key was in the old key style (75 x 32 px) and not marked as the opener of the open picker. |
| DGSUB | Chip tiles (consistent). Header as DIGI. |
| XVTR | Title at x 0. Values in square frames. Key row 32 px. |
| FREQ | Pad keys 55 x 47 px, radius 4, framed. Message line dim. BACK 75 x 32 px. |
| BAND, MODE, FILTER (sheets) | Consistent; unchanged. Two small differences among themselves are kept because they are approved: MODE tiles are 57 px high and end at x 470. |
| Back / exit | EXIT (physical) = back on every screen. A tap on the title = back on MENU, GROUP, FUNC and XVTR only. Left as it is: adding a tap action is behaviour. |
| MULTI hint | Only EDIT (its hint line) and FUNC (its title) say what MULTI does. Left as it is (texts of the binds). |

## 3. The common style (after)

These rules are implemented by the shared drawing code. `main/firmware/app/view.c` draws the touch surfaces through `surface()`,
`caption_font()` and `row_caption_font()`. `main/firmware/app/lay.c` sets the widget defaults. A layout gets the style without any
per-screen pixel code.

1. **Grid.**
   - 480 x 272. Margins 8 px left and right, gaps 6 px.
   - Columns: 6 x 72/73 px (x 8, 86, 164, 242, 320, 399); 5 x 88 px (x 8, 102, 196, 290, 384); 4 x 111 px (x 8, 125, 242, 359);
     3 x 150 px (x 8, 165, 322); 2 x 229 px (x 8, 243).
2. **Header.** Row y 0..22.
   - Home screens: the status row, 11 px, dim.
   - Every other screen: the title 14 px in the accent at x 8 (a tap = back where it was before). Its information (page, count,
     "saved", profile) is 11 px dim, right-aligned to x 472.
   - A 1 px `line` rule at y 22. The sheets put it at y 76, under the live frequency block.
3. **Content.** y 28..222.
4. **Key row.**
   - y 226..270: 44 px, the height of the home screen's chips.
   - Keys on the column grid. The old touch centres stay inside the new keys.
5. **One touch surface.** Keys, value chips, tiles and list rows are all the chip: radius 6, `sel` fill, no frame.
   - The defaults of `key`, `tile` and `list` are now `bg=sel`, no border.
   - `vfotag` is a small chip (radius 4): the VFO in use filled, the other one a dim ring.
6. **One state marking.**
   - In use / open / on: `shade` fill, 2 px `accent` ring, caption in `accent`. This covers a key's `on=` (SHIFT, SHOW), a tile's
     state 1 (the band / mode / filter / decoder in use, a function that is on) and the current value of a choice list.
   - MULTI selection: 1 px `dim` ring (tiles, list rows).
   - Primary / context key (`style=ctx`: OK, SPAN, M<>S, XVTR, ENTER): caption in `accent`, no ring.
   - Receiver off: captions dim, except MENU / BACK and a key that is on.
7. **Captions.**
   - Bold, 19 px (`big_b`). When a caption does not fit, 14 px bold (`label_b`, new font index 12, `UF_LB`).
   - All keys of one row share one size. If any caption of the row does not fit, the whole row is 14 px bold. This does not apply to
     value chips: each chip picks its own size, as the home screen always did.
   - `font=label` on a key or tile means 14 px bold.
   - Tiles: the name bold, the second line 11 px dim. FUNCTION's tiles keep the bigger names (owner 20261216v05): name 19 px bold,
     state 14 px.
8. **Text roles.** Titles and values in the accent; secondary information and hints 11 px dim; the message line 11 px accent.
9. **Fields** (editable values: XVTR values, the EDIT value, the keyboard's text): radius 6 with a 1 px `line` ring, the text inset 6 px.
10. **Pop-ups** (knob popup, MULTI pop-up): a card in the chip fill `sel`, radius 8, with the accent ring (in focus).
11. **Touch targets.**
    - Keys are at least 44 px high (up from 32 / 36). Tiles are 44 px or more.
    - Two exceptions: list rows have a 39 px pitch (was 40; five rows per page are fixed by the menu code), and the keyboard keys stay
      at 44 x 46 px, a dense grid on 2 px margins.

## 4. What changed per screen

- **Unchanged:** MAIN (pixel-identical), BAND, MODE, FILTER. DGSUB changed only in its header.
- **Restyled:** all other screens, with the geometry above. Every `tap=` / `hold=` / `bind=` / `on=` target, every widget id and every
  key order is kept.
- **New layout widgets:** none. Removed: the CHOICE window box and the separator above the key rows. Both were drawing only.
- **Test rig:** the touch centres in `emu/fw/uirig.py` follow the new geometry. The hard-coded centres in the suites still land inside the
  same widgets.

## 5. Screens added on main after this audit (merged 20261218v46)

The same rules applied to the screens that came with the decoder and transverter work:
- **DGMODE** (the paged decoder picker, 10 tiles a page): the DIGI header; the MODE key marked open (shade, accent ring and caption);
  the MORE key (`dg.page`) on the key-row grid, x 320..472, y 226..270.
- **DGIMG** (the SSTV / WEFAX picture view): the DIGI header and key row; the picture y 23..205, the message line 11 px accent at y 206.
- **XVTR** (the profile with IF / RF / TX delay, 8 rows): the common header (title at x 8, the profile 11 px dim right), rows of 24 px from
  y 28 (fields: rounded, line ring), the key row y 226..270.
- **BAND** with the transverter tiles: unchanged (a sheet, already the model).

## 6. SCOPE in the home screen's style; the METER screen (20261222v95)

Owner, 2026-12-22, with a photo of SCOPE in 3D on v93: "this screen is inconsistent with the main one, a lot of data at the top (filters, AGC
...) - match it". And: "one more screen without the waterfall, with a beautiful analog moving-needle S-meter, like the IC-7610's".

**Decision: SCOPE stays, restyled (not merged into home).** Home screen B already has the 3D waterfall; what SCOPE adds is the scope's controls
(span, 2D / 3D, REF, the history speed) and the 2D spectrum. The owner removed span and line rate from home on 2026-12-18, so merging them in would
undo that decision, and the physical M.SCOPE key needs a screen to open. SCOPE is now home's header plus the scope's controls:
- the header is MAIN's, pixel for pixel (a test compares y 0..75 of both): status row (UTC, supply, RF power, battery), the 1 Hz frequency in
  groups (amber MHz = BAND sheet, hold = direct entry), the mode and filter value chips. Gone: the status text "USB-D FIL1 3.0k AGC-F P.AMP- MUTE
  0.4V lin -- [TX]", the VFO tag, the second mode label, the bar meter, the TX tag in the header (home has none) and MUTE (home has no MUTE
  in the header; its message line says it). The TX KEY stays as a control (62 x 44, left of the chips): it is the touch path to TUNE (held
  1 s), red while transmitting;
- the S-meter as home's (the value over a short bar, hold = the next meter) and four value chips 64 x 44: AGC (tap = next, hold = off),
  P.AMP / ATT (tap = P.AMP, hold = ATT; off = "P.AMP" dimmed), span (tap = next, hold = the history speed), 2D / 3D (hold = REF);
- home's message row (SPLIT / RIT / XFC / RDS left, the message right), the panorama y 139..258 (2D: 64 px spectrum; 3D: the surface over the
  waterfall), home's five scale labels;
- no key row: BAND = the amber digits, MODE / FILTER = the chips, MAIN = M.SCOPE or EXIT (the physical keys are below the screen).

**ANALOG and DUAL** (20261222v96, owner: "yes, the same way"): MAIN's header pixel for pixel (tested), no status text, no title, no VFO tags,
no key row. ANALOG: the needle meter (290 x 98) beside the chips AGC / P.AMP, the TX key and XVTR, home's message row, a scope strip and home's
scale labels. DUAL: home's S-meter, the TX key, chips AGC / P.AMP / M<>S / XVTR; SUB as values (its frequency dim, tap = swap; its mode and
filter), the message row, a scope strip and the scale labels.

**METER** (new, `ui/METER.LAY`, `app/ameter.c`): home's header over an analog meter of our own design - a back-lit ivory face with a warm
glow (DAY; NIGHT / PHOSPHOR / AMBER: a dark face in the theme's hue), the scales S (S1..S9, +10..+60 dB, red above S9), Po 0..10 W, SWR 1..inf
(red from 3) and the ALC zone, a thin needle with a shadow, a peak-hold ghost needle, the value top left, the meter's name top right; the bottom
line shows Po / SWR / ALC / Id / Vd while transmitting, else home's message line. Reached by the MODE sheet's METER tile, MENU > Display >
Home screen (METER) and `home.next`. Details: docs/UI_DESIGN.md section 2b. 20261222v99 (owner): the face black in every theme - since 20261223v01 the screen's own background, no frame (the
theme colours the scales and the needle), the dial bigger (+-42 degrees, S arc r 306), no shadow, no name top right (the value top left
names the meter, clear of the S labels for the longest texts); the TX key in the top right corner on SCOPE / DUAL's chip row, in the FIL
chip's column (404, 84, 64 x 44).
