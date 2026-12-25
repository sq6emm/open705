# FreeDV RADE on the IC-705 - feasibility (phase 1) and RADE V2 (phase 2)

Question (GitHub issue #6, 2026-12-24): can open705 run FreeDV's current modes, RADE V1 and RADE V2 (github.com/freedv/rade_c),
instead of or beside the legacy codec2 modes (700D / 700E / 1600, docs/FREEDV.md)?

**Answer (phase 2, 2026-12-25):** RADE V2 fits with the quarter-width FARGAN that tmiw trained for ezDV (PR #62, section 11): the
complete V2 receiver in sync takes ~57 % of the CPU by the project's 2-cycles-an-instruction convention (Opus's FARGAN: 152 %), the
transmitter ~35 %; the speech is somewhat below rade_c's reference decoder on clean signals and close to it once the channel
dominates (section 11.2). RADE V2 is in the firmware as a fourth FreeDV submode (section 12, fw 20261225v43, emulator only); the
radio's cycle counter (`fdv bench rade`, section 13) has the last word. RADE V1 stays out (its acquisition search, 664 %). The legacy
modes stay until RADE has proven itself on the air.

**Phase 1 (2026-12-24, sections 1-10, unchanged below):** transmit fits the CPU with room to spare; receive with Opus's FARGAN does not
fit by the project's measuring convention, and the
deciding number - how many cycles the A9 really needs per instruction of this NEON code - can only come from the radio. The
benchmark for that is in this firmware (`fdv bench rade`, section 7). Memory fits only with the int8 copies of the weights (for RX
just short even then, section 4); the
loss test says they are as good as the float ones (section 4). The SHARC cannot take the vocoder (section 6). The legacy modes
stay in; no RADE mode is in the radio yet (phase 2 not started, section 9).

Sources: rade_c commit `9d7a950dd6139d3a054a57a98aa19fae52471f6c` (2026-12-17), Opus 1.6.1 (the release tarball rade_c pins,
sha256 `6ffcb593...a1`), radae `b007911b81ccc665b0550a52d09eaea4339172cc` (rade_c's `RADAE_REF`, for `loss.py` only). File:line
references are to those trees. Upstream checkouts live outside the repository in `/data/claude/rade-open705/`; what the
benchmark compiles is vendored in `main/rade/` (main/rade/PROVENANCE.md). Target facts: docs/HW_FACTS.md, docs/FREEDV.md (RZ/A1H
Cortex-A9 at 384 MHz, VFPv3 + NEON, 10 MiB on-chip RAM, the project's convention of 2 cycles an instruction = 192 MIPS).

## 1. What RADE does per second of speech

The chains (rade_c README "Pipeline Overview", `src/rade_rx.c`, `src/rade_tx.c`, Opus `dnn/fargan.c`, `dnn/lpcnet_enc.c`):

    RX: IQ 8 kS/s complex -> [V1] acquisition / sync, OFDM demod (30 carriers, 120 ms frames) -> neural decoder (one 80-value
        latent -> 4 feature frames, 25 a second) -> 36-value features every 10 ms -> FARGAN vocoder -> speech 16 kS/s
    TX: speech 16 kS/s -> LPCNet feature analysis (incl. the pitch DNN) every 10 ms -> neural encoder (4 frames -> 1 latent)
        -> OFDM modulator -> IQ 8 kS/s

### 1.1 Multiply-accumulates (from the model dimensions)

Weight counts parsed from the generated model data files (`tools/rade/` method: one MAC per weight per call; GRU = input +
recurrent matrices; a conv1d layer = its kernel x inputs x outputs):

| Part | per call | calls / s | MMAC/s | source |
|---|---|---|---|---|
| FARGAN: cond net (fdense1, fconv1, fdense2) | 67 584 | 100 | 6.8 | Opus `dnn/fargan_data.h`, `fargan.c` |
| FARGAN: signal net, per 2.5 ms subframe (fwc0, 3 GRUs 160/128/128, 4 GLUs, skip dense, out) | 746 320 | 400 | 298.5 | same |
| **FARGAN total** | 3 052 864 / frame | 100 | **305.3** | |
| RADE V1 decoder (dense 80->96, 5 x (GRU 96 + GLU + conv 32), output 736->84) | 904 064 | 25 | 22.6 | `rade_dec_data.h`, `rade_dec.c:47-95` |
| RADE V2 decoder (the same structure at 128 wide, latent 56) | 1 457 280 | 25 | 36.4 | `rade_dec_v2_data.h` |
| RADE V1 encoder | 934 656 | 25 | 23.4 | `rade_enc_data.h` |
| RADE V2 encoder | 913 920 | 25 | 22.8 | `rade_enc_v2_data.h` |
| Pitch DNN (dense + GRU 64; its 2-D convolution not counted) | 65 024 | 100 | 6.5 | Opus `dnn/pitchdnn_data.h` |
| V1 acquisition search: 960 timings x 40 frequencies (+-50 Hz, 2.5 Hz) x 160 samples x 2 pilots, complex | 49.2 M | 8.33 | **409.6** | `rade_acq.c:115-160`, `rade_dsp.h:85-86` |
| V1 in sync: fine search 20 x 16 x 160 x 2, pilot noise update 48 x 40 x 160 x 2, DFT demod | ~3.0 M | 8.33 | ~25 | `rade_acq.c:177-300`, `rade_rx.c:186-245` |

So: **RX in sync ~350 MMAC/s (V1) / ~365 MMAC/s (V2), 86 % of it FARGAN; V1 RX while searching ~410 MMAC/s** (FARGAN does not run
then, but the acquisition correlates every timing at every frequency every 120 ms). **TX ~30 MMAC/s** (encoder + LPCNet analysis;
FARGAN is not in the TX chain). The A9's NEON does at most 4 single-precision MACs every 2 cycles (64-bit datapath) or 8 int8
MACs a cycle before the pairwise adds - FARGAN alone needs 0.8 MAC every cycle of the 384 MHz CPU, sustained, from weights that do
not fit any cache (0.81 MB int8 per 10 ms frame, read 4 times = 325 MB/s from on-chip SRAM through the 128 KiB L2).

## 2. Instruction counts on the emulated A9

`tools/rade/arm.sh` builds rade_c + the Opus vocoders bare-metal for the Cortex-A9 with the firmware's float flags (softfp, NEON,
-O2, no FMA; the codec2 port's libm and heap; `tools/rade/arm/`), and `tools/rade/arm/run.py` runs it under Unicorn on upstream's
own sample (`input_sample.wav`, 9.8 s; host reference vectors from upstream's tools). **Unicorn / QEMU is not cycle-accurate**
(no caches, no wait states, no NEON pipeline): the instruction counts are exact (to 2000 per mark), the time is the project's
estimate of 2 cycles an instruction. Upstream default = float weights; the harness also used the codec2 port's byte-wise memcpy
(14 % of TX - the firmware's is faster).

| Chain (4 s of signal) | M instructions per second of signal | at 2 cycles / insn |
|---|---|---|
| V1 RX in sync: modem + 3 decoder calls per 120 ms (19.4 M a frame) | 162 | 84 % |
| V1 RX: FARGAN, 2.26 M a 10 ms frame | 226 | 118 % |
| **V1 RX in sync, total** | **388** | **202 %** |
| **V1 RX searching** (154 M a 120 ms frame; FARGAN idle) | **1286** | **670 %** |
| V2 RX in sync: modem + decoder (0.7 / 4.8 M a 20 ms symbol, alternating) + FARGAN | ~365 | ~190 % |
| V2 RX searching (0.6 M a 20 ms symbol) | 30 | 16 % |
| **V1 TX** (LPCNet analysis 0.47 M a frame + encoder / modulator 6.4 M a 120 ms frame) | **101** | **53 %** |
| **V2 TX** | **111** | **58 %** |

Where the time goes (PC samples, V1 RX): `cgemv8x4` (Opus's int8 matrix kernel = FARGAN) 34 %, `rade_acq_detect_pilots` 31 %,
`compute_linear_c` (float sgemv = the decoder) 12 %, `rade_acq_check_pilots` 11 %. The int8 kernel needs 0.74 instructions a MAC
(39 instructions for 64 MACs in its inner loop: 8 `vmull.s8`, 8 `vpadd.i16`, 4 `vpadal.s16`, 4 loads and GCC's register moves).
-O3 + `-funsafe-math-optimizations` (GCC vectorises float loops on ARMv7 NEON only with it) cut the V1 search by 21 % and nothing
else: the acquisition needs a different algorithm, not a compiler flag (section 8).

Functional check against the host build of the same code: RX features 63 dB SNR (V1) / 59 dB (V2) - the same decoder output to
float rounding; TX features 37.5 dB (the pitch search near ties, as upstream's commit c90d36a notes for AVX2 vs C); modem IQ 11 dB
(follows the features). FARGAN's speech samples are not comparable sample by sample (autoregressive: a last-bit difference in its
int8 activations changes the waveform, not the sound; Opus's x86 path uses unsigned activations, the NEON path signed ones).

## 3. Cycles: what the benchmark measured in the emulator, and what is missing

The firmware's own benchmark (section 7) measured in the fw rig (2 cycles an instruction, int8 weights, the firmware's memcpy),
`emu/fw/test_fw_fdv.py bench_rade`, 3 calls an item:

| Item | cycles a call | calls / s | CPU at 2 cycles / insn |
|---|---|---|---|
| FARGAN synthesis, 10 ms | 4 374 305 | 100 | 113.9 % |
| RADE V1 decoder (int8), 40 ms | 2 290 436 | 25 | 14.9 % |
| RADE V1 modem RX in sync, 120 ms | 22 797 846 | 8.33 | 49.5 % |
| RADE V1 acquisition, 1/16 of a 120 ms frame | 19 129 872 | 133.3 | 664 % |
| RADE V2 decoder (int8), 40 ms | 3 337 132 | 25 | 21.7 % |
| LPCNet analysis, 10 ms | 691 981 | 100 | 18.0 % |
| RADE V1 encoder (int8), 40 ms | 1 520 008 | 25 | 9.9 % |
| RADE V1 OFDM modulator, 120 ms | 1 257 925 | 8.33 | 2.7 % |
| RADE V2 encoder (int8), 40 ms | 1 502 430 | 25 | 9.8 % |
| **= V1 RX in sync** | | | **178 %** |
| **= V1 RX searching** | | | **664 %** |
| **= V2 RX in sync** (without the V2 modem: + ~18 % by the harness) | | | **136 % (~154 %)** |
| **= V1 TX** | | | **30.5 %** |
| **= V2 TX** (without the V2 modulator / band-pass: + ~6 %) | | | **27.7 % (~34 %)** |

These agree with the harness (FARGAN 2.19 M vs 2.26 M instructions a frame; the int8 decoder is cheaper than the float one).
The emulator cannot say how many cycles an instruction really takes. For the scalar codec2 code the project's 2 is its working
figure; for streaming NEON code on the A9 it may be between ~1 and ~2 (NEON issues one instruction a cycle beside the integer
pipe; `vpadal.s16 q` and quad loads take two; the weights come from on-chip SRAM through the L2, on a bus clocked at a third of the
CPU by the RZ/A1H clock plan - not measured here).
**Break-even:** V2 RX with int8 weights needs about 300 M instructions a second (154 % x 192 M), so it runs in real time at all only
below ~1.3 cycles an instruction
with nothing else running; with ~70 % of the CPU left over by the UI, the IQ path and the waterfall it needs ~0.9 - unlikely, but
only the radio can say. That
is the go/no-go measurement (section 7).

## 4. Memory

Per model, bytes (from `main/rade/gen/*_shapes.c`; "float" = what rade_c uses by default: the float copy of every quantised layer,
kept by `#undef DISABLE_DEBUG_FLOAT` in its data files since commit c90d36a; "int8" = Opus's own build: only the int8 copies):

| Model | float (rade_c default, all arrays) | int8 (Opus build) |
|---|---|---|
| RADE V1 decoder | 4 557 856 | 1 219 616 |
| RADE V1 encoder | 4 674 720 | 1 234 080 |
| RADE V2 decoder | 7 366 288 | 1 877 648 |
| RADE V2 encoder | 4 591 680 | 1 151 040 |
| FARGAN (Opus; int8 already) | 872 164 | 872 164 |
| Pitch DNN (Opus; int8 already) | 74 548 | 74 548 |
| V2 frame sync | 31 492 | 31 492 |

Working RAM (harness): V1 receiver state 848 KB (`rade_acq.h:79-80`: the Dt1 / Dt2 correlation grids, 960 x 40 complex each =
614 KB), V2 receiver 94 KB, transmitters 98-154 KB. **Stack:** Opus keeps its layer scratch on the stack - `run_fargan_subframe`
has a 44 KB frame alone, `compute_conv2d_c` (pitch DNN) 33 KB (`gcc -fstack-usage`); measured in the fw rig: FARGAN 59.7 KB, LPCNet
analysis 55.6 KB, the decoders / encoders 13.5-14.3 KB, the modem 2.3-4.9 KB. The firmware's SVC stack is 44 KiB (FreeDV uses 18-21 KB):
the first version of the benchmark ran on it and overflowed it into the no-init area below (caught by the test's stack pattern); the
module now runs every call on a 96 KiB stack of its own at the start of the arena, and the SVC stack stays at 20 KB. A port needs the
same (or Opus's scratch moved to the heap).

**Where it could live.** The 10 MiB RAM is fully mapped (main/firmware/link.ld); the two places a feature can have are the decoder
arena (2 084 864 bytes in this build, the FreeDV / DIGI decoders' heap) and the module arena (960 KiB, code + constants, docs/MODULES.md
4). Float weights (V1 RX 4.6 + 0.9 MB) cannot fit at all; they cannot be read from the XIP flash either (the decoder streams 3.6 MB
every 40 ms = 90 MB/s; FARGAN 325 MB/s - the QSPI flash gives tens of MB/s). With the int8 weights:

- V2 RX = 1.88 (decoder) + 0.87 (FARGAN) + 0.13 (sync, state) = 2.88 MB: FARGAN's weights + the code (~90 KB) in the module arena
  (942 KB of 960 KiB, nothing else loaded), the decoder and state in the decoder arena (2.01 of 2.04 MB) - and the ~60 KB of stack
  FARGAN needs (above) on top of that: about 30 KB over unless Opus's per-layer scratch is shared (it is 8 KB per inlined layer).
  Fits only with work.
- V1 RX = 1.22 + 0.87 + 0.85 = 2.94 MB: the same split is 2.07 MB in the decoder arena, 30 KB too much; the acquisition grids would
  have to shrink. V1 / V2 TX = 1.3-1.5 MB: fits the decoder arena alone.
- RX and TX together do not fit; the TX model would be swapped in at the key (inflating ~1.2 MB of stored int8 chunks, roughly
  0.1-0.3 s) - or TX and RX share the arena in turns.
- The module loader puts a module's constants only into the module arena; a RADE module needs a new way to unpack its weight blob
  into the decoder arena (module ABI minor 1). Flash: V1 + V2 int8 ~6.4 MB of the payload's free ~6.6 MB (payload limit 9.3 MB);
  ICOM's package size rule is exceeded either way (open705 installer path only, as CWNN).

**Are the int8 weights good enough?** Measured with upstream's procedure (rade_c README "Verifying RADE Integration": `wav/all.wav`,
`loss.py --clip_start 100 --clip_end 300`), host builds of the same rade_c commit, float (default) vs int8 (the data files'
`#undef DISABLE_DEBUG_FLOAT` removed), AWGN at the given SNR in 3 kHz (`tools/rade/awgn.py`, seeded), `tools/rade/loss.sh`:

| | clean | +3 dB | 0 dB | -2 dB |
|---|---|---|---|---|
| V1 float TX -> float RX | 0.113 | 0.160 | 0.211 | 0.272 |
| V1 float TX -> int8 RX | 0.113 | 0.160 | 0.211 | 0.272 |
| V1 int8 TX -> int8 RX | 0.113 | | 0.211 | |
| V2 float TX -> float RX | 0.079 | 0.139 | 0.186 | 0.247 |
| V2 float TX -> int8 RX | 0.081 | 0.140 | 0.188 | 0.249 |
| V2 int8 TX -> int8 RX | 0.081 | | 0.192 | |

Acquisition time the same in every case (V1 1.36 s, V2 1.24-1.36 s). V2 clean float 0.079 matches upstream's documented 0.080.
The int8 variant is within 3 % of the float loss everywhere (upstream's pass band for an integration is +-10 %). On this evidence
the int8 weights are usable; whether FreeDV considers them the same mode is their call (question in section 10).

## 5. Audio path

- **RX:** RADE wants complex IQ at 8 kS/s with the signal at its audio offset (V1: 30 carriers x 50 Hz = 1.5 kHz wide; V2: 14 x
  62.5 Hz). The radio already gives FreeDV complex IQ, 12 kS/s, centred on the dial (IF-DSP stream mode 2, rtcore/iq.c ->
  digi_dfr_feed); today digi_fe_run32 turns it into 8 kS/s REAL USB audio. RADE should get the complex samples instead: a 2:3
  resampler + a shift so that USB audio frequency f lands at +f, no Hilbert transform (better than rade_rx_wav's real-signal path:
  rade_api.h `RADE_INT16_SCALE` note). The speech comes out at 16 kS/s (FARGAN): `apath_rx_play(s, n, 16000)` - the path resamples.
- **TX:** the microphone at 16 kS/s (`apath_mic_read(.., 16000)`; today 8000) -> features -> IQ 8 kS/s -> the real part ->
  `apath_tx_write(.., 8000)` into the USB modulator, as 700D does (rade_tx_wav writes the real part, `src/rade_tx_wav.c:176-183`).
  Level: rade's nominal peak 1.0 with peaks above (`RADE_INT16_SCALE`: 6 dB headroom). Same keying path, same gates.
- Bandwidth: both inside the 300-3700 Hz SSB passband; V2 carries its own TX band-pass (rade_c `test/v2_c_obw.sh` checks the 99 %
  occupied bandwidth).

## 6. The SHARC IF-DSP (analysis only)

The IF-DSP is an ADSP-21478 (docs/FPGA_DSP_TOOLCHAINS.md: [SM] IC202): SIMD float, 2 x 2 MACs a cycle at up to ~300 MHz (on the
order of 1 GMAC/s peak) - faster than the A9 for float matrix work. What stops it taking the vocoder or the decoder is memory:
its on-chip RAM is a few Mbit (ADSP-2147x: 2-5 Mbit = 256-640 KB, [datasheet, not checked on this part]); FARGAN's weights alone
are 0.87 MB int8 (and the SHARC has no int8 SIMD: 3.2 MB as float, 1.6 MB as 16-bit), and there is no external memory on its bus in
the IC-705 that open705 knows of. Streaming the weights from the A9 over the SPORT / FPGA link is ~3 orders of magnitude too slow
(325 MB/s needed). The C5517 DV-DSP is the same story (320 KB RAM, fixed point, 8 Mbit/s link, docs/DVDSP.md). What the SHARC could
take is the **modem**: acquisition, band-pass and OFDM are small-memory float DSP (the V1 search is ~410 MMAC/s - within the
SHARC's reach, and with an FFT-based search much less). That needs the project's own SHARC program (no free toolchain,
docs/FPGA_DSP_TOOLCHAINS.md) and frees at most the modem share; FARGAN stays on the A9.

## 7. Benchmark on the radio (`fdv bench rade`)

Firmware 20261224v03 (this branch) has module **RADEB** (main/modules/radeb: rade_c + Opus vocoders from main/rade, 84 KB code,
44 KB stored, no weights) and the console command (main/firmware/fdv/fdvbench.c):

    fdv bench rade [N] [float]     run every item N times (default 100), int8 weights (float: rade_c's default, only where it fits)
    fdv bench                      status: per item cycles and CPU share; the full report is in the log
    fdv bench stop

It stops FreeDV and the decoders (it takes their arena), refuses / stops when the transmitter is in use, keys nothing, and runs
one timed call per main-loop pass, each on a 96 KiB stack of its own (section 4; the longest call, the V1 modem frame, ~23 M cycles
in the emulator = 60 ms at 384 MHz; an item's set-up - weights filled, state - is one pass too, at most 10.1 M cycles = 26 ms; the watchdog
allows 80 ms). Weights: arrays of the real shapes with pseudo-random values in the decoder arena - the kernels have no
data-dependent branches, so the time is the real model's (with FZ + DN; the values are not speech, the output is not). Per item it
logs `avg / max cycles` (the CPU cycle counter, 384 MHz) and the share of the CPU at the item's real-time rate, then the five chains.

**Steps for the owner (radio, any band, no antenna needed, nothing transmitted):**
1. Install `out/fw/OPEN705_20261224v03.FWM` as usual.
2. Console: `fdv bench rade 200` (about 20 s), then `log` (or watch the console): lines `fdv bench: ...` and five `fdv bench: = ...`.
3. Optional: the same with the home screen's 3D waterfall running vs a static screen (the UI's share), and `fdv bench rade 200 float`
   (the float decoders do not fit: reported as such; FARGAN / LPCNet are int8 anyway).
4. Report the log lines. **Decision rule:** RX is plausible if `= RADE V2 RX in sync` is at most ~70 % (leaving the V2 modem
   ~10 % and the UI / IQ path); the ratio radio / emulator of the FARGAN line gives the real cycles an instruction for this code.
   V1 RX additionally needs a new acquisition (its search line will stay far above 100 %).

## 8. Go / no-go per mode

| Mode | Verdict now | Why | What would change it |
|---|---|---|---|
| **RADE V1 TX** | **GO** (plausible) | 30.5 % at the convention's 2 cycles an instruction (int8, bench); 1.46 MB fits the decoder arena | - (needs the 16 kS/s mic path and a TX module) |
| **RADE V2 TX** | **GO** (plausible) | ~34 % with its band-pass; 1.33 MB | as V1 |
| **RADE V2 RX** (phase 1, Opus's FARGAN; with the mini-FARGAN: GO, section 11) | **NO-GO by the convention, open on the radio** | ~154 % at 2 cycles / insn, three quarters of it FARGAN; real time only below ~1.3 cycles / insn with nothing else running (~0.9 with the UI); memory only with work (2.88 MB + ~60 KB stack split over both arenas, ~30 KB over) | the radio's `fdv bench` <= ~70 %; or a lighter vocoder (section 10) |
| **RADE V1 RX** | **NO-GO** | as V2 in sync (178 %) plus a search of ~664 % (every 120 ms frame while no signal is there - the normal state) and 30 KB over the arena | an FFT-based acquisition (the 40 frequency offsets as circular shifts of one 3200-point FFT: ~8 M flops a frame instead of 98 M), the radio's FARGAN number, the grids shrunk |

TX without RX is of limited use on the air (one hears nobody), so the owner's order (RX first) is not met by any RADE mode on the
current evidence. The legacy modes (700D / 700E / 1600) therefore **stay**; the owner's decision to remove them applies only after RADE
works, which it does not yet.

## 9. Phase 2 (not started) and what it would take

Not started, per the brief (only if phase 1 says real time is plausible). If the radio's benchmark says yes: a module RADE with
the int8 weights (ABI minor 1: weight blob into the decoder arena), complex 8 kS/s IQ from the existing ring, 16 kS/s speech both
ways, the receive chain sliced at FARGAN frames (one 10 ms frame per main-loop pass, ~5-11 ms), the stack issue solved, an FFT-based
V1 acquisition (or V2 only), goldens from rade_c's own loss test through the emulator, a TX -> RX loopback, MENU entries; then
the legacy modes' removal as its own commit (owner decision 2026-12-24).

## 10. Draft reply to issue #6 (phase 1; superseded by section 14, not posted)

> Thanks for the pointer, and for rade_c - it builds bare-metal for the IC-705's Cortex-A9 with very little glue. We measured
> before deciding (open705 docs/FREEDV_RADE.md):
>
> - TX is fine: LPCNet analysis + the RADE encoder + OFDM take ~30-35 % of the 384 MHz A9 (NEON, by our 2-cycles-per-instruction
>   estimate), and fit in RAM with the int8 weights.
> - RX is the problem, and it is FARGAN: ~305 MMAC/s, 2.2 M instructions per 10 ms frame with Opus's NEON int8 kernel, i.e. more
>   than the whole CPU by our estimate; RADE V2 RX in sync totals ~154 %, V1 more (its acquisition search alone is ~49 M MACs every
>   120 ms while searching). We have a cycle-counter benchmark ready to run on the radio to replace the estimate with a measurement.
> - RAM: the radio has 10 MiB on chip, ~3 MB of it free for a mode. Float weights don't fit; the int8 copies (what remains with
>   Opus's DISABLE_DEBUG_FLOAT) do, and with radae's loss.py on wav/all.wav they score within 3 % of float (V1 0.113 vs 0.113, V2 0.081 vs
>   0.079 clean; 0.211 vs 0.211 and 0.188 vs 0.186 at 0 dB SNR in AWGN).
>
> Questions: (1) Do you consider RADE with the int8 decoder/encoder weights the same mode on the air (interoperable), or would you
> want it validated another way? (2) Is a lighter vocoder for RADE's features planned or possible (FARGAN with smaller GRUs, or
> fewer subframe passes) - that would decide RX on this class of CPU. (3) For V1, is there a reason the acquisition correlates all
> 40 frequency offsets in the time domain rather than via an FFT (results would differ in the last bits)?
>
> For now open705 keeps the legacy 700D/700E/1600 modes; RADE TX alone isn't useful on the air, and we'll decide RX after the radio
> benchmark.

## 11. Phase 2 (2026-12-25): the mini-FARGAN of ezDV PR #62

**Source.** The FreeDV maintainer (tmiw, Mooneer Salem) trained a quarter-width FARGAN so that RADE V2 runs on ezDV's ESP32-S3:
github.com/tmiw/ezDV pull 62 "Add RADE V2 and run the TLV320 at 16 kHz" (branch `rade-v2`, head `4b93260`, open, not merged; clone
in /data/claude/rade-open705/ext/ezdv). The model is `tools/rade_models/fargan_data.c`, a float export in Opus's generated layout;
ezDV quantises it to its own format for the S3's PIE unit (`nnet_q8.c`, `pie_gemv.S`). Licence: the ezDV firmware's, GPL-3.0 (README
"License"), compatible with open705's. Training: "adversarial training of ezDV's quarter-width FARGAN", 19 000 steps in all (commit
af73aa6: the second run of 15 000 steps raised its high-frequency level from -19.8 to -19.0 dB, the original speech -18.4 dB); the
training script and its data are not in the PR (Opus's own recipe is dnn/torch/fargan/train_fargan.py + adv_train_fargan.py).

**Architecture.** The same network as Opus's FARGAN - `fargan.c` runs it unchanged, only the sizes in `fargan_data.h` differ: the
conditioning net is the same size (pembed 224 x 12, fdense1 32 -> 64, fconv1 192 -> 128, fdense2 128 -> 320), the signal net is a
quarter as wide - fwc0 328 -> 48 (Opus 192), GRUs 40 / 32 / 32 (160 / 128 / 128), GLUs 40 / 32 / 32 / 32, skip dense 232 -> 32
(688 -> 128), output 32 -> 40, gain 48 -> 4. ezDV's other change to fargan.c sizes `skip_cat` to the layers (Opus: 10000 floats =
40 KB of stack); open705 makes the same change (`main/rade/mini/fargan_mini_core.c`).

**int8 here.** open705 keeps Opus's own int8 kernels (vec_neon.h cgemv8x4) and so needs Opus's int8 layout, not ezDV's:
`tools/rade/fargan_q8.py` re-implements Opus 1.6.1's export rules (wexchange `compute_scaling`, `quantize_weight`, the 8x4 block order,
`subias`, `scale`; the `unquantized` list of dump_fargan_weights.py: pembed, fdense1, cond_gain_dense, gain_dense_out stay float).
Checked against the exporter itself: re-quantising rade_c's V2 decoder and encoder (whose data files keep the float copies) gives
their int8 tables, scales and subias **bit for bit** (25 layers, `fargan_q8.py check`). The result (`main/rade/mini`): an Opus weight
blob of 184 576 bytes (int8 145 536 + float 34 372; Opus's full FARGAN: 872 164), compiled into module RADE (and RADEB).

| | Opus FARGAN | mini-FARGAN (ezDV) |
|---|---|---|
| MAC a 10 ms frame (cond net once + signal net 4 x) | 3 052 864 | 388 672 (67 584 + 4 x 80 272) |
| MMAC/s | 305.3 | **38.9** |
| weights (int8 build) | 872 164 B | 184 576 B |
| cycles a frame (fw rig, 2 cycles / insn, 20 calls) | 4 374 442 | **741 128** |
| CPU at 384 MHz | 113.9 % | **19.3 %** |
| cycles per MAC | 1.43 | 1.91 (small layers: the activations and the per-layer overhead weigh more) |
| stack (fargan_synthesize) | 60 KB | 58 KB with upstream's skip_cat, ~18 KB with the fix |

### 11.1 The complete V2 chains in `fdv bench rade` (module RADEB b2, exports v2)

New items: the mini-FARGAN on its real weights; the whole V2 receiver (`rade_rx_v2_process`: band-pass, AGC, CP autocorrelation,
the wrong-carrier detector, timing / frequency, demodulation, the frame-sync net, and the decoder on every other symbol) in sync, on a
V2 signal the module makes with the real modulator (smooth periodic latents - with random ones the wrong-carrier detector vetoes the
acquisition, as it should) - it syncs after 15 symbols; the same receiver searching (noise); the whole V2 transmitter (encoder, OFDM,
TX band-pass). Emulator, 2 cycles an instruction, 20 calls an item (`emu/fw/test_fw_fdv.py bench_rade` runs 3):

| Item | cycles a call (avg / max) | calls / s | CPU |
|---|---|---|---|
| mini-FARGAN, 10 ms | 741 128 / 741 508 | 100 | 19.3 % |
| V2 receiver in sync, 20 ms symbol | 2 902 230 / 4 562 822 | 50 | 37.7 % |
| V2 receiver searching, 20 ms symbol | 1 004 828 / 1 005 070 | 50 | 13.0 % |
| V2 transmitter, 40 ms | 2 601 093 / 2 601 254 | 25 | 16.9 % |
| LPCNet analysis, 10 ms | 692 095 | 100 | 18.0 % |
| **= V2 RX in sync, mini-FARGAN** | | | **57.0 %** |
| = V2 RX in sync, Opus's FARGAN | | | 151.6 % |
| = V2 RX searching | | | 13.0 % |
| **= V2 TX** | | | **34.9 %** |

The A9 harness on 50 s of real signal (all.wav through the reference transmitter, `tools/rade/arm.sh decode v2_8m`): V2 RX with the
int8 decoder + mini-FARGAN 119-121 M instructions a second of signal = 62-63 % (it includes FARGAN's priming and the real decoder
cadence); TX 82 M = 43 %. **By the project's convention V2 RX now fits** (the phase-1 decision rule: at most ~70 %, leaving the UI,
the IQ path and the waterfall ~30-40 %); the radio's cycle counter decides (section 13). V1 stays out (its acquisition, 664 %).

### 11.2 Speech quality (offline, Docker)

`tools/rade/quality.sh`: wav/all.wav (radae's verification speech, 49.8 s, 16 kHz) -> LPCNet features -> rade_c's `rade_tx_iq --v2`
(float: what a FreeDV station sends) -> `tools/rade/channel.py` (AWGN at SNR3k as FreeDV quotes it; the two-path Watterson channel:
mpg 0.1 Hz / 0.5 ms, mpp 1 Hz / 2 ms, mpd 2 Hz / 4 ms; seeded) -> three receivers:
**A** rade_c's reference receiver (float decoder + Opus's FARGAN, host), **B** ours (the A9 harness = the firmware's code: int8
decoder + mini-FARGAN, NEON), **C** the A9 with the int8 decoder + Opus's FARGAN (the vocoder's share). Scores (`tools/rade/qscore.py`,
image o705-radeq:1 = pesq 0.0.4 + pystoi 0.4.1): PESQ-WB (P.862.2, MOS-LQO) and STOI against the original speech, in 6 s segments
each aligned on its own (the receivers' output time base moves at a resync), from 3 s on; radae's feature loss (loss.py, upstream's
procedure). Results: $RADE_DIR/q/quality.txt.

| Channel | PESQ-WB A (reference) | PESQ-WB B (ours) | STOI A | STOI B | loss A | loss B | PESQ-WB B against A |
|---|---|---|---|---|---|---|---|
| vocoder alone (clean features) | 2.47 | 2.05 | 0.905 | 0.857 | - | - | - |
| AWGN clean | 1.92 | 1.80 | 0.856 | 0.799 | 0.079 | 0.081 | 2.39 |
| AWGN +6 dB | 1.79 | 1.68 | 0.829 | 0.724 | 0.112 | 0.112 | 2.46 |
| AWGN +3 dB | 1.64 | 1.59 | 0.760 | 0.723 | 0.139 | 0.140 | 2.45 |
| AWGN 0 dB | 1.54 | 1.48 | 0.795 | 0.751 | 0.186 | 0.187 | 2.45 |
| AWGN -2 dB | 1.42 | 1.41 | 0.776 | 0.677 | 0.247 | 0.249 | 2.43 |
| MPG +6 dB | 1.69 | 1.60 | 0.785 | 0.771 | 0.151 | 0.152 | 2.42 |
| MPP +10 dB | 1.72 | 1.66 | 0.812 | 0.765 | 0.127 | 0.128 | 2.48 |
| MPP +6 dB | 1.60 | 1.54 | 0.762 | 0.790 | 0.158 | 0.159 | 2.48 |
| MPP +3 dB | 1.48 | 1.47 | 0.742 | 0.762 | 0.205 | 0.206 | 2.47 |
| MPD +10 dB | 1.10 | 1.10 | 0.491 | 0.502 | 1.334 | 1.347 | 2.48 |

C (int8 decoder + Opus's FARGAN on the A9) scores as A within 0.03 PESQ everywhere (e.g. clean 1.93, 0 dB 1.52, MPP +6 1.62), and the
vocoder alone on the A9 gives 2.47 as on the host: the port is faithful and **the int8 decoder costs nothing measurable** (feature
loss within 0.002 of the float decoder in every condition, acquisition time the same 1.24-1.36 s). What the mini-FARGAN costs: about
**0.4 PESQ on clean features and 0.05 STOI**; through the channel the gap shrinks with the SNR (0.12 PESQ clean, 0.06 at 0 dB, 0.01 at
MPP +3 dB, where the channel dominates) - "slightly worse but passable", as tmiw says. STOI differences of +-0.05 between runs of the
same decoder are the noise of this measure here (C against A); PESQ is more stable. MPD (2 Hz Doppler, 4 ms) defeats the reference
receiver as much as ours (loss 1.33). These are objective scores only; a listening test on the radio is still to be done.

## 12. RADE V2 in the firmware (fw 20261225v43)

FreeDV gets a fourth submode, **RADE V2** (`fdv.h FDV_RADE2` = 3), beside 700D / 700E / 1600 (which stay: the owner's decision to
remove them applies once RADE works on the air):

- **Operating:** MODE -> FreeDV tile -> the FDV screen; the header label / SUB cycles 700D -> 700E -> 1600 -> RADE V2. The FDV screen
  shows SYNC / no sync, the SNR (rade_rx_v2's estimate, 3 kHz), the frequency offset, the symbols (frames) in sync; the text line
  says "(RADE V2: no text channel)" (V2 has none). Squelch and TEST do not apply (speech only in sync; no test frames).
  Console: `fdv on RADEV2`, `fdv status`, `fdv off`. TX: the FDV screen's TX key or PTT through the normal gates (TX enable, power,
  band checks, the RT-core's TX_ARM / lease / time-out - unchanged; RADE only supplies the modem samples).
- **Module RADE** (main/modules/rade, 360 KB in the module arena): rade_c 9d7a950's V2 receiver / transmitter (unchanged; their
  weight tables through pointers), the mini-FARGAN, the LPCNet analysis + pitch DNN, Opus's layers; it exports module FDV's engine
  table, so the glue (main/firmware/fdv/fdv.c) drives it the same way: speech at 16 kS/s both ways (apath), modem audio at 8 kS/s
  (USB), the data calls only queue, one bounded work call a main-loop pass (at most 2 symbols + 4 vocoder frames, 12 ms guard).
- **Weights:** the frame-sync net (31 KB), the pitch DNN (75 KB) and the mini-FARGAN (185 KB) are in the module image; the decoder's
  (1 883 392 B) and the encoder's (1 155 648 B) int8 weights do not fit the module arena and are **data entries** RADEDEC / RADEENC of
  the module directory (tools/mkmod.py payload `NAME=file`, container "O705DAT1"; module API minor 1: `api->blob(name, &bytes)` = the
  entry's data in the XIP window). The engine copies them into the decoder arena a 32 KB slice a pass and checks their SHA-256 against
  the values compiled into it (tools/mkmod.py sha-h; the manifest pins the module, the module pins its data). RX and TX do not fit
  side by side (2 036 K arena): one weight region holds the decoder (RX; its 1.88 MB load took 612 ms in the emulator) or the encoder +
  the transmitter's state + the TX stack (TX);
  the first TX after RX loads the encoder (the speech meanwhile is analysed and queued, sent late, not lost), the first RX after TX the
  decoder (the audio meanwhile is dropped). Heap use in RX 2 022 856 of 2 038 720 bytes.
- **Stacks:** RX calls run on a 32 KB stack of their own (heap), TX calls on a 64 KB one inside the weight region (the LPCNet analysis
  needs 57 KB, more than the SVC stack); fw-fdv rx_radev2 sees 20 KB of the SVC stack used.
- **Package:** the firmware-main payload grows from 2.74 MB to **6.25 MB** (of 9.31 MB allowed): the two weight files (3.04 MB) are
  stored, int8 does not deflate. This is the open705 installer / recovery.dat path only (ICOM's package size rule was exceeded
  already); the OTA download grows the same.
- **Tests** (emu/fw/test_fw_fdv.py, fixtures from the A9 harness: emu/fw/radegen.sh): `rx_radev2` - module RADE, the decoder weights
  loaded, the V2 signal of 6 s of speech played through the IQ stream: sync (349 of 370 symbols), SNR 16.8 dB mid-signal, 16 kS/s speech
  whose 20 ms envelope matches the harness's decode (r 0.990), longest work call 22.9 ms (average 18.3), SVC stack 20 KB; `tx_radev2` -
  keyed from the FDV screen, 6 s of 16 kS/s speech in the microphone: 48 000 modem samples handed to apath_tx_write, **bit for bit
  the harness's** (the same code on the same weights); `interface` (`fdv on RADEV2`, mode 4 refused), `ui` (the submode cycle reaches
  RADE V2). fw-mod `list` knows RADE.
- **Not done / open:** no EOO frame at un-keying (the RT-core un-keys at once; a V2 receiver then decodes ~1.5 s of noise until its
  hangover ends - also ours, for other stations' overs without EOO); no V2 data symbol / callsign; the receiver takes the 8 kS/s real
  USB audio of the DIGI front end (imaginary part 0, as rade_c's own real path) rather than the complex IQ (phase 1 section 5: a 2:3
  complex resampler would skip the front end); the mini-FARGAN is not FreeDV's reference vocoder - interoperable on the air (the
  vocoder is receive-side only; the modem and the latents are V2's), but the speech is the mini model's. Nothing measured on the
  radio yet.

## 13. Radio checks for the main session (exact commands)

1. Install `out/fw/OPEN705_20261225v43.FWM` (6.25 MB) as usual.
2. Cycles: console `fdv bench rade 200` (about a minute; nothing transmitted, no antenna needed), then `log`. Decisive lines:
   `fdv bench: FARGAN mini (ezDV PR 62, int8), 10 ms frame: ...`, `fdv bench: RADE V2 receiver in sync, 20 ms symbol: ...`,
   `fdv bench: = RADE V2 RX in sync, mini-FARGAN: NN.N %`, `fdv bench: = RADE V2 TX: NN.N %`. Rule: V2 RX in sync at most ~70 %.
   The radio / emulator ratio of the mini-FARGAN line = the real cycles an instruction (emulator: 741 128 cycles at 2).
3. RX on the air: 14.236 MHz USB (or wherever freedv-gui RADE V2 stations are), FDV screen, SUB until "RADE V2" (or console
   `fdv on RADEV2`); `log` shows `rade: RADE V2 decoder weights loaded, 1883392 bytes in N ms`; `fdv status` while a station
   transmits: `sync 1`, `snr`, `speech` growing, `rx us max` (one main-loop pass, must stay < 80 000). Listen.
4. TX into the Siglent (the 2026-12-09 permission: radio -> 50 W 30 dB pad -> Siglent RF IN, minimum power first): RADE V2, key
   from the FDV screen, speak; `log`: `rade: RADE V2 encoder weights loaded`, `fdv status` `tx frames` growing; on the Siglent the
   V2 signal (14 carriers x 62.5 Hz, about 0.9 kHz wide around 1.5 kHz above the dial, inside the 300-2700 Hz TX band-pass). A second receiver
   (freedv-gui RADE V2) can decode it.

## 14. Reply for issue #6 (phase 2; for the owner, not posted)

> Thank you, tmiw - the quarter-width FARGAN from ezDV PR #62 is exactly what this radio needed. Results on open705 (IC-705,
> Cortex-A9 at 384 MHz with NEON; docs/FREEDV_RADE.md):
>
> - We kept Opus's own int8 NEON kernels, so we re-quantised your float model with Opus 1.6.1's export rules (the same tool reproduces
>   rade_c's own int8 tables bit for bit). The mini-FARGAN is 38.9 MMAC/s against 305 for Opus's model; in our emulator it takes
>   19 % of the CPU (Opus's FARGAN 114 %). The complete RADE V2 receiver in sync (rade_c 9d7a950 with int8 weights) plus the
>   mini-FARGAN comes to about 57 % by our 2-cycles-per-instruction estimate, the transmitter to 35 % - so RADE V2 now fits. RADE V1
>   still doesn't (its acquisition search).
> - Quality, offline: all.wav through rade_c's V2 transmitter and AWGN / two-path Watterson channels, our decoder (int8 + mini-FARGAN,
>   the target code on an emulated A9) against rade_c's float decoder with Opus's FARGAN. The int8 decoder costs nothing measurable
>   (loss.py within 0.002). The mini-FARGAN costs about 0.4 PESQ-WB on clean features (2.05 vs 2.47) and much less once the channel
>   dominates (clean 1.80 vs 1.92, 0 dB AWGN 1.48 vs 1.54, MPP +3 dB 1.47 vs 1.48). Slightly worse but passable, as you said.
> - It is wired in as a fourth FreeDV submode next to 700D/700E/1600 (those stay until RADE has proven itself on the air). The
>   decoder's and encoder's weights don't fit our module RAM side by side, so they live in flash and are swapped into RAM at
>   PTT (a fraction of a second; the first TX speech is queued, not lost).
> - Not yet measured on the radio itself; that comes next, then on-air tests against freedv-gui.
>
> Two questions: (1) Would you be OK with us shipping your quarter-width FARGAN weights (GPL-3.0 as in ezDV) in open705, with
> credit? (2) Is the training recipe (dataset, hyper-parameters, the adversarial stage) something you could publish, so that the
> model can be re-trained or tuned later? We don't send an EOO frame at un-keying yet; is a receiver expected to rely on it, or is
> the hangover the normal end of an over?
