# digi - digital-mode decoder / encoder library for the open705 main CPU

Self-contained C (C99 + a few GCC builtins), host-testable, later linked into firmware-main
(RZ/A1H, Cortex-A9). Nothing here touches hardware. Owner of this tree: `main/digi/`, build
products and measurements: `out/digi/`.

## Constraints (all met by construction, checked by `tools/arm.sh`)

- no malloc: every instance gets a caller-supplied arena (`DIGI_xxx_ARENA_MIN` /
  `_ARENA_REC` in `include/digi.h`), carved once at `init`; decoders fail cleanly if it is small
- no file I/O, no libc beyond `memcpy/memset/memmove` (weak fall-backs included) - no libm:
  `src/core/digi_math.c` has the few functions used
- single-precision float in the hot paths (table set-up uses double: VFPv3-D32 has it)
- one instance = one struct + one arena, no hidden shared state; see "Re-entrancy"
- time-sliced: `feed()` only stores samples, `step(budget)` does bounded work and returns

## Signal flow

```
IF-DSP / codec --> digi_fe (front end) --> 8 kS/s real s16 --+--> digi_ft8 / ft4 / wspr / jt4 / pi4   (period decoders)
  real 12k | real 48k | IQ 12k | real 8k                     +--> digi_cw                              (stream decoder)
                                                             +--> digi_wf  (waterfall rows -> hook)
IF-DSP IQ 12 kS/s, carrier near 0 Hz  ----------------------------> digi_dcf77 / digi_eczas             (stream decoders, own decimator)
```

Internal rate is **8 kS/s real** because the owner's FT8 / WSPR / JT4 / PI4 decoders are
validated at 8 kS/s. The front end converts:

| input | conversion |
|---|---|
| real 12 kS/s | polyphase 2/3, 96-tap Kaiser prototype (flat to 3.4 kHz) |
| real 48 kS/s | decimate by 6, 192 taps |
| IQ 12 kS/s  | complex polyphase 2/3 (low-pass +-1.5 kHz, 352 taps), then shifted up by `center_hz` (default 1500) and the real part taken: audio = IQ offset + 1500 Hz, i.e. like USB with the dial 1.5 kHz below the IQ centre |
| real 8 kS/s | copy |

## Time-sliced API

```
digi_xxx_init(&d, &cfg, arena, arena_bytes)   once
digi_xxx_set_time(&d, utc_ms_of_day)          UTC of the next sample fed (period modes)
digi_xxx_feed(&d, samples, n)                 any block size; cheap (copy / down-convert only)
digi_xxx_step(&d, budget)                     DIGI_IDLE or DIGI_BUSY; results via cfg.on_result
```

`budget` is microseconds when a clock is installed (`digi_set_clock`), else a count of
decoder poll points (each a few ms of A9 time). Results are `digi_result_t` (text, SNR in
2500 Hz, audio frequency, time offset, period time) delivered from `step()` on the caller's
stack; `digi_queue_t` is a ready-made ring to collect them.

**Period decoders** (FT8, FT4, WSPR, JT4, PI4) reuse the owner's batch decoders, which are
written "decode one captured period, poll `should_abort` every few ms". They are made
resumable without touching them: each instance runs its decode on a private stack inside its
arena (`src/core/digi_coro.c`, 25 lines of context switch for ARM and x86-64) and the poll hook
yields when the budget is used up. Where no context switch exists (other hosts,
`-DDIGI_NO_CORO`) `step()` runs the decode to completion.

Capture: samples of the capture window of each period go to a slot in the arena; a slot is
decoded when its window closes. With two slots (FT8 / FT4 recommended) a decode may take a
whole period; with one it must finish before the next period starts, otherwise that period is
skipped and counted (`stats.skipped`). WSPR stores 375 S/s IQ instead of audio (180 KB).

**Stream decoders** (CW, DCF77, e-CzasPL): `feed()` fills a ring, `step()` consumes blocks.

## Re-entrancy

Instances are independent and may be interleaved freely in one thread (main loop). Not
thread-safe: `feed`/`step` of one instance must not preempt each other, and the library keeps
one "current decode" pointer while a `step()` is executing. The owner's FT8 and WSPR decoders
keep two file-scope variables each, so two instances of the *same* period mode never decode at
the same time: the second waits (`DIGI_BUSY`) until the first is done.

