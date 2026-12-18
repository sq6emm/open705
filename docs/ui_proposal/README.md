# Main screen proposal (mock-ups only, 2026-12-17, revision 2)

Revision 2 (owner feedback the same day: "I like the design"): the VFO chip is gone, the band-name label is gone, and
the frequency fits every value up to 999.999.999.999 Hz (section 2, Frequency).

Status: PROPOSAL for the owner to look at. Nothing here is implemented; no firmware file was changed.
Update 2026-12-18: variant B is implemented in the product firmware (emulator only so far): main/firmware/ui/MAIN.LAY, BAND.LAY,
MODE.LAY, FILTER.LAY, main/firmware/app/view.c. Owner changes after the mock-ups: no span / line rate on the home screen, the
battery instead of the RX tag, no TX tag, S units only, the classic multi-colour waterfall map.
Viewable canvas (private to the owner): https://claude.ai/artifact/PyuE3bmiaSyw8cwFkCD3Xh
Local: open `index.html`, or the files in `png/` (1:1, 480 x 272), `png2x/` (2x, nearest neighbour) and `svg/`.

## 1. What the owner asked for

1. A minimalist, modern home screen with a waterfall (2D or 3D).
2. No BAND key: a tap on the MHz (or GHz) digits opens the BAND menu.
3. The mode control shows the current mode (USB, LSB, CW ...), never the word MODE.
4. The filter control shows the current width (2.4k, 1.8k, 500), never the word FILTER.
5. No control without a live value.

## 2. Design rules

Hardware facts they rest on (checked in the repo):
- 480 x 272 px, about 95 x 54 mm, 5.05 px/mm (`docs/UI_DESIGN.md` section 1).
- 4-wire resistive panel, single touch, no pinch (`docs/TOUCH_MULTITOUCH.md`, SM p78).
- Scope: 240 bins a frame, 10 / 20 / 30 frames a second, spans 6 kHz .. 2 MHz (`docs/UI_DESIGN.md` section 4,
  `docs/WIDE_SCOPE.md`). The mock-ups show span 24 kHz: 100 Hz a bin, 2 px a bin.
- Physical controls that already exist and therefore get NO touch key: main dial, MULTI, AF/RF/SQL, TWIN PBT,
  RIT, MENU, FUNCTION, M.SCOPE, QUICK, EXIT (`docs/UI_PHYSICAL_KEYS.md`).
- Filters as the firmware has them: SSB FIL1/2/3 = 0-3000 / 300-2700 / 600-2400 Hz (`main/firmware/app/radio.c`),
  shown as 3.0k / 2.4k / 1.8k. Modes: LSB USB CW CW-R RTTY RTTY-R AM FM WFM DV. 15 bands, 630m .. 70cm.

### Colour: 5 neutrals + 1 accent + 1 data colour + 1 alarm

| role | hex | use | contrast on bg |
|---|---|---|---|
| background | `#0B0F14` | about 60 % of the screen | - |
| surface | `#18212C` | chips, tiles | 1.2 (the text identifies the control) |
| line | `#2B3848` | separators, meter track | 1.6 |
| text | `#E8EEF4` | every value | 16.4 |
| dim | `#93A1B2` | secondary text, scales | 7.3 |
| accent | `#FFB224` | where you are tuned (MHz digits, marker, pass band) and what is selected | 10.7 |
| data | `#5CC8F5` | spectrum trace, meter bar, the middle of the waterfall ramp | 10.1 |
| alarm | `#FF5A4F` | transmit and faults only, always with the word TX | 6.2 |

- Derived fills, no new hues: selected / pass band `#2A2415` (accent on it 8.6), spectrum fill `#123044`.
- Waterfall ramp, one hue, brightness rises with level: `#0B0F14` `#0D1D2C` `#1A5A86` `#5CC8F5` `#F2FBFF`.
  The amber marker is then the only warm colour on the scope.
- Variant C (outdoor): background `#000000`, text `#FFFFFF` (21:1), dim `#C9D1DA` (13.6), outline `#8A96A3` (7.0),
  same accent and alarm; waterfall ramp black, dark amber, amber, white.
- The base colours are the existing DAY theme (`main/firmware/ui/THEME_DAY.PAL`), so the proposal fits the
  theme-file mechanism. The existing NIGHT red theme can stay as it is.
- State never by colour alone: selected = amber text AND an amber frame; transmit = a filled tag with the word TX.
- No blur, no transparency, no gradients: every fill is a solid colour.

### Type

- One family: Nunito (already in the firmware, `main/fonts/nunito`), tabular digits.
- Sizes: 11, 14, 19, 34 px and the frequency digits (next section). Scale labels may go down to 10 px.
  11, 14, 19, 34 exist in the firmware (`small`, `label`, `big`, `huge`); so does 62 px (`dig_l`). The 52 / 44 px
  digits and the 40 / 34 / 28 px Hz digits would be new sizes of the existing font tool.
