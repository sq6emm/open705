# ifdsp/cc: g21k (GCC 2.3.3 for the ADSP-21k) as a C compiler for the ADSP-21478

Experiment of 2026-12-07. Offline only; nothing here has run on a radio.

**Result: yes, with limits.** The 1992 compiler builds (2 small patches), and C compiled by it
runs correctly in our emulator core (`sharc_run`) once its assembly output is re-assembled with
our own `sasm.py`. Usable for control code next to hand-written signal kernels; not for the
kernels themselves.

## What is here

| File | What |
|---|---|
| `Dockerfile` | image `open705-g21k:1` (i386 Debian 12 slim + gcc 12, make, bison, gperf; 260 MB), label `owner=claude` |
| `docker.sh` | `./docker.sh <task> <cmd>`: throw-away container, no network, mounts the repository root and the g21k clone read-only |
| `build_cc.sh` | copies the pristine tree from the clone, applies `patches/`, builds static `cc1` + `cpp` into `out/ifdsp/cc/bin` |
| `patches/0001-c-parse-modern-bison.patch` | typed mid-rule values (`$<ttype>$`), `YYLEX` macro: bison 3.8 |
| `patches/0002-cccp-no-sys_errlist.patch` | `sys_errlist` -> `strerror` (glibc >= 2.32); cpp only |
| `g21k2sasm.py` | g21k assembly -> `sasm.py` source (the forms sasm lacks as raw `.op` words) |
| `opcheck.py` | disassembles every raw word with `sdis.py` next to the g21k text (independent decode) |
| `rt/crt0.asm` | start-up: modes, L / M registers, stack, call of `_main`, `_exit` |
| `rt/libcc.c` | `__divsi3 __modsi3 __udivsi3 __umodsi3` in C (compiled by g21k itself) |
| `tests/fir.c sm.c extra.c main.c` | the test programs; `main.c` also builds on the host as the reference |
| `run.sh`, `compare.py` | compile, convert, assemble, run in `sharc_run`, compare with the host |

    docker build -t open705-g21k:1 --label owner=claude .       # once (network: base image + apt)
    ./docker.sh build sh build_cc.sh                              # cc1, cpp
    IMG=rza1h-dev:latest ./docker.sh run sh run.sh                # tests; "RESULT PASS"
    IMG=rza1h-dev:latest ./docker.sh t python3 -I -B opcheck.py /work/out/ifdsp/cc/t/cprog.inc

Output: `out/ifdsp/cc/` (`bin/`, `build/` = patched tree and objects,
`t/` = `.s`, `cprog.inc`, `prog.lst`, `prog.dis`, `run.txt`, `ref.txt`; own copy of `sharc_run`).
Nothing under `ifdsp/` outside `cc/` is written; the tools and core sources are only read.

## 1. Build

`cc1` (compiler proper) and `cpp` built; the driver `g21k` was not (it wants ADI architecture
files and an assembler we do not use; `run.sh` calls `cpp | cc1` directly).
Host flags: `gcc -std=gnu89 -w -fcommon -fno-strict-aliasing -O0 -static`. Source patches: 2 (above).

**The host must be 32 bit.** The first build ran by accident in an amd64 userland (`FROM
--platform=linux/386 debian:...` silently used the amd64 image already on the host). That `cc1`
built without errors and passed every integer test, but compiled the constant `1.0f` as `0.0`
(`CONST_DOUBLE` holds a host `double` in two rtx fields; with 8-byte fields the two halves no
longer line up, so the cached constant "1.0" is all zero). `build_cc.sh` now refuses a 64-bit
userland and the Dockerfile uses `i386/debian`.

## 2. Generated code (g21k `-O2`)

