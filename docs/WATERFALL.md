# Waterfall and 3D scope: smoothness and resolution (fw 20261219v05)

Owner, 2026-12-19: "the waterfall is not smooth enough - from the very beginning - and its resolution looks blocky; make it less
blocky and smoother." This file has the measurements before and after the change, what was changed, and what a DSP / FPGA change
could still add.

## 1. Where the picture comes from

- **IF-DSP** (`dsp/src/scope.inc`, our own program): command word `6C rr ss aa` (rate 10 / 20 / 30 frames a second, span, average).
  Narrow spans 0..3 (48 / 24 / 12 / 6 kHz): a 1024-point FFT of the complex baseband (Blackman-Harris), wide spans 4..8: a 2048-point
  FFT of the FPGA scope link. Either way the frame has **240 bins**: each bin is the max-hold of ~4.3 FFT bins (narrow), 8 bits,
  (dBFS + 160) x 2 = 0.5 dB a unit, bin 120 = the dial. Frame = header + 60 words of 4 bins on the SPI link (reply class C).
- **RT-core** (`main/firmware/rtcore/rx.c` scope_poll, `main/drivers/ifdsp.c`): one frame -> one `o705_scope_frame` record (240 bins)
  in the scope stream ring (8 slots). The ring record is exactly one 256-byte slot (`_Static_assert` in `api/o705api.h`).
- **Application** (`main/firmware/app/input.c`, `radio.c` mif_scope_frame): takes the newest frame each pass (older ones are counted
  in `scope_records`), the floor (REF), then `ui_view_scope_frame` (`app/view.c`).
- **Defaults**: frame rate 20 a second (`rad_scope_rate` 2, MENU "Frame rate"), 2D waterfall 10 lines a second (`wfspeed`), 3D 10 lines
  a second (`speed3d`), 64 3D rows (`rows3d`), trace smoothing 1/4 (`smooth`), history line = average of the frames since the last
  line (`scopeacc`), display range 60 dB (`range`), colour map classic (`wfmap`).
- **Screens**: home screen B (`MAIN.LAY`: scope 480 x 130, style=3d - the 3D surface only), SCOPE (480 x 142, 64 px spectrum + 78 px
  waterfall, or the 3D surface over the waterfall), DUAL (480 x 64: 34 + 30), ANALOG (480 x 48: 30 + 18). The DIGI screen's decoder
  waterfall (`dgview.c`, 256 audio bins over 480 px, rows from the decoders) is a separate widget.
- **Drawing**: into the canvas (`gfx_fb`), then `gfx_present(rect)` copies the rectangle into the API back buffer and queues an
  LCD_FLIP; the RT-core copies it into the VDC5 front buffer. The application has no access to the VDC5 layers (no layer-address
  scrolling is possible from the application; it is also not needed, see the costs below).

## 2. Before (fw 20261218v47, emulator)

