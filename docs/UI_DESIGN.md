# open705 operator UI: research, design, phased plan

Status 2026-12-09:
- **Phase 1** is implemented in diag 0.8: `main/diag/m_radio_ui.c` (the page) and `main/diag/m_radio.c` (the control part).
- Emulator suite `emu/diag/test_m_radio.py` passes.
- Installed on the live emulator :8099 through the bootloader (`out/live08/`). Not yet on the radio.
- **TX stays BANNED**: every transmit element is shown disabled and calls nothing.

## Summary for the owner

**What we learned from other radios.** I reviewed the interfaces of, and operator opinions on, the IC-705/7300/7610, Yaesu
FT-891/FTDX10/FT-710, Elecraft KX2/KX3/K4, Kenwood TS-890, Xiegu G90/X6100, Lab599 TX-500 and Flex Maestro / SDR++ /
Thetis / mcHF. The sources are in section 1.
- The most common complaint is about functions hidden in menus (FT-891). The most praise goes to radios that always keep band,
  mode, filter and AF/RF under a single key or knob. The rest they put in a context menu or under a key
  hold (KX3, K4, IC-7610).
- Touch keys should be at least 10 mm, and 15–19 mm for gloves. Our screen has about 5 px/mm.
- The frequency must be large, in MHz.kHz.Hz groups. Tapping a digit sets the tuning step (IC-705, SDRs).
- S-meter: a bar with a scale and peak hold.
- Night mode: red on black, dimmed. No screen may suddenly flash white (a rule from marine
  electronics).

**What I did (phase 1, works on the current RX chain):**
- **Screen:**
  - status bar (VFO, band, mode, filter, AGC, PRE/ATT/NB/NR/MUTE, "RX/-" = transmit disabled);
  - large 7-segment frequency; tapping a digit = step from 10 Hz to 1 MHz;
  - second VFO;
  - S-meter with an S1..S9+60 scale and peak hold;
  - AF/RF/SQL knob line;
  - **10 large keys** (92×58 px ≈ 18×12 mm, comfortable with gloves too). Tap = main function, hold
    0.6 s = the function in brackets, printed on the key.
- **Keys:**
  - BAND: a grid of 15 bands. Each band has 3 stack registers: phone / FT8 / CW. Tapping the band again or holding
    BAND switches to the next register.
  - MODE, FILTER, STEP: step forward; hold = step back.
  - MUTE.
  - A/B: swap VFOs; hold = A=B.
  - AGC: F/M/S/OFF.
  - PRE/ATT, NB/NR.
  - MENU; hold = receiver off/on.
- **Knobs:**
  - main dial: tuning;
  - AF/RF-SQL: value of the selected function. Pushing it changes the function AF→RF→SQL; after 10 s of inactivity it returns to AF;
  - MULTI: band down/up, and selection in overlays. Pushing MULTI = STEP or "apply".
- **MENU:** backlight brightness, DAY/NIGHT theme, dial sensitivity, AF limit (for the night), S-meter speed, panel keys,
  USB audio, receiver on/off, diagnostic pages, Transmit = DISABLED.
- **RADIO.CFG** stayed backward compatible. New keys `night`, `bl`, `aflimit`, `agc`; `step` can also be 100 kHz and 1 MHz.
- Autostart, ADC priming, holding PWRS and power-off by a long POWER press work unchanged.

**Next phases:**
- **Phase 2:** panorama and waterfall. Needs FFT data from our IF-DSP; the spec for the IF-DSP agent is in section 4.
- **Phase 3:** RIT, memory channels, CW/FT8 decoders as a text line, PBT knob (pass-band shift/width), notch,
  automatic brightness from the light sensor (AN0).

## 1. Research findings (sources)

The research is web-based. Claims rest on manufacturer manuals and reviews, and some on search-result summaries; the
unverified ones are listed at the end of this section.