FIR inner loop (`tests/fir.c`, 8 taps, index wrapped by hand):

    lcntr = 8,  do _L$8-1 until lce;      ! hardware DO loop
        m0=r12;
        f4=dm(m0,i4);                     ! dline[k]: pre-modify, no update
        r12=r12-1,f2=dm(i0,m5);           ! k--, taps[i] in the same instruction
        r12=pass r12;
        if ge jump (pc, _L$4) (DB);       ! delayed branch, both slots used
        f8=f2*f4;
        f9=f9+f8;
        r12=r1;                           ! k = 7
    _L$4: modify(i0,m6);  r1=7;  nop;     ! nop: no branch near the loop end

State machine (`tests/sm.c`): `switch` becomes a range check plus a jump table in data memory:

    r8=4;  r8=r8-r12;  if ac comp(r0,r0);  if ne jump (pc, _L$24)(DB);   ! unsigned state > 4
    r5=r4;  nop;
    r2=dm(_sm_state);  i4=r2;  i12=dm(_L$25,i4);  jump (m13,i12); nop;nop;
    .var _L$25[5]= _L$11, _L$13, _L$16, _L$19, _L$21;

Quality:
- Registers: arguments stay in R4 / R8 / R12, values that live across calls go to callee-saved
  registers (R5, R9, R13, I0), saved only when used. Globals are re-read from memory after calls
  (correct, conservative). Compute and move are merged into one instruction
  (`r12=r4+r8,i4=r4`), conditional moves instead of branches (`if gt r0=r2`), bit fields with
  `fext`, small structure copies inline.
- Loops: counted loops become `lcntr = N, do ... until lce`; an integer dot product becomes
  `mrf=mrf+r4*r2 (ssi)` in a DO loop with post-modify loads (3 instructions per element).
- No circular addressing ever (L registers are assumed 0, B registers unused), no SIMD, no
  40-bit float. The FIR costs 9 to 11 instructions per tap; a hand kernel with circular DAGs
  costs 1. Leaf functions still pay 4 instructions of return sequence, a call 5.
- PM / DM: everything (variables, constants, strings, jump tables) goes to one data segment and
  is addressed through DAG1 with `dm()`; DAG2 is used only for indirect jumps (I12, M13 / M14).
  The `pm` type qualifier exists (`int pm x;` -> segment `seg_pmda`, `pm(i12,m13)`) but the
  converter rejects it.
- Float: `a / b` is inlined (RECIPS + 3 Newton steps), `(int)f` is inlined (mask the fraction
  bits, then FIX), unsigned <-> float inline. No library call for any of these.

## 3. Path into our emulator: source translation, not ADI's assembler

`g21k2sasm.py` rewrites the compiler's assembly into `sasm.py` source. Reasons:
1. A 2106x object file is not 21478 code. ADI's own assembler in the clone encodes the
   system registers with the 2106x codes (`binutils/include/regid.h`: MODE1 0x7B, ASTAT 0x7C,
   IMASK 0x7D, IRPTL 0x79, PX 0xDB) where the 214xx (sasm.py, sharc_core.c) has MODE1 0x72,
   ASTATX 0x76, IMASK 0x7B, IRPTL 0x7A, PX 0x6B, and the universal-register moves (type 5,
   which every call uses: `r2=i6`) are laid out differently. So asm21k + ld21k + a COFF
   converter would need an encoding fix-up on top; the text is portable, the binary is not.
2. The result is plain sasm text: `.include` it next to hand-written kernels, labels are shared
   (`_name` for C `name`), no linker, no object format.
3. No ADI-origin tool in the build (licence, section 6).

The converter lays out data itself (`--dm ADDR`, `.equ` + `.data` + `.word` / `.zero`), renames
`$` labels, gives non-global symbols a module suffix, and stops on any statement it does not
know. 33 distinct shapes are emitted as raw words in the tests (type 9 indirect jump, type 5
with a compute or a condition, type 4, type 7, multiplier / MR forms, dual add-subtract);
`opcheck.py` shows `sdis.py` decoding each one back to the same text.

### Calling convention (from `config/21k/21k.h`, `21k.c`; defaults `-mxrtrts -mxregparm -mxdmstack`)