- Weight 800 for values, 600 for secondary text, 700 for digits. No capitals-only labels, no captions on chips.
- Every value is at least 14 px (2.8 mm); 10-11 px (about 2 mm) only for scales and the status row.

### Frequency: up to 999.999.999.999 Hz

- Resolution shown: always 1 Hz, in groups of three: [GHz.]MHz.kHz.Hz (today's screen shows 10 Hz, "7.074.00").
  The Hz group is smaller and dim. Digits sit in fixed cells (pitch 0.6 x size, dot 0.24 x size), as the firmware
  draws them, so nothing moves while tuning.
- Variants A and B (and every sheet, which keeps the header): the frequency owns x 8..328; the two chips start at
  x 336. Two sizes, chosen by the number of groups, not by the value, so the size never changes while tuning inside
  a band:

  | frequency | digits | Hz digits | widest case | ends at x |
  |---|---|---|---|---|
  | below 1 GHz (up to 999.999.999) | 52 px | 34 px | 268 px | 276 |
  | 1 GHz .. 999.999.999.999 | 44 px | 28 px | 316 px | 324 |

- Variant C: one size for every frequency, 62 px (Hz 40 px), on a row of its own: the worst case is 447 px of the 464
  available. The S-meter moved into the third slot of the chip row.
- The generator refuses to draw a frequency that crosses its limit (`freq()` throws), so the three worst-case
  mock-ups (`A_freq_999GHz`, `B_freq_999GHz`, `C_freq_999GHz`) are the proof that it fits.
- **Band target** = every digit left of the kHz group, drawn in the accent: "7" at 7.074.000, "144" at 144.300.000,
  "10.368" at 10.368.100.000, "999.999" at the worst case. Its touch zone runs from the left screen edge to the
  middle of the dot before the kHz group and includes the status row above: never narrower than 45 x 76 px
  (8.9 x 15 mm). The kHz and Hz digits set the tuning step, as today. Consequence: a 1 MHz step is no longer set by
  a tap on the MHz digit; it stays reachable through the MULTI step setting.
- From 1 GHz the scope scale shows offsets from the dial (-12 kHz .. 0 .. +12 kHz): the absolute value is already in
  the header and a 10-digit label per grid line would not fit.

### Geometry and touch

- 4 px grid, 8 px screen margin, 4-6 px gaps, one corner radius: 6 px.
- Targets: value chips 64 x 44 px (12.7 x 8.7 mm); band tiles 88 x 56 (17.4 x 11.1 mm); mode tiles 88 x 87;
  filter tiles 150 x 180; the band target at least 45 x 76 px (see Frequency).
  Variant C chips: 150 x 52 px (29.7 x 10.3 mm).
- The TX tag is 40 x 16 px on purpose (v04: accidental TUNE; hold 1 s). Its touch zone can stay the 50 px corner.

### Sources

Read on 2026-12-17. The Material pages render only with JavaScript, so their figures are quoted from the published
M3 spec as generally known, not from a page fetch; the Apple, Adobe and W3C figures were read from the pages.

- Google Material Design 3: colour roles https://m3.material.io/styles/color/roles (name colours by role:
  surface / on-surface / primary / error / outline), type scale https://m3.material.io/styles/typography/type-scale-tokens
  (a small fixed set of sizes, 11 .. 57), accessibility https://m3.material.io/foundations/designing/structure
  (48 x 48 dp touch targets), 4 dp spacing grid.
- Apple Human Interface Guidelines: Dark Mode https://developer.apple.com/design/human-interface-guidelines/dark-mode
  ("make sure the contrast ratio between colors is no lower than 4.5:1 ... strive for 7:1, especially in small text";
  base and elevated backgrounds), Accessibility https://developer.apple.com/design/human-interface-guidelines/accessibility
  (controls 44 x 44 pt, minimum 28 x 28; "Consider spacing between controls as important as size"; "Convey information
  with more than color alone"), Typography https://developer.apple.com/design/human-interface-guidelines/typography
  (11 pt smallest).
- Adobe Spectrum, colour fundamentals https://spectrum.adobe.com/page/color-fundamentals/ (use colour sparingly, to
  "create hierarchy, signal meaning, and guide attention"; grey layers for structure; never colour alone);
  Adobe Color contrast checker https://color.adobe.com/create/color-contrast-analyzer.
- W3C WCAG 2.2: 1.4.3 contrast https://www.w3.org/WAI/WCAG22/Understanding/contrast-minimum.html (4.5:1, large text
  3:1), 2.5.8 / 2.5.5 target size https://www.w3.org/WAI/WCAG22/Understanding/target-size-minimum.html (24 px
  minimum, 44 px enhanced).
- 60-30-10: a designers' rule of thumb from interior design. No Adobe page states it as Adobe's rule (searched; not
  found), so it is used here only as a proportion check: about 60 % background, 30 % neutrals and data, 10 % accent.
