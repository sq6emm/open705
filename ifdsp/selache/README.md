# ifdsp/selache: can the open SHARC+ toolchain "Selache" compile C for our ADSP-21478?

Time-boxed assessment with an experiment, 2026-12-07. Offline only; nothing here has run on a radio.

**Result: not as is, and not after a small port. Recommendation: stay with g21k for control
code, hand-written kernels for signal code; watch Selache; use its assembler / disassembler as an
independent cross-check of our own tools today.** Its instruction output is almost entirely
2147x-compatible (737 of 757 instructions identical for our disassembler, the tests run bit-exact in
`sharc_run` after text fix-ups), but its data model (8-bit bytes, byte-addressed pointers, DAG
scaling done by SHARC+ hardware) is spread through the whole compiler.

## Files

| File | What |
|---|---|
| `Dockerfile`, `docker.sh` | image `open705-selache:1` (= `rust:1-slim` + label `owner=claude`, 929 MB); `./docker.sh <task> <cmd>`: throw-away container, no network, cargo home / target under `out/ifdsp/selache` |
| `tests/` | `fir.c sm.c extra.c main.c` (unchanged copies of `ifdsp/cc/tests`; C99 needed no change), `fir2.c` (code-quality probes) |
| `dump.sh`, `discmp.py` | compile for both encodings, dump code sections (`seldump`), decode every word with OUR `sdis.py` and compare with Selache's text |
| `fix2147x.py` | EXPERIMENT: rewrites selcc's assembly text for a word-addressed core ("sparse byte model", below) |
| `sel2sht.py` | EXPERIMENT: minimal linker, ISA `.doj` objects -> `sharc_run` SHT1 file + map |
| `rt/crt0.s` | start-up in Selache syntax (modes, L = 0, M constants of the sparse model, stack, `main`) |
| `build.sh`, `run.sh`, `compare.py` | stage 1 (C -> asm), stage 2 (fixed asm -> objects), link + run + compare with the host |

    docker build -t open705-selache:1 --label owner=claude .          # once (network: base image)
    git clone <upstream> out/ifdsp/selache/src   # once (network)
    ./docker.sh build sh -c 'cd /work/out/ifdsp/selache/src && cargo build --release --offline'
    ./docker.sh dump sh dump.sh
    IMG=rza1h-dev:latest ./docker.sh discmp sh -c 'python3 -I -B discmp.py /work/ifdsp/tools/sharc isa /work/out/ifdsp/selache/t/isa/*.dump'
    ./docker.sh b1 sh build.sh 1
    IMG=rza1h-dev:latest ./docker.sh fix sh -c 'T=/work/out/ifdsp/selache/t/run; for f in crt0 fir sm extra main fdiv runtime; do python3 -I -B fix2147x.py $T/$f.s $T/$f.fix.s; done'
    ./docker.sh b2 sh build.sh 2
    IMG=rza1h-dev:latest ./docker.sh run sh run.sh                    # "RESULT PASS"

Output: `out/ifdsp/selache/` (`src/` upstream clone, `target/` 117 MB,
`cargo-home/`, `cargo-test.log`, `t/isa`, `t/visa`, `t/run`, `t/quality`, own copy of `sharc_run`).
Nothing under `ifdsp/` outside this directory was written.

## 1. The project (verified)