| Item | Value |
|---|---|
| Stack pointer / frame pointer | I7 (grows down, points at the next free word) / I6; argument pointer = frame pointer |
| Fixed constants | M5 = 0, M6 = +1, M7 = -1 (DAG1); M13 = 0, M14 = +1, M15 = -1 (DAG2) |
| Call | `r2=i6; i6=i7; jump f (DB); dm(i7,m7)=r2; dm(i7,m7)=pc;` (old frame and the PC of the second slot pushed) |
| Return | `i12=dm(-1,i6); jump (m14,i12) (DB); i7=i6; i6=dm(0,i6);` (saved PC + 1) |
| Arguments | first three words in R4, R8, R12; further ones on the stack at `dm(1,i6)` upwards (pushed by the caller before the call sequence) |
| Return value | R0 (float in F0 = R0; 64-bit in R0:R1; structure address in R1) |
| Caller-saved (scratch) | R0 R1 R2 R4 R8 R12, I4 M4 B4 L4, I12 M12 B12 L12, I13, ASTAT |
| Callee-saved | R3 R5 R6 R7 R9 R10 R11 R13 R14 R15, I0-I3 I5, M0-M3, I8-I11, M8-M11, MRF / MRB (saved when used) |
| Never touched | I14 I15 (reserved for a PM stack, unused here), system registers, alternate registers |
| Modes assumed | L0-L15 = 0, RND32 = 1, TRUNC = 0, ALUSAT = 0, PEYEN = 0, BR0 = BR8 = 0 (crt0 also clears CBUFEN) |
| Types | char = short = int = long = pointer = float = double = 1 word of 32 bits; long long 2 words; `sizeof(int) == 1` |
| `main` | ends with `jump _exit` (R0 = value), it does not return |
| Helpers called | `___divsi3 ___modsi3 ___udivsi3 ___umodsi3` (in `rt/libcc.c`); 64-bit multiply / divide and 64-bit double would need more (not provided) |
| Useful switch | `-mreserved=i0,m0,r9`: registers the compiler must not use (tried: works) |

## 4. Results in `sharc_run` (2026-12-07, `out/ifdsp/cc/t/run.txt`)

One program: crt0 + `fir.c sm.c extra.c main.c libcc.c`, 1251 instruction words, 527 data
words, 36774 instructions executed, `UNIMPL=0`.

| Test | Result |
|---|---|
| (a) FIR, 64 samples (impulse, then noise) | 64 of 64 outputs bit-identical to the host (float32); first 8 = the taps |
| (b) state machine, 127 input words, 12 frames | 16 of 16 result words identical: hash 0x1E0DD344, 9 good frames, 3 errors; signed / unsigned divide and modulo, float -> int |
| (c) other constructs (`extra.c`) | 32 result words (40 compared) identical: structure copy, MAC loop, bit fields, shifts by a variable, function pointers, float divide and compares, unsigned <-> float, recursion, 6 arguments, AGC-style clamp logic |
| stack | `main` returned 0x1234, I7 back at 0xC2FFF |
| other switches | `-O0`, `-O1`, `-O2 -mno-doloops`, `-O2 -fno-delayed-branch`: same results, all PASS |

## 5. 2106x code on a 21478: what was checked, what was not

- Instructions: every instruction g21k emitted in these tests exists on the 214xx and is
  accepted by the emulator and by `sdis.py`. The compiler itself touches no system register
  (only PC in the call sequence, LCNTR through DO, MR0F..MR2B); encodings are ours.
- Memory: code in block 0 from 0x8C100 (48-bit words, after the vector table), C data and
  stack in block 2 normal words (0xC1000.., stack top 0xC2FFF; `--dm` and `CC_STACK_TOP` are
  parameters; `ic705_dsp.inc` uses 0xB2000.. in block 1, the hwtests 0xC0000..). Data and code
  must not share physical words; nothing checks that yet.
