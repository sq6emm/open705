# digi - integration into firmware-main (`main/diag/`)

Written 2026-12-07, refreshed 2026-12-08 (deframer, Q65 budget / deadline, sizes, line numbers checked against today's
`main/diag/`) for the owner of `main/diag/`; `main/diag/` and `dsp/` were read, not changed. Marks: **[V file:line]** read in
that source (paths relative to the repository root, line numbers of today's tree); **[M]** measured here, with the
method; **[A]** assumption / proposal, not verified. Nothing was run on a radio. CPU times are instruction counts under
Unicorn / 192 MIPS (estimates). Memory: `MEMORY_PLAN.md`. API: `include/digi.h`, `digi_cw.h`, `digi_lftime.h`, `digi_mem.h`.

**The four things that decide whether it works at all:** (1) build the library with VFP/NEON, softfp (section 1);
(2) enable the FPU in `main/diag/start.S` before the first call (section 2); (3) give the decoders cached data memory -
firmware-main runs with the MMU and the D-cache off today (`MEMORY_PLAN.md` 4); (4) let opcode 7E through the two
receive guards, and write the SSIF5 DMA driver for the IQ stream; the word deframer now exists in the library
(`digi_deframe.h`, section 5).

## 1. Compiler flags

| Item | Statement | Mark |
|---|---|---|
| diag today | `-mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -Os -g -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections` | [V `main/diag/Makefile:17`] |
| library | the same plus `-O2 -mfpu=neon-vfpv3 -mfloat-abi=softfp -fbuiltin -fno-math-errno -ffp-contract=off -std=gnu11` | [V `main/digi/tools/arm_build.sh:4-6,42`] |
| CPU | Cortex-A9 of the RZ/A1H: VFPv3-D32 + NEON, **no VFPv4, no fused multiply-add**. `-mfpu=neon-vfpv4` must not be used: GCC would emit `vfma` / `vfms` (also from NEON intrinsics and contraction), which are undefined instructions on the A9 -> undef exception = `fault_c` | [A: core feature set from ARM's A9 documentation, not read from the chip; `main/diag/start.S:149` for the fault path] |
| `-mfloat-abi` | softfp passes floats in core registers = the same calling convention as diag's `soft` objects: they link and call each other. `hard` objects would not link with diag (different `Tag_ABI_VFP_args`) | [M: `digi_check.elf` of softfp objects linked with a `-mfloat-abi=soft` link line: 0 undefined symbols, `out/digi/integ_arm.sh`] |
| libgcc | toolchain image `svc705-tools:1`, gcc 12.2.1. Multilib chosen by the LINK line: `-mfloat-abi=soft` -> `thumb/v7-a/nofp/libgcc.a` (diag today, `build/diag/diag.map`); `-mfpu=neon-vfpv3 -mfloat-abi=softfp` -> `thumb/v7-a+simd/softfp/libgcc.a`; hard -> `.../hard`. Both are Thumb-2 (interworking calls from ARM code are fine). Both export the same `__aeabi_*` entry points; the softfp one executes VFP instructions inside them, the nofp one never does | [M `arm-none-eabi-gcc -print-multi-lib`, `-print-libgcc-file-name`, `nm`, `objdump` in the image] |
| which to link | **keep diag's link line** (`main/diag/Makefile:33`, nofp libgcc): diag's own objects stay soft-float and unchanged; the library then gets `__aeabi_ldivmod`, `_udivsi3`, `_fixsfdi`, `_fixdfdi`, `_fixunsdfdi`, `_fixunssfdi`, `_popcountsi2` ... from the nofp libgcc - float -> 64-bit integer conversions are emulated there (correct, slower; not in a hot loop [A]). Linking the softfp libgcc instead is equally valid once the FPU is on | [M: member list of the two links] |
| diag's objects | may stay `-mfloat-abi=soft`. Only files that hold `float` / `double` arguments of library calls in their own code need nothing special either (same ABI) | [V ABI] |
| must not be used | `-ffast-math` / `-funsafe-math-optimizations` (NaN / infinity tests and the evaluation order of the host-tested code are relied on [A: no build with it was tried]), `-mfpu=neon-vfpv4`, `-mfpu=vfpv3-d16` with the NEON kernels, `-mthumb` for `digi_pdec.c` (the context switch is ARM-state assembly; in Thumb the library falls back to run-to-completion decodes, `digi_pdec.c:18`), `-fshort-enums`, `-mfloat-abi=hard` | [V `digi_pdec.c:18`; A for the rest] |
| the library assumes | `-fno-math-errno` (inline `vsqrt`), `-ffp-contract=off`, 8-byte aligned arenas, little endian, `-fbuiltin` (memcpy inlining; `-fno-builtin` works too) | [V `Makefile:5`, `arm_build.sh`] |
| NEON vs portable | `src/core/digi_simd.h` (agent perf): NEON kernels when `__ARM_NEON` is defined, plain C with `-DDIGI_NO_NEON` (`DS_NEON` 1 / 0); `digi_fe.c:79` has its own NEON dot product under the same switch. Results agree to rounding, not bit for bit | [V `digi_simd.h:3,17-26`, `digi_fe.c:77-80`] |
| soft-float build | `tools/arm.sh fw` builds the library with exactly diag's flags; it links but is unusable (front end 15 x the instructions, an FT8 period did not finish) | [V `DESIGN.md` target notes] |

## 2. CPU start: FPU, interrupts, context switch

What must be on before the first library call (`test/arm/arm_main.c:_start` [V], the image the instruction counts ran on):

    mrc p15, 0, r0, c1, c0, 2 ; orr r0, r0, #0x00f00000 ; mcr p15, 0, r0, c1, c0, 2 ; isb    @ CPACR: cp10 / cp11 full access
    mov r0, #0x40000000 ; vmsr fpexc, r0                                                       @ FPEXC.EN
    vmrs r0, fpscr ; orr r0, r0, #0x03000000 ; vmsr fpscr, r0                                  @ recommended: FZ + DN ("RunFast")

- **Where:** `main/diag/start.S`, in `reset_h` after the I-cache block (after line 71, before the PMU set-up) or directly
  before `bl fw_main` (line 82). r0 is free there (`mov r0, r8` at line 81 reloads it). The assembler needs
  `.fpu vfpv3` (or `-mfpu=vfpv3` for `start.S`) for `vmsr`; `mcr p10, 7, r0, cr8, cr0, 0` is the encoding without it. [V start.S:31-83]
- **NSACR:** only matters when the code runs in the non-secure state; the RZ/A1H starts secure and nothing in `main/bootloader/start/`,
  `main/bootloader/core/`, `main/diag/` leaves it (no SCR / NSACR write found by grep) -> not applicable. [V grep; A that the mask ROM does not]
- **FPSCR:** reset value 0 = IEEE, subnormals and NaN payloads honoured. Recommendation FZ (bit 24) + DN (bit 25):
  (a) NEON arithmetic on ARMv7 always behaves as flush-to-zero / default NaN whatever FPSCR says, so with FZ + DN the
  scalar VFP code (`-DDIGI_NO_NEON`, and everything GCC does not vectorise) gives the same results for tiny values as the
  NEON kernels; (b) subnormal operands take a slow path in VFP hardware; decaying filter states and noise-free test input
  produce them. [A: stated, not measured.] [M: the decodes of six captures (FT8 x 2, JT4, PI4, WSPR, FT4) and the 32-bit
  front end give identical results and identical instruction counts with and without FZ + DN under Unicorn (image
  `out/digi/arm_vfp_integ_rf`, `-DDIGI_ARM_RUNFAST`); whether Unicorn models FZ was not checked.] The library never
  writes FPSCR and does not depend on a rounding mode other than round-to-nearest.
- **Interrupts:** firmware-main is polled; it has no interrupt handlers. `reset_h` masks A, I, F (`start.S:32`) and the
  IRQ / FIQ vectors lead to `exc_common` -> `fault_c` like every exception (`start.S:154-155,157-185`); the USB
  console is "polled, no interrupts" (`main/diag/lib/usb0.c:3`), its GIC line is only enabled while uploaded code runs
  (`usb0.c:473-475`). So **no exception entry has to save VFP state today**. [V]
- **If interrupts are added later:** a handler compiled with diag's flags (`-mfloat-abi=soft`) cannot contain VFP / NEON
  instructions: with the soft ABI GCC has no FPU registers to allocate and the vectoriser has no NEON (it is not
  enabled by any `-O` level without `-mfpu` + softfp / hard). The exclusion holds as long as no object reachable from
  a handler is built softfp / hard and no handler calls into `libdigi.a` or the softfp libgcc. Then IRQ entry needs
  no d0-d15 / d16-d31 / FPSCR save at all (neither eager nor lazy). If a handler ever must use floats: eager save of
  d0-d7, d16-d31 and FPSCR (the caller-saved set; d8-d15 are callee-saved) around the C call, or lazy by clearing FPEXC.EN
  on entry and saving in the undef handler - not needed for this library. [A]
- **Fault recovery:** `fault_c` longjmps to the main loop (`main.c:208-216`); `svc_setjmp / svc_longjmp` save r4-r11,
  sp, lr only (`start.S:216-228`), not d8-d15 - harmless for soft-float diag code. After a fault inside a library call
  the library's state is undefined (a decode task may be half-way on its private stack, the "current decode" pointer
  `g_cur` of `digi_pdec.c:36` is stale): the digi module needs a fault hook like `m_lftime_fault()` (`main.c:213`)
  that forgets every instance and initialises again on the next `digi <mode> on`. [V]
- **The library's own context switch** (`digi_pdec.c:109-133`): `digi_ctx_switch` is an ordinary function call, so only
  callee-saved state must survive it: it pushes r4-r11, lr and, when built with an FPU (`__ARM_FP`), d8-d15, swaps sp,
  pops the same. d0-d7 and d16-d31 are caller-saved under AAPCS (also with NEON: q4-q7 = d8-d15 is the whole
  callee-saved set), FPSCR is shared and never changed. Correct. The frame is 8-byte aligned (`CTX_ALIGN 8`), the
  private stack is `DIGI_STACK_BYTES` (32 KiB) inside the arena with a fill pattern for the peak figure
  (`stats.stack_peak`). The soft-float build has no d8-d15 push (`CTX_VPUSH` empty). [V digi_pdec.c:109-133; line numbers of `main/digi/` move, other agents edit it]

## 3. Link order, sections, symbols, size

- Link line: firmware objects, then `libdigi.a`, then `-lgcc` last: `$(OBJS) libdigi.a -lgcc` in `main/diag/Makefile:33`
  (an archive is searched once, left to right). `-Wl,--gc-sections` is already there and the library is built
  `-ffunction-sections -fdata-sections`: unused modes cost nothing. [V]
- Undefined symbols of the library: **none** beyond libgcc. `tools/arm_build.sh:23-24` links a freestanding image that
  references every public entry point with `-nostdlib ... -lgcc` and fails on any `nm -u` output. `memcpy`, `memset`,
  `memmove` (owner's `digi_util.c`) and `stpcpy` (`digi_libc.c`) are weak fall-backs: diag's own versions win. [V; M:
  0 undefined in `out/digi/arm_vfp_integ` built from today's tree including the 32-bit front end and `digi_mem`]
- `main/diag/link.ld` needs no new input section for code: `.text*`, `.rodata*`, `.data*`, `.bss*` patterns catch
  everything (`link.ld:22-29`). `.ARM.exidx` is kept by `link.ld:27`. [V] The arena: `MEMORY_PLAN.md` 3.
- Size, all modes, `-O2` softfp + NEON [M `out/digi/arm_vfp/size.txt`, final tree of 2026-12-08 incl. the deframer]:
  library objects text + rodata 278 790, data 428, bss 9 584 bytes (deframer 4 092); the check image after
  `--gc-sections` 276 272 bytes of text + rodata, 0 undefined symbols. (The earlier image figures, 252 256 on 2026-12-07,
  were too small: `-O2` had folded the `api[]` reference array of `test/arm/arm_main.c` away, so only the functions the
  measurement jobs call were linked - 51 public functions instead of all; fixed with volatile reads, now 94.)
  Soft-float variant (`tools/arm.sh fw`): 269 673 bytes of library text, links. Largest objects: ft8dec 38.2 K,
  ft4dec 24.2 K, q65dec 23.7 K, digi_cw 23.6 K, wsprdec 22.1 K (+ 9.5 K bss), digi_dcf77 16.7 K, pi4dec 11.9 K,
  jt4dec 11.4 K, digi_fe 8.3 K. The soft-float variant (`out/digi/arm_fw_integ`) links too: 251 064. IMAGE has 0x200000 - 0x88C3C = 1.47 MiB free (`build/diag/diag.sym`). [M]
- Licence: the owner accepted GPL-3 for WSPR / JT4 / PI4 / Q65 (2026-12-08): the library and the firmware image that
  links it are GPL-3.0-or-later (`PROVENANCE.md` "Licence"). Mode sets (`DIGI_MODES` of `tools/arm_build.sh:7,12`): the GPL-3 parts (WSPR,
  JT4, PI4 decoder, JT / WSPR / Q65 encoders, msg77 / ft8enc, `digi_util`, the three glue files) are 75.5 K of object text; Q65 decoder + glue
  24.8 K before the 77-bit unpacker `q65msg.c` was added (2026-12-08); the rest (core, FT8, FT4, CW, DCF77, e-CzasPL, ft8_lib, `txsynth`)
  171.8 K. Sums of object sizes [M, same size.txt]; a link of each set was not made here.

## 4. Main-loop call pattern and time budgets

**Rule: every library call comes from the main-loop context; nothing is thread-safe** (`digi.h:9`; one "current
decode" pointer, `digi_pdec.c:36`). In diag terms: never from an exception handler; `step()` only from the module's
poll function at the top level of the main loop (`main.c:217-234`, next to `m_lftime_poll()` line 232); `feed()` may
come from the stream pump, which like `audio_poll()` would hang on `bg_poll()` (`plat.c:127`) - but `bg_poll()` is
called from every bounded wait, also from inside console output, so: **result and waterfall callbacks must only store
(`digi_queue_put`) and never print or wait**, otherwise the pump re-enters the library during `step()`. A flag
"inside step" that makes the pump only buffer is a cheap guard. [V for diag's structure; A for the proposal]

    m_digi_pump()   (from bg_poll, after audio_poll)        per finished DMA set of the IQ stream (50 ms = 4800 words):
        for (off = 0; off < nw; ) {                          digi_deframe.h: any block size, result independent of it
            off += digi_dfr_feed(&fx->dfr, w + off, nw - off, iq, IQ_MAX, &o);      IQ_MAX >= nw / 2 + 12
            if (o.events & (DIGI_DFR_EV_FORMAT)) digi_fe_init32(&fx->fe, o.fs == 12000 ? DIGI_IN_IQ32_12K : DIGI_IN_IQ32_48K, &fx->fcfg);
            if (o.events & (DIGI_DFR_EV_RESTART | DIGI_DFR_EV_FORMAT)) fx->time_dirty = 1;      set_time again (section 6)
            else if (o.lost) digi_pdec_drop(dec, digi_dfr_lost_audio(&fx->dfr, &o));    keeps the period alignment
                                                     (the first lock gives no FORMAT event: init the front end for the mode you selected)
            n = digi_fe_run32(&fx->fe, iq, o.nframes, pcm);          600 pairs -> 400 samples; 0.83 ms per 50 ms [M]
            digi_xxx_feed(dec, pcm, n); digi_wf_feed(&fx->wf, pcm, n); digi_cw_feed(...)      cheap: copies
        }                                                    TX-flagged pairs arrive as zeros (default), SETTLING ones are skipped
    m_digi_poll()   (main loop, once per pass)
        if (time known and due) digi_pdec_set_time(dec, utc_ms_of_day_of_the_next_sample)   section 6
        digi_pdec_step(dec, BUDGET_US); digi_cw_step(cw, 1); digi_wf_step(&fx->wf)
        while (digi_queue_get(&fx->queue, &r)) print one line (section 7)

- **Block sizes:** any; the audio driver's unit is one DMA register set = 2400 frames = 50 ms (`m_audio.h:24` [V]) =
  600 complex samples of stream mode 2 = 400 audio samples. Output buffer: `digi_fe_max_out(fe, n)`.
- **Clock:** `digi_set_clock(now_us)` wants free-running microseconds that wrap at 2^32. diag has `ccnt_read()`
  (`start.S:93-110`: 384 MHz units accumulated from OSTM1, 32 MHz; wraps every 11.2 s) and `ms_now()`
  (`plat.c:30-39`). `ccnt_read() / 384` wraps at a non-power of two, so a `us_now()` built like `ms_now()`
  (accumulate differences of `ccnt_read()`, divide by 384) is needed: 6 lines in `plat.c`. Without a clock the budget
  counts poll points instead. [V]
- **Budget and latency:** `step(budget)` returns at the first poll point after the budget = budget + longest gap between
  poll points. Longest gaps [M `out/digi/icount.txt`, `integ_icount.txt` runs of 2026-12-07; **to be refreshed**, the
  decoders changed during the day; the second figure is the tree of 23:45, image `out/digi/arm_vfp_integ`]: FT8 3.3 ->
  9.0 ms, JT4 3.0 -> 2.2 ms, PI4 6.4 -> 6.3 ms, WSPR 58.9 (with a decode) -> 8.2 ms, FT4 51 -> 21 ms, Q65 and CW not
  measured here. The audio pump must see every
  50 ms set (`m_audio.c:146`: the same set twice = one missed, `aud_xruns`; 300 ms without progress closes the stream,
  `m_audio.c:162`), and the IQ stream will have the same rule. **Recommended: BUDGET_US = 5000, one `step()` per
  main-loop pass**; worst added latency per pass = 5 ms + the gap above (FT4: 26 ms). That
  leaves less than half of the 50 ms set period for the rest of the pass with FT4; a gap of 50 ms (the morning's FT4 and
  WSPR figures) would lose sets. Gaps above about 10 ms should come down in the decoders (mode owners) - an open point.
- **CPU share** [M, same files, 192 MIPS, per period of input; to be refreshed]: FT8 2.1 - 5.1 s per 15 s (14 - 34 %),
  FT4 1.8 - 6.4 s per 7.5 s (24 - 85 %), WSPR 1.2 - 6.3 s per 120 s (1 - 5 %), JT4 0.6 - 1.4 s per 60 s (1 - 2.3 %),
  PI4 1.4 - 2.1 s per 60 s (2.3 - 3.6 %), CW 1.9 s per 60 s (3.1 %), DCF77 0.33 s / e-CzasPL 0.40 s per 40 s (1 %),
  waterfall 72 ms per 10 s (0.7 %), front end 1.7 % (section 5). With a 5 ms budget per pass the decoder gets at most
  5 ms of every pass: the main loop's own pass time decides how long a decode takes in wall time.
- **Overrun:** a capture slot is decoded when its window closes. Two slots (FT8, FT4, JT4, PI4, Q65 15 / 30 s at `_REC`):
  a decode may take one whole period. If every slot is still being decoded when the next period starts, that period
  is not captured: `stats.skipped++` (`digi_pdec.c:301-303`); a decode cut short because its slot is needed counts in
  `stats.aborted`; captures with more than 100 ms missing in `stats.damaged_periods` (`digi.h:208,245`). Print all
  three in `digi stats`. [V] **Q65 60 s** has one slot and 4.8 s between captures: its decode has a work budget (2400
  poll points: an empty period now costs 3.5 - 3.6 s instead of 4.8 - 7.3 s at 192 MIPS [M `out/digi/q65_icount.txt`];
  decodes unchanged, 50 % points unchanged [M `out/digi/q65_budget.txt`]) and a deadline in the engine
  (`struct digi_pmode.abort_lead_ms` = 300 ms): a decode still running 0.3 s before the next period is stopped and keeps
  what it found (`stats.aborted`), so the next capture is not skipped **as long as `step()` runs at least once in those
  0.3 s** (a main-loop pass shorter than 300 ms). [M `test_q65 budget`: 60 s, one slot, about half the CPU: both
  periods captured, the second decoded.]
- **Waterfall:** `digi_wf_init(&wf, hop, ref_db, fn, user)`; `fn(user, row, 256, index)` is called from `digi_wf_step()`
  with one row of 256 bytes (0 .. 4 kHz, 0.5 dB per step) - at most one row per call, 3.1 KB of stack. With the
  automatic front-end gain the absolute level of the rows moves by 6 dB at a gain change: subtract
  `digi_fe_gain_db()` (or set `ref_db` relative to it) for an absolute scale. [V digi.h; A for the remark]
- **Results:** `cfg.on_result = digi_queue_put`, `cfg.user = &queue`; 32 entries, the oldest is dropped when full
  (`dropped`). Drain every pass. [V digi.h:52-60]
- **Transmit:** `digi_tx_ft8(&m, "CQ SP6ABC JO81")` etc. fill a `digi_txmsg_t` (symbols, timing);
  `digi_tx_wait_ms(&m, utc_ms_of_day, late_ok_ms)` gives the wait until the next allowed start;
  `digi_mod_init(&mod, &m, fs, f0, level)` then `digi_mod_audio / digi_mod_iq / digi_mod_freq(&mod, buf, n)` in blocks
  until they return 0 - cheap, call from the transmit pump. In diag the only door to the transmitter is the transmit
  module: 8 kS/s samples in the transmit-modulation slot of DCR_PLAY (`m_txmod.c:153`), today from a WAV in the play
  store (`m_txmod.c:36,447`; 65 s at most, `m_audio.h:31`). FT8 (12.64 s), FT4, PI4, JT4 (47 s), Q65-15 / 30 fit that
  store when rendered in advance with `digi_mod_audio(fs = 8000)`; WSPR (110.6 s) and Q65-60 need a streaming source in
  `mtxm_pump` (`plat.c:128`). The IF-DSP also offers IQ transmit (`7E 02`, CONTRACT 7), simulation only. [V / A]

## 5. IQ stream from the IF-DSP

Source: `dsp/CONTRACT.md` section 6 ("OUR extension", format version 1, checked in the DSP's runner only).

| Item | Statement | Mark |
|---|---|---|
| discovery | send `7E 00 00 00`; reply `FE 4F vv cc`, cc bit 2 = IQ stream present (dsp_rx: `FE4F0105`); ICOM's program gives no reply | [V CONTRACT 6.2, 7] |
| select | `7E 01 mm xx`: mm 0 off, 1 raw 48 kS/s, 2 decimated 12 kS/s, 3 channel-filtered `u` 48 kS/s; xx 0 = `DCX_FMT` (SSIF5, P7_10), 1 `DCX_LAN`, 2 `DCX_REC`. Query `7E 01 FF xx` -> `FE 49 vm sc` | [V 6.2] |
| **guards** | **both receive guards refuse opcode 7E today**: `mif_allowed` (`main/diag/m_ifdsp.c:212-217`) and `dl_allowed` (`main/probes/audio_common/dsplink.c:73-76`) have no 0x7E in their lists. Add it with a rule: `7E 00`, `7E 01` (mm 0..3 or FF, xx 0..2) and `7E 03` only - **never `7E 02`** (transmit data source) | [V] |
| CPU receiver | the SSIF5 driver does not exist in `main/diag/`: slave mode with 32-bit data (`SSICR` 0x0C330031 [G in the contract]), DMA ping-pong like `m_audio.c`. The word deframer (CONTRACT 6.6 `rx12` / `Rx48`, both formats) is in the library: `include/digi_deframe.h`, `src/core/digi_deframe.c` (4.2 KB code, state 168 B), `test/test_deframe.c` | [V 6.7 item 1; M test_deframe] |
| identity | `digi_dfr_parse_cap(w, &c)`: `FE 4F vv cc`; the stream is usable when `c.iq` (cc bit 2) and `c.known_version` (vv = 1). The owner's note gives `FE4F0105` (rx + IQ); CONTRACT section 7 now lists `FE4F0165` for dsp_rx (bits 5 / 6 added) - both are accepted, only bit 2 and the version decide. `digi_dfr_parse_query` reads `FE 49 vm sc` | [V CONTRACT 7; M test_deframe] |
| mode 2 word format | group of 8 words per sample: `A5 seq16 00`, `5A v mode flags 00`, **Q**, **I**, 4 x 0. Lock on the markers at stride 8; `seq` detects loss; flag bit 9 SETTLING (first 20 samples), bit 8 TX: do not decode | [V 6.3.2] |
| modes 1 / 3 format | frame = L word **Q**, R word **I**, 24 bit left-justified, bits 7..0 = tag (frame counter / check / TX / kind) | [V 6.3.1, 6.3.3] |
| scaling | full scale 1.0 = 2^31; no gain word of the receiver acts on the stream; clipped to +-0.99999988 | [V 6.3] |
| sense | z = I + jQ, positive frequency = above the dial; "that the FPGA's Q sign gives the true side-band sense is the receiver's own assumption" -> `DIGI_FE_F_CONJ` exists for the other case | [V 6.3; contract section 3 item 3] |
| band of mode 2 | flat +-0.0104 dB to +-4500 Hz, aliases >= 84.1 dB down (worst at +-7600 Hz), 81-tap FIR | [V 6.3.2, the DSP runner's measurement] |

**Deframer** (`digi_dfr_feed`): takes the 32-bit slots as the DMA buffer holds them (first bit received = bit 31), finds the
format itself (mode 2 groups of 8 words or mode 1 / 3 frames of 2 words), locks at any start word, and returns int32 pairs
**I, Q** (not the wire order Q, I) - exactly what `digi_fe_run32` takes without `DIGI_FE_F_QI`; in modes 1 / 3 the tag
byte is cleared. Loss is reported per call (`o.lost`, from the sequence numbers; `digi_dfr_lost_audio` converts it to
8 kS/s samples for `digi_pdec_drop`), restarts / format changes as events. Defaults where the contract leaves a choice:
strict field validation in mode 2, SETTLING pairs skipped (not counted as lost), TX pairs delivered as zeros (the sample
count keeps the time), loss across a re-lock counted from the sequence numbers, lock lost after 4 bad frames in modes
1 / 3; flags switch each of these (header). Limit of the format: in modes 1 / 3 a word added and one lost close together
at counter 0x7F can deliver one wrong pair that passes the 8-bit tag check. [M: `test_deframe` 120 checks incl. block-size
invariance, 900 fuzzed streams, ASan / UBSan clean; a tone through deframer + front end -0.0004 dB (mode 2), FT8 at -16 dB
4 / 4 decoded including streams with a slipped word and 5 lost groups.]

**Scaling chain (32-bit input).** Stream word = sample x 2^31 (full scale 1.0, CONTRACT 6.3; a 24-bit receiver: bits
31..8, set `DIGI_DFR_F_RJ24` if it right-justifies) -> deframer: unchanged int32 -> front end: `out_LSB = in / 2^31 x
32768 x gain x 2^exp` -> s16 audio at 8 kS/s for every decoder. With `DIGI_AGC_AUTO` exp keeps the audio RMS at 1024 ..
2048 LSB; the decoders measure SNR relative to the noise, so the absolute level only matters for display
(`dBFS(s16) - digi_fe_gain_db()`).

**Front end for it** (`digi_fe_init32` / `digi_fe_run32`, `digi.h`; `test/test_fe32.c`, 174 checks):

- Input: `DIGI_IN_IQ32_12K` (mode 2: the deframed pairs) or `DIGI_IN_IQ32_48K` (modes 1 / 3: the frames as they come;
  the low byte is masked here). Pairs are I, Q; `DIGI_FE_F_QI` takes them in wire order Q, I (both formats put Q first);
  `DIGI_FE_F_CONJ` negates Q. Slot order is fixed by the contract (the header fixes the phase in mode 2), the Q sign is open.
- Level: `out_LSB = in / 2^31 x 32768 x gain x 2^exp` - exp 0 maps full scale to s16 full scale, exp 16 hands on the low
  16 bits. `DIGI_AGC_AUTO`: exp is set so that the audio RMS is 1024 .. 2048 LSB (-30 .. -24 dBFS) and changes only when
  a 0.5 s block leaves 256 .. 4096 LSB, or within 8 ms when a peak passes -3 dBFS (attack, not ramped); other changes
  are ramped over 4 ms; start-up: exp 0, first decisions after 16 and 80 ms. `DIGI_AGC_HOLD` / `DIGI_AGC_FIXED`
  (`digi_fe_agc`) freeze / set it. Reported: `digi_fe_gain_db()`, `digi_fe_level_dbfs()`, `fe.agc.steps`, `fe.clipped`.
  **SNR figures are unaffected; absolute levels are `dBFS(s16) - digi_fe_gain_db()`.** [M: noise from -20 to -150 dBFS
  (12 kS/s; -130 at 48 kS/s, 24-bit words) lands at 1226 .. 1916 LSB RMS, reported level within 0.6 dB; a +50 dB step
  clips 30 samples; FT8 at -19 dB decodes 24 / 24 / 24 of 24 at -20 / -80 / -130 dBFS, the s16 IQ path 24 of 24
  (23 / 24 / 23 and 23 in a run earlier the same day, one marginal trial); reported SNR differs by at most 0.10 dB
  (0.32 dB earlier) between levels; at most one gain change per period, none clipped; `out/digi/integ_fe32_ft8.log`.] Dynamic
  range inside one gain setting: the s16 output carries about 78 dB between a full-scale tone and noise at 2 LSB RMS
  (0.09 dB SNR loss there); the float filter itself limits at roughly 140 dB below the strongest signal in the 12 kHz
  band [A: float32 rounding, not measured].
- Filter (the specification the code was designed to): audio = IQ offset + `center_hz`; flat within +-0.1 dB over
  300 .. 3700 Hz; -0.55 dB at 200 / 3800 Hz; everything that would fold or mirror into 200 .. 3800 Hz at least 78 dB
  down. [M: +-0.008 dB; worst leak -81.1 dB (tone at audio -200 Hz appearing at 200 Hz; 17 tones at 12 kS/s, 29 at
  48 kS/s up to +-23.9 kHz).] 240-tap prototype (120 per branch), one dot product per output sample; 48 kS/s adds a
  32-tap decimator by 4. The present s16 IQ path (`DIGI_IN_IQ_12K`, 352 taps, two dot products, audio 200 .. 2800 Hz
  only) was left as it is: other agents' tests and sweeps use it. It can be replaced by this structure (wider band,
  half the CPU) - the integrator's decision; `test_core` expects the old stop band at IQ offset +1900 Hz, which is pass
  band in the new one.
- Group delay (`digi_fe_delay`, output samples): 39.83 = 4.98 ms (12 kS/s), 42.42 = 5.30 ms (48 kS/s). [M: 39.829 / 42.415 from the phase slope]
- CPU [M `out/digi/integ_icount.txt`, per 10 s of input]: 32-bit 12 kS/s **166 ms (1.7 %)**; 32-bit 48 kS/s 410 ms
  (4.1 %); s16 IQ 12 kS/s (old path) 328 ms today (672 ms in `icount.txt` of the morning, before the NEON dot product);
  real 12 kS/s 89 ms; real 48 kS/s 256 ms; `digi_iq16_run` 60 ms.

**Recommendation per decoder family:**

| Family | Stream | Front end | CPU | Remark |
|---|---|---|---|---|
| FT8, FT4, WSPR, JT4, PI4, Q65, CW, waterfall | mode 2 (12 kS/s) | `DIGI_IN_IQ32_12K`, `center_hz = 0`, automatic gain | 1.7 % CPU, 11.4 % of the DSP's frame budget (CONTRACT 6.4) | 32-bit samples; band +200 .. +3800 Hz of the dial is inside the flat +-4.5 kHz |
| the same, if only 48 kS/s is wanted for something else (wide scope) | mode 1 | `DIGI_IN_IQ32_48K` | 4.1 % | 24-bit samples; no gain for the decoders |
| DCF77, e-CzasPL | mode 2 | `digi_iq16_run` -> `digi_dcf77_feed` / `digi_eczas_feed` (their own decimator) | 0.6 % + 0.8 / 1 % | below |
| mode 3 (`u`, channel-filtered) | - | `DIGI_IN_IQ32_48K` with `center_hz` = the window centre's audio frequency | - | only +-h wide, group delay not constant (CONTRACT 6.3.3): not for the period decoders |

**Centre and dial arithmetic.** `center_hz` = audio frequency at which the IQ centre (0 Hz of the stream = the sub-CPU's
tuning word, CONTRACT section 3 item 3) appears; range -500 .. 4500. A result's RF frequency:
`f_RF = f_IQ_centre - center_hz + result.freq_hz` (with `DIGI_FE_F_CONJ`: `f_IQ_centre + center_hz - freq_hz`).
**Use `center_hz = 0`: the IQ centre is the USB dial** - FT8 dial 14 074 000 Hz, a decode at 1234.5 Hz is at
14 075 234.5 Hz; WSPR dial 14 095 600, signals 1400 .. 1600 Hz (default search 1350 .. 1650); JT4 default 600 .. 1400;
PI4 tone 0 at 682.8 +- 300 Hz; FT4 / FT8 default 200 .. 3000 (`src/modes/digi_*.c` [V]). Reason: the DC offset and the LO
leakage of the IQ pair then fall on 0 Hz audio, outside the pass band; with `center_hz = 1500` (the convention of the
s16 path and of `digi_fe_init`'s default) they are a carrier in the middle of the audio band. [A for DC / leakage on
the real FPGA link; V that 24-bit truncation alone puts a tone there, seen while writing the test.] For transmit the
same arithmetic: `digi_mod_init(.., f0_hz)` = audio (or IQ offset) of tone 0; WSPR: centre - 1.5 x df (`digi.h`).

**LF time decoders** (`digi_lftime.h`, agent rob; not edited): they take s16 IQ pairs at 12 kS/s (or 8 kS/s) with the
carrier at `cfg.offset_hz` from the IQ centre. From stream mode 2: `digi_iq16_init(&c, DIGI_FE_F_QI if wire order, mode,
exp)`, `digi_iq16_run(&c, in, npairs, out)`: `out = in x 2^(exp - 16)`, rounded, saturated (`c.clipped`), same gain
control on the wide-band level (attack 128 values, level blocks 8192 values = 0.34 s). Tune the IQ centre e.g. 100 Hz
below the carrier (77 400 Hz / 224 900 Hz, `offset_hz = 100`, as the instruction-count harness does) so that DC is off
the carrier. A gain change is an amplitude step of 6.02 dB in the stream: harmless for the phase decoders (DCF77 phase
code, e-CzasPL), a false edge for the DCF77 amplitude path - use `DIGI_AGC_AUTO` until `c.agc.steps` stops changing
(a second or two), then `DIGI_AGC_HOLD`-like behaviour by re-initialising with `DIGI_AGC_FIXED` at `c.agc.exp`, and go
back to automatic when `c.clipped` grows. [A: not tried with the decoders; the converter itself is tested.]

## 6. UTC time stamps

- `digi_pdec_set_time(d, utc_ms_of_day)` = **UTC of the next sample that will be fed** (`digi.h` "UTC (ms of day) of the
  next sample fed"). Within 50 ms of the running sample count it is ignored (`DIGI_PDEC_TIME_TOL_MS`), a forward step up
  to 100 ms is filled with zeros (`DIGI_PDEC_GAP_FILL_MS`), anything else re-aligns the periods and gives up the
  capture in progress (`stats.time_jumps`, `damaged_periods`). Call it once when the time becomes known and then as
  often as wanted (e.g. every period). [V `digi.h:244-250`, `digi_pdec.c:381-403`]
- What to pass: `t = UTC at which the newest input sample arrived at the CPU - D`, with D = `digi_fe_delay(fe) / 8000`
  s (4.98 ms) + 40 / 48000 s (0.833 ms, the DSP's FIR, constant; CONTRACT 6.3.2 [V]) + the ADC-to-stream pipeline delay
  of the FPGA / DSP ("a pipeline property, unknown, not observable by the CPU", CONTRACT 6.3.2 [G]) + the receiver's
  analogue delay (the time-signal module calls its own figure `lft_delay_us`, `m_lftime.c:39` [V]). The arrival time
  must come from the **frame count** of the stream, not from the moment the pump noticed a set (that moment is late
  by up to a main-loop pass; `m_audio.h:49-51` gives `ccnt_read()` "of the moment the set was noticed"): keep
  `epoch = min over recent sets of (t_noticed - frames_received / 48000)`. [A]
- Accuracy needed [M `out/digi/tolerance.txt`, 40 trials per point, signals well above threshold]: FT8 decodes from
  -2.0 to +2.5 s clock error; JT4A -1.0 .. +3.0 s; PI4 -1.0 .. +2.0 s; WSPR at least +-2.5 s. FT4 and Q65: not in that
  file (FT4's window is 6.6 of 7.5 s: assume +-0.5 s [A]). `result.dt_s` reports signal start minus nominal start: for
  that to mean something the stamp should be good to 50 ms or better (the tolerance of `set_time` itself). DCF77 /
  e-CzasPL need no time: they deliver it (`digi_lf_fix_t`, UTC second + sample position).
- Sources in diag [V]: software clock `tk_now_us()` (`m_ntp.c:62`: RTC seed + millisecond tick + correction;
  `tk_seeded_from_rtc()`, `m_ntp.h:50-59`), disciplined by SNTP / the chrony-style client / GPS (`m_ntp.h:80-98`,
  `ntp_gps_valid()`); GPS validity `gps_time_invalid(now_ms)` (`m_gps_nmea.c:155`, `m_gps.h:66`); RTC
  `m_gps_rtc_read(&epoch2000)` (`m_gps.c:152`, one-second resolution); long-wave fix `lftime_get(src, &fix)`
  (`m_lftime.c:455`, `m_lftime.h:15-26`: UTC second + `tick_ms`). Proposal: `utc_ms_of_day = (tk_now_us() / 1000) %
  86 400 000` when `m_time_last()` shows a source set the clock since power-up (`m_ntp.h:100`); the RTC alone is good
  to a second at best (enough for WSPR / JT4 / FT8 decoding, not for `dt_s`). `tk_now_us()` rests on `ms_now()`:
  1 ms resolution. [V for the functions; A for the rule]
- **Time unknown:** do not call `set_time`. The period decoders free-run: periods start with the first sample fed,
  `result.t_ms` = 0-based period count x period (`digi.h:47`), and a signal is decoded only when it happens to lie in the
  capture window (FT8: the window is 14.6 of 15 s, so most free-running alignments cut a transmission). `digi time`
  should say which case applies.

## 7. Console commands (proposal in diag's style)

Style read from `main/diag/main.c:77-139` (one word per module, dispatched to `<module>_cmd(arg)`), `m_lftime.c:635-700`
(tokens split at blanks, `streq`, replies as `dprintf("<module>: ...")`, refusals start with `refused:` / say why), the
hooks `m_lftime_before_cmd` (`main.c:156`: any other console line ends background decoding) and `=DONE` after every
line (`main.c:164`). Add `else if (streq(line, "digi")) m_digi_cmd(arg);` to `exec_line`, `m_digi_before_cmd(lbuf)` to
`console_poll`, `m_digi_poll()` to the main loop, `m_digi_fault()` to the fault path, a help line in `cmd_help`.

| Command | Arguments | Reply (one or more lines, prefix `digi: `) |
|---|---|---|
| `digi` / `digi list` | - | one line per mode: `digi: ft8  period 15 s  arena 848 K  decode+tx  [on]` ... (cw, dcf77, eczas: `stream`) |
| `digi <mode> on` | mode = ft8 ft4 wspr jt4 pi4 q65 cw dcf77 eczas; q65: `[15\|30\|60]` | `digi: ft8 on: arena 848 K at 2071a000, IQ stream mode 2 on DCX_FMT, centre 0 Hz (USB dial), time: NTP 12 s ago` or `refused: jt4 is on (digi jt4 off first)` (`digi_mem_acquire` = 0), `refused: IF-DSP has no IQ stream (7E 00 gave no reply)`, `refused: transmit is on` |
| `digi <mode> off` | | `digi: ft8 off: 41 periods, 133 decodes, 0 skipped` |
| `digi off` | | everything off, IQ stream off (`7E 01 00 00`), arena free |
| `digi status` | - | modes on; front end: `level -97.3 dBFS gain +66.2 dB (exp 11, auto) clipped 0 changes 2`; stream: locked / lost samples; period position; time source |
| `digi freq <lo> <hi>` | Hz, audio (0 0 = default of the mode) | `digi: ft8 search 200 .. 3000 Hz` (re-initialises the decoder: `cfg.f_lo / f_hi`) |
| `digi sub <A..G>` | JT4 A..G, Q65 A..E | `digi: jt4 submode F` or `refused: ft8 has no submodes` |
| `digi time` | - | `digi: UTC 12:34:56.7 from NTP (chrony), 12 s ago; period decoders aligned` or `digi: time unknown: periods free-run` |
| `digi wf on\|off` | | waterfall rows to the LCD page / as `=WF <index> <512 hex digits>` lines for a host tool |
| `digi gain auto\|hold\|<exp>` | exp -2 .. 24 | `digi: front-end gain fixed 2^11 (+66.2 dB)` |
| `digi mem` | - | `digi: region 20700000-208fffff 2048 K: fixed 24 K, stream slot 80 K [dcf77], arena 1944 K [ft8, needs 848 K], refused 0` |
| `digi stats` | - | per active decoder: `periods decoded skipped aborted damaged time_jumps last_us max_slice_us stack_peak`, queue `dropped` |
| `digi tx <mode> <message>` | text as `digi_tx_*` accepts | **does not transmit**: prints `digi: ft8 "CQ SP6ABC JO81": 79 symbols, 12.64 s, next start in 7.3 s` and renders the 8 kS/s audio into the play store for the transmit module; `refused: message cannot be encoded` (`DIGI_ERR_MSG`) |

Decode line, one per result, printed with `rprintf` (console + report, as the tests do), fields separated by one blank,
text last so that it may contain blanks:

    =DIGI <mode> <hhmmss|p<count>> <snr dB, %+d> <dt s, %+.2f> <freq Hz, %.1f> <quality> <aux> <text>
    =DIGI ft8 123445 -17 +0.31 1234.5 78 0 CQ SP6ABC JO81
    =DIGI wspr p3 -24 +0.4 1502.3 0 30 SP6ABC JO81 30          (time unknown: period count; aux = dBm)

**Transmit guard.** The receive modules cannot transmit by construction: `mif_allowed` refuses every word with a
transmit bit (`m_ifdsp.c:13-14,210-222`), the audio module never writes the transmit-modulation slot
(`m_audio.h:13-17`), and transmit tests need `tx-arm I-AM-ON-A-DUMMY-LOAD-OR-EMULATOR` (`main.c:24,91,103-106`). A digi
module is a receive module: it must not send key words, `7E 02`, or write DCR_PLAY's modulation slot. `digi tx` therefore
only prepares (table above); the transmission itself is `tx ...` of the transmit module with its arm phrase, time-out and
protections (`m_tx.c`, `m_txmod.h:1-5`), started by the operator at the time `digi tx` printed. Any console line but
`digi ...` ends decoding, like `lftime` (and frees the arena for `audio rec`, `ic553`, the RAM test: `MEMORY_PLAN.md` 3).

## 7a. The own stream decoders of the product firmware (20261218: `main/firmware/dg/dgx*.c`, GPL-3)

RTTY, NAVTEX / SITOR-B, ACARS, PSK31 / 63 / 125, SSTV and WEFAX are not in this library: they are own code in
`main/firmware/dg/` (`dgx.h`), written after the published standards (ITA2, CCIR 476 / ITU-R M.476 + M.625 + M.540, ARINC 618,
the G3PLX varicode, the SSTV mode timings, the WMO radiofax practice), nothing ported. They share two patterns that a new decoder
(another agent's Olivia, DSC, ...) should reuse.

**The continuous decoder pattern.** A decoder is a plain C struct in the arena slot (`union dgx_any` in `dgx.h`; `dg.c` puts it
at the start of `digi_mem_acquire(DIGI_FT8)`'s slot, ~2 MB) with three functions:

    int  dgx_<m>_init(dgx_<m>_t *d, int sub, [dgx_img_t *img,] digi_result_fn fn, void *user);   /* 0 or DIGI_ERR_ARG */
    void dgx_<m>_feed(dgx_<m>_t *d, const int16_t *pcm, uint32_t n);      /* audio: 8 kS/s USB of the front end, or */
    void dgx_<m>_feed(dgx_<m>_t *d, const int32_t *iq, uint32_t npairs);  /* IQ: 12 kS/s pairs (I, Q) of stream mode 2, 0 Hz = the dial */

- All the work happens in feed, sample by sample (no step function, no thread): the cost of a `dg_poll` pass is proportional to
  the signal pumped (at most `DG_SETS_PASS` = 4 sets = 200 ms of IQ a pass). Measured longest passes in the emulator (192 MIPS):
  RTTY 6.3 ms, NAVTEX 7.3, ACARS 6.4, PSK31 6.3, SSTV 9.4, WEFAX 8.4 ms (FT8 / CW: 6.3 / 7.4) - the front end and the waterfall
  included; the RT-core's late-tick limit is 80 ms.
- Results go to the library's queue: `fn = digi_queue_put, user = &queue` (`dgx_emit` / `dgx_text_*` build a `digi_result_t`);
  `dg.c` drains it into the line ring (`dg_lines`, the `=DIGI <mode> ...` log line, the DIGI list) exactly as the period decoders'.
  freq = audio Hz, snr = dB in 2500 Hz, aux = mode specific (RTTY / PSK: baud x 100, ACARS: the label, SSTV: the VIS code).
- Text decoders use `dgx_text_t`: a line at CR / LF, at 38 characters on a word boundary, or after an idle time; lines of mostly
  `*` (errors) are dropped.
- Squelch: the decoders print nothing without a signal (FSK / PSK: the spectrum's search lock + a quality measure; ACARS: the
  BCS; SSTV: a VIS; WEFAX: an APT tone or 20 s of a smooth FM signal).
- Glue in `dg.c`: a `DG_*` mode in `dg.h` (`DG_IS_X`), its name in `mode_names`, a case in `x_init` / `x_feed_audio` /
  `x_feed_iq`, the sub check in `dg_start`; `rtcore/spot.c` reports only the modes its `mode_name()` knows (FT8 FT4 WSPR JT4 PI4
  Q65): a new mode is never spotted unless added there.
- Tests: a generator of known content in `emu/fw/dgxgen.py` (pure Python, seeded, no stored fixtures; checked against a
  reference decoder in a container where one exists: minimodem for RTTY, acarsdec's own recording for ACARS), the IQ streamed
  into the ring by `XStream` (`emu/fw/test_fw_digi.py`); a host runner `emu/fw/dgx_host.c` (gcc:13) for quick sweeps.

**The image view.** A decoder that makes pictures takes a `dgx_img_t *` (`dgx.h`, `dgx_img.c`): `dgx_img_begin(im, w, h,
title)`, `dgx_img_row(im, y, r, g, b, n)` (n pixels scaled to w; RGB565 in the arena after the decoder, up to 1024 x 800),
`dgx_img_end(im)`. `dgx_fmd_t` is the shared FM tone demodulator (IQ -> instantaneous frequency). The rest is generic:
`dg_image()` (dg.h) gives the view the picture; `ui/DGIMG.LAY` (a `deco` widget with `rows=300` = the picture, scaled to fit)
shows it (the SSTV / WEFAX tiles open it, the header label switches between it and the line list); when `done` is set `dg.c`
asks the RT-core to save it (`O705_MSG_IMG_SAVE`, docs/API.md 23): `\OPEN705\IMG\<prefix>nnnn.BMP`, 24-bit, written a few rows
a main-loop pass. A new image decoder adds its mode to `is_img()` (dgview.c) and its prefix in `img_autosave()` (dg.c).

**Signal paths and their limits.** The IQ the decoders get is stream mode 2: 12 kS/s complex, flat +-4.5 kHz (-3 dB at 5.6 kHz),
0 Hz = the sub-CPU's tuning word = the dial [the AM / FM / LSB centre being the dial too: to verify on the radio]. Enough for
ACARS (AM: the envelope; the MSK audio is 1.2 .. 2.4 kHz, the whole double sideband fits) and for SSTV / WEFAX (taken from the
IQ, not the 8 kS/s audio: 12 kS/s FM demodulation, LSB = conj). An FM channel (APRS: 3 kHz deviation + 2.2 kHz tones, Carson
~10.4 kHz) only just fits: the outer Bessel lines above 5.6 kHz are cut; stream mode 3 (48 kS/s, the receiver's channel filter)
would be the clean path for it.

## 8. Open questions

For the diag owner: MMU / D-cache (who owns the page table, which sections cached; `MEMORY_PLAN.md` 4); the arena range
0x20700000-0x208FFFFF or `.bss`; whether `bg_poll` may carry a second DMA pump (IQ) and what main-loop pass time is
guaranteed; SSIF5 driver and the two guards for opcode 7E; a `us_now()`; whether `digi tx` may write the play store.
For the IF-DSP owner: the constant ADC-to-stream delay (needed for `dt_s` and for LF time); the sign of Q on the real
FPGA link; DC offset / LO leakage at the IQ centre; whether mode 2 should be centred on the dial (then `center_hz = 0`,
proposed here) or on dial + 1500 Hz (CONTRACT 6.7 item 6); samples flagged TX: zeros or dropped (dropped samples shift
the period timing unless `set_time` is called again - zeros are easier for the decoders); a 24-bit SSIF receiver loses
the low 8 bits of mode 2 (still fine: -130 dBFS noise is 2.6 LSB of 24 bits).

Deframer choices where the contract is silent (`include/digi_deframe.h`, marked `[open]`; each has a flag): (1) mode 2
validates every defined field (HDR / INFO low bytes, version, mode, reserved flag bits, words 4..7 = 0) where the
contract's `rx12()` only tests the markers (`DIGI_DFR_F_LAX`); (2) TX-flagged samples: zeros (default), passed or dropped
(CONTRACT 6.5 / 6.7 item 6); (3) loss across a re-lock: counted from the sequence numbers as the text says, `rx12()`
forgets them (`DIGI_DFR_F_RELOCK_FRESH`); (4) a stream restart (SETTLING set, sequence < 20) is treated as a restart
(`DIGI_DFR_F_NO_RESTART`); (5) modes 1 / 3 have no rule for losing the lock: 4 bad frames as `tools/iqcheck.py`, and a
frame must also be the successor of the last one (`DIGI_DFR_F_TAG_ONLY` = the contract's rule alone); (6) skipped SETTLING
pairs are not counted as lost, dropped TX pairs are. For the IF-DSP owner: a wider tag (or a mode 2 for 48 kS/s) would
remove the one undetectable slip case of modes 1 / 3.