- Touch sizes for this panel and the review of other radios: `docs/UI_DESIGN.md` section 1.

## 3. The screens

All variants share one header: status row (UTC, supply, power, RX/TX tag; RIT only while on), the frequency, two
chips (mode, filter). There is no VFO indicator and no band name on the home screen.

| file | what it shows |
|---|---|
| `A_waterfall_2d` | Variant A. S-meter row, frequency scale, spectrum 48 px, waterfall 112 rows down to the screen edge. |
| `B_waterfall_3d` | Variant B. The same header; a 3D surface of 60 history rows in perspective; S-meter (S and dBm) and span in the two empty upper corners. |
| `C_outdoor` | Variant C. Pure black / white / amber, 62 px digits across the full width, two wide outlined chips with the S-meter beside them, 76-row waterfall. |
| `A_freq_10GHz` | Variant A at 10.368.100.000: 44 px digits, GHz.MHz amber, offset scale. |
| `A_freq_999GHz`, `B_freq_999GHz`, `C_freq_999GHz` | The worst case 999.999.999.999 in each variant. |
| `A_waterfall_2d_tx` | Variant A while transmitting: red TX tag, Po bar, SWR, own signal in the pass band. |
| `sheet_band` | BAND menu after a tap on the MHz digit: 15 tiles (band, last frequency and mode), the band in use marked. |
| `sheet_mode` | Mode picker after a tap on the mode chip: 10 tiles. |
| `sheet_filter` | Filter picker after a tap on the filter chip: 3 tiles, each with its pass band drawn to scale. |
| `current/current_main_screen.png` | The current screen (live emulator, read only), for comparison. |

Behaviour proposed (to be confirmed):
- The amber digits (MHz, or GHz.MHz): BAND sheet. kHz / Hz digits: set the tuning step (as today; the bar under a
  digit is the step). Hold on the digits: direct frequency entry (as today).
- Chip tap: its sheet. The sheet replaces the scope; the header stays live. A tile tap applies and closes; EXIT or a
  tap on the chip again closes; MULTI moves the selection, MULTI push applies.
- Scope: tap = tune, double tap = zoom, hold and drag = zoom (as today). RIT appears in the status row only while on.
- Meter: tap = next meter (as today). In transmit it shows Po and SWR.

### What each variant costs to draw

- **A:** per history line (default 10 a second) scroll 480 x 112 px (about 107 kB at 16 bit a pixel) and write one
  row from the colour table; per scope frame redraw the 480 x 48 px spectrum (fill + one line). The same code as
  today's strip (spectrum 50 px, waterfall 36 rows), about 3 times the scrolled area.
- **B:** per frame 60 rows back to front; per column one interpolated sample, one vertical fill to the row's base
  line (this hides the rows behind: no z-buffer) and the trace pixels; pass band and marker are a different fill
  colour per column, not a blend. About 23 000 columns a frame. The firmware's 3D view (`scope_3d`, view.c) already
  draws 64 rows at up to 10 frames a second.
- **C:** the cheapest: 76 waterfall rows, 40 px spectrum, two outlined chips.
- **Sheets:** static, drawn once when opened.
- Header: redrawn only when a value changes; the S-meter bar is a two-rectangle update.

## 4. Open questions for the owner

1. Default home screen: A, B or C? **Decided (owner 2026-12-17): B, the 3D waterfall, is the default home screen.**
2. Chip tap: open the picker (as drawn) or step to the next value, with hold for the picker?
3. ANSWERED (owner, 2026-12-17): no VFO chip and no band name on the home screen. The freed room is what lets
   999.999.999.999 fit beside the two chips. A/B swap and A=B stay on the FUNCTION tile "VFO A/B" (it exists today).
   Still open inside this: should the home screen show nothing at all about VFO B, even while B is in use?
4. Transverter bands, memories, direct entry: a second page of the BAND sheet (MULTI turns the page)?
5. S-meter: the S value alone, or dBm too (as in B)? **Decided (owner 2026-12-17): S units only (S1..S9, S9+dB), no dBm.**
6. TX tag small on purpose: still wanted? **Decided (owner 2026-12-17): no TX tag - it goes away.**
7. Waterfall colours: one cool hue (as drawn) or the classic multi-colour map? **Decided (owner 2026-12-17): multi-colour (classic map).**

## 5. Regenerating

`gen_mockups.mjs` draws everything (synthetic 40 m band data, fixed seed). It was run in containers only:
static Nunito weights made with fontTools in `python:3.12-slim`, rendering with `@resvg/resvg-js` in `node:22-alpine`
(both installed inside the container / a scratch directory, nothing on the host). Without resvg it writes the SVGs
only. The SVGs name the font Nunito; a viewer without that font shows a fallback, so the PNGs are the reference.
`canvas/project/` holds the files of the viewable canvas.