- PM data (`pm` qualifier): rejected by the converter (48-bit words; not needed so far).
- Interrupts: this compiler has no interrupt pragma. A C handler needs an assembly stub at the
  21478 vector (`.vector N`): save the scratch set above plus ASTAT / MODE1 state, run the call
  sequence, restore, RTI. ADI's 2106x start files and vector numbers do not apply. C code is
  not re-entrant-safe against a kernel ISR that uses DAG registers with L != 0 unless the ISR
  restores L = 0 and the fixed M registers; `-mreserved=` can keep registers away from C.
- Not verified on hardware (the emulator may be more forgiving): reading PC in a delay slot
  (`dm(i7,m7)=pc`), the 5-stage pipeline's rules for short DO loops and for branches near a
  loop end (the compiler pads to the 2106x rules), RND32 (the core always rounds to 32 bit).

## 6. Limits and remaining work

Limits: control code only; no circular buffers / SIMD / 40-bit float; `char` is 32 bit;
`long long` multiply / divide and `-m` 64-bit double unsupported (no helpers); no C library at
all (no `memcpy`: large structure copies or `string.h` calls will not link); names that match
ADI's library list (`config/21k/21klibs.gperf`: `fir`, `abs`, `div`, `sin` ...) get special
treatment; sasm is case-insensitive (`Foo` and `foo` collide: reported); compiler correctness is
"believed", not verified, by its own README: keep C modules covered by host-compared tests as
here; no debugger support (`.def` lines are dropped).

To make it a routine optional step of `ifdsp/build.sh` (done 2026-12-07, see section 8; kept for the record):
1. `build.sh`: if `out/ifdsp/cc/bin/cc1` exists, run `cpp | cc1 | g21k2sasm.py` for `src/*.c`
   into `out/ifdsp/rx/c_code.inc`, included by `dsp_rx.asm`; skip otherwise.
2. `cc_init` from `rt/crt0.asm` into the program start; a `CALL_C` stub and an ISR wrapper;
   fix the data / stack region in the program's memory plan (and a stack-depth check).
3. A register contract between the ISR kernels and C (`-mreserved=`, or save / restore).
4. `check.sh` step: `run.sh` (host-compared) for every C module.
5. Review the three hardware unknowns of section 5 against the PGR before any radio test.

## 7. Licence