**What operators praise and complain about**
- IC-705: readable in sunlight; the touch screen is "responsive and intuitive", almost every function is a tap on its area.
  Complaints: the menu learning curve, and a front panel that feels fragile.
  [swling.com review](https://swling.com/blog/2021/03/a-review-of-the-icom-ic-705-qrp-portable-sdr-transceiver),
  [mrrashbone](https://mrrashbone.substack.com/p/icom-ic-705-in-depth-review)
- IC-7300: "UI very good for such a small radio thanks to the touchscreen"; some users find the screen too small.
  [qrpblog](https://qrpblog.com/2016/03/icom-ic-7300-review/)
- IC-7610: menus take days to learn, but the MULTI push context menu, which follows the current function, is praised.
  [VE3VN](https://ve3vn.blogspot.com/2023/10/?m=0), [AB4OJ notes](https://www.qsl.net/ab4oj/icom/ic7610/7610notes.pdf)
- FT-891: the most common complaint is the unintuitive menu and the "frequent navigation through menus"; its three
  assignable A/B/C keys are praised. [eHam](https://www.eham.net/reviews/view-product/13042),
  [dxzone](https://www.dxzone.com/yaesu-ft-891/)
- FT-710 / FTDX10: every function is reachable both by touch and by the FUNC knob. [eHam](https://www.eham.net/reviews/view-product/15395)
- KX2 / KX3: tap = the key's label, hold = the label below it, so the menu is "rarely needed".
  [KX3 manual](https://ftp.elecraft.com/KX3/Manuals%20Downloads/E740163%20KX3%20Owner%27s%20man%20Rev%20C5.pdf)
  K4: hard keys plus context soft keys work "even without the touchscreen". [cq.sk](https://cq.sk/en/elecraft-k4-sdr/)
- G90: users cannot remember which function is a short press and which a long one: the long function must be visible.
  [electronics-notes](https://www.electronics-notes.com/store-shop/ham-radio-reviews/xiegu-g90-hf-sdr-transceiver-summary-review.php)
- X6100: band and mode on keys instead of menus is praised; readability in the sun loses some clarity.
  [ZL3DW](https://www.qsl.net/z/zl3dw/X6100.html)
- TX-500: its high-contrast monochrome LCD is preferred in full sun.
  [swling.com](https://swling.com/blog/2020/08/lets-hit-the-field-with-the-new-lab599-tx-500-discovery-qrp-transceiver)
- Flex Maestro: the less-used controls are on the touch screen instead of in multi-level menus; AF and AGC-T get more use
  than the VFO. [Maestro brochure](https://www.flexradio.com/wp-content/uploads/assets/FLEX-Maestro_Brochure-202011.pdf),
  [RadCom review](https://www.flexradio.com/wp-content/uploads/assets/Radcom-Aug2016-Maestro-Review.pdf)

**Touch targets.** Our screen is 4.3", 480 x 272, about 95 x 54 mm, so about 5.05 px/mm.
- Apple 44 pt ≈ 7 mm ≈ 35 px.
- Google 48 dp ≈ 7.6-9 mm, 38-45 px, with gaps of 8 dp.
  [Google](https://support.google.com/accessibility/android/answer/7101858)
- NN/g: at least 10 x 10 mm (50 px) with about 2 mm spacing; 20 mm for main targets used on the move.
  [NN/g](https://www.nngroup.com/articles/touch-target-size/)
- Android Auto: at least 76 dp ≈ 12 mm.
  [Android Auto](https://developers.google.com/cars/design/android-auto/design-system/sizing)
- Gloves: about 19 mm with 12 mm spacing. This is a secondary source citing ISO 9241-960 / MIL-STD-1472 (unverified);
  resistive panels work with gloves.

**Frequency and S-meter**
- IC-705: tapping the kHz group toggles the step; holding the Hz digits gives 1 Hz tuning.
  [manual p.26](https://www.manualslib.com/manual/1875929/Icom-Ic-705.html?page=26)
- SDR apps: a digit takes the mouse wheel, or its top / bottom half means +1 / -1.
  [radioreference](https://forums.radioreference.com/threads/sdr-changing-digits-with-mouse-scroll-wheel-problems.477318)
- S-meter: operators want a bar with scale marks and a peak hold of about 1-3 s, or a needle.
  [Flex community](https://community.flexradio.com/discussion/7707060/smartsdr-for-windows-requested-enhancements)

**Spectrum and waterfall**
- IC-7300: up to about 30 frames/s, spans 5-1000 kHz, 475 points (CI-V) for a 475-pixel scope.
  [IC-7300 brochure](https://www.k-state.edu/ksuarc/IC-7300_brochure.pdf)
- IC-705: centre spans ±2.5 to ±500 kHz; holding SPAN resets to ±2.5 kHz; touch-to-tune is "touch = zoom, then touch the
  signal". [manual p.47-48](https://www.manualslib.com/manual/1875929/Icom-Ic-705.html?page=47)
- X6100: spans 100 / 50 / 25 / 12.5 kHz.
- mcHF / UHSDR: 256-512 point FFT with a zoom FFT.
  [UHSDR wiki](https://github-wiki-see.page/m/df8oe/UHSDR/wiki/Spectrum-display-Magnify-mode-=-Zoom-FFT)
- PX3: click-to-QSY with an "undo". [Elecraft PX3](https://elecraft.com/products/px3-k-panadapter)
- Thetis users see no difference between 30 and 60 fps.

**Day and night**
- IC-705: backlight 50 % with an ambient sensor; screen saver times separate for battery and DC.
  [manual p.68](https://www.manualslib.com/manual/1875929/Icom-Ic-705.html?page=68)
- Marine night mode: red on black, plus an "extra dark" level. A day screen that opens in night mode ruins night vision.
  [Raymarine](https://docs.raymarine.com/81406/en-US/latest/DisplayMode-57D09E78.html)

**Not verified:**
- scope frame rates of IC-705, X6100 and mcHF;
- the ISO / MIL glove figures;
- any ranking of the most-used controls (inferred from the praise above, not from a survey);
- digit-height guidance;
- the spectrum-to-waterfall ratio;
- one-hand reviews.

**Rules adopted**
1. Main keys about 18 x 12 mm (92 x 58 px), with gaps.
2. Band, mode, filter, step, mute and AF/RF/SQL are always one action away. AGC, PRE/ATT, NB/NR and A/B are one tap,
   their second function one hold.
3. The hold function is printed on the key.
4. Every key function is also reachable from the knobs where it matters: MULTI = band, AF push = knob function.
5. Large MHz.kHz.Hz digits; a tap on a digit sets the step.
6. S-meter bar with scale and peak hold.
7. A night theme in red / amber that never flashes white.
8. Band stack registers.
9. A flat menu: one level, two pages, left = -, right = +.

## 2. Phase 1 design (implemented, diag 0.8)

Screen 480 x 272, text cell 12 x 16:

```
y   0 | A 40m  USB FIL2 AGC-M PRE NB MUTE              RX/- |  status bar (tap: A/B; right end: TX element -> "TX disabled")
y  16 | 7.074.000  (7-segment 30 x 50 px, pitch 36)   VFO A |  tap a digit = step (bar under it); 10 Hz .. 1 MHz
      |                                               MHz   |
y  80 | B 14.074.000 USB      step 100 Hz                    |  other VFO (tap = swap); a message replaces it for 5 s
y  96 | S 1   3   5   7   9   +20  +40  +60                 |  scale
y 115 | [=========bar=========|....peak.........]           |  S-meter bar, red above S9, peak hold 1 s
y 128 | S-meter S9+10   >AF 10  RF 255  SQL 0               |  '>' = what the AF/RF-SQL knob adjusts (tap = next)
y 144 | BAND  | MODE  | FILTER | STEP   | MUTE |  keys 92 x 58 px
      | 40m   | USB   | FIL2   | 100 Hz | off  |  line 2: value
      |(stack)|(back) |(back)  |(back)  |      |  line 3 (dim): what HOLD does
y 208 | A/B   | AGC   | PRE/ATT| NB/NR  | MENU |  keys 92 x 62 px
      | VFO A | MID   | -- AT  | NB --  |      |
      |(A=B)  |(OFF)  |(ATT)   |(NR)    |(OFF) |
```

**Overlays**
- Band grid: 15 cells of 92 x 68 px, each with the band, the register's frequency, mode and "n/3". The band in use is
  green. A tap goes to the band; tapping the band in use goes to its next register; the header or BACK closes the grid.
- Menu: 5 rows of 36 px a page; left third = -, the rest = +; PAGE 1 / PAGE 2 / EXIT.

**Knobs and keys** (sub-CPU key bitmap)

| control | main screen | in an overlay |
|---|---|---|
| main dial | tune by the step (`dialdiv` counts a step) | - |
| DIAL-B (AF/RF-SQL) | AF / RF / SQL as selected | - |
| AF/RF-SQL push | knob function AF -> RF -> SQL (back to AF after 10 s) | same |
| DIAL-C (MULTI) | band down / up (4 counts a band) | move the selection |
| MULTI push | STEP | apply (grid: go; menu: +) |
| DIAL-A (PBT) | 08D: SHIFT 25 Hz a count; PBT push = WIDTH 50 Hz a count (SSB / AM; word 20 edges) | - |
| POWER short / long | next diag page / power off (unchanged) | |

**What is where**
- One tap: band grid, mode, filter, step, mute, A/B, AGC, PRE, NB, menu, knob function, step by digit, VFO swap.
- One hold: band stack register, previous mode / filter / step, A=B, AGC OFF, ATT, NR, receiver off.
- Menu, one level: backlight, theme, dial speed, AF limit, S-meter rate, panel keys, USB audio, receiver, diagnostics,
  transmit (disabled).
- Console: `radio ...`, unchanged and extended.

**Day / night**
- DAY: yellow digits and white text on black, blue keys, backlight 60 %.
- NIGHT: amber / red on black, dark red keys, backlight 10 %.
- The backlight level is also what m_power's power save restores (`pw_bl_full`).

**Safety**
- Receive only: no transmit function is reachable from the page; the TX element and the menu's Transmit item only say
  "TX disabled".
- Inherited from 07G: PWRS held for the ADC, ADC priming, post-priming restart, raw-0 restart, and autostart through the
  console path.
- POWER held 2 s = off (main.c, unchanged).
- The page owns the whole screen, so a stray touch can no longer start RE-RUN ALL. Diagnostics are reached through MENU,
  `page`, or POWER short.

## 2a. Meters with a mechanical movement (0.8G; owner request: simulate the behaviour of a mechanical meter movement for all meters)

**Model.** One reusable movement for every meter (`main/diag/m_meter.c`): θ'' = ω0²(target − θ) − 2ζω0·θ'.
- It is integrated at a fixed 100 Hz (semi-implicit Euler) in the main loop, independent of how often a reading arrives:
  each reading is a step target (the S-meter is polled 8 times a second).
- Every meter has its own needle state; all use the same dynamics, as a multi-function movement in a real rig does.
- Readings stop at pins at -2 % and 103 % of the scale.

| preset | ω0 (rad/s) | ζ | rise 10-90 % | overshoot | settling 2 % |
|---|---|---|---|---|---|
| FAST | 25 | 0.65 | 0.08 s | 4.1 % | 0.21 s |
| ANALOG (default) | 10 | 0.70 | 0.21 s | 3.6 % | 0.56 s |
| SLOW | 5 | 0.75 | 0.46 s | 2.4 % | 1.08 s |

These values are the firmware's own step response at mid-scale (`radio meter test`, test `meter_step`). The fall has the
same dynamics as the rise. RADIO.CFG `meterdyn=fast|analog|slow`, menu "Meter speed".

**Meters and scales.** The scale position is linear unless stated:

| meter | scale | source | red zone |
|---|---|---|---|
| S | S1..S9, +20 / +40 / +60 (stock meter scale, 120 = S9) | IF-DSP status poll | above S9 |
| Po | 0..10 W; optional PEP: hold the peak 0.5 s (menu "Po PEP", `pep=1`) | TX: test values only (`radio meterval po <0.1 W>`) | - |
| SWR | 1, 1.5, 2, 3, 5, ∞ (position = reflection coefficient (s-1)/(s+1)) | TX: test values only | from 3 |
| ALC | 0..100 % | TX: test values only | above 50 % |
| COMP | 0..30 dB | TX: test values only | - |
| Id | 0..4 A | TX: test values only | - |
| Vd | 0..16 V | live: the supply as m_power reads it (VIN, every 2 s) | - |

**Display.**
- BAR (default): the bar's tip is the needle position, the peak marker holds 1 s, the scale labels sit at the tick
  positions.
- NEEDLE: an arc of radius 230 px around a pivot below the screen (±28°, y 116..143). Ticks and the red zone are on the
  arc; the needle is 2 px in the digit colour; the value is on the left, the knob function on the right.
- Both are partial redraws only (the old needle line erased, the arc redrawn), up to 30 times a second.
- Menu "Meter" or `meterstyle=bar|needle`.

**Selection.** A tap on the meter cycles S → Po → SWR → ALC → COMP → Id → Vd → S (also `radio metersel <name>`).
- Receive: the S-meter by default. The transmit meters rest at 0 and Vd shows the supply.
- Transmit (once the owner lifts the ban): the meter would switch to the selected TX meter (default Po) while keyed and back
  to S on release. The same tap cycles the TX meter, and its choice is kept separately. Until then nothing in this firmware
  keys the transmitter; the TX meters move only with `radio meterval` test values (emulator / tests).

## 2b. The METER screen's analog meter (product firmware 20261222v95, `main/firmware/app/ameter.c`)

Owner 2026-12-22: a screen without the waterfall with "a beautiful analog moving-needle S-meter, like the IC-7610's". The face is our own
design: arcs, ticks and labels drawn by the firmware in our Nunito fonts; no artwork, logo or lettering of another maker.

**Face** (widget `ameter`, 464 x 174 at y 78 under home's header; the header rows y 0..75 are MAIN's pixel for pixel, tested). 20261222v99
(owner on v97: "drop the ivory face, black in every theme, make the meter big"): one needle sweep of +-42 degrees (was +-38) around a pivot
334 px below the face's top (off the face, hidden by a dark half-disc shield with "open705"); the S arc spans 409 px of the 464 (was 369).
Four concentric scales, outer to inner:

| arc | radius | scale | red |
|---|---|---|---|
| S | 306 | S1 3 5 7 9 (S2..S8 minor), +10 +20 +40 +60 dB (+30, +50 minor); labels above the arc, 14 px bold; "dB" inside the arc's end | above S9: a 5 px band, red ticks and labels |
| Po | 280 | 0..10 W, labels every 2 W | - |
| SWR | 254 | 1 1.5 2 3 5 inf (the reflection-coefficient scale of meter.c) | from 3 |
| ALC | 228 | the ALC zone 0..50 % as a band; COMP / Id / Vd / Vin / Iin (no printed scale) take this arc with their meter_defs scale (end labels pulled 4 % inwards, clear of the bezel) | - |

Each scale's name sits left of its arc's start, the active one bold. **Colours (20261223v01, owner: "the same as the rest of the screen", "why the frame?"):** the face is the screen's own background (K_BG) in every theme, with no frame (v99: black inside a 1.5 px
bezel in the theme's line colour); the ink is the theme's text, the needle its accent, the red zone DAY #FF4A3A / NIGHT its own red / PHOSPHOR
and AMBER their TX-warning colour - NIGHT, PHOSPHOR and AMBER keep their tint, no panel ever lights up at night. No needle shadow (none
would show on black).

**Corners (v99).** The value readout ("S9+12", "Po 5.0W") sits in the face's top left corner, box x 18..122 / y 84..108, in 19 px bold; a text
wider than the box's 104 px ("Po 10.0W PEP") is set in 14 px bold. "peak hold" (while the ghost needle is on) is under it (x 18..98, y
109..122). The S labels never enter these boxes (the "5" starts at x ~124, the "3" below y ~120) and the text is clipped to its box: test
t_meter checks the rendered face holds no scale pixel there in all four themes and the longest readouts ("S9+74" of a -10 dBm signal, "Po
10.0W PEP") fit. The meter's own name is no longer printed: the readout names it ("Po", "SWR", "Id", ...; S units for the S-meter) and the
active scale's name is bold. The **TX key** (tap = TX in the receiver's mode / back to receive, hold 1 s = TUNE, unchanged) is a 64 x 44 key
in the top right corner at x 404 / y 84: the FIL chip's column of the header and the chip row of SCOPE / DUAL, at least 6 px clear of the dial
(t_meter: the strips left of and below it are black on the panel).

**Ballistics** (100 Hz, `am_physics`): a peak detector (attack at once, release tau 0.40 s) drives a second-order movement (w0 18 rad/s, zeta
0.70). Measured by `am_steptest` (10 % -> 70 % of the scale and back): 10..90 % rise 110 ms, overshoot 2.8 %, 2 % settling 290 ms, 90..10 %
fall 870 ms. The ghost needle holds the highest position 1.5 s, then falls at 0.4 of the scale a second. Tap = the next meter, hold = the
ghost needle on / off (20261222v96: stored as `meterpeak`, default off; MENU > Meters > Peak needle). While transmitting the needle shows Po (or the TX meter chosen) and the bottom line Po / SWR / ALC / Id / Vd.

**Cost.** The face is rendered once (screen entered, theme or meter changed) into the canvas and kept in a 161 KB BSS copy (no flash image:
each theme gets its own colours). v99: 131 ms in the emulator (v95 ivory face 160 ms; on the radio v97's face took 16.4 ms), built in 8
stages over the main-loop passes (0..1 the black face and bezel, 2 the S arc and red band, 3 the S ticks and labels, 4 Po, 5 SWR, 6 ALC, 7
the shield and the copy), stages run while less than 6 ms of the pass are spent: longest pass 27 ms in the emulator (limit 30 ms, tested;
a whole face in one pass hit the RT-core's 126 ms watchdog in the emulator). The black face needs no glow tables: BSS 3 KB smaller. The
needles are drawn once the face is whole. A needle move restores only the pixels the old needle(s) covered (7 px row spans from the copy:
~900-2500 px), draws the new needle(s) and presents the two bounding boxes: at most ~4.2 ms in the emulator (v97 on the radio: 0.55 ms). 20261222v96 (owner): the METER needle is redrawn up to 50 times a second
(every 20 ms; the other screens' meters stay at 30); the radio's measured cost is in docs/STATUS.md (console `ui`).

**Anti-aliasing** (owner on the first mock-ups: "smooth everything on the dial"): arcs, bands (the red +dB zone, the ALC band), ticks, the
infinity sign, the pivot shield, the needle and the ghost needle are drawn by exact coverage - each pixel near a shape gets the
share the shape covers, from its distance to the shape's edges in 1/16 px (radial and angular edges of a band, both sides and both ends of a
stroke). A colour band over a line is one band (two touching bands would leave a light seam). The needle tapers from 1.6 px to 0.75 px (v95..v97:
with a soft shadow, dropped on the black face in v99); the ghost is 1 px, the needle's colour at 7/16 over black. The scale numbers and texts are the Nunito glyphs, 4-bit anti-aliased by the
font tool. Before / after: out/ui_mockups_v95/meter_rx_before_aa_zoom3x.png, meter_rx_aa_zoom3x.png.

## 3. Phased plan

| phase | content | needs |
|---|---|---|
| 1 (done, 0.8) | everything in section 2 | current RX chain (ICOM or own FPGA / IF-DSP) |
| 1b | radio checks: counts per detent of DIAL-B / DIAL-C, touch calibration on the panel, sunlight / night check, glove test; persist UI settings to RADIO.CFG (needs PWRS off: written at `radio off` / power off) | the owner on the radio |
| 2 | spectrum + waterfall view (section 4) | FFT frames from our IF-DSP; later a wide-span FFT in the FPGA |
| 3 | RIT; memory channels (list overlay); PBT knob = IF shift / width (word 20 / 21 pass-band, already in m_ifdsp); notch; CW / FT8 decoder text line; auto brightness from the light sensor (AN0, test `light`); S-meter needle option | DSP decoders (own IF-DSP agent) |
| TX | XIT, power, PTT: shown disabled until the owner lifts the ban | owner's decision |

**Phase 2 status (diag 0.8C, emulator only).** The CPU side and the rendering are implemented and tested against the frame spec of
section 4 with a rig model of our DSP. Entry: MENU > Scope (page 3) or `radio scope on|off|span <0-3>|rate <1-3>`. They
are refused unless our own IF-DSP program is the boot source (`dsp=` in RADIO.CFG). Once the IF-DSP agent delivers the
frames, it works on the radio without CPU changes. Screenshot `out/radio_ui_scope.png`.

The view as built:
- text rows: frequency + S-meter + step, span + rate;
- spectrum y 48..111 (2 px a bin, about 2.3 dB a pixel above -130 dBFS, a line at the receive frequency);
- waterfall y 112..205, scrolled in the frame buffer, 1 dB per colour step (day blue..white, night dark red..orange);
- one key row: BAND MODE FILTER SPAN (hold = rate) SCOPE-off;
- tap on spectrum / waterfall = tune there, snapped to the step.

Zoom (0.8E; single touch, because the resistive panel has no pinch, docs/TOUCH_MULTITOUCH.md):
- MULTI = span narrower / wider around the receive frequency, MULTI push = widest;
- double tap = zoom in around the tapped frequency;
- hold 400 ms, then drag up / down = zoom in / out (24 px a step);
- short tap = tune;
- jump filter 40 px, first and last samples of a stroke ignored.

Still open for phase 2: UNDO QSY, a passband overlay, and a SCOPE key on the main screen (decided after the owner's phase-1
feedback).

**Original phase 2 plan.** A SCOPE key replaces NB/NR in row B; NB/NR moves to the menu. With the scope on:
- the frequency shrinks to 32 px digits;
- spectrum 64 px + waterfall 96 px take y 64..224;
- the keys become one row of 48 px: BAND MODE FILTER SPAN SCOPE-OFF.

Scope gestures:
- tap = tune to the bin, snapped to the step, with UNDO (PX3);
- double tap = zoom one span step;
- the main dial keeps tuning; the centre follows (centre mode) or the marker moves (fixed mode).

## 4. What the IF-DSP must deliver for phase 2 (hand-off to the IF-DSP agent)

Goal: a panorama centred on the receive frequency, sent over the existing RSPI3 link. The CPU builds the waterfall itself.

| item | requirement |
|---|---|
| source | the complex IF / baseband the DSP already has after the DDC (DFR_RXIF), before the demodulator's filters |
| span | phase 2a: the DSP's complex sample rate (e.g. ±24 kHz at 48 kS/s), plus decimated zoom spans ±12 / ±6 / ±3 kHz. Phase 2b (wide, ±100..±500 kHz): needs a FFT in the FPGA on its scope path (DFR_SCIF, "scope D" in `fpga dbg`): FPGA agent |
| FFT | 1024 points; Blackman-Harris 4-term window; power average over N frames (N = 1..8, command) |
| bins delivered | 240 bins a frame (decimated from the FFT by max-hold per group, so narrow carriers are not lost); the CPU draws 2 px per bin over 480 px |
| scale | 8-bit dB per bin: value = (dBFS + 160) x 2, clipped to 0..255 (0.5 dB steps, -160..-32.5 dBFS) |
| rate | 10 / 20 / 30 frames a second (command); 20 by default |
| framing | a new reply class (top nibble C) on the existing link: the DSP raises HSK0 when a frame is ready. First word `Cs qq nn ff`: s = span code (low nibble of the top byte), qq = sequence, nn = number of bin words = 0x3C (60), ff = flags (bit 0 ADC overload, bit 1 averaging active). Then the 60 words of 4 bins each, MSB = the lower frequency. HSK0 is raised for each data word; the CPU reads it within 500 us |
| control | command word `6C rr ss aa`: rr = rate code (0 off, 1 = 10, 2 = 20, 3 = 30 frames/s), ss = span code (0..3 = 48 / 24 / 12 / 6 kHz), aa = average 0..8. It is in the receive guard `mif_allowed()` with these ranges. Scope off = `6C000000`. The CPU sends it only while our own IF-DSP program is the source, never to ICOM's |
| link budget | 61 words x 20 fps ≈ 1220 words/s, about 2 % of the RSPI3 link; the CPU fetches one frame a poll cycle |
| centre | bin 120 = the dial frequency (the carrier point); the frame says the span so the CPU can map bins to Hz |
| test hooks | the CPU side is done (diag 0.8C): `mif_scope()` / `mif_scope_poll()` / `mif_scope_frame()` in m_ifdsp.c. The rig model `ScopeSharc` in emu/diag/test_m_radio.py sends frames of exactly this format; test `scope` |

## 5. Files

- Code: `main/diag/m_radio_ui.c` (page), `main/diag/m_radio.c` (control), `main/diag/m_radio_int.h` (interface between them).
- ui.c: the page owns the whole screen.
- m_power.c: `pw_bl_full`.
- Docs: `main/diag/M_RADIO.md` section 0.
- Tests: `emu/diag/test_m_radio.py`: phase-1 tests `vfo_ab`, `band_grid`, `digit_step`, `agc_nb_nr_knob`, `menu_theme`,
  plus the earlier tests adapted.
- Live evidence: `out/live08/` (install transcript, demo transcript, screenshots).