Measured with `emu/fw/wfall_probe.py before` on the live-band rig `emu/fw/wfall_rig.py` (every frame different: noise, a keyed CW
signal, a drifting carrier, FT8-like tones, an SSB hump), sampled every 5 ms of emulated time over 3 s. The emulator runs the image at
8 cycles an instruction (48 MIPS: pessimistic; the radio's Cortex-A9 is several times faster), so the times are upper bounds. The
drawing time was measured with the cycle counter (the old `rad_scope_us` had millisecond resolution and read 0).

| screen | frames drawn / s | history lines / s (interval ms) | 3D surfaces / s (interval ms) | scope draw, longest (ms) | longest app pass (ms) |
|---|---|---|---|---|---|
| home B (3D) | 19.3 | 9.0 (100..155, 4 of 27 off by > 25 %) | **4.7 (201..256)** | 9.6 (a quarter strip) | 13.6 |
| SCOPE 2D | **15.0** | **7.3 (130..137)** | - | **25.2** | 27.5 |
| SCOPE 3D | 16.3 | 8.0 (117..127) | 8.3 (116..127) | 26.6 | 28.7 |
| DUAL | 18.0 | 9.0 (106..117) | - | 16.6 | 19.1 |

Why it looked blocky and jerky:

- **Bins vs pixels**: 240 bins on 480 px, nearest bin (`bin_at`): every bin 2 px wide - square blocks in the waterfall, stair steps in
  the 3D rows (the 3D comment promised interpolation, the code took the nearest bin) and in the spectrum trace.
- **Rows**: 1 px each (no doubling), 10 lines a second - but a line was due "100 ms after the last one", checked only when a frame
  came (every 50 ms): lines 100 / 150 ms apart in turn, and on SCOPE (frames at 15 a second) only 7.3 a second.
- **Lost rows**: a line pushed on a frame that was not drawn (the draw throttle) was never painted.
- **Colour map**: 256 entries, but in RGB565 the dark-blue part of the classic map (black -> 0,0,96 -> 0,40,220) has 12..28 blue
  steps: visible bands in the noise floor. The 3D surface used 64 colours.
- **3D rate**: home screen B drew its surface in 4 strips, one a frame, a new surface every 200 ms (4.7 a second) while the history
  moved 10 rows a second - every new surface jumped 2 rows (~13 px at the front).
- **SCOPE screen cost**: the spectrum trace was an anti-aliased line per pixel step (`aa_line` + `aa_px` per pixel of every steep noise
  segment): 17 of the 25 ms; the main loop then took only 15 frames a second. The waterfall scroll (memcpy of 78 rows) was ~1.3 ms,
  the present (the whole 142-row widget every frame) ~2 ms: copies were never the problem.

## 3. What changed (app/view.c, app/gfx.c, app/dgview.c)

- **Horizontal interpolation**: pixel x of a w-px widget is at bin x * 240 / w; even pixels sit exactly on a bin (a peak keeps its full
  height, bin 120 = the centre pixel), odd pixels interpolate linearly (Q8). Used by the 2D waterfall, the spectrum trace and every
  3D row (Q16 bin step for the trapezoid rows).
- **Finer levels and dither**: the level is computed from the interpolated value (Q8 bin units -> 0..255); the colour map is built in
  8-bit RGB and converted to RGB565 with four dither thresholds; the waterfall picks the table by the column (order 0 2 1 3 along the
  row, the same in every row: identical rows stay identical while they scroll - no shimmer). ~2 extra bits per channel, no bands.
- **3D surface**: each history row's levels are computed once when it is pushed (`h3l`; again only when the display range changes);
  128 colours (was 64); the 8 depth shades are built once per colour map (were rebuilt every row of every strip); the inner loop is
  its own small function (`span3d`, -O2, the marker column handled apart). A full 480 x 130 surface costs ~19 ms in the emulator
  (was ~38 ms for the 4 strips).
- **Glide**: the history moves back continuously - the fraction of the time between two lines (`ph`) puts every history row that much
  deeper; at slow speeds (5 / 2 / 1 lines a second) the surface slides instead of jumping.
- **Steady cadence, locked to the DSP's frame clock**: every frame received (`scope_records`, also the ones a newer frame superseded)
  adds the line rate to an accumulator; a line is due when it reaches the frame rate (20 frames, 10 lines = exactly every 2nd frame).
  The 3D surface likewise every 2nd frame. Lines pushed while frames were not drawn are painted later (`wf_pend`, up to 12): none
  lost.
- **Home screen B**: a new surface 10 times a second in 2 strips (was 5 in 4). **Adaptive**: when a whole surface takes under 8 ms
  (`rad_3d_fast_us`; the radio's CPU), one is drawn every frame in one pass (20 a second, the glide in half rows), back to 10 a second
  above 10 ms. Either way the 3D costs about the same CPU share as before (~19 % of the emulator's CPU).
- **Spectrum trace** drawn per column (the polyline from the left midpoint through the point to the right midpoint as one vertical run,
  its two end pixels blended by coverage - Wu's result for flat pieces), the area under it filled from the run down: 7.5 ms (was 17).
- **Present** only what changed: the spectrum alone when no waterfall row came; `gfx_copy` (32 bytes a step) for the present and the
  scroll.
- **DIGI decoder waterfall**: the 256 bins interpolated over the 480 px, 64 shades (was `aa_mix`'s 16).
- Console `scope ui`: one more line - the draw time of each part (spectrum / waterfall / 3D strip / present), the last 3D surface time,
  fast or 10 a second, waterfall rows painted.

Settings kept as they were (Frame rate, wfspeed, speed3d, smooth, scopeacc, rows3d, depth3d, amp3d, wfmap, range); the defaults
already were the best trade-off once the cadence is steady (20 frames, 10 lines a second, 60 dB, classic).

## 4. After (fw 20261219v05, emulator, same rig)

| screen | frames drawn / s | history lines / s (interval ms) | 3D surfaces / s (interval ms) | scope draw, longest (ms) | longest app pass (ms) |
|---|---|---|---|---|---|
| home B (3D) | 19.0 | 9.3..9.7 (95..159, 1 of 28 off: a frame the link lost) | **9.3..9.7 (100..155, 1 off)** | 11.0 (a half strip; 3D 9.6) | 12.3 |
| SCOPE 2D | **19.0** | **9.7 (100..112)**, rows painted 9.3..9.7 | - | **11.3** (spectrum 7.5, waterfall 1.3, present 2.0) | 13.2 |
| SCOPE 3D | 19.3 | 9.7 (96..107) | 9.7 (100..108) | 15.0 (3D 13.7) | 17.0 |
| DUAL | 19.7 | 10.0 (96..107) | - | 7.0 | 9.2 |
| home B, fast path forced (rad_3d_fast_us 60 ms) | 16.5 | 8.5 | 16 (57..69): the emulator's CPU is then full | 19 (whole surface) | 21.5 |

Suite check: `fw-ui wfall_perf` (emu/fw/test_fw_ui.py) asserts these rates, the intervals, the pass lengths and the fast path.

Pictures for the owner (out/waterfall/, made by `emu/fw/wfall_probe.py before|after|compare` and ffmpeg):
`compare_<screen>.png` (before | after), `zoom_<screen>.png` (4 x, before above, after below), `before_after_<screen>.gif` (3 s at 20
captures a second, before above, after below), `<tag>_<screen>_strip.png` (6 captures 0.25 s apart), screens main / scope2d / scope3d
/ dual.

## 5. What a DSP / FPGA change could add (not done: needs a new IF-DSP image and the coordinator's radio test)

- **480 bins a frame** (one per pixel): the narrow FFT has 1024 points (46.9 Hz a point at 48 kHz), the frame carries 240 max-hold
  groups of ~4.3 points (200 Hz). 480 groups of ~2.1 points (100 Hz) would double the real resolution at every span. Needs: `scope.inc`
  sw_bin with 480 outputs and 120 words a frame (link time per frame doubles, still far below the frame period), a new stream format
  `O705_SCOPE_FMT_480` with a 2-slot record (the ring record is one 256-byte slot today), the app's bins per frame as a variable.
  The display side is ready (the interpolation maps any bin count to the width).
- **Peak vs average groups**: max-hold groups keep weak carriers but widen the noise; a mean-of-groups option would give a smoother
  floor (the waterfall's "grass").
- **30 frames a second** is already possible (MENU Frame rate 30: the cadence logic handles 1.5 frames a line); the DSP's FFT slices
  and the link have room; the main CPU then draws 30 spectra a second.
- **Finer levels**: 0.5 dB a unit is enough for the display (60 dB over 120 units, interpolated to 256 colours).

## 6. fw 20261219v11: the 3D surface continuous in depth

Owner on the radio (v50): smoother, but the 3D waterfall still shows "segments" in DEPTH - the history rows read as separate strips;
he wants density.

Cause: every history row painted its band (from its own top down to the nearer row's top) in ONE colour - its own level - with a
3/16-white ridge line on top, and the depth shade stepped every ~8 rows (8 shades). In a column that is a staircase of flat colours
with a bright line per row. The geometry was already right (the band is exactly the projection of the surface patch between the two
rows, hidden parts clipped at the horizon); the shading was not.

Change (`app/view.c` span3d / scope_3d, `app/menu.c`):
- **Depth interpolation**: each column keeps the nearer row's top and colour (`ptop`, `pcol`); a history row's band is shaded from
  its own level at its top to the nearer row's level at the nearer row's top (a per-pixel colour step, 4096/n reciprocal table, no
  divide). That is exactly what drawing infinitely many interpolated rows between the two would give (both the top and the level
  run linearly between them), at the cost of one add per pixel; hidden-line correct as before (front to back, per-column horizon).
- No ridge line on history rows (the live front row keeps it); 16 depth shades (was 8).
- **Denser history**: `rows3d` choices 32 / 48 / 64 / 96 / **128 / 192** (console `set rows3d` 8..192); the row spacing factor now
  follows the row count (q^rows = 0.93^64: 64 rows look as before, 128 / 192 are denser at the front instead of piling up at the
  back). Default stays 64: with the interpolation it already reads as one continuous sheet (see the pictures); 128 / 192 add time
  detail, not continuity.
- **Cost bounded by strips**: the SCOPE screen's 3D is drawn in strips too (was one pass); the strip count follows the last surface's
  cost: up to 30 ms 2 strips (10 surfaces a second), more ~12 ms each, at most 6.

Measured (emulator, live-band rig, 3 s; "depth steps" = share of vertical pixel neighbours inside the panel whose luminance jumps by
more than 40 - a strip at every row edge shows up here):

| | full surface (emulator) | longest strip / pass | surfaces / s | depth steps | radio estimate (/ 4) |
|---|---|---|---|---|---|
| v50, home B, 64 rows | 19.3 ms | 9.6 / 12.3 ms | 9.7 | 0.057 | ~5 ms |
| v50, SCOPE 3D, 64 rows | 13.7 ms (one pass) | 13.7 / 17.0 ms | 9.7 | - | ~3.5 ms |
| **v11, home B, 64 rows** | 27.7 ms | 14.4 / 17.5 ms | 9.0..9.3 | **0.0156** | ~7 ms: the fast path, 20 a second in one pass |
| v11, SCOPE 3D, 64 rows | 22.4 ms (2 strips) | 11.6 / 16.7 ms | 9.3 | - | ~5.6 ms |
| v11, home B, 96 rows | 35.9 ms (3 strips) | 18.7 / 21.2 ms (measured before the strip rule) | 8.7 | - | ~9 ms |
| v11, home B, 128 rows | 46.6 ms (4 strips) | 17.1 / 19.5 ms | 4.7 | 0.0147 | ~11.7 ms: 10 a second, 2 strips |
| v11, home B, 192 rows | 67.9 ms (6 strips) | 16.5 / 18.7 ms | 3.3 | 0.0143 | ~17 ms: 10 a second, 2 strips |

Radio estimate: the emulator runs 8 cycles an instruction (48 MIPS); the decoder rig (fw-digi) models the radio at 2 cycles an
instruction, so the radio is ~4 x faster - not measured on the radio (console `scope ui` shows the real numbers: "3D surface N us").
The interpolation costs ~45 % more per surface (the extra per-pixel step and the per-column depth state).

Pictures (out/waterfall/): `zoom_v50_r64_main.png`, `zoom_v50_r64_scope3d.png` (4 x crops of the depth, v50 above, v11 below),
`compare_v50_r64_main.png`, `compare_v50_r64_scope3d.png` (whole panel), `zoom_r64_r128_main.png` (64 vs 128 rows),
`v50_v11_main.gif`, `v50_v11_scope3d.gif` (3 s, v50 above, v11 below). `fw-ui wfall_perf` now also asserts the depth continuity
(< 0.03), the longest pass on home B (< 20 ms) and the 192-row case (>= 2.5 surfaces a second, passes < 30 ms, continuous).

### Deterministic cadence and goldens (integrator: the 3D tests flipped with code-layout changes)

The 3D tests depended on where the main loop's passes happened to fall (an extra C wrapper moved the 3D frame phase). Now:
- history lines are counted in DSP frames (`scope_records`, as before); the 3D surface begins with the line when a line comes every
  surface (`line3`: a line since the last surface began, also one pushed on a frame that was not drawn) and its glide phase is then 0
  by definition (the glide matters at slower line rates); the strip count follows the row count (64: 2, 96: 3, 128: 4, 192: 6), not a
  measured time;
- the trace smoothing (`smooth`) and the receiver's floor median (`sc_med16`, app/input.c) are rounded away from zero, so a steady
  band reaches its value exactly - truncated, they stopped up to one unit short, where depended on how many frames the main loop had
  taken (the floor and the live row differed by a bin unit between builds);
- tests: `wfall_perf` checks the cadence in DSP frames (`frames_steps`: a line exactly every 2nd frame, a surface begun every 2nd
  frame, at most one other step), independent of pass timing, plus a loose 210 ms bound; goldens of 3D screens are captured right
  after a surface with glide phase 0 (`uirig.sync3d`); fw-ui host calls into the image are made outside the ring code
  (emu/diag/rig.py call: a host call while the CPU was stopped inside `o705_ring_put` lost a command - seen in fw-ui freq_txcolour
  and fw-state lazy).

Checked by a build with a dummy 1700-iteration function at the top of `app_poll` (code and timing moved): home, scope,
scope_3d_multi, home_b, v24_panels and wfall_perf pass against the same goldens.

## 7. The 3D cost on the radio (v60 / 20261220v17 / v18)

Radio v57 (home B, 64 rows): a surface 59 ms, strips 15 / 29 ms, present 5.9 ms, the longest pass 32 ms - the emulator has no cache
model and could not show it. All of the memory is on-chip RAM (no SDRAM is used); with the MMU on only the image, the module arena
and the decoder arena were cached - the gfx canvas, the 3D tables, the LCD back buffer, the stacks and all of .bss were strongly
ordered: every store waited for the bus.

- v60 (build A, d1417e0): the UI buffers cached (then inside IMG), the LCD back buffer write-back (4 KiB pages of the MiB 0x209),
  the 3D surface in STRIPS3D strips (32 -> 2, 64 -> 4, 96 -> 6, 128 -> 8, 192 -> 12) whose later strips are drawn on the following
  main-loop passes; console `scope ui` "3D last surface: N strips, longest strip, px". Radio (rows3d 96 there: 6 strips): longest
  pass 10.2 ms (was 32), surface 35.2 ms (was 59), present 0.61 ms (was 5.9), 10 surfaces a second.
- 20261220v17 (4149bc0): the UI buffers OUT of IMG (they took 370 KiB of the code room): no whole free MiB exists in 0x203-0x206
  (0x203-0x204 .bss, 1.5 MiB used; 0x205-0x206 the rings 0x20500000-~0x20534000, TX audio 0x20580000-0x205A0040, RX audio
  0x205B0000-0x205BFFFF reserved, IQ ring 0x20600000-0x2064B000, application scratch 0x2064C000-0x206FFFFF; 0x207-0x208 the decoder
  arena, used to its end by the decoders / FreeDV heap), so they sit in two free stretches of the ring MiB mapped write-back in
  4 KiB pages: .fastbss 0x20560000-0x2057FFFF (the tables, 107 KiB of 128) and .fastfb 0x205C0000-0x205FFFFF (the canvas, 255 KiB
  of 256); link asserts for both and for the rings (now up to 0x20560000); sizecheck reports them. And the stacks
  0x209F0000-0x209FFFFF write-back (the only DMA is the IQ / TX-audio rings and the .rings buffers).
- 20261220v18 (bfe88cf): v17 + all of .bss write-back (0x203-0x204); the page tables moved to .rings (strongly ordered, for the
  non-cacheable table walks). USB and the SD card are PIO (SDHI CC_EXT_MODE DMA off), so nothing but the CPU touches .bss.