- github.com/js216/selache, commit `29b0c6c80792e34ab230ab35a8d71fce6f9edcd3` (2026-12-03), first
  commit 2026-04-07, 1496 commits, one author (works at an instrument maker; TODO.md shows it
  builds that company's 21569 firmware), no tags / releases, 4 stars, 2 forks. Commits per month:
  Apr 180, May 97, Jun 5, Sep 488, Oct 497, Nov 175, Dec 54.
- Licence: `LICENSE` = GPL v3 (all tools; SPDX headers say `GPL-3.0`), `libsel/LICENSE` = MIT
  (run-time library, start-up, `link.ldf`). Third-party test corpora under `xtest/cases/*/LICENSE`.
- Rust workspace, 12 crates, **no external crates** (builds offline), 181 k lines of Rust:
  selcc 125 234, selsim 12 084, selas 11 482, seld 10 927, selinstr 9 018, seldump 4 088,
  selelf 2 857, selload 2 554, small tools 2 835. libsel: 150 files (C + 3 `.s`). Repository
  140 MB, of which `xtest/` 132 MB (10 257 C test cases: gcc / llvm / csmith / chibicc / tinycc ...).
- Build: rustc 1.100.1, `cargo build --release` 13 s, no errors. `cargo test --release`: 33 suites,
  **2455 passed, 0 failed**. The big corpus (`xtest`, run against selsim or an evaluation board
  over USB) was not run.
- Exists and works here: `selcc` (C99 + GNU inline asm, own preprocessor; `-S`, `-c`), `selas`
  (48-bit ISA and VISA 16/32/48), `seld` (LDF linker), `selload` (2156x boot stream), `selsim`
  (2156x core + UART / SPORT / timers, cycle counts fitted to a board), `seldump`, `selar`.
- Claims checked: "C99 compiler, assembler with VISA, LDF linker, loader, simulator, Rust,
  GPL-3 tools, MIT run-time, one author, no releases, active" - all true. Target: the whole
  2156x / SC5xx family by name, effectively one data model (`-char-size-8` is accepted and ignored,
  `-char-size-32` is rejected by a unit test).
- `-proc` is not validated: `selcc -proc ADSP-21478` produces the same SHARC+ assembly, silently.
  `selas` uses the name for one thing: names starting `215` / `SC5` get VISA, anything else gets
  48-bit ISA. That is what made the experiment cheap.

## 2. Architecture (paths under `out/ifdsp/selache/src`, line counts)

| Part | Where | Note |
|---|---|---|
| Target description | `selcc/src/target.rs` (228) | constants only: I7 stack, I6 frame, args R4 R8 R12, return R0 (R0:R1), scratch R0 R1 R3-R7, callee-saved R8-R15, R2 = frame link. No trait / table for a second target; "SHARC+" is assumed in every pass |
| Data model | `selcc/src/types.rs` (1411) `size_bytes_ctx` | char 1, short 2, int / long / float / pointer 4, long long / double 8 **bytes**; little-endian; 4 chars packed per word. `size_bytes` appears about 220 times in 5 files; a literal 4 (`* 4`, `/ 4`, `<< 2`, `>> 2`, `div_ceil(4)`) about 150 times in a dozen files |
| Memory access lowering | `lower.rs` (23 087), `isel.rs` (5 755), `emit_asm.rs` (15 964), `lib.rs` (26 321, passes + 312 tests) | globals and pointers are byte addresses; index scaling is explicit (`LSHIFT BY 2`) in R registers, but offsets and modifiers of DAG accesses are element counts that the SHARC+ scales in hardware; char / short use `(BW) (BWSE) (SW) (SWSE)` accesses; the stack is addressed in normal-word space (`MODIFY (I7,n)(NW)`, `DM(n,I6)`), addresses of locals are converted with W2B / B2W |
| Call sequence | `emit_asm.rs`, `isel.rs` | `R2=I6` + `CJUMP f (DB); DM(I7,M7)=R2; DM(I7,M7)=ret-1` and `I12=DM(M7,I6); JUMP (M14,I12) (DB); RFRAME; NOP` - ADI's C run-time model, the same family as g21k's (registers differ: g21k passes R4 R8 R12 too but saves R3 R5-R7 R9-R11 R13-R15) |
| Optimiser | `ir_opt.rs` 7 278, `loops.rs` 7 253, `regalloc.rs` 3 228, `gra.rs` 2 411, `simd.rs` 2 267, `swp.rs` 1 946, `inline.rs` 806, `ccp.rs`, `avail.rs` | inlining, constant propagation, hardware DO loops, dual-DAG post-modify walks, modulo scheduling of loop bodies, SIMD (PEYEN) pairing, cost model fitted to the 2156x (11-stage pipeline, branch predictor, L1 / L2 timing) |
| Encoder / decoder | `selinstr/src/encode.rs` 4 639, `disasm.rs` 2 295, `visa.rs` 1 100, `visa_encode.rs` 961 | 48-bit ISA; VISA chosen per instruction (16 / 32 / 48) |
| Assembler | `selas/src/asmparse.rs` 7 670, `assemble.rs` 2 179, `preproc.rs` 1 067 | ADI syntax, C preprocessor, ELF `.doj` with ADI-style relocations (0x0b 24-bit address, 0x0c 32-bit immediate, ...) |
| Linker | `seld` 10 927 (`ldf_parse.rs` 1 790, `layout.rs` 1 132, `relocate.rs` 997, ...) | LDF subset; section kinds PM / SW / BW with 2156x address-space rules; `libsel/link.ldf` (278) is the 21569 map |
| Loader | `selload/src/ldr.rs` 1 338 | 2156x boot stream: 16-byte block headers, signature 0xAD, BFLAG / BCODE, optional CRC32. Nothing in common with the 2147x SPI-slave stream of `mkldr.py` (boot kernel + TAG / COUNT / ADDRESS blocks) |
| Simulator | `selsim/src/machine.rs` 9 514 (+ `sport.rs`, `fir.rs`, `uartdma.rs`) | one SHARC+ core in SISD mode, byte / normal-word address map of the 2156x, cycle model |
| Start-up / run-time | `libsel/src/support/startup.s` 272, `runtime.s` 644, `setjmp.s` 140, C library | start-up writes 2156x MMRs (SYSCTL, SHBTB), circular stack (B7 / L7, CBUFEN); divide / modulo helpers in assembly, `___fdiv` in C |

## 3. Selache's output against our disassembler and emulator

Same three test programs as `ifdsp/cc` (no source change). 757 instructions.

**(a) `sdis.py` against Selache's own listing** (`out/ifdsp/selache/t/discmp_isa.txt`, `discmp_visa.txt`):

| Encoding | identical | unknown to sdis | decoded differently |
|---|---|---|---|
| 48-bit ISA (`-proc ADSP-21478`) | 737 | 15 | 5 |
| VISA (`-proc ADSP-21569`: 229 x 48, 378 x 32, 150 x 16 bit) | 737 | 15 | 5 |

- unknown, 15 x: `I7=MODIFY (I7,n)(NW)` (word `1587 nnnnnnnn`: type 19 with a SHARC+ width bit).
- different, 2 x: `R1=DM (0x0,I4) (BWSE)` (`683e 00b1 0000`): sdis and the core take it as a plain
  word load; the byte-access bits are SHARC+ only.
- different, 3 x: DO loops, text only (Selache prints the relative end, sdis the absolute one).
- Everything else, including CJUMP / RFRAME, type 1 dual-DAG moves with compute, multiplier forms,
  system-register bit operations and all VISA short forms, decodes to the same text. So Selache's
  VISA packing is the 214xx VISA as our tools know it (30 % smaller code than ISA in this sample).

**(b) `sharc_run`.** Unmodified code, linked at 0x8C100 with `rt/crt0.s`: the first instruction of
`main`, `I7=MODIFY (I7,-0xF)(NW)` at 0x8C419, is `unimplemented instruction op=1587fffffff1`; the
run never reaches the end. Beyond that single opcode the code cannot work on a word-addressed core
as it stands: pointers are byte addresses, and it relies on the DAGs multiplying offsets and
modifiers by 4.

**Fix-ups that make it run** (`fix2147x.py`, text level, compiler untouched): treat every SHARC+
byte address as a 21478 word address ("sparse": a 32-bit object at every 4th word, a char at any
word), and do in text what the SHARC+ DAGs do in hardware: (NW) modify -> plain modify x 4 (19 x in
the linked program), immediate offsets x 4 (131 x), 4 type-4 instructions split because the scaled
offset leaves the 6-bit field, M6 / M7 = +-4 in crt0, `PM(I,M14)` -> M12 = 4 (4 x; M14 = 1 is also
the return-jump modifier), an index moved to an M register shifted by 2 (1 x), byte loads -> word
load + `FEXT` (2 x). `sel2sht.py` links (2 relocation types) and lays the data out sparsely.

Result (`out/ifdsp/selache/t/run/run.txt`): **RESULT PASS** - `main` returned 0x1234, I7 back at
the top; FIR 64 of 64 outputs bit-identical to the host; state machine / integer 16 of 16;
other constructs 40 of 40 (g21k: 32 compared); 26 121 instructions executed, `UNIMPL=0`;
1573 code words (323 of them libsel's `runtime.s`, 85 `fdiv.c`), 513 data words spread over 2052.

This is a probe, not a way to work: data and stack cost 4 x memory, char and int views of the same
object do not alias (byte stores, `memcpy` through `char *`, short accesses and addresses of locals
are not handled and stop the script), and a C pointer is not the address our assembly kernels use.

## 4. Code quality against g21k `-O2` (same sources, both tools' assembly)

| Item | g21k | selcc |
|---|---|---|
| FIR of `tests/fir.c` (index wrapped by hand), instructions per tap | 9 to 11, DO loop, branch in the loop | 9, DO loop, no branch (conditional move), index through `DM(M0,I1)` |
| float dot product, constant count (`fir2.c dot`) | 2 (ADI's special pattern), DO loop, DAG1 post-modify | 2, DO loop, DAG1 + DAG2 post-modify in one instruction with the multiply |
| float dot product, pointers, run-time count (`dotp`) | 7, no DO loop, delayed branch | 2, DO loop (plus a short-count path) |
| integer dot product (`idot`, `mac`) | 2 (`MRF=MRF+R*R`) | 2 (unrolled by 2, two accumulators) |
| circular buffer | never | `__builtin_circptr` exists; in my probe (`firc`) it became compare / add / subtract, 14 instructions per tap, no B / L registers. Whether another loop shape reaches the DAGs' circular mode: not determined |
| conditional branches delayed | 38 of 38 | 0 of 25 (tuned for the 2156x branch predictor); `NOP` in the second slot of every return |
| DO loops in the three tests | 2 | 5 |
| code words: fir / sm / extra / main | 40 / 214 / 509 / 337 = 1100 | 56 / 282 / 419 / 364 = 1121 (ISA; about 30 % less memory as VISA) |
| instructions executed, whole test | 36 774 | 26 121 (-29 %; more inlining, fewer calls) |
| language | C89 with K&R habits, no library | C99, `<stdint.h>`, `<string.h>`, `<math.h>`, printf family (MIT) |

Neither reaches a hand kernel (1 instruction per tap with circular DAGs). selcc is clearly the
better optimiser for loops with run-time counts and for call-heavy control code.

## 5. What a 2147x target would need

| Change | Where | Size, risk |
|---|---|---|
| **Data model, option A: 32-bit `char`, word pointers** (the vendor ABI of the 2147x; what our kernels and g21k use). Sizes in words; remove sub-word accesses, byte packing of strings and narrow arrays, W2B / B2W of local addresses, (NW) forms; audit every literal 4 | `types.rs`, `lower.rs`, `emit_asm.rs`, `lib.rs`, `isel.rs`, `loops.rs`, `frame_layout.rs`, `pack.rs`; libsel headers (`limits.h`, `stdint.h`: no 8 / 16-bit types) and its string / stdio code | about 220 `size_bytes` uses + 150 literal-4 sites + 30 byte-scalar paths in 125 k lines; 4 to 8 weeks for someone new to the code; risk high (silently wrong addresses where a 4 stays). Generated code would be as today minus the shifts: no speed or size cost |
| Option B: keep 8-bit bytes, emulate byte pointers on the word machine | same passes + new expansions for every dereference | every non-walk access pays 1-2 instructions (shift to a word address), a char access 3-6; C pointers differ from kernel pointers. More work than A and slower code. The sparse variant of this README needs no compiler change but 4 x data memory: only for experiments |
| Instruction selection | `isel.rs`, `emit_asm.rs` | small: everything emitted here except (NW) and byte accesses exists on the 2147x. Not swept: other SHARC+-only forms the compiler may emit for code outside these tests |
| Pipeline (5 stages instead of 11) | cost tables in `loops.rs`, `swp.rs`, `hotness.rs`; branch emission in `emit_asm.rs` | 1-2 weeks: use delayed branches (a non-delayed taken branch is the expensive case on our chip), re-fit loop costs, check the 214xx loop-end and short-loop restrictions against the PGR; correctness risk low, tuning has no board behind it |
| Registers / modes | `startup.s`, target constants | same core registers and UREG codes for what was used (MODE1 bits, L / M / B, PCSTK); circular stack optional. Small |
| Start-up, run-time | `startup.s` (272), `runtime.s` (644), `setjmp.s` (140), libsel I/O | start-up replaced by ours (`rt/crt0.s` is 30 lines); `runtime.s` assembled and ran as is; UART / stdio are 2156x code: drop |
| Linker | `seld` or our own | a 2147x LDF (PM 48 / DM 32 sections) through `seld`: unknown effort, its section rules are byte-space ones. Bypass: `sel2sht.py` is 119 lines |
| Loader | none | do not port `selload`; feed the linked words to `mkldr.py` |
| Simulator, tests | `selsim` (12 k) is 2156x only; corpus expectations assume 8-bit char | use `sharc_run` as the oracle; re-baseline or filter 10 k cases: 1-2 weeks of harness work |

Total for option A: roughly 2 to 3 months of one person, then a fork to maintain against an
upstream that moves at about 190 commits a month. Upstream: nothing in README, TODO or the tracker
(2 issues, both closed assembler bugs; the pull-request tab shows 3; no discussions) mentions other SHARC
generations; the option parser rejects `-char-size-32` on purpose and the test rig is tied to
2156x boards. No sign that a second data model would be welcome, none that it would be refused.
Nothing was posted.

## 6. Recommendation

1. **Now: stay with g21k for control code** (`ifdsp/cc`): it has the chip's own data model, its
   pointers are our kernels' pointers, and it runs today. Signal kernels stay hand-written.
2. **Do not port Selache now.** The cost is months, the gain for control code is about 30 % fewer
   instructions and C99; the signal kernels would stay in assembly either way.
3. **Use Selache as a cross-check today** (zero porting): `selas -proc ADSP-21478` encodes ADI
   syntax to the same 48-bit words our `sdis.py` decodes, and its VISA encoder matches our VISA
   decoder. That gives an independent second opinion on `sasm.py` / `sdis.py`, and a ready VISA
   encoder if code memory ever gets tight.
4. **Watch**: a `-char-size-32` switch, a second `-proc` family, a release tag, or a statement on
   scope would change the picture. If g21k's limits start to hurt (C89, no library, "believed"
   correctness), re-run this directory against the then-current commit before deciding.

Long term: g21k is frozen 1992 code under GPL v2 that nobody maintains but that needs nothing
either. Selache is the only live open SHARC C compiler: C99, a real optimiser, 2455 unit tests and
a 10 k case corpus, GPL v3 tools with an MIT run-time (compiled output and linked run-time carry no
copyleft; as a separate build tool GPL v3 fits an open-source firmware, and nothing of it would be
linked into our GPL-2.0-or-later Python tools). Its risks are one author, no releases, fast churn
and a design fixed on one chip family.

## 7. Not determined

- Hardware behaviour: nothing ran on a 21478; the emulator may forgive what the 5-stage pipeline
  does not (loop-end rules, PM-bus data accesses of the dual-DAG loops, PC-relative DO forms).
- Whether `__builtin_circptr` ever becomes real circular addressing, and SIMD output (not provoked).
- The `xtest` corpus and `selsim` accuracy (not run); `seld` / `selload` were built and unit-tested
  but not used here.
- Compiler correctness beyond the three programs; a sweep of all instruction forms selcc can emit.
- Upstream's attitude to a 2147x target (not asked).