`cc1` / `cpp` are GPL v2 (GCC 2.3.3 + ADI's port, `gcc/COPYING`); we keep only patches and a
build script here, no copy of the tree. Compiler output is not covered by the GPL, and no
libgcc is linked: the four helpers in `rt/libcc.c`, `crt0.asm` and the converter are our own
(the converter imports `sasm.py`, GPL-2.0-or-later like the rest of the tools). The ADI-origin
binutils (asm / link / ldr, unclear licence) are **not used** and not built; one header
(`binutils/include/regid.h`) was read to confirm the 2106x register codes.

## 8. C control code in the DSP program (src/c/, 2026-12-07; simulation only)

Status: `recalc` (words 11 / 20 / 21 / 22 -> DEMOD, ST1, ST2, COEFP) exists twice in the program:
`recalc_asm` in `src/dsp_rx.asm` (the reference, the radio candidate) and `_cc_recalc` from
`src/c/recalc.c`. The build constant `C_RECALC` selects at run time (sasm has no conditional assembly):
0 = assembly (variant `dsp_rx`, `dsp_trx`, `dsp_conv`), 1 = C (variant `dsp_rx_c`), 2 = assembly but the C
runtime initialised (variant `dsp_rx_c0`, the audio reference of `tools/ccheck.py`: same start-up timing).
Nothing here has run on a radio.

### 8.1 Build

`build.sh` calls `cc/ccbuild.sh <ifdsp> <out>` before the variants: `cpp -undef -nostdinc -P -I src/c |
cc1 -O2 -mreserved=r13,m1` for every `src/c/*.c` and `cc/rt/libcc.c`, then `g21k2sasm.py --dm 0xC1008` ->
`$OUT/rx/c/c_body.inc`; `$OUT/rx/c_code.inc` = glue (`src/c/cc_glue.asm`) + that file, included by every
top file after `src/dsp_rx.asm` (code continues behind the program). Compiler: `$CC_BIN` (default
`/work/out/ifdsp/cc/bin`, then `$OUT/cc/bin`). Without `cc1` / `cpp`: `c_code.inc` is `src/c/cc_stub.asm`
(`cc_init: RTS`, `recalc_c: JUMP recalc_asm`), no `c_present` marker, the variants `dsp_rx_c` / `dsp_rx_c0` are
not built (message), `check.sh` step 10 prints SKIP. A compiler or converter error stops the build.
`src/c/addr.h` holds the addresses of the shared memory words as `#define`s; they are not generated:
`tools/ccheck.py --addr` (run by `build.sh`, group `static`) assembles the variant and compares every
`#define` with the assembler's symbol of the same name, a difference stops the build.
The C code is compiled with `-mreserved=r13,m1` (the kernel's R13 = 0 and M1 = 1 are never written by C).
`g21k2sasm.py` learned `Rn = FEXT Rx BY b:l (SE)` (shifter opcode 0x12, raw word; the core and `sdis.py` decode it).
Code size: `_cc_recalc` 179 words, glue 21 + `cc_init` 31, `libcc` about 100 (not used by recalc), the loader
stream of every variant grows from 14116 to 16260 bytes.

### 8.2 Memory plan (block 2 normal words, all other blocks untouched)

| Range | Content |
|---|---|
| 0xC1000..0xC1007 | `CC_SV`: glue save area (R0, R2, MODE1, I6, I7) |
| 0xC1008..`cc_dm_end`-1 | C data (`--dm`; zero-filled `.data`, so C statics start at 0); today empty (recalc has no static) |
| `cc_dm_end`..0xC2FFF | stack, grows down from `CC_STACK_TOP` = 0xC2FFF; filled with 0xA5A5A5A5 by `cc_init` (software loop of 8184 iterations, once at start, interrupts off) |

The rest of the program lives in 0xB2000..0xB7FFF (block 1); `ccheck.py --group static` assembles the
variant and checks that no `.data` word and no symbol of the program (apart from C's own) lies in
0xC1000..0xC2FFF. [G] Block 2 at 0xC0000.. exists on the chip and is unused by our program; the
address map was not re-read in the data sheet for this experiment (the hardware tests of the project
already use 0xC0000 in block 2).
Stack high-water mark (`ccheck.py --group stack`, fill pattern): `recalc_c` uses 8 words of 8184.

### 8.3 Register and mode contract between the interrupt code and C

Context: command words are handled inside the 48 kHz interrupt: `sp4_isr` -> `isrx` -> `link_poll` -> `frame`
-> `app_cmd` -> `JUMP recalc` -> (`C_RECALC` = 1) `JUMP recalc_c` -> glue -> `_cc_recalc`; the glue's `RTS`
returns to `frame` exactly like `recalc_asm`'s. One context: `ccheck.py` finds one vector (19, SPORT4) and no IMASK / NESTM access in the sources; the runner shows IMASK = 3 at the end of a run (reset state, not decoded against the PGR here: [G]), LIRPTL unmasks only P8I.

What the kernel gives and keeps (checked in the sources by `ccheck.py --group static`):
R13 = 0 and M1 = 1 always; free for hooks: R0..R12, R14, R15, I1, I2, I4, I5, M4; `frame` needs R0 and R2
(ring pointer, limit) preserved across `app_cmd`.

What the glue does (`recalc_c`, instruction counts in 8.5):
1. saves R0, R2, MODE1, I6, I7 in `CC_SV`;
2. `BIT CLR MODE1` of CBUFEN, PEYEN, TRUNC, SSE, ALUSAT, BR0, BR8 (g21k's assumptions; all 0 in the
   kernel today, so this is a no-op and a safeguard); **RND32 is not touched** (see 8.6);
3. I7 = I6 = 0xC2FFF (empty C stack), pushes the old frame pointer and the return address - 1 (g21k's call
   sequence, but with the address as a constant instead of `DM(I7,M7) = PC`; g21k returns to saved + 1), `JUMP _cc_recalc (DB)`;
4. after return: MODE1, I6, I7, R0, R2 restored from `CC_SV`, `RTS`.
`cc_init` (called once from `start` after `conv_init`, interrupts off; returns at once if `C_RECALC` = 0, so
`dsp_rx` is untouched): L0..L15 = 0, M5 = 0, M6 = 1, M7 = -1, M13 = 0, M14 = 1, M15 = -1 (g21k's fixed
constants; MODE1 is not set here: the glue does it per call), stack fill.

What C may clobber (g21k convention, README section 3): R0 R1 R2 R4 R8 R12, I4 M4, I12 M12, I13, L4 / B4 /
L12 / B12 (never written), ASTAT (the kernel never depends on flags across `app_cmd`: it recomputes them with COMP before
each IF; `recalc_asm` clobbers them as well), MRF / MRB only when saved. Callee-saved registers (R3 R5..R7 R9..R11 R14 R15,
I0..I3 I5, M0..M3, I8..I11 ...) are saved and restored by the C code itself when it uses them; R13 and M1 are not used at all
(`-mreserved`). The kernel's I1 / I2 / I4 / I5 are not live across `link_poll` (they are loaded afresh in every use), so nothing
else has to be saved. Not touched by C: system registers (IMASK, IRPTL, LIRPTL, FLAGS ...), the secondary register set, I14 / I15.
Loop stack: C code may use `LCNTR ... DO` loops (it restores nothing: loops complete); PC stack: balanced (g21k returns with `JUMP (M14, I12)`,
the glue enters with a plain delayed `JUMP`, so the hardware PC stack is untouched).

Why this is safe against the kernel today (verified in the sources by `ccheck.py --group static`, [G] for sources added later):
- No kernel source (`dsp_rx.asm`, `board.inc`, `rxfeat.inc`, `tx.inc`, `iqout.inc`, `conv.inc`, `boot_kernel.asm`) names an L or B
  register, nothing sets CBUFEN (MODE1 is written only for IRPTEN, 3 places), no circular buffer exists; the DAG registers the sources use are
  I0 I1 I2 I4 I5 and M1 M4 M6 (the only write of M6 is `boot_kernel.asm` `M6 = 1`, the value C assumes).
  So g21k's "L = 0, M5 = 0, M6 = 1, M7 = -1, M13..M15" hold at every call, set once by `cc_init`.
- I6 / I7 / I12 / I13 are not used by the kernel; the glue saves and restores I6 / I7 anyway.
- One interrupt vector (19, SPORT4), no IMASK / NESTM access ([G] that IMASK = 3 masks nothing else of ours): nothing is expected to preempt C code, so there is no
  re-entrancy and `CC_SV` / the stack need no protection.
- Run-time check (`ccheck.py --group regs`): after C calls M1 = 1, M5 = 0, M6 = 1, M7 = -1, M13 = 0, M14 = 1, M15 = -1, R13 = 0, MODE1 and I6 / I7 equal the values of
  the run without C. (The runner's register dump has no L registers; they are covered by the source scan and by `cc_init`.)

Rules for future kernels / modules: (1) no circular buffer (L != 0) and no write to L / B / M5 / M6 / M7 / M13..M15 / I6 / I7 / I12 / I13 outside
`cc_init`; a module that needs them must save and restore them around its own use, or the glue must save the registers (extend `recalc_c`).
(2) Any new interrupt (or enabled nesting) means C code can be preempted: then the glue needs its own save area per context and the kernel must not
use the stack or `CC_SV`. (3) A C entry point is called through a glue of the same form as `recalc_c`, never directly; the kernel's R13 / M1
invariants stay. (4) New MODE1 bits the kernel sets must be added to the save / clear list. (5) `ccheck.py --group static` must be extended with every new register class.

### 8.4 Equivalence (tools/ccheck.py, check.sh step 10)

`--group equiv`: 1195 cases (every mode and filter of `rxcheck.MODES`, all 256 RX mode codes with a window and BFO, word 20 with every lo / hi
combination of {0, 1, 319, 320, 321, 400, 511} for 7 modes (hi <= lo, hi = 0, lo = 0), word 21 with codes {0, 1, 9, 10, 11, 20, 63} x centre {0, 1, 1000, 8191} for 6 modes,
BFO -4096..4095 and garbage bits, FM with word 20, word order 20 / 21, 16 recalcs in a burst, interleaved words of other opcodes, 300 random sequences): `dsp_rx` and
`dsp_rx_c` give identical DEMOD, ST1, ST2, COEFP, the other words of the neighbouring handlers (VOL MUTET HOLD RXG GMAX BST BLEV BON BAMP LASTFIL), all 256 CMDTAB words and the frame count.
The cases spread over 385 distinct (DEMOD, ST1, ST2, COEFP) states, 232 ST1 values, all 11 filter classes. Mutation tests: replacing `abs(bfo)` by `bfo` makes 8 cases fail,
replacing the FIX by g21k's truncating `(int)` cast makes 15 fail. `--group audio`: 6 stimuli (SSB, CW narrow, command during signal, AM, FM, muted): the complete speaker
audio (`--txdump 5`, 138776 bytes each) of `dsp_rx_c0` and `dsp_rx_c` is identical bit for bit. check.sh also runs all 7 `rxcheck.py` groups on `dsp_rx_c`.
Float: g21k's `(int)f` truncates (masks the fraction bits, then FIX); the kernel's `R6 = FIX F4` rounds to nearest (TRUNC = 0). `recalc.c` therefore uses
`FIXR` (`addr.h`), a one-line `asm("%0 = fix %1;")` that g21k passes through (the converter handles it like any FIX).

### 8.5 Cost (measured, `ccheck.py --group cost`, instructions executed, no stalls counted)

One recalc, all 33 mode / filter cases of `rxcheck.MODES` and 3 odd ones: assembly 17..164 instructions (mean 116; 17 = muted path), C 60..227 (mean 166; muted 60;
of which the glue is 21). The dispatch at `recalc` costs 4 instructions in both versions (`R4 = C_RECALC; R5 = 1; COMP; IF EQ JUMP`).
One command word that triggers a recalc adds 91..211 (assembly) / 134..267 (C) instructions to that frame (whole `link_poll` -> `frame` -> `app_cmd` chain; difference of two runs).
Steady state worst case of `rxcheck.py --group budget`: 384 instructions per frame, so the worst frame when a word arrives is about 384 + 267 = 651
instructions (limit: 5120 cycles; even at 3 cycles per instruction 1953 cycles). The cycle cost of taken branches is not modelled by this count.

### 8.6 RND32 and what the emulator cannot show

PGR Table A-2 (p. A-5) bit 16: RND32 = 1 rounds float results to 32 bit, 0 to 40 bit; Figure A-1 shows reset value 0 for the bits drawn (31..16); the kernel's MODE1
at run time is 0x1000 (IRPTEN only), i.e. RND32 = 0, TRUNC = 0 ([G]: the PGR text on p. 3-37 calls RND32 = 1 "the default mode", which contradicts the figure; the
kernel's value is observed in the emulator, the real reset value was not measured). The emulator rounds every float result to 32 bit whatever RND32 says, so
assembly and C agree there by construction. On a real chip the assembly version multiplies `float(s) * 89478.4853` with a 32-bit significand
and then FIX rounds to nearest; if the glue set RND32 = 1 the product would be rounded to 24 bits first and ST1 / ST2 would differ from the assembly in about 98 % of the nonzero
cases by up to 128 phase units (1.4 mHz; computed offline in exact arithmetic for all integers up to +-45100, not on a chip). Therefore the glue leaves RND32 alone, and `recalc.c`
is written as the same single-operation sequence as `recalc_asm` (FLOAT, multiply, FIX; checked in the generated code: no float spill to memory), so that it computes the same
on hardware. Any future C float code that needs IEEE-single semantics must set RND32 in the glue (and then its results cannot be bit-compared with 40-bit assembly).

## 9. The three hardware unknowns of section 5, read against the PGR (docs: ADSP-214xx programming reference `pgr.txt`, rev 2.4, a local text copy)

1. Reading PC in a delay slot (`DM(I7,M7) = PC` in g21k's call sequence). PGR p. A-10 "Program Counter Register (PC)": the PC register "reads the last stage in the
   F1-F2-D-A-E pipeline and contains the address of the instruction that the processor executes on the next cycle"; the example shows `n: R0 = PC` without
   saying which address the read returns; p. 4-22: during a delayed branch the PC stack already shows the return address pushed; Table A-10 (p. A-32) gives no read latency for PC. NOT decided by the document. Generated code of `recalc.c`:
   independent (it is a leaf function, `grep` finds no `=pc` and no call in `recalc.s`); the glue avoids it (explicit return address, 8.3). Other C modules with
   calls and `libcc` depend on it: needs one test on the chip or the emulator-independent answer from the ADI documentation of the call convention.
2. Loop-end restrictions on the 5-stage pipeline. PGR p. 4-55: "Branch (JUMP or CALL) instructions may not be used as any of the last three instructions of a loop" (also for loops of 1..3 instructions);
   p. 4-46: the termination test is done at the instruction e - 4; p. 4-56: no write to CURLCNTR from memory at e - 4, no `IF NOT LCE` after a CURLCNTR write, `IDLE` not in short loops;
   p. 4-60: tables for loops of 1..3 instructions (single-instruction loops are legal, with overhead cycles). Generated code of `recalc.c`: independent, it contains no `LCNTR` / `DO`
   (its search loop is a conditional jump loop); `cc_init` uses a software loop. For loops g21k does emit (README section 2) the compiler pads
   with `nop` so that no branch is among the last instructions; the rule was not machine-checked against the generated code of other modules (no `ccheck` for it yet).
3. RND32. PGR p. A-5 (MODE1 bit 16, "round to 32 bit if 1, to 40 bit if 0"), p. 3-37 / 3-38 (40-bit extended format; fixed to float conversion always rounds at the 40-bit
   boundary even when RND32 is set). Generated code of `recalc.c`: DEPENDS on it for ST1 / ST2 (the product before FIX), see 8.6: handled by leaving RND32 as the kernel has it;
   `FLOAT` of an integer below 2^24 and `FIX` are not affected by the mode.
Also relevant: MODE1 effect latency 1 cycle (PGR p. A-31): the glue's `BIT CLR MODE1` is followed by integer instructions only before the first C operation.

## 10. What has to be true before C code goes into a radio

The radio candidate stays `dsp_rx` with `C_RECALC = 0` (it contains the C code in its image and runs 4 instructions of `cc_init`). For C_RECALC = 1 on a radio: (a) the
three questions of section 9 answered on the chip, in particular a hardware run of `dsp_rx_c` against `dsp_rx` that compares ST1 / ST2 / COEFP / DEMOD for the mode list with a
debug read-out (the emulator cannot show RND32 effects); (b) the compiler's output is still "believed correct" (section 6): the 1195-case equivalence plus the host-compared self-test (`check.sh`) are the only evidence;
(c) the benefit: today none (C is slower, 166 against 116 instructions per recalc); the value of the step is the process (build, contract, tests) for later control code (modes, command parsing,
decoders' framing); (d) the owner's decision, with the first real upload watched (project rule: QEMU test before any radio upload).
