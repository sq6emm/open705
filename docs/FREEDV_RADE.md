# FreeDV RADE on the IC-705 - feasibility (phase 1)

Question (GitHub issue #6, 2026-12-24): can open705 run FreeDV's current modes, RADE V1 and RADE V2 (github.com/freedv/rade_c),
instead of or beside the legacy codec2 modes (700D / 700E / 1600, docs/FREEDV.md)?

**Answer so far:** transmit fits the CPU with room to spare; receive does not fit by the project's measuring convention, and the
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
| **RADE V2 RX** | **NO-GO by the convention, open on the radio** | ~154 % at 2 cycles / insn, three quarters of it FARGAN; real time only below ~1.3 cycles / insn with nothing else running (~0.9 with the UI); memory only with work (2.88 MB + ~60 KB stack split over both arenas, ~30 KB over) | the radio's `fdv bench` <= ~70 %; or a lighter vocoder (section 10) |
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

## 10. Draft reply to issue #6 (for the owner; not posted)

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