## Encoders

`digi_tx_*`: message -> channel symbols (owner's encoders / ft8_lib) and a rate-independent
modulator (`digi_mod_t`): real audio, complex baseband IQ, or instantaneous frequency + envelope
for a DDS, at any sample rate; GFSK for FT8 (BT 2) / FT4 (BT 1), fractional symbol timing for
JT4 / PI4 / WSPR. CW: text -> shaped keying envelope.

## Tests (`test/`, run by `tools/host.sh` in `gcc:13`)

Unit tests per module; encode -> AWGN at a stated SNR in 2500 Hz -> front end -> decoder loops
(`sweep_*`) giving decode probability vs SNR; frequency / time offset; multi-signal FT8;
off-air recordings from the owner's trees. `tools/arm.sh` cross-compiles with the firmware's
toolchain image and flags and reports size; `tools/icount.sh` counts instructions of a decode
on the emulated A9 (Unicorn). Results: `out/digi/`, summary in `RESULTS.md`.

## Layout

```
include/digi.h          public API           src/core/   math, FFT, front end, coroutine, period engine, queue, waterfall, tx
src/owner/              owner's decoders/encoders, copied unchanged (PROVENANCE.md)
src/modes/              glue per mode + new decoders (FT4, CW, DCF77, e-CzasPL)
test/  tools/           tests, build and measurement scripts
```

## Target notes (measured 2026-12-07, see `out/digi/`)

- The CPU is a Cortex-A9: VFPv3 + NEON, no VFPv4 / FMA. `diag` is built `-mfloat-abi=soft` and never enables
  the FPU. The library is meant to be built `-O2 -mfpu=neon-vfpv3 -mfloat-abi=softfp` (`tools/arm.sh vfp`),
  which links with soft-float objects; the firmware must enable CP10/CP11 (CPACR) and FPEXC.EN before the first
  call (`test/arm/arm_main.c: _start` shows the six instructions). The soft-float build (`tools/arm.sh fw`)
  also links, but is not usable: the 12 kS/s front end alone needs 15 times the instructions (2.5e8 against
  1.7e7 per 10 s of input), and an FT8 period was abandoned after 8e10 emulated instructions without finishing
  (not investigated further: slow or stuck is not known).
- Longest stretch between two poll points (emulated, 192 MIPS assumed): FT8 3.3 ms, JT4 3.0 ms, PI4 6.4 ms,
  WSPR 8.2 ms. `step(budget)` therefore returns within budget + that much.
- Coroutine stack 32 KiB inside the arena; measured peak 9.2 KiB (FT8).
- Two instances of the same period mode do not decode at the same time (the owner's decoders keep file-scope
  state); the second one waits. Different modes run side by side.
- `tools/icount.sh` counts instructions under Unicorn; all CPU figures derived from it are estimates
  (2 cycles per instruction at 384 MHz), not measurements on the radio.
- 32-bit IQ from the IF-DSP stream: `digi_fe_init32` / `digi_fe_run32` (`DIGI_IN_IQ32_12K`, `DIGI_IN_IQ32_48K`,
  block-floating gain, `test/test_fe32.c`), `digi_iq16_run` for the LF time decoders; one memory region for all
  decoders: `include/digi_mem.h` (`test/test_mem.c`). Firmware side: `INTEGRATION.md`, `MEMORY_PLAN.md`.

## Robustness (period engine `src/core/digi_pdec.c`; tests `test/test_robust.c`, `test/fuzz_all.c`; numbers `out/digi/robustness.txt`, `out/digi/fuzz.txt`)

**Arena layout and guards.** `work | guard A (8 B) | capture slot(s) | canary (64 B) | private stack | results |
mode state | guard B (8 B)`. The stack grows down, so an overflow hits the canary and then the capture slots
(sample data, 100 KB or more) instead of leaving the arena as it did when the stack was the first region; only a
single frame larger than the slots could still get out. The canary sees an overflow only when a frame writes into
its 64 bytes: a frame whose untouched part (a large local array that is not filled) lies exactly over it passes
unnoticed, and `stats.stack_peak` has the same blind spot. The canary is checked at every poll point (from the task,
which then leaves its stack for good), after every slice in `step()` and at the decode end; the guard words (behind
the decoder's work area and behind the glue's state) at the decode end. On damage the decode is abandoned, nothing
it produced is delivered, the mode lock is released, `stats.stack_faults` / `stats.guard_faults` count it and
`step()` returns `DIGI_ERR_STACK` / `DIGI_ERR_CORRUPT` on this and every later call (`feed`, `drop`, `set_time` are
ignored) until the instance is initialised again. Canary and guards (80 bytes) come out of the stack budget, so
the arena need is unchanged: `stack + results + state + work + n * slot` (`stats.arena_used`).
`stats.stack_peak` is updated after every slice (probe every 32 bytes) and exactly at the decode end.
Stack size: `DIGI_STACK_BYTES` (32 KiB, `-D` overridable) or per mode `struct digi_pmode.stack_bytes`
(Q65 or any new mode states its need there and adds the difference to its arena macros).
Measured peaks: FT8 9.5 KiB, FT4 5.1 KiB (4.1 on ARM), WSPR 1.2, JT4 1.6, PI4 1.1 KiB.

**Arena carving.** `init` returns `DIGI_ERR_ARENA` for every size below the need and for a pointer that is not
8-byte aligned, without writing a byte; sizes are summed in 64 bits. The decoders' own split of `work` is checked
by their entry code (too small = their argument error in `stats.last_rc`, no results).

**Configuration.** `init` never rejects `f_lo` / `f_hi`: NaN, inf, negative and > 4 kHz are clamped to 0..4000 Hz,
an empty or reversed range selects the mode default, a range too narrow for the mode gives decoder errors in
`stats.last_rc`. `digi_dcf77_init` / `digi_eczas_init` refuse an offset that is not a number in +-4 kHz,
`digi_wf_init` a reference level that is not a number, `digi_mod_init` rates / message structs that are not sane.
Results are delivered with NUL-terminated printable text and finite numbers; a repair is counted in
`stats.bad_results` (0 in all tests and fuzz runs).

**Missing samples** - `digi_pdec_drop(d, nsamples)`: the period alignment is kept. Up to capture / 32 (at least
100 ms; FT8 456 ms, FT4 206 ms, WSPR 3.6 s, JT4 1.66 s, PI4 875 ms) per capture window is replaced by zeros;
more gives the capture up (`stats.damaged_periods`), the next period is captured normally; gaps outside a capture
window cost nothing. Measured cost at the 50 % decode point: FT8 0.05 dB for 100 ms, 0.2 dB for 500 ms; FT4 0.1 dB
for 100 ms, 0.15 dB for 200 ms (1200 trials per point). LF time decoders: `digi_dcf77_drop` / `digi_eczas_drop`
keep the input pair count (the time stamps), run zeros for up to 120 s and restart the decoder beyond that. CW
needs nothing: a gap is at worst a broken character.

**Clock** - `digi_pdec_set_time`: a disagreement below 50 ms with the running sample count is ignored (also across
a period boundary and midnight); a step forward within the fill budget is treated as that many missing samples;
any other step re-aligns the periods and gives the capture in progress up (`stats.time_jumps`,
`stats.damaged_periods`); a time that lands within the fill budget after a period start still captures that
period. Period times wrap at 86 400 000 ms. A decode that is running and captures that are complete keep the time
stamp of their period. `feed()` may be called with any amount: with more than a period at once the engine keeps
the newest captures its slots hold and counts the others in `stats.skipped`.

**Fuzzing** - `sh tools/fuzz.sh` (ASan + UBSan + float-cast-overflow, 20 targets - `fe32` (32-bit IQ front end and
`digi_iq16_run`) and `q65w` (`q65_decode` called directly, every period / sub-mode, garbage parameters, work sizes,
budgets) added 2026-12-08 - table in `out/digi/fuzz.txt`; the deframer has its own randomized streams in `test_deframe`);
`fuzz_all quick` is the same generator as a 20 s regular test. The decode task switches stacks: under ASan the
engine uses the sanitizer's fiber annotations and clears the red zones of a task that was abandoned
(`#ifdef __SANITIZE_ADDRESS__` in `digi_pdec.c`).

## Q65 (`src/modes/q65dec.[ch]`, `q65dec_tab.h`, `digi_q65.c`; tests `test/test_q65.c`, `test/sweep_q65.c`; numbers `out/digi/q65_sweep.txt`, `out/digi/q65_icount.txt`)

A C port of the owner's Rust Q65-60D decoder (PROVENANCE.md), generalised: `digi_q65_init` with
`cfg.period_s` 15 / 30 / 60 and `cfg.submode` 0..4. Supported at the 8 kS/s capture rate: Q65-15A..C, 30A..D,
60A..E (every sub-mode whose 65 tones fit below 4 kHz with the sync tone at 900..1100 Hz; else `DIGI_ERR_ARG`).
**Not supported: 120 and 300 s.** 120 s has 10 666.67 samples per symbol at 8 kS/s (not an integer, the symbol
FFT would need resampling first) and 300 s needs a 4.8 MB capture; both would want a decimated complex capture,
which this engine does not have for audio modes.

- Pipeline per period: one pass of `nsps`-point real FFTs every 1/8 symbol into a comb accumulator of the 22 sync
  symbols (start time x frequency, the only large array) -> the 4 strongest maxima (+ 2 of the comb smoothed along
  frequency for B..E) -> per candidate 63 symbol FFTs, Lorentzian fast-fading metric for 7 steps of the b90 sweep
  (b90 = 1.72^ibw Hz; ibw from 1 for A, 3 for B, 8 for C..E, as WSJT-X) -> belief propagation on QRA(15,65)/GF(64),
  50 iterations, CRC-12 -> 77-bit unpack (`q65msg.c`, every WSJT-X type) -> acceptance test -> WSJT-X `q65_snr`. Two retries for the strongest candidate
  that the sources do not have: the narrow steps ibw 1.. for B..E, and an extraction 3/8 bin off the FFT grid.
- Search: sync tone `cfg.f_lo..f_hi` (default 900..1100 Hz, up to about 1 kHz wide), start time -1.0..+3.0 s
  (60 s), -0.5..+3.0 s (30 s), -0.5..+1.6 s (15 s) around the nominal start (1.0 s for 60 s, else 0.5 s).
  Several stations in one period are decoded when their tone ranges do not overlap.
- **Not implemented:** averaging over periods, a-priori decoding (WSJT-X q1 / q2 with known calls), list decoding
  (q3), frequency-drift search, the source's known-message template mode. Results are single-period, no a-priori.
- Memory: work area 211 KB (re-carved per phase: sync, extraction, sweep, SNR) + stack 32 KB + results + the
  capture as plain s16 at 8 kS/s: 233 KB (15 s), 456 KB (30 s), 863 KB (60 s) per slot.
  `DIGI_Q65_ARENA_MIN_P(period)` = 482 / 705 / 1111 KiB (one slot), `_REC_P` = 714 / 1161 / 1111 KiB (two slots
  for 15 and 30 s). The capture dominates; a complex capture at 2 kS/s (442 KB for 60 s, wide enough for every
  60 s sub-mode with the default search range) would halve it at the price of a mixer and decimator in `feed()`
  (not done).
- Measured (AWGN, real 12 kS/s input through the front end and the engine, 320 trials per dB): 50 % decode at
  -27.1 dB (60A, 60D), -24.2 dB (30A, 30B), -21.1 dB (15A, 15C) in 2500 Hz, against the WSJT-X figures -27 / -24 /
  -21 dB (WSJT-X `lib/q65params.f90` line 15, read in a local reference checkout). Q65-60D with Doppler spread (32 paths, Lorentzian
  spectrum): -23.5 dB at 5 Hz, -20.6 dB at 25 Hz, -17.3 dB at 80 Hz. No false decode in 1920 noise-only periods;
  with a signal present one wrong text (CRC-12 passed by a neighbouring word) in 38 400 trials, seen at two SNR steps
  (before the plausibility check below; it is refused now).
- Cost (emulated A9, estimates at 192 MIPS): a decode 0.4 s (15A) .. 2.3 s (60D at -27 dB); a period with nothing
  decodable runs the whole search: 3.4 s (15A), 3.8 s (30A), 5.4 s (15C). Longest stretch between poll points 3.0 ms.
  **60 s (one slot, 4.8 s between captures), 2026-12-08:** the decode has a work budget of 2400 poll points
  (`q65_params_t.max_polls`, set by `digi_q65.c`): an empty period costs 3.5 - 3.6 s instead of 4.8 (60A) / 7.3 s
  (60D / 60E); single-signal decodes and the 50 % points are unchanged (`out/digi/q65_budget.txt`: every decode comes
  from the strongest candidate, which is tried first). Backstop in wall time: the engine stops a 60 s decode 0.3 s
  before the next period if it still holds the slot (`struct digi_pmode.abort_lead_ms`), keeping what it found, so the
  next capture is not skipped when `step()` runs at least every 0.3 s.
- **Wrong texts, 2026-12-08:** the wrong text above was belief propagation converging on a neighbouring codeword whose
  CRC-12 passed (attempt: the off-grid retry, path FRAC). CRC-12 alone lets 1 in 4096 such words through. A first fix
  (`q65_plausible`, callsign shape rules) refused hashed, compound, contest and telemetry messages; the owner did not
  accept that, so since the evening of 2026-12-08 every type is decoded and the protection does not depend on the type:
  a result must be a valid WSJT-X message (`q65msg.c`, a port of `unpack77`: all types 0.0 / 0.1 / 0.3 / 0.4 / 0.5 /
  0.6 / 1 / 2 / 3 / 4 / 5; WSJT-X's own `callok` refuses the known wrong word) and pass `accept_word`: plog (sum of
  ln p of the decoded symbols) > -192 (`Q65_MIN_PLOG`). Measured on the 51 200-period grid (`out/digi/q65_gate.txt`):
  the limit keeps 27 % of the wrong codewords BP converges on and refuses 1.6 % of the right ones (a refused right word
  is usually found again at another b90 step): 50 % points 0.00 .. 0.03 dB worse, 0 wrong texts in 44 800 trials + 6 400
  noise periods. Hashed calls `<...>` are resolved from a 32-entry table of the calls this instance decoded
  (`q65_params_t.calls`, in the mode state; both calls of types 1 / 2 / 3 / 0.1 / 0.3 / 0.4, the call of type 4 if it
  has a letter and a digit, WSPR-LF calls); WSJT-X learns only the "from" call. There is no "my call" input yet.

## CW decoder, stage 2 (`src/modes/digi_cw.c`; numbers `out/digi/cw_stage2.txt`, `cw_offair_after.txt`, `cw_cost.txt`)

- Two envelope detectors per channel, both always computed: the speed-matched narrow coherent filter (tones) and a
  band-energy detector (one complex pole 40 .. 250 Hz wide, power, two real poles of 0.7 / dot) for Doppler-spread
  signals. The channel chooses by the share of the band power that passes the narrow filter and by the rms width
  of the hump in the STFT; `DIGI_CW_NO_WIDE` in `digi_cw_cfg_t.flags` forbids the band detector. The band
  detector works up to 30 wpm and needs the spread to be several times the keying rate (50 Hz at 18 wpm is the
  limit: 3 independent fades per dot).
- Noise level and its spread come from the STFT floor through the filter gains (no envelope statistics needed),
  corrected upward by the 20th percentile of the envelope in the gaps when that lies 1.3 x above the model
  (coloured noise, splatter).
- Frequency: second-order loop (drift term) to 10 Hz/s, re-tune from the STFT after a step; the band detector
  follows the centre of the hump.
- Timing: dot length from a log-domain fit with dash ratios 2.3 / 3 / 3.9 while probing, then two clusters each
  for marks and for the gaps up to 4.2 dots; the element and character thresholds lie between the cluster means
  and follow the length bias of the slicer. Word gaps: lowest jump of x 1.5 .. 4.5 between the sorted long gaps
  (Farnsworth). No dictionary and no language model.
- Text is only printed after a lock: timing fit, a dry run of the stored elements that must read as characters,
  tighter limits for strong signals, for the band detector and above 38 wpm. A locked channel holds its timing
  through a beacon's carrier (up to 90 s).
- Not solved: fades of 15 dB and more that are shorter than a character (QSB 15 dB at 2 Hz and faster, 20 dB at
  1 Hz and faster); 50 Hz spread above 15 wpm.

## Speed, stage 2 (`src/core/digi_simd.h`, `digi_fft.c`, `digi_math.h`; numbers `out/digi/icount_stage2.txt`, `ft4_profile.txt`)

- `digi_simd.h` holds every vector kernel behind one interface: NEON intrinsics when `__ARM_NEON` is defined,
  plain C otherwise or with `-DDIGI_NO_NEON`. Both variants do the same operations in the same order (four
  partial sums = the four lanes, products rounded before they are added), so they return the same bits;
  `test/simd_check.h` runs every kernel and every FFT size on fixed data and compares with the values the plain-C
  kernels gave on the host (`test_core`, and job `simd` of the ARM image under Unicorn).
- `digi_fft.c`: radix-4 passes with per-pass sequential twiddle tables; the size-n table also serves n/2, n/4, ...
  (`digi_fft_sub`). Additions: `digi_ifft`, `digi_rfft`, `digi_irfft`, `digi_fft_br` (input already bit-reversed).
  Only powers of two; Q65 keeps its own mixed-radix FFT.
- `digi_math.h` fast variants for hot loops (tables in `digi_math_tab.inc`): `dm_fast_sincos_u32` (256-entry table
  + correction, tested error < 3e-7), `dm_fast_log2f` / `dm_fast_logf` (tested < 4e-7 absolute in log2),
  `dm_fast_exp2f` / `dm_fast_expf` (tested relative error < 1e-7 x (8 + |x|)); the accurate functions are unchanged.
- Estimated time per period at 192 MIPS after this stage (worst capture): FT4 1.9 s of 7.5 s, WSPR 2.1 s of 120 s,
  JT4 1.3 s of 60 s, PI4 2.0 s of 30 s. Longest stretch between two poll points: FT4 4.7 ms (start of the call),
  WSPR 1.8 ms, JT4 2.9 ms, PI4 3.7 ms. These replace the WSPR / PI4 figures in the target notes above.
- Private build / measurement helpers of this stage: `tools/perf_arm.sh`, `tools/perf_icount.sh`,
  `tools/perf_hist.py`, `test/cap_dec.c` (host decode of a capture, same text hash as the ARM image),
  `test/same_pm.c` (result lines of WSPR / JT4 / PI4 on fixed scenes, to compare two builds).

## FT8, stage 2 (`src/owner/ft8dec.[ch]` blocks marked `digi:`, `src/modes/digi_ft8.c`; tests `test/test_ft8.c`; numbers `out/digi/ft8_loss.txt`, `ft8_tradeoff.txt`, `ft8_false.txt`, `ft8_offair_*.txt`)

- Profiles in `digi_pcfg_t.submode`: 0 default, 1 legacy (the owner's decoder unchanged), 2 fast (no OSD), 3 deep.
  50 % decode at -21.15 dB (legacy -19.75), no false decode in 3200 noise-only and 3216 weak-signal periods,
  5.4 s per busy period and 1.3 s per empty one at 192 MIPS (estimate).
- Fine stage per candidate of the waterfall search: integer-frequency mixer to 200 S/s (32 samples per symbol) for
  the three Costas groups only, power sync in time and frequency, then a joint coherent estimate of the time and
  frequency error from the Costas phases (0.1 Hz, 1 ms); only candidates with a sync ratio >= 2.6 and >= 9 of 21
  Costas symbols get the rest of the baseband. Metrics from 1, 2 and 3 symbols summed coherently, BP on each,
  OSD on the 2- and 3-symbol sets. OSD and a-priori results must pass a plausibility class (`ft8_msg_class`) and
  a distance limit, and do not enter the callsign hash table.
- A-priori decoding is off until `digi_ft8_set_ap()` gives the own call (and the partner's): -21.7 / -22.3 dB for
  messages to the own call.
- Decoded signals are subtracted in place: the fine profiles **modify the capture slot** (the engine's slot buffer is
  passed as `ft8_ext_t.pcm`); the legacy profile does not. File-scope state added: `h_ro` (next to the owner's `cur_st`).
- Work area 300 KiB (was 256), arena minimum 608 KiB, recommended 848 KiB. The decoder's own FFT is `cfft_p` /
  `rfft` / `rpow` in `ft8dec.c`, used only by `build_wf`; the fine stage uses no FFT.
- Lab and scripts: `test/ft8_lab.c` (includes the decoder source with test hooks: stage table, OSD statistics, knob
  variants), `out/digi/ft8_lab.sh`, `ft8_var.sh`, `ft8_sweep.sh`, `ft8_offair.sh`, `ft8_arm.sh`, `ft8_build.sh`.
