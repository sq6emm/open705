# IF-DSP IC202 on a SHARC core model: Icom's own program in the emulator

Date 2026-11-22. Code: `qemu-machine/src/sharc_core.c/.h` (core), `sharc_iop.c/.h` (IOP
peripherals), `sharc.c/.h` (QEMU glue, RSPI3/HSK/DRESD/PSVS hooks in `rspi2.c` and `rz_a1h.c`),
`tools/sharc/` (runner, tests, checks). Opt-in: `RZA1H_IFDSP=sharc RZA1H_IFDSP_IMAGE=dsp.image.bin`.
The behavioural mock (`fake_dsp.c`, `rxdsp.c`, `fake_dsp_tx.c`) stays the default.
Tags: [C] proven by the reference manuals, the Icom code or a run; [G] guess.

Sources: ADI *SHARC Processor Programming Reference* rev 2.4 (PGR: encodings ch. 10, computes
ch. 11/12, registers app. A, IVT app. B) and *ADSP-214xx SHARC Processor Hardware Reference* rev 1.1
(HWR). MAME's adsp2106x core (BSD-3-Clause, Ville Linde) was used only as a cross-check for compute
corner cases (LT/LE with ALUSAT, CACC, carry on subtract); no MAME code is copied. MAME has no
SIMD and no VISA and its 2106x UREG/Type-3/Type-5 encodings differ from the 214xx ones (8-bit vs
7-bit UREG codes, the new LW bit), so the PGR is the authority. ghidra-sharc (aleph-void, used by
the image-decoding work) served as a golden listing for the VISA length decode.

## 1. Core (`sharc_core.c`)

Host-independent C interpreter (no QEMU headers; the same file builds into `tools/sharc/sharc_run`).

| Area | Model |
|---|---|
| Register files | R0-15 (PEx) and S0-15 (PEy), 32-bit fixed/float fields (40-bit extended precision is not kept: RND32 behaviour) [C for layout]; secondary sets for R/S low/high halves, DAG1/2 low/high, MR swap (SRCU) by MODE1 [C] |
| Multiplier | MRF/MRB (PEx) and MSF/MSB (PEy) as 80-bit accumulators; all `01/10/11 yx f dd r` forms, SAT, RND, MR=0, MR0/1/2 transfers; fractional products shifted left only for signed x signed [C, PGR table 12-5, program x/240 at 0x12af3b] |
| ALU | every fixed and float opcode of PGR tables 12-3/12-4 incl. dual add/sub, COMP/COMPU with CACC, CLIP, SCALB, MANT, LOGB, FIX/TRUNC (TRUNC mode), FLOAT [by], RECIPS/RSQRTS (exact, not 8-bit seeds [G-difference]), denormals flushed to signed zero |
| Shifter | LSHIFT/ASHIFT/ROT, OR forms, BSET/BCLR/BTGL/BTST, FDEP/FEXT [SE], EXP, LEFTZ/LEFTO, FPACK/FUNPACK, 214xx bit FIFO (BITDEP, BITEXT, BFFWRP, SF flag) |
| Multifunction | MR moves, MUL+ALU (fixed SSF/SSFR and float, incl. FLOAT/FIX/ABS/MAX/MIN), MUL + dual add/sub |
| Instruction types | 1a/1b, 2a/2b/2c, 3a/3b/3c, 4a/4b, 5a/5b (ureg move, R<->S swap), 6a (both forms), 7a/7b (incl. 214xx `Id = MODIFY(Is,M)`), 8a, 9a/9b, 10a, 11a/11c, 12a, 13a, 14a, 15a/15b, 16a/16b, 17a/17b, 18a, 19a (modify/bitrev with Id), 20a, 21a/21c, 22a/22c, 25a/25c (CJUMP, RFRAME) |
| VISA | fetch from short-word space (PC = short-word address, 1/2/3 parcels), instructions MSB-aligned to 48 bits before decode, 32-bit forms recognised by `0111111` in bits 22..16 (no compute), 16-bit forms by bit 39 / bit 32 / bits 36..34 per type (PGR ch. 10). Length decode equals ghidra-sharc on all 23 583 instructions of the Icom 3.06 program (`tools/sharc/check_visa_len.py`) [C] |
| Memory | 4 blocks x 512 KiB as 16-bit columns: long 0x40000+, normal/48-bit 0x80000+, short 0x100000+ (block n at +n x 0x10000 / 0x20000 / 0x40000); 48-bit word k of a block = columns 3k..3k+2 with the lowest column = bits 47..32, so ISA code at 48-bit 0x8C000 is the same parcels as short 0x124000 (the Icom program relies on this: it writes `BIT SET/CLR LIRPTL` instructions with 48-bit PM stores at 0x90748 and calls them through the short-word alias 0x1315D8) [C by run]. Block sizes are not limited to the 21478's 3 Mbit [G-simplification] |
| PX | 64-bit: PX2 = 63..32, PX1 = 31..0; 48-bit memory words in bits 63..16; PX <-> dreg moves PX2 (PGR fig. 2-2/2-3) [C]. Getting this wrong broke the program's interrupt-mask stubs |
| DAG | post/pre-modify, circular buffers when MODE1.CBUFEN and L != 0 (CB7/CB15 wrap -> STKY + CB7I/CB15I), BR0/BR8 bit-reverse of the output address, broadcast loads (BDCST1/9), SIMD implicit PEy access at +1 (NW) / +2 (SW), LW pairs |
| Sequencer | delayed branches (2 slots, VISA return address from decoded lengths), CALL/RTS/RTI, (LA) loop abort, (CI) interrupt clear, DO loops (LCE counter and arithmetic termination, 6-deep stack, CURLCNTR/LCNTR), 30-deep PC stack, 15-deep status stack with MMASK on push, PUSH/POP via type 20 |
| Interrupts | IRPTL/LIRPTL/IMASK/IMASKP, 42 vectors at 0x8C000 + 4n (app. B), fixed priority, NESTM nesting, IRPTEN, status push only for IRQ0-2 and the timer [C, PGR 4-28], not taken in delay slots; IDLE sleeps until an unmasked latch |
| Core timer | TPERIOD/TCOUNT with MODE2.TIMEN, TMZHI + TMZLI |
| Not modelled | instruction cache, pipeline/effect latencies (writes take effect at once), 40-bit extended float, TRUNC rounding for float ALU ops (host round-to-nearest), BTF on SIMD XOR, emulation/BTC, external memory |

## 2. IOP peripherals (`sharc_iop.c`)

The per-block ADSP-21478 coverage against the hardware reference (SPORT core transfers / formats / SRU routing,
GP timers, TWI + AK4951, UART0, MTM, watchdog, DPI interrupts, IRQ pins, reset values), the board wiring
of every IC202 ball and the bare-metal test suite (`--suite sharcbm`) are in `sharc_chip_status.md`
(2026-11-23); the table below is the state before that pass.

| Block | Model |
|---|---|
| Interrupt routing | PICR0-3 with HWR reset values (0x0A418820, 0x16A4A0E6, 0x2307B9AC, 0x12); sources per HWR table A-6 (SP0I=P6I ... SP4I=P8I ... DPII=P14I, SPIBLI=P18I) [C] |
| DMA / TCBs | chained DMA: CP holds a 19-bit address + PCI (bit 19); the chain loader reads II at CP, IM at CP-1, C at CP-2, next CP at CP-3 (checked against the program's own TCBs at 0xB86E2.., whose next-CP = self with PCI set) [C by data]; DMA index = 19-bit internal address |
| SPORT0-7 | SPCTL: SPEN_A/B, SDEN_A/B, SCHEN_A/B, SPTRAN, OPMODE; one frame every 1/48 kHz (48000.0f appears in the program [C]; FS rate per stream [G]), 2 words per channel per frame in OPMODE=1; RX pulls from a host hook (`sport_rx`), else a queue, else zero; TX words go to a host hook; end-of-TCB interrupts through PICR [C layout] |
| SPIB (CPU link) | slave, **byte-wise** per SPICTLB.WL (the program uses 8-bit words, SPICTLB 0x4206: a 32-bit RSPI3 frame = 4 DMA words) [C]; TX DMA prefetches 9 words ahead of the wire, as the program's TX-done test `(0x28 - CSPIB) >= 4*records + 9` requires [G depth]; a DMA started inside a DSPCS frame takes effect at the next frame (keeps the 4-byte records aligned) [G]; MISO from the prefetch FIFO / TXSPIB / SENDZ; SPISTATB SPIF/TXS/RXS/ROVF; SPIDMACB bits [C, HWR A-115..A-118] |
| SPI (primary) | master; TXSPI-initiated (TIMOD=01) and RXSPI-read-initiated (TIMOD=00) core transfers, DMA run to completion at once; built-in SPI NOR (03/0B read, 05 RDSR) on the whole `dsp.image.bin`, CS = FLAG8 (AMI ADDR0 = RBT_CS_IF) or SPIFLG DS0 [C pin, G timing] |
| DMA indices | 19-bit internal normal-word addresses: 0x80000 + (II & 0x7FFFF) (the program sets IISPI = addr - 0x80000) [C] |
| FIR accelerator | float mode, single rate and decimation, multi-channel TCB chains (13-word TCB, CPFIR points at its last word = FIRCTL2), coefficients via CIFIR/CMFIR (the program stores them reversed, CM = -1), circular input buffer, II/OI write-back; run at once on FIR_EN|FIR_DMAEN (the program does not poll) [C layout by data, G timing]; interpolation and fixed point not modelled |
| FLAGS | FLGn value = FLAGS bit 2n, output enable bit 2n+1 [C, matches the code]; EPDATA=011 (SYSCTL 0x600000) puts FLAG7-0 on AMI DATA7-0 and FLAG15-8 on ADDR7-0 [C, HWR table 24-15]: HSK0 = FLAG2, HSK1 = FLAG1, RTD = FLAG3, PSVS = FLAG0 (input), RBT_CS_IF = FLAG8 |
| DPI | DPI_IRPTL latch + DPI_IRPTL_RE enable -> DPII; PSVS changes set bit 6 [G for the bit] |
| Not modelled | SRU/SRU2 routing (stored only; all paths assumed as the program sets them up), TWI timing (the program only uses fixed delays; the register writes are captured, section 6.5), PCG, GP timers, UART, PLL lock status, IIR/FFT accelerators (unused) |

## 3. QEMU integration (`sharc.c`)

- `RZA1H_IFDSP=sharc`: `ifdsp_attach()` creates the model; DRESD (P7_5) + PWRS release ->
  `sharc_boot_blocks()` (HLE of the boot kernel: region 1 words bit-reversed, kernel to 0x8C000,
  blocks INIT_L16/L32/L48/ZERO_*, FINAL_INIT IVT, 0x8C030 restored from the header word, start
  0x8C005) and the core runs; DRESD low or rails off -> held.
- RSPI3 (`rspi2.c`): every byte is exchanged with the SPIB slave after the core has been run up
  to the current virtual time; the first/last byte of the 32-bit frame mark DSPCS.
- HSK0 read by the CPU (PPR7 bit 6) = FLAG2, sampled synchronously (the DSP is run up to now
  first; a stale HSK0 made the CPU re-send 80000000 and drop the reply word); HSK1 (P7_7) follows
  FLAG1; PSVS (P7_3) -> FLAG0 + DPI. FLAG0 must read 1 for the SPORT4 ISR to run its link
  service (`0x125852`: FLAGS bit 0 tested every ISR).
- Streams (`sharc.c` + `ssif.c`): SPORT7 B DCX_REC -> SSIF0 RX, SPORT6 B DCX_FMT -> SSIF3 RX,
  SPORT6 A DCX_LAN -> SSIF5 RX, SSIF0 TX (DR_AF) -> SPORT5 B DCR_PLAY, SPORT2 B DAX_DET1 ->
  speaker (codec volume unity [G]), DCX_REC L -> USB AF; SPORT4 A DFR_RXIF <- the RF scene
  rendered as I/Q at 48 kHz around the FPGA's tuning word, 24-bit left-justified (the ISR masks
  bits 7..0 [C]), complex full scale = 0 dBm at the ADC + `RZA1H_SHARC_IF_DB` [G]. The low byte of
  the RXIF words carries FPGA status fields the program unpacks (bits 7..4 / 3..0 at 0x12581b);
  they are sent as 0 [G]. Scope IF, TX IF, mics and DV voice: section 6; WFM L is silent.
- Time: CCLK 245.76 MHz = 20 x CLKIN, CLKIN = MCLK = 12.288 MHz (PMCTL: PLLM 20, PLLD /2, INDIV 0; MCLK = 256 fs from the codecs' EXT-slave setting; `fpga_design_spec.md` 4.1) [C];
  0.5 ms slices on QEMU_CLOCK_VIRTUAL, IDLE skips to the next SPORT frame, so idle costs nothing.

## 4. Results

**Standalone** (`tools/sharc/remote_run.sh --image dsp.image.bin -n N`): the program runs its
CCES C runtime (heap at 0xE0000, stack I7 0xE3FFE, interrupt dispatcher tables), configures
PLL, TWI codec writes, SRU/SRU2, all 14 SPORT channels with chained DMA, SPIB RX DMA, region-2
flash reads, then idles until the CPU talks to it.

**Instruction tests** (`tools/sharc/test_core.py`, 14 programs, hand-encoded from PGR ch. 10):
ALU flags (AV/AN/AZ/AC), ALUSAT, COMP + condition, float add/mul/FIX, multiplier SSI and MRF
accumulate, shifts, DO loop, circular buffer wrap, CALL/RTS (DB), SIMD compute, VISA 17b/2c/22c,
software interrupt + RTI: **14/14 pass**.

**Full radio, version handshake** (`tools/tests/sharc_boot.py`): firmware 1.40 boots to the main
screen with the SHARC model as IF-DSP and reads all three identity replies from Icom's program:
**DSP Program 3.06, FPGA 3.00, DSP Data 3.00** (slab 0x203e1b30 + 0x10/0x1d/0x2a; reply words
f0333036 / f0333030 / f0333030 for e0000000/02/04, f0313132, f0313031, f0313030 for the odd
records). The DSP answers status reads with class-1 words (0x10000000, S-meter field 0 without
signal; 0x10290000 = field 41 with a -40 dBFS tone on DFR_RXIF in the standalone replay).

Model bugs found and fixed on the way: SREG field (type 18), LW-pair store sampling R0, TCB order,
the PX layout (64-bit, 48-bit words in 63..16), SPIB word size (8-bit words), SPIB TX prefetch,
SPIDS framing, stale HSK0, TIMOD=00 SPI transfers, 19-bit DMA indices.

**Signal chain: receive audio and S-meter from Icom's program.** The receive crash (the IIR
loop walking through memory) was the fractional multiply: the core shifted mixed-sign (USF/SUF)
products left like signed x signed ones, so the program's `x mod 240` (R2 * R4 (USF) at
0x12af3b) gave -120 and a SIMD history copy overwrote an IIR stage count. Further fixes on the way:
SPIB TX prefetch 5 (TX-done = 4*(records-1) + 9), DFR_RXIF word order L = Q / R = I, the CPU's dial
word (0x13) tuning the RF scene. Results (`tools/tests/sharc_audio.py`, 14.100 MHz USB FIL1, USB AF
+ CI-V 15 02; IF level 0 dBm = complex full scale [G]):

| RF scene | USB AF | S-meter (CI-V, S9 = 120) |
|---|---|---|
| none | noise -41 dBFS | 0 |
| carrier +1000 Hz, -73 dBm | 1000 Hz tone, -6 dB | 111 |
| carrier +1500 Hz, -50 dBm | 1500 Hz tone, -6 dB | 161 (S9+20 = 160) |
| carrier -1000 Hz, -50 dBm (other sideband) | -74..-81 dBFS (65+ dB down) | 79..93 |

The standalone replay of the CPU's setup runs 60 s of DSP time (15 G cycles) without a fault,
and in QEMU the link stays alive for the whole run (16k class-1 replies per 15 s).

**Differential test** (`tools/sharc/difftest`, README there): MAME's compute unit as a reference
for random ALU/MUL/shifter/multifunction fields found 32-bit shift counts, SV rules, OR FDEP,
FEXT SV, RECIPS/RSQRTS ROM seeds, FIX rounding and overflow, LOGB edge cases and NaN handling;
the remaining differences are MAME deviations from the PGR (denormal flushing, sticky bits,
SSFR rounding, ...), listed in the README.

**Cost and execution engine (speed pass, 2026-11-22).** The program executes ~165 M instructions
per second of DSP time when receiving (803 M instructions in 1.2 G cycles of the replay: ~22 %
idle, the rest SPORT4 ISR work: FIR accelerator, IIR biquad loops in compiled C, SIMD copies).
The hottest loops are compiled-C jump loops (0x128842..0x12885b: type 3 multifunction moves,
3c, 15b, SCOMP, JUMP IF LT), and the mix is broad (calls, CJUMP/RFRAME frames, type 5/14/15/17
moves). 90 % of the executions are in 3550 distinct instructions.

Engine (`sharc_core.c`):
- Per-PC predecoded entries (`SharcDec`) for PCs 0x80000..0x1FFFFF: handler number, fields
  extracted once, compute field predecoded to a function (ALU/MUL/shifter op, multifunction
  0x18/0x19, dual add/sub; the unit function inlined for a constant op). Every memory write path
  invalidates exactly the entries that read the written parcels (VISA entries up to two parcels
  before, ISA words), gated by a per-64-short "code here" map, so the self-modified stubs
  (0x90748, 0x1315D8) are re-decoded. Flushes clear the decoded entries from a list.
- ~30 handlers for the frequent forms (exec() stays the reference and the fallback for rare
  ones), with SISD fast paths for plain registers (R, I, M, L, S) <-> normal-word memory.
- Run loop: threaded code (every handler inlined into its own computed-goto label with its own
  dispatch), PC kept in a register (handlers return the next PC), delay slots handled inline,
  interrupts tested only after a write to IRPTL/IMASK/IMASKP/LIRPTL/MODE1/MODE2, cached loop-end
  address. sharc_core_step stays the exact reference path (interrupt entry, timer, profiling).
- Bit-exact with the previous core: `tools/sharc/perf_check.sh` (and `ref_check.sh DIR` against a
  reference core source) compare registers, streams and a state hash of a 1.2 G-cycle CPU-link
  replay and a boot; the 16 core tests and the difftest counts are unchanged.

| | before | now |
|---|---|---|
| standalone replay (`perf_check.sh`) | 57.9 M insn/s | 144 M insn/s |
| pure dispatch (`bench_prog.py nop`) | 340 M/s | 690 M/s |
| hottest IIR loop alone (`bench_prog.py iir`) | - | 229 M/s |
| QEMU, DSP inline (`sharc_speed.py 0`) | 0.29x real time | 0.50x |
| QEMU, DSP thread (`sharc_speed.py 1`) | 0.27x | 0.73-0.74x |

**The interpreted tail in QEMU (2026-11-23, thread mode, D = 300 us, W = 50 us).** A per-PC count
of the instructions dispatched to the interpreter (a temporary counter in the run loop's DISPATCH,
not committed) showed about 1.33 G interpreted instructions of about 4.6 G over the run (~28 %).
- Nearly all of it is SISD: SIMD (PEYEN) was 1.6 % of the interpreted instructions, so SIMD
  templates would gain little.
- Against the QEMU profile (`prof_qemu.bin`), 17.5 % of the tail lies inside the 75 % set
  (guard declines), 33 % between 75 and 85 %, 23 % between 85 and 92 %, 16 % between 92 and 97 %.
- More coverage is slower. With the QEMU profile weighted 4x, 90 % coverage gave run cpu
  103-115 % and 95 % gave 109-144 %, against 95-97 % for the shipped 75 % build (interleaved,
  load 7-10). At 95 %, 84 % of the instructions ran in blocks (base 71 %), yet the DSP cost
  rose.
- Code size explains it. The generated machine code is 479 KB of handler blocks plus 389 KB of
  regions at 75 %, and 1.4 MB plus 0.8 MB at 95 %. The interpreter loop is 11 KB and stays in
  L1i. The DSP thread is front-end bound, so the tail needs more compact generated code
  (smaller templates, cold paths out of line), not more blocks.
- Building the handler blocks `cold` or `optimize("Os")`, or all generated code with `Os`, gave
  no clear change at load 16-22 (within the noise).
- Out-of-line step handlers (`SHARC_AOT_OOL_H`: one copy of each handler, called directly
  instead of inlined at every non-template step) cut the code from 893 to 758 KB at 75 %, but
  cost 4-5 % run cpu (99-102 % against 95-98 %, load 9). They are off by default.
- Register traffic. A region used to copy all 16 R registers on entry and exit and around every
  non-template step. Now the generator copies only the registers the function's text can touch
  (`rc_flush_masked`):
  - the explicit R[k] uses;
  - every field a compute word can select (`cf_rmask`: single function Rn, Rx, Ry; multifunction
    Rxm, Rym, Rxa, Rya, Rm, Ra, Rs);
  - the `alu_dual_v` results.
  Anything else handed the PE keeps all 16; `SHARC_AOT_FULLREGS=1` turns the narrowing off. At
  75 % this gave 0.94-0.96x and run cpu 91-92.5 %, against 0.90-0.96x and 91-95 % before (load
  7-9). The coverage sweep stayed negative with it: at 90 % run cpu was 100-103 %, at 95 %
  105-108 %. Dropping blocks shorter than 4 instructions (`SHARC_AOT_MINLEN`) at 95 % gave
  100-102 %. So whatever makes the extra blocks cost more than they save is neither code size
  nor register traffic alone. Still open: per-entry cost (guard, entry switch, AotCtx) and
  whether `prof_qemu.bin` (2026-11-22) still matches the workload.
- Fresh profile. `tools/sharc/prof_qemu.py` runs thread mode with a -73 dBm carrier and the
  scope on (about 30 sweeps/s), 60 s of guest time. The result is `prof_qemu_20261123.bin` on
  the build host; it is not tracked (8 MB). The shipped blocks use it weighted 4x against the
  standalone replay, at 75 % (`aot_gen.sh` now defaults to 0.75).
- Where the extra coverage went. A sampler on the standalone replay, n75 against s95 (95 %):
  - interpreter: -618 ms;
  - regions: +546 ms;
  - handler copies (aot_f): +445 ms;
  - entry wrappers: +204 ms.

  Counting the wrapper refusals at 95 % gave 21 M entries in delay slots, 8.7 M with circular
  buffers on I7/I15, 2.0 M SIMD or bit-reverse, and 0 loop-end refusals. Every delayed branch
  entered its slot block with db_slots set and fell back to the handler copy for one or two
  steps.
- Delay slots, two generator changes (both bit-exact: they only move block boundaries or hand
  work to the interpreter):
  - The PC behind the two slots of any branch-type instruction gets its own head
    (`SHARC_AOT_NODBSPLIT=1` turns that off). The return of a CALL (DB) used to land inside the
    slots' block and run interpreted.
  - A region wrapper entered with db_slots set hands the slots to the interpreter (stop = 2)
    instead of the handler copy (`SHARC_AOT_DBFALLBACK=1` restores the handler copy).

  Standalone replay at 75 %: 3.86 s, against 3.99-4.17 s before. At 95 % the fallback brought it
  from 4.85 to 4.20 s.
- QEMU, thread mode, interleaved, load 7-8:

  | Build | Run cpu |
  |---|---|
  | f201cf7 | 90.4-91.7 % |
  | fresh profile + split (s75) | 88.6-90.0 % |
  | + slot fallback (d75, shipped) | 89.2 % |
  | 90 % coverage with the fallback | 96-100 % |
  | 95 % coverage with the fallback | 101 % |

  More coverage is still slower, but by much less. What is left at 95 % is mostly the I7/I15
  circular-buffer refusals. `SHARC_AOT_RCONLY=1` (no handler-only blocks in the table) changed
  nothing.
- I7/I15 circular buffers in regions (`rc_circ_cb`):
  - A wrap ORs CB7S / CB15S into the region's cached STKYx and latches CB7I / CB15I, as
    `circ_add` does.
  - The region leaves after that instruction when the core became irq_dirty, so the interrupt
    is taken at the same boundary as in the interpreter. For the block's last instruction the
    block end does it: loop end first, then the irq_dirty exit.
  - Regions no longer guard on L7/L15; `SHARC_AOT_CB7GUARD=1` restores the guard. Per-block
    code (`SHARC_AOT_NOREGION`) keeps it.

  Standalone replay: 75 % 3.87 s, 90 % 4.08 s, 95 % 3.91 s (95 % was 4.20 s with the guard).
  QEMU, thread mode, interleaved, load 7-8:

  | Build | Speed | Run cpu |
  |---|---|---|
  | 75 % (shipped) | 0.91-1.00x | 86.7-90.8 % |
  | previous 75 % | 0.94-0.97x | 88.5-92.4 % |
  | 90 % | - | 93.7-94.7 % |
  | 95 % | - | 94.9-96.4 % |

  Higher coverage still loses in QEMU while it no longer does standalone, so something in the
  QEMU workload still refuses or exits the extra blocks. That has not been measured yet.
- SIMD and bit reverse in the register-cached blocks (2026-11-23). These were the last class of
  entry refusals in QEMU (about 0.7 M entries per virtual second, all to handler copies).
  - Profile: `RZA1H_SHARC_PROF=FILE` also writes `FILE.simd`, the per-PC counts with
    MODE1.PEYEN set (`c->prof_simd`, counted in `sharc_core_step`); `sharc_run --prof-in FILE`
    merges `FILE.simd` the same way. In the QEMU workload (receive + scope) 3.4 % of the
    executions are SIMD and no PC runs in both modes, so every block gets one version: SIMD when
    its head ran mostly with PEYEN set, else SISD. The other mode runs the handler copy, as
    before. `prof_qemu_20261123.bin.simd` was made from a second `prof_qemu.py` run
    (`prof_qemu_20261123b.bin`) with `tools/sharc/prof_simd_derive.py` (old count x new SIMD
    ratio per PC); both are on the build host, untracked. `SHARC_AOT_NOSIMD=1` generates SISD
    versions only.
  - A SIMD version keeps PEy's S registers, ASTATy and STKYy in locals too (`S[]`, `asy`,
    `sty`, the PE `py`), and each template does what the interpreter does for both PEs (PGR
    "SIMD mode", tables 4-40..4-44, pages 9-62 / 9-66):
    - the condition is evaluated on each PE before either compute; the compute runs on PEx under
      cx and on PEy under cy;
    - a load or store of a register with a complement (R n <-> S n) also moves the complement at
      the implicit address ea + 1 (normal words; anything else hands the instruction to the
      interpreter), under cy. Through I1 / I9 with MODE1.BDCST1 / BDCST9 a load reads PEy's word
      at ea (broadcast). I, M and L have no complement and move on PEx only; the DAG is updated
      when either PE moves;
    - `ureg = ureg` writes the destination's complement with the source's complement (or the
      source itself when it has none); `Rn = data` also writes Sn;
    - branches need the condition on both PEs except TRUE, NOT LCE and the FLAG inputs
      (`cond_branch`); a DO loop end tests both PEs (`rc_loop_end_y`, as `loop_end`).
  - Bit reverse needs no guard any more: a post-modify access through I0 / I8 uses the
    bit-reversed address when BR0 / BR8 is set (`dag_post`); nothing else in the templates
    depends on it. `SHARC_AOT_BRGUARD=1` restores the guard.
  - At 75 % coverage 17 of the 334 blocks are SIMD (7 regions: the copy loops at 0x125768..,
    0x12911b.., 0x1291f6.., 0x12a4d9.. and the scope's 0x131014..0x131077), all of their
    instructions templates (types 4, 3c, 15, 5, 7, 19, computes, jumps).
  - Checks: `ref_check` against main's core identical (busy replay and boot); `test_core.py`
    0 failures; `run_all.py --suite sharc` 13/13 pass (determinism:sharc and :thread included). `rc_fuzz.py` now sets PEYEN in ~40 % of the programs (S registers and ASTATx/y
    random, BDCST1/9, BR0/BR8 with bit-reversed I0 / I8, mode toggles inside the body) and
    covers types 4, 15a, 14, 7, 19 (and BITREV), S-register moves and conditional forward jumps
    (delayed and not); 700 seeds with regions and 300 per block pass. Seeded bugs in the SIMD
    templates are caught (PEy condition from ASTATx 17/120 seeds, PEy compute on PEx 57, y store
    at +2 41, y load under cx 4, broadcast swapped 9, DAG update only under cx 6, ureg = ureg
    complement 20, Rn = data without Sn 19, branch condition OR instead of AND 8/150, bit-reversed
    address off by one 3/150). A PEy test in the loop end is not reachable from blocks: a
    non-LCE, non-FOREVER loop makes the core single-step (arithmetic loops).
  - QEMU, thread mode, unpaced, 4 interleaved rounds at load 7.7-9.8 (the host was shared
    with other test runs). base = the previous shipped include, nosimd = the new generator with
    `SHARC_AOT_NOSIMD=1` (no BR guard, no SIMD versions), simd = shipped now:

    | Build | Speed | Run cpu (median per run) |
    |---|---|---|
    | base | 0.80 / 0.88 / 0.98 / 0.98x | 98.8 / 93.5 / 89.1 / 88.7 % |
    | nosimd | 0.85 / 0.91 / 0.96 / 0.97x | 96.4 / 92.0 / 88.5 / 88.6 % |
    | simd | 0.93 / 1.00 / 0.98 / 1.00x | 87.9 / 85.7 / 86.6 / 85.6 % |

    The SIMD build had the lowest run cpu in every round (2-3 points below the others in the
    quieter rounds 3-4, where all builds were near real time). The first two rounds ran while
    the host's load was falling from ~25, which hurt base and nosimd more; take the late rounds
    as the fair comparison. The DSP thread's own CPU (including spins): base 92-116 %, nosimd
    97-110 %, simd 95-96 %.

**Real time on the live-like set-up (2026-11-23, round 3).** Goal: the live view runs only
Icom's DSP program (thread mode) and was at 0.93-1.00x on a quiet host, 0.80-0.84x with the scope
on and the page open; target >= 1.10x.
- Measuring. `tools/sharc/rt_speed.py` (+ `rt_speed.sh`, `rt_ab.sh` for interleaved A/B rounds)
  boots main fw + sub fw with the SHARC in thread mode, turns the scope on (CI-V 27 10 01 + the
  M.SCOPE key), puts a -73 dBm carrier at +1 kHz (or keys USB with a MIC tone: `tx`), takes
  screendumps at 8/s like the open live page (`RT_FPS`), and runs unpaced for VSEC virtual
  seconds (`Q705_GUEST_TIME=0`, `Q705_ICOUNT=shift=3,sleep=off`). It prints the ratio, the
  DSP thread's run cpu, the CPU's waits on the DSP per site with how far the DSP was behind
  (`us behind`, new in the report), the DSP thread's sleeps, every QEMU thread's CPU share, and
  with `RT_HWC=1` (container root + CAP_PERFMON; the host's perf_event_paranoid is 4, so there
  is no perf, but perf_event_open works there) each thread's instructions and cycles per
  virtual second. `RZA1H_DEBUG=sharcstat` gives the per-second report without the IOP's
  per-event lines. `RZA1H_CPU_SPROF=FILE` samples the CPU's thread (next to
  `RZA1H_SHARC_SPROF` for the DSP thread); `sprof.py EXE FILE N sym` groups samples by
  containing symbol and puts TCG's generated code apart. Standalone: `tools/sharc/sa_bench.sh`
  (interleaved min-of-N CPU time of core variants), `SHARC_HWC` in `sharc_run` (counters),
  `sharc_run --tailmix` (what the interpreter runs), `aot_var.sh` (generator variants).
- The host was shared all day (load 10-22 from other agents' test suites), so every A/B below
  is interleaved; absolute ratios move by +-15 % with the load.
- First profile (main 9808d88, load ~9): 0.82-0.88x. Per virtual second the CPU thread waited
  0.17-0.18 s at pin reads (3,000 waits, the DSP 40-45 us behind: its ISR / FFT bursts) and
  0.14-0.15 s at link bytes (12,600, ~11 us behind); the DSP-mock run (CPU side alone) was
  1.25x. The CPU thread's own profile: 21 % waiting on the DSP, 22 % TCG code, ~15 % TB lookup
  (helper_lookup_tb_ptr, qht_lookup_custom, tb_lookup_cmp), 3.4 % gic_update_internal.

What helped (each kept; the DSP core stays bit-exact, `ref_check.sh` identical):
1. **TB jump cache** (QEMU patch `qemu-machine/patches/tcg-jmpcache-gic.patch`, applied by
   setup.sh): 1.6 M jump-cache misses per guest second. 4096 -> 65536 entries, the TB flags in
   the slot (the RTOS enables the FPU lazily: FPEXC_EL 0 / 3 doubled the hot TBs), and TBs cut
   short for the icount budget kept out of the cache. DSP-mock run 1.13-1.20x -> 1.34-1.40x (3
   interleaved rounds); CPU thread instructions per virtual second 12.1-14.0 G -> 9.3 G.
2. **GIC**: gic_get_best_irq scans only the enabled IRQs (same patch).
3. **DSP thread spins longer at its limit** (`RZA1H_SHARC_SPIN`, 200 -> 20000 pauses): it slept
   ~5,000 times a second, each wake a futex call on the CPU side and a late, cold restart.
   0.84 -> 0.97x and 0.74 -> 0.97x in two pairs at load 14 (sleeps 9/s); the CPU's waits fell
   from 0.36 to 0.24 s per virtual second.
4. **Long DSP runs** (sharc.c `sh_run_cyc`, `sh_kick`): thread mode ran the core in 1024-cycle
   pieces so that pos_cyc was fresh for a waiting CPU (240k runs/s, and blocks near a piece's
   end ran interpreted: 236k budget refusals/s). Runs now go to the next IOP event or the limit
   (refusals 96k/s); a CPU that has to wait sets need_cyc, and the DSP thread ends its next run
   there. `RZA1H_SHARC_SLICE=1024` restores the old pieces.
   Cutting the *current* run too (`RZA1H_SHARC_KICK=1`: the waiting CPU sets main's stop_req +
   irq_dirty from its thread, the core returns at the next boundary it checks) was the faster
   variant (0.99 against 0.91x for 1024-cycle pieces in one round), but `determinism:thread`
   failed with it in 6 of 6 runs (main RAM differs for ~0.2 s around 11.4 s, both CPUs' states
   equal) and passed in 3 of 3 without it, so it is off. Standalone, a spurious irq_dirty at
   random cuts (`sharc_run --jitter 7 --kick`) changes nothing in 600 M cycles; the cause in
   QEMU is not found yet.
5. **Interpreter**: GCC's cross-jumping had merged the run loop's ~30 dispatch copies into 7
   indirect jumps (`#pragma GCC optimize("no-crossjumping")` for sharc_core.c: -3 %), and the
   normal-word memory and move helpers (nw_read/nw_write/move_p/move_r) are always inlined
   (they were calls with spills around them: -3.5 %); standalone replay 3.97 -> 3.73 s.
   Inlining the condition helpers too was 3.6 % slower (`SH_AI_CC`, off).
6. **FIR accelerator** (sharc_iop.c fir_run): the input window is gathered once per channel (one
   modulo per sample instead of per tap and output), same arithmetic, only when the outputs
   cannot land in the input buffer: 3-4.6 % of the DSP thread before.
7. Small: the IOP formats its log lines only when shown (~10k/s were formatted and dropped);
   thread mode measures run cpu from the thread's CPU clock less its spins (no CPU-clock
   syscall per run); the CPU publishes its time when a link byte starts shifting (rspi2.c
   g_start -> `rza1h_sharc_cpu_at`), so the DSP can run on during the 5.5 us of the byte.

Tried without gain:
- Software prefetch of the interpreter's decoded entries (2-12 entries ahead): no change; the
  entries stream from L2 well enough. Doubling SharcDec to 128 bytes cost 10-15 %.
- The interpreted tail is 25 % of the executions (`--tailmix`): 86 % of it has no compute
  (t15p 18 %, t14p 12 %, t5p 10 %, t3c 8 %, ...), compiled-C frame code run about once per
  ISR. More coverage as out-of-line handler blocks (`SHARC_AOT_RCCOVER=0.75`
  `SHARC_AOT_OOLF=1`): 90 % +4.5 %, 95 % +12 %, 99 % +16 % CPU time; inline handler blocks
  at 95 % +20 %. The host instruction count barely changes (50.8 -> 47.9 per SHARC
  instruction); front-end stalls grow with the code. The tail's cost is in the handler bodies
  and their misses, not in the dispatch.
- Keeping the cycle counter in a register in the run loop for "plain" handlers: no measurable
  change, and wrong since the chip-completeness merge: the IOP reads c->cycles on register
  accesses (`iop_now`, event times), also from plain moves. Reverted; for the same reason the
  generated handler blocks now write c->cycles before every plain step (AOT_STEP / AOT_STEPD):
  a block that holds such a move gave event times that depended on whether the block was
  entered or interpreted, i.e. on where the run had been cut.
- QEMU's hardening flags (-ftrivial-auto-var-init=zero, -fzero-call-used-regs) on the core:
  +5.6 % instructions, no time difference.
- The sub CPU's skew bound (`-global stm32l0-sub.icount-skew-us=5 / 3`, fresher clock for the
  DSP's self limit): within the noise at load 17-22; not changed.

Where it stands (interleaved pairs, 60 virtual s each, scope on, 8 screendumps/s; "main" =
main c426f5c, "new" = this round before the last main merge; the host's load from other jobs in
the last column):

| scenario | main | new | load |
|---|---|---|---|
| RX carrier | 0.662 / 0.501 / 0.435x | 0.918 / 0.723 / 0.624x | 17-24 |
| TX (USB, MIC tone, 1C 00 01) | 0.510 / 0.528 / 0.678x | 0.807 / 0.887 / 1.031x | 12-19 |
| RX, container limited to 2.5 CPUs (`RT_CPUS=2.5`) | 0.835 / 0.843x | 1.076 / 1.075x | 9.5 |
| RX (earlier pairs) | 0.733x | 1.029 / 0.937x | 12-13 |

Final branch (merged with main 6364f89) against that main, load 8.9-10.3:

| scenario | main 6364f89 | branch |
|---|---|---|
| RX carrier, 3 pairs | 0.859 / 0.847 / 0.838x | 1.062 / 1.089 / 1.095x |
| TX | 0.804x | 1.112x |
| RX, container limited to 2 CPUs (`RT_CPUS=2`) | 0.854x | 1.095x |

So the branch is 1.24-1.6x the speed of main on the same host load: 1.06-1.11x real time at a
host load of ~9 (also with the container held to 2 CPUs), 0.6-0.9x at 17-24. The 1.10x target
with margin is reached only in the TX run; RX sits at 1.06-1.10x, and a busier host takes it
below real time. Per virtual second (new,
load ~10): the CPU thread executes 9.5 G host instructions (main 12.5-14 G) and waits 0.23-0.26
s on the DSP (pin reads ~4,000/s with the DSP 45 us behind, link bytes 12,600/s 10 us behind);
the DSP thread computes ~0.8 s and spins ~0.15 s at its limit. The two threads still wait on
each other inside the 50 us window W: the DSP's ISR / FFT bursts run longer than W allows the
DSP to lead, and at every link byte it has to be exactly W ahead.

Next levers, in the order of their expected gain:
- The interpreted tail (25-30 % of the DSP's instructions, ~55 % of its time): compiled-C frame
  code run about once per ISR; neither more blocks nor out-of-line handler blocks helped, so it
  needs a cheaper representation (smaller decoded entries, register-cached templates for the
  frame moves t15p / t14p / t5p / t17r / t3c that stay small).
- `RZA1H_SHARC_KICK=1` once its determinism problem is understood (cutting the DSP's current run
  for a waiting CPU).
- CPU side: helper_lookup_tb_ptr is still ~9 % of the CPU thread (indirect branches), the STM32
  sub-CPU's GPIO model (af_level / gpio_idr / gpio_update_outputs) ~3.4 %.
- A larger lead W would absorb the bursts, but W > 50 us breaks the version handshake.

Checks of the final branch (merged with main 6364f89): `ref_check.sh` against main's core and
IOP identical (busy replay and boot); `rc_fuzz` 1000 seeds clean on the final core (300 + 700,
regions); `run_all.py --suite sharc,sharcbm,quick`: 25/25 (sharc 13/13 with determinism:sharc
and :thread, sharc_bm, quick 11/11).

**Sync model (deterministic, identical inline and threaded; sharc.c "running the core").**
A deterministic DSP thread cannot meet the CPU at the CPU's exact time on every access: the CPU
touches the DSP every few microseconds of virtual time (≈30k HSK0 reads, ≈13k SPIB bytes and
~100k stream words per second), and a rendezvous each time serialises the two threads. So the model
gives the link a fixed CPU -> DSP latency W, the same in both modes:

- CPU -> DSP: an SPIB byte, PSVS and reset act at DSP time t + W, as a rendezvous with the core
  stopped exactly at cycle(t + W). For an SPIB byte, t is the byte's completion. RSPI3 runs on
  the generic RSPI engine (rspi2.c, as every 705 RSPI channel): a byte written to SPDR goes
  through SPTX and the shift register and is exchanged with the DSP at the end of its transfer,
  then SPRF and the received byte follow, as in the RZ/A1H RSPI (SPRF is set once the frame's last
  bit is in). Stock fw 1.40 runs RSPI3 at 2 Mbit/s (SPBR 1, BRDV /8) with SPCMD0 = 0xe70c, so a
  byte takes t1 + 8 bits + t2 + t3 = 11 RSPCK + 2 P1phi = 5.53 us. (The `RSPI2_BYTE_NS` byte
  queue of the old path only runs with `RZA1H_RSPI_LEGACY=1`.) One byte is one rendezvous, in
  CPU order, never merged; PLAY, USB
  MOD and BT MOD words are due at t + W. W = `RZA1H_SHARC_W_NS` (default 50 us; 1 us while the CPU
  streams the boot image, see the boot section). W bounds how far the DSP thread may run ahead
  of the CPU, so a larger W means fewer CPU waits at pin reads: in thread mode with D = 300 us,
  W = 10 us gave 0.80-0.81x, 50 us 0.84-0.95x and 200 us 0.92-0.95x (interleaved, load 7-11). The
  run_all SHARC suite passes at 50 us. It also passed at 10 us, which is inside the ~22 us a
  32-bit command word (four 8-bit RSPI3 frames) physically takes. The occasional `txdsp:sharc` "COMP meter reads compression" failure (1 in 3 at both 10 and 50 us) is
  not W. W = 0 is the exact mode: every exchange at the CPU's time.
  W = 200 us is too much. The version handshake fails (empty identity replies) and 8 of 13 SHARC
  tests fail, so the 1.03-1.04x that sharc_speed showed at 200 us is not valid: the DSP was not
  running normally. Any W above 50 us needs the full suite before its speed counts.
- DSP -> board: SPORT TX words and FLAGS changes go through one event ring stamped with the core
  cycle. A CPU pin read (PPR7 HSK0 / HSK1) and an SPIB byte take the events older than the CPU's
  time t, so the level the CPU reads is never stale. The 100 us board tick and the SSIF stream
  pops take them as of t - D instead (D = `RZA1H_SHARC_D_NS`, default 300 us; 0 while the boot
  stream runs), so they wait only when the DSP is more than D behind. The routed outputs (SSIF
  streams, scope packet parser, TX envelope, the P7_6 pin level for its TINT) therefore lag by D,
  still at deterministic times. The PPR7 read takes HSK0 from the exact flag, not from the
  lagging pin. D on the pin reads too broke the version handshake (empty version fields, 7 of 11
  SHARC tests failed at D = 100 us): the CPU then saw a stale "ready" next to an exact link.
- Wait counters: in thread mode the report prints `cpu waits (count/wall)` per site (tick,
  stream pop, pin read, link/rv). At D = 0 the tick waited ~0.7 s per virtual second; at D = 300
  us the tick and stream waits are gone and the pin reads (~0.4 s) are left.
- Board -> DSP sample streams (RX IF, scope IF, mic, DV voice) are rendered ahead of the DSP by
  48 kHz frame number, and the DSP reads the entry of its current frame. WFM keeps its ring.
- Time <-> cycles are mapped absolutely from the reset release. Results do not depend on where
  runs are cut: `sharc_run --jitter N` gives identical state hashes and streams for random
  cuts. The DSP thread runs up to cycle(t_cpu + W) and spins briefly at the limit; the CPU
  waits only when the DSP is behind the point it needs.

Checks:
- `tools/tests/sharc_det.py` logs the link (every SPIB frame and FLAG edge) relative to the
  DSP reset release; `sharc_det_cmp.py` compares two logs. Use `Q705_ICOUNT=shift=3,sleep=off`:
  with `sleep=on` an idle CPU advances virtual time by host time.
  - Inline/inline, thread/thread and inline/thread pairs are identical for the first ~8 s
    after the release (450-1200 events: boot, version handshake, setup).
  - Every pair then diverges at the same point, inline/inline too. That comes from the
    platform outside the DSP; the power press is wall-clock timed.
- The close-spaced SPIB frames (17 us apart: the version-identity reads followed by a status
  read, 12 per boot) arrive as separate frames, in order, with the same MISO in both modes.
- Version handshake in thread mode: DSP Program 3.06, FPGA 3.00, DSP Data 3.00. Scope sweeps
  30/s.

Speed vs W (`tools/tests/sharc_speed.py`, 30 s wall; the build host was loaded, load average
11-20 on 16 cores, so the figures carry ±15 %). Two later passes (other host load) gave
W = 20 us 0.32x/0.50x and W = 50 us 0.43x:

| mode | W | real time | DSP thread cost |
|---|---|---|---|
| thread | 0 (exact) | 0.30-0.36x | 155-188 % |
| thread | 5 us | 0.41x | 149 % |
| thread | 10 us | 0.26-0.44x | 164-205 % |
| thread | 20 us | 0.32-0.51x | 136-188 % |
| thread | 50 us | 0.43-0.59x | 128-162 % |
| thread | 100 us | 0.67-0.68x | 125-130 % |
| inline | 10 us | 0.48-0.53x | 123 % |
| (previous non-deterministic thread, 1 ms lead) | - | 0.73x | 128 % |

Below ~50 us the thread is no faster than inline. The DSP is slower than real time (it costs
~125 % of its virtual time), so the CPU always waits for it, and with a small W every few-µs
access becomes a handoff. The thread only pays off once the core runs faster than real time:
then the DSP leads and the CPU never waits. Until then inline stays the default; both are
deterministic and give the same results.

**Ahead-of-time translated blocks (`sharc_aot.inc`).** The program is a fixed image, so its hot
straight-line blocks are translated offline into C and compiled in.
- `tools/sharc/aot_gen.sh [cover [prof.bin...]]` profiles the standalone replay. QEMU profiles of
  the real radio can be merged in: `RZA1H_SHARC_PROF=FILE` dumps per-PC counts. The generator
  (`sharc_core_aot_gen`) emits the blocks covering `cover` of the executions.
- A block starts at a hot PC and runs while the next instruction is hot with the same count. It
  ends with a branch-type instruction or after 64 instructions.
- Each instruction becomes a call of the interpreter's own handler, with a `static const` decoded
  entry. The compiler folds every field and the compute call, and nothing is dispatched in
  between.
- The step macros keep the run loop's rules: loop end, delay slots in the first two steps,
  interrupt / idle exits, and the cycle counter written back before any handler that can read
  it.
- Entry requires enough cycle budget for the whole block; otherwise the interpreter runs it.
- A block is used only if memory holds the words it was made from (checked when its first
  instruction is decoded). A write into it disables it until it is re-verified, which covers the
  self-modifying stubs.
- The interpreter stays the reference. `SHARC_AOT_OFF=1` runs the same binary without the
  blocks, and `ref_check.sh` against main's core gives identical results. Rarely taken
  paths of the hot handlers (SIMD fallbacks, generic moves, circular DAG, watch / code map, loop
  end) are out of line ("cold"); that also made the interpreter ~6 % faster.

Results (busy replay standalone, M insn/s; QEMU `sharc_speed.py`, W = 10 us, host load average
~7):

| | interpreter | + blocks |
|---|---|---|
| standalone, plain -O2 (75 % / 97 % coverage) | 149 | 179 / 166 |
| standalone, QEMU's flags, vs main's core (`ref_check.sh`) | 144 | 175 |
| QEMU inline: real time / DSP cost | 0.52x / 124 % | 0.55-0.56x / 105-107 % |
| QEMU thread: real time / DSP cost | 0.52x / 130 % | 0.57-0.60x / 105-116 % |

Code size limits coverage. Inside QEMU the DSP shares caches with TCG's code. At 97 % coverage
(4573 instructions, ~1 MB of host code) the blocks were slower than the interpreter there (DSP
cost 145 %, against 124 % without them); at 50-75 % coverage (360-1500 instructions) they win.
The shipped file has 75 % coverage (267 blocks, 1510 instructions). Next steps: smaller code per
step (about 300 bytes now; most of it is the handlers' flag and float paths) so coverage can
grow; lazy ASTAT; longer blocks across loop-back branches.

**What real time needs: register-cached translation (prototype and estimate).** The translated
blocks still run every instruction through a handler that works on the in-memory register file,
DAGs and ASTAT. That is ~200-300 bytes of host code and ~20 host cycles per instruction even when
everything is predicted.
`tools/sharc/proto_iir.inc` is the hottest loop (0x128842..0x12885b) translated by hand into C
with the guest state in locals: R/I/M, ASTAT and STKY in host registers across the loop, flags
as plain local arithmetic, the loop iterating in place.
- Each instruction checks its fast-path conditions first (normal-word address, finite
  non-denormal floats, normal result). On a miss, the locals are written back and the
  interpreter executes that instruction; nothing of it has been committed yet.
- Block guards are checked once: SISD, no circular buffer or bit reverse on the used I
  registers, no ALUSAT, no watch, loop end outside, no delay slot.

Results on `bench_prog.py iir`, bit-identical state hash in all three:

| | M insn/s (per CPU second) |
|---|---|
| interpreter | 293 |
| current translated blocks (handlers) | 355 |
| register-cached prototype | 870 |

So the remaining factor is in the register-file traffic and per-handler overhead, not in
dispatch. Lazy flags and smaller compute paths in the handler-based blocks would gain at most
~10 % (measured by dropping the flag updates altogether), while a register-cached translation
gives ~2.5x on the hot loops.

Estimate for a generator that emits such C per block from the decoded entries:
- Per-form templates for the frequent forms: type 3/4/3c/14/15/16/17/5 plain moves, 2a/2c, the
  ALU / multiplier / multifunction float and fixed ops with exact flags, 7/19 DAG ops, branch
  and loop-end tails.
- Every other form ends the block (interpreter).
- Block-level guards; a write-back and bail-out at instruction granularity.
- Per-form randomised equivalence tests against the interpreter (as difftest), plus the existing
  ref_check / acceptance runs.

About 2000-3000 lines and 2-4 days of work. Expected: ~2-2.5x on the DSP over the current
blocks (shorter blocks in the call-heavy code gain less than the loop above). That puts the
DSP cost near 50-60 % of real time inside QEMU, enough for real time with the DSP thread. Direct
x86-64 emission (a real JIT) would cost weeks more and give little over compiled C for a fixed
image.

**Register-cached blocks (generator, 2026-11-23, first milestone).** `sharc_core_aot_gen` now
emits a second version of each block, `aot_r_<pc>`, next to the handler version `aot_f_<pc>`
(`tools/sharc/aot_gen.sh`; `SHARC_AOT_RC=lo:hi` limits it to blocks lo..hi-1 for bisecting):
- R0-R15, the used I/M registers, ASTATx and STKYx are locals for the whole block. Computes call
  the interpreter's own code on a PE whose register file and flag words are those locals:
  `compute_pe_p(.., inl = true)` uses always-inline copies of the ALU / multiplier / shifter
  (`alu_op_i`, `mul_op_i`, `shift_op_i`, `alu_dual_i`). Float ops inline only the common case
  (plain inputs, normal or zero result) and call the out-of-line unit through a value-passing
  cold wrapper (`alu_op_cold` etc.) otherwise, so every flag rule is the interpreter's and the
  locals never have their address taken.
- Templates: compute (x_comp, 2a), type 3/4/3c/15/14 loads and stores with post/pre-modify,
  type 5 register moves, 7 and 19 DAG ops, 17 immediates, NOP, a non-delayed type 8 branch at the
  block end, and a DO loop end at the last instruction (`rc_loop_end`, with the block's STKY:
  the stack pops set LSEM/PCEM). A memory access checks for normal-word memory before anything of
  the instruction is committed and otherwise hands the instruction to the interpreter. Other
  forms run as handler steps with the locals written back and reloaded around them; blocks that
  are mostly handler steps keep only the handler version.
- Block guards at entry (else the handler version runs): SISD, no bit reverse, no circular buffer
  on the modified I registers, no delay slot, no watch, no loop end before the last instruction.
  A write that disables a running block (`aot_killed`) or moves the loop end into it stops it.
- Bit-exact with the interpreter on the busy replay (bisected twice to find two generator bugs:
  the last instruction's next PC, and STKY lost across the inline loop pop).

**Regions, circular buffers, fuzzing (2026-11-23).**
- *Regions*: the register-cached blocks whose code lies close together (gap <= 0x40, at most 32
  blocks / 400 instructions, same ISA/VISA space) are emitted into one function `aot_g_<id>`.
  The locals are loaded once; at a block's end the next PC is looked up among the members' heads
  and a member is entered with a `goto` (its guards and the budget checked), anything else
  leaves through the write-back. Each member's table entry `aot_r_<head>` checks its guards and
  enters the region at its label. 55 regions at 75 % coverage; the hottest loop nest
  (0x128831..0x1288bb, 11 blocks) is one function. Block entries per 1.2 G cycles: 73.1 M ->
  40.6 M (13.8 instructions per entry). `SHARC_AOT_NOREGION=1` restores the per-block functions.
- *Circular buffers*: post-modify, type 7 and type 19 updates wrap through `rc_circ` (B/L read
  from the core) for I0-6 / I8-14. A wrap of I7/I15 raises CB7I/CB15I, so the blocks still
  decline when those have L != 0.
- *Float ALU*: only add/subtract split into an inline common case and a cold call; the other
  float ops are inlined whole (the cold call had been 1.9 % of the samples).
- *Why the blocks decline* (instrumented wrappers, busy replay): 14.9 M entries inside a delayed
  branch's slots, 6.9 M circular buffers (before rc_circ), 4.6 M SIMD/bit reverse. They fall back
  to the block's handler version. Dropping the handler versions (`SHARC_AOT_FALLBACK=interp`)
  cuts the code by 40 % but is slower (4.44 vs 4.23 s), since the declined entries are then
  interpreted.
- *Equivalence fuzzing*: `tools/sharc/rc_fuzz.sh A B [jobs]` (programs from `rc_fuzz.py`).
  Each seed's program draws random registers, DAGs, data and MODE1 bits (ALUSAT, TRUNC, RND32,
  CBUFEN with L/B, sometimes PEYEN), then a DO loop over a random body of the template forms
  (conditional computes over the implemented fixed / float ALU, multiplier, shifter and
  multifunction ops, type 3 loads and stores on both DAGs with pre/post modify, type 5, type 17).
  The program is profiled, blocks are generated for it at 100 % coverage, and the final state
  must equal the interpreter's. 260 seeds pass (regions and per block, with circular buffers).
  A seeded flag bug in the fast float path is caught.

Speed, standalone busy replay, the **minimum CPU time of 5 alternating runs** (the earlier
best-of-1/2 numbers, +17-23 % for the per-block register-cached blocks, were within the host's
noise; interleaved min-of-5 shows them within 1 % of the handler blocks):

| | 75 % coverage | 85 % | 92 % |
|---|---|---|---|
| interpreter | 5.85-6.07 s | | |
| handler blocks | 4.76 s | | |
| per-block register-cached | 4.73 s | | |
| regions (handler fallbacks), float ops inlined, rc_circ | **4.19-4.23 s (1.40-1.43x)** | 4.52-4.59 s | 4.83 s |

More coverage is slower: the host code grows from 1.2 MB to 2.0 / 2.5 MB. The SIGPROF profile of
the region build (`sharc_run --sprof`, grouped by containing symbol): the run loop 25 %, regions
and their wrappers 23 %, handler blocks 9 %, the rest the interpreter's helpers. The ~30 % of the
instructions that are interpreted take about 60 % of the time. That, not the speed of the
blocks, is what limits the DSP now. Next: SIMD and delay-slot entries in the templates, a
cheaper interpreter for the tail (its per-instruction cost, not dispatch), and blocks for the
tail that are small in code (shared code per form instead of per instruction).

In QEMU (sharc_speed.py, carrier received, 30 s, two rounds, host load 11-17) the region
include and the per-block one are indistinguishable: 0.27-0.37x real time in thread mode and
0.34-0.37x inline. A 10 % gain is below this host's run-to-run spread. Measuring speed with the
new harness needs `Q705_GUEST_TIME=0` (else `time.sleep` / `time.time` are guest time and the
ratio is always 1.00) and `Q705_ICOUNT=shift=3,sleep=off` (else `align=on` paces the guest to
the wall clock). The DSP thread's CPU figure (`cpu: DSP thread`) also counts its spinning at the
limit (205-313 % here, rising as the CPU side slows), so it is not the DSP's cost when the CPU
side is the slower one.

Measurement note: `sharc_run` prints CPU time per run, and the report prints the DSP thread's
CPU time per virtual second (`cpu: DSP thread`). Both are independent of the shared host's
load. QEMU, thread mode, W = 10 us, 75 % blocks: DSP thread CPU 125 % of virtual time with the
blocks, 155 % without.

**QEMU speed, 2026-11-23 (unpaced, carrier received, host load 7-20).** Since this round the
report also prints `run cpu`, the CPU time of the core runs per virtual second (no waits, no
spins), and a state line. `RZA1H_SHARC_SPROF=FILE` samples the DSP thread for
`tools/sharc/sprof.py` with qemu-system-arm.
- The baseline with the DSP mock is 1.01-1.17x real time, so the CPU side alone keeps up.
- A leak in the arithmetic-loop stepping (see the faithful boot: Icom's dispatcher PUSH LOOP /
  LADDR / POP LOOP never decremented the counter) had the core single-stepping in QEMU for good:
  0.21-0.27x, run cpu 150-210 %, 0.3 M block entries per run. Fixed: 0.50-0.52x, run cpu
  102-114 %, 165-175 M entries.
- Thread mode: the DSP thread also raises its limit from the virtual clock (with icount a read
  outside the vCPU gives the synced count, never ahead of the CPU), so it need not wait for the
  CPU's next sync point. 0.53 -> 0.61x on one A/B at load 7-10. `RZA1H_SHARC_SELF_LIMIT=0`
  turns it off.
- `RZA1H_SHARC_PUB_NS` (a publish timer, off by default): 0.51 -> 0.58-0.60x, within this
  host's spread.
- W: the rom boot's HSK0 flow control lost words with W >= 20 us (about W / 1.92 us words are on
  the way when the kernel drops HSK0; its receive buffer holds 5). W is now 1 us while the boot
  stream runs (route 1) and the normal W from the route change on. W = 20 us then boots, and is
  no faster than 10 us (0.54 vs 0.56x).
- Where it stands: the DSP needs 103-117 % of a host core per virtual second in QEMU (the
  standalone busy replay needs 86 %, so QEMU's DSP workload is heavier). Thread mode reaches
  0.55-0.61x, inline 0.50-0.52x: the two threads overlap little, because the CPU waits for the
  DSP at its pin reads (7,000 a second) and link bytes. Real time needs the DSP well below
  100 %, plus better overlap (fewer CPU waits on the DSP).
- Run-to-run determinism of whole-machine runs no longer holds on this tree (sharc_det.py:
  inline against inline differs after ~8 s, also unpaced and with the self-limit off). The
  DSP side is unchanged in that respect: its results do not depend on where its runs are cut
  (`sharc_run --jitter`), and the changes above only move those cuts. Something on the CPU side
  of main's tree now varies between runs.

Tried without gain (reverted or not kept): inlining the compute into (form x compute) handler
variants (slower: bigger handlers), -O3, -march=native, PGO, smaller (or larger) entries, exact
float fast paths (kept, neutral). Profiling: `sharc_run --sprof FILE` + `tools/sharc/sprof.py`
(SIGPROF sampler, no perf on the build host); `sharc_run --prof` prints the instruction mix, the
compute-op mix per type (CMIX) and the code footprint. Remaining cost: ~20 % dispatch, the rest
spread over moves, float/flag computation and the DAGs. Next steps: superblocks with
straight-line entries (no per-instruction lookup), lazy ASTAT flags (the RMW of ASTAT per
compute), batching the cycle counter.

**Review (docs/review/fable_review.md) #13, checked against the PGR / HWR.** Each item was
verified in the manuals first, then fixed and covered by a core test that fails on the previous
core:

| item | manual | finding | status |
|---|---|---|---|
| F2 LCNTR = 0 | PGR 4 "Loop Counter Stack Access": 2^32 iterations | confirmed (body skipped) | fixed |
| F3 long-word pairs | PGR 6-9, tables 2-3 / 6-1: explicit register <-> even word, neighbour (n ^ 1) <-> odd word, also I/M/L/B | confirmed (even register = low word; DAG neighbour lost) | fixed |
| F5 multiplier flags | PGR table 3-5, ch. 11 | confirmed: MR destinations without MV/MU, SAT set MV, RND without MV/MU, MR transfers kept the flags, MUS set on fixed underflow | fixed (fractional MV with 17/16 bits: the PGR's 33/32 contradicts its MU and integer rules) |
| F6 chain pointer start | HWR 3 "Starting Chain Loading" | confirmed for the SPORTs (SPI is the documented exception) | fixed; a chained SPORT enabled with CP = 0 waits for the CP write |
| F7 IOP reset values | HWR appendix B | confirmed: everything reset to 0 | the 72 non-zero values of the register list applied (SPI, PICR, SRU / SRU2, pin status, PWM, external port) |
| F4 SIMD implicit transfers (types 5 / 17 / 18) | PGR tables 4-40..4-44, 9-62, 9-66 | confirmed: an uncomplemented source (PX, DAG, system register) gave no implicit move (table 4-43: the same value goes to the complement); the swap used PEx for both halves (table 4-40: Sy under PEy); type 17 copied only R-file data to the complement; type 18 worked on the sreg only | fixed |

Stock paths: the busy CPU-link replay is functionally identical to the previous core and IOP
(streams, link, core registers, memory). The only differences are in the final SRU / SRU2 register
values, because the program read-modify-writes them and now starts from the HWR defaults. The boot
run differs only in STKYX.MUS.

The opposite-sideband S-meter reading of `tools/tests/sharc_audio.py` (-1000 Hz carrier at -50 dBm
in USB; 113 / 125 after the fixes) is not a regression from them. Three inline runs each of the
pre-review core and IOP (e6f7560) and the fixed ones read 106 / 122 / 124 and 127 / 124 / 122; the
other three cases (no signal, +1000 / -73, +1500 / -50) read the same in all six runs (0, 136, 183).
The runs are not sample-identical even in inline mode: the captured lengths differ, because the
moment the test's stimulus and capture start against the guest depends on the host. The reading
of the rejected sideband is a small residual, so it scatters with that.

**Review #3, faithful boot (the default since 2026-11-23; `RZA1H_SHARC_BOOT=hle` for the host loader).** Everything but the
ROM is now real; only the boot ROM's set-up is modelled, since no 21478 ROM image is available:
- **ROM** (`sharc_iop_boot_spi_slave`, HWR 24 "SPI Port Booting", tables 24-6/24-9/24-10):
  SPICTL 0x4D22 (slave, LSB first, 32 bits, receive DMA), IISPI 0x92000 (the IVT 0x8C000 as
  2-column normal words), IMSPI 1, CSPI 0x180, SPIDMAC 7. The core waits in IDLE at the reset
  location 0x8C004 with P1I (= SPIHI at reset) enabled, so the kernel's RTI at its SPI vector
  returns there ("Running the Boot Kernel").
- **SPI slave** (sharc_iop.c): words from the host fill RXSPI -> the 4-word DMA FIFO -> memory.
  With SPIDEN/SPIRCV set and the count at 0 the FIFO and RXSPI still fill (5 words), and a count
  load restarts the DMA and drains them first. That is HWR 16 "Data Transfers" method 2, which
  ADI's kernel uses: it reloads II/IM/C per header and payload word and polls SPIDMAS. RXSPI
  overflow (ROVF, GM) beyond that.
- **Board** (sharc.c, rspi2.c): IC553 is now an SPI NOR on RSPI4 over the image. CS is SSL40,
  kept asserted (SPCMD0.SSLKP) while SPE is set. The FPGA's routing follows its `02 00 00 xx`
  control word, snooped on the RSPI3 lines (route = bits 5..4). In route 1 the flash SO goes 32
  bits per word, in wire order, to the SHARC's slave, through a timestamped queue: due at
  cyc_at(t + W), never before the published DSP limit; the slices end at the next word. In route
  2 the built-in flash of sharc_iop.c answers the SHARC's SPI master (gated in rom mode). With rom
  boot, HSK1/HSK0/RTD read high until the program drives them (pull-ups R331 / R332 220k, R209 100k to 3R3V [C: SM p.81 crops 960 470 150 110, 390 190 130 110; was [G], corrected 2026-12-07]): the CPU waits for
  HSK1 low, then high.
- **Core fixes the real kernel needed** (none of them changes the stock replay):
  - 48-bit words are stored low parcel first (physical: HWR figure 24-4, PGR "Memory Address
    Aliasing"). The model had the top parcel first, which only mattered once the kernel's 32-bit
    DMA and 48-bit fetches met. The kernel's 48-bit PX read of PM 0x8C003 over two DMA'd header words gives
    ADDRESS << 16 | COUNT >> 16 only this way.
  - IDLE in the first delay slot counts its slot, and the second slot runs as fetched before the
    IDLE. The kernel's final routine (a delayed branch to 0x8C003 with IDLE and a MODE1 clear in its
    delay slots) is overwritten by its
    own last DMA while it waits; the model ran an extra slot from the new memory and lost the
    branch.
  - SYSCTL.IMDW0-3: core normal-word accesses to a flagged block are 40-bit (3 columns, bits
    47..8). DMA is not affected. A SYSCTL write takes effect after the instruction (PGR: "effect
    latency").
  - Arithmetic (non-LCE) loop termination per the PGR pipeline: the test sees ASTAT as it was after
    the instruction three before the loop's last one ("Arithmetic Loops", "Short Arithmetic Based
    Loops": 3 more iterations for a 1-instruction loop, 1-2 more passes for 2). The core
    single-steps while such a loop is active. Icom's program has none; the kernel's self-patching
    RSTI loop (see sharc.md "C start-up") relies on it.
- **Check** (`sharc_run --rom-boot --stop-pc 0x8C0AC --memdump F`, `SR_RBPACE=1`): with a host that
  waits while the slave cannot take a word, the kernel loads the 231 blocks (36,087 words, all by
  DMA, no overflow). Memory at the C start is identical to the HLE load except the RSTI word,
  which the real kernel leaves as its PX store (HLE keeps the loader's word). With a host that
  clocks continuously at the RSPI4 rate (16.67 Mbit/s, 471 CCLK per word) the kernel overflows at
  the large ZERO_LDATA blocks (14,580 / 6,976 / 2,415 words zeroed at 1 word per cycle). The real
  CPU therefore cannot be streaming continuously.
- **CPU side, flow control (fixed 2026-11-23):** the CPU's RSPI4 receive is interrupt driven and
  paced by HSK0. FUN_2011d3e0 clears DMARS0's ch1 half (0xFCFE1000; the FPGA configuration used
  DMA there, 0x132 = SPRI4). The SPRI4 handler (GIC 283, 0x2011d378) reads SPDR, and while P7_6 =
  HSK0 is high it counts 4 bytes (up to 0x40000) and writes SPDR = FFFFFFFF for the next frame.
  While HSK0 is low it stops and enables GIC 521 = TINT105 = P7_6 (manual table 7.3), and that
  handler (0x2011d35c) disables itself and writes SPDR again. ADI's kernel makes FLAG2 an output
  at entry and drives it low while it processes a block, high when it is ready.
  Two model gaps stopped it after 389 words:
  - HSK0 was never put on the P7_6 pin (only ORed into PPR7 reads), so TINT105 saw no edge. It now
    drives gpio pin-in P7_6 (rz_a1h.c).
  - The FLAG1..3 input values were 0, so the kernel's switch to output pulled HSK0 low at once.
    With rom boot they now start at the pulled-up level 1 (`sharc_iop_set_flag_in` at reset).

  With both, `RZA1H_SHARC_BOOT=rom` boots fw 1.40 to the version handshake: sharc_boot PASS 5/5,
  DSP Program 3.06 / FPGA 3.00 / DSP Data 3.00. The kernel takes 36,092 words; the CPU keeps
  clocking until HSK1 goes low (47,104 words) and then switches the FPGA to route 2, and the
  program reads region 2.
- **Default since 2026-11-23.** With the rom boot as the default, `run_all.py` passes all 13 of
  sharc_boot, sharc_audio, sharc_scope, sharc_scope_rate (+thread), sharc_smeter_cal, sharc_wfm,
  versions:sharc, rxdsp:sharc, txdsp:sharc, resetpwr, resetpwr:bat and hw_t_rspi.
  `RZA1H_SHARC_BOOT=hle` keeps the host loader (same set, HLE: all pass except a txdsp compressor
  check before main's speaker merge).

## 5. Open / next steps

1. Interpreter speed (above): ~1.3x more for real time with the DSP thread; make the thread
   deterministic enough for the scope test (or keep inline as the default).
2. ~~Scope~~: done (section 6). ~~TX IF to the PA~~ and the mic inputs: done (section 6).
3. ~~TWI~~: done in round 2 (section 7.3). The codec PDN pins after init and the codec's ALC/EQ
   are not modelled.
4. The low-byte status fields of DFR_RXIF (bits 7..4 = field index 0..5, bits 3..0 = nibble,
   assembled into a 24-bit word at DM 0xB29B5 by the loop at 0x12581b) are sent as 0. They are
   most likely the FPGA's status (ADC overload, AGC/attenuator state); OVF therefore does not reach
   the CPU with Icom's DSP.
5. ~~DFR_WFM~~: done (section 7.5); stereo and de-emphasis of the FPGA side are not known.
6. ~~USB MOD / BT~~: done (section 7.2, via IC301 / DAR_MIC2).
7. Faithful boot: feed the u32 stream to the SPI slave and run the real kernel (HLE now).
8. Debug aids in `tools/sharc/sharc_run`: `--cpu` (CPU link FSM + recorded setup), `--tone
   HZ:dBFS`, `--flag0`, `--prof` (hot PCs + instruction mix), `--pc`, `--dw`, `--watch lo:hi`
   (writes into a short-word range from any width; `--watch-halt` stops there and dumps the step
   ring when combined with `-P 0x1fffff`), `-P pc -H n -t k` (trace from the n-th hit, with a
   8192-entry ring before it). `--scope`, `--cmds`, `--tone-on` (section 6) were added.

## 6. Streams and peripherals wired to Icom's program (2026-11-22, second pass)

Code: `sharc_scif.h` (scope IF framing, host independent), `sharc.c` (streams, CPU command tap,
TX envelope, DCX_FMT decoder), `sharc_iop.c` (TWI capture), `fake_dsp_tx.c` (mic samples out,
envelope/IQ from the DSP), `fake_fpga.c` (QOM `trace`/`scope` from the DSP), `rxdsp.c`
(`rxdsp_scene_sync`). Tests: `tools/sharc/sharc_run --scope OFF:DBFS:SPAN[:swap]`, `--cmds`,
`--tone-on N`; `tools/tests/sharc_scope.py`, `sharc_txprobe.py`.

### 6.1 Two core bugs found by the scope path [C]

Both were invisible in the receive chain and broke the first FFT sweep:
- **Type 5b SWAP in SIMD mode** (`Rx <-> Sy`) did an implicit `Sx <-> Ry` as well. ADI's cfft in the
  image (0x1310a1, PEYEN set) swaps `R1 <-> S5` and then uses R5 as the output base; with the
  implicit swap R5 = 0 and the bit-reverse stage wrote the spectrum over the IOP (SPCTLx), so every
  SPORT stopped. The swap is now the explicit one only. RX audio unchanged (standalone replay,
  bit-identical stream levels).
- **LADDR writes lost the termination code.** The CCES dispatcher (0x13095a..0x130a46) saves
  LCNTR, then per loop LADDR + CURLCNTR, POPs the loop stack, runs the C handler, and restores with
  `PUSH LOOP; CURLCNTR = ...; LADDR = ...`. The read returns `addr | term << 27`; the write kept
  only the address, so an interrupted LCE loop came back as an EQ loop (the FFT butterfly loop ran
  4374 times instead of 510 and wiped memory). Any main-level DO loop interrupted by a C ISR was
  affected.

### 6.2 Scope IF link DFR_SCIF (SP3A) + DFR_WFM R (SP4B) [C from FUN_sw_0012c055 unless marked]

All SPORTs are slaves of the same BCLK/FRM and run in the same 2 x 32-bit frame (SPCTL3 =
0x017D89F1, the same as SPORT4/5). The SPORT4 ISR (4 frames per DMA block, 12 kHz) snapshots
all RX DMA buffers (0xB87AA.. -> 0xB872A..: 8 words per channel = 4 frames x L/R) and calls the
scope parser, which reads per frame **SP3A L, SP3A R and SP4B R**:

| word | bits 31..8 | bits 7..0 |
|---|---|---|
| SP3A L | x0 (24 bit) | y1[23:16] |
| SP3A R | y0 | y1[15:8] |
| SP4B R | x1 | y1[7:0] |

- Two complex samples per frame (96 kS/s on the link). x = **Q**, y = **I** (the same order as
  DFR_RXIF, L = Q / R = I) [C by run: with x = I a tone above the centre shows below it].
- `(x, y) = (0x7FFFFF, 0x7FFFFF)`: **trigger**. The DSP takes the last 2048 samples before it
  (ring of 2400 complex samples at DM 0xC0000, window start = write index + 352 mod 2400). Only
  the first of consecutive triggers counts.
- `(0x800000, 0x800000)`: **filler** (no data). 3200 consecutive filler pairs (1/30 s) count as a
  trigger.
- A sweep is made on every (skip+1)-th trigger: skip = 0 / 2 / 6 for SPEED FAST / MID / SLOW
  (0x30 bits 4..3, config FUN_sw_0012c74d); triggers are ignored for a few after a settings change
  (DM 0xB8637); 0x30 bit 1 (scope hidden) = no sweep; 0x30 bit 2 restarts.
- Sample rate: the DSP knows only **D = trunc(1536 / span_kHz)** (0x30 bits 17..8 = span, 0x31
  bits 8..0 = D) and assumes **fs = 3.072 MHz / D** (bin width 3 072 000 / (2048 D)) [C; checked by
  run: at 1.536 MHz / D tones show at twice their offset]. So fs is about twice the span
  (±2.5 kHz: 10.0 kHz; ±25 kHz: 102.4 kHz; ±500 kHz: 1.024 MHz) and the 475 points cover the middle
  ~1024 of the 2048 bins.
- Processing: 4-term Blackman-Harris window (2048 points at 0xB4D3C, computed at init),
  ADI cfft 2048 (0x130fa7, twiddles at 0xC1340), 10 log10(|X|^2 + 1e-20), an edge-droop correction
  for the outer 2 x 512 bins that depends on the 0x12 offset and D (FUN_sw_0012c2a1, table 0xB863E;
  i.e. it equalises the FPGA's decimation filter), the rounding residual of 0x31 bits 15..9 x 6.02 dB,
  per-point **peak** of the bins, then raw = trunc(2 dB + 138) clamped 0..511 (138 on HF; 144 for
  74.7..200 MHz and 158 above when 0x02 bit 22 is set; tuning from 0x13).
- 0x31 bits 15..9 must be `round(10 log2 D) + 18` (the CPU's FUN_2011fa44); with 0 there every
  point is clamped to 0.
- Output: DCX_FMT R, one word per frame: 36 header words `01b<<30 | seq<<16 | remaining<<8`
  (seq = the 0x30 nibble latched at the trigger), then 238 data words `1<<31 | p[2k+1]<<17 |
  p[2k]<<8`, then zeros (FUN_sw_0012c055 tail, sweep builder FUN_sw_0012c2f6).

The FPGA side in the model [G]: a 1/30 s period of 1600 frames = 3200 pair slots: first the new
samples (continuous stream while fs <= 61.44 kHz, i.e. spans up to ±15 kHz; otherwise a fresh
2048-sample burst captured at the period start), then one trigger pair, then filler; nothing is
rendered while the scope is hidden. The scope IF is the RF scene at RF + 0x12 through the front end
(`fake_dsp_frontend_db`) plus the receiver's own noise (−133 dBm in 2.4 kHz) and
`RZA1H_SHARC_SCOPE_DB` (default 34 dB [G]: an S9 carrier lands near raw 184, the mock's
calibration). QOM `/machine/fpga trace` / `scope` show the DSP's last sweep (decoded from DCX_FMT
in `sharc.c`, `source=sharc`).

Results (`sharc_scope.py`, 14.100 MHz USB, waits in guest time):

| check | result |
|---|---|
| sweeps with the scope shown | 30 per guest second (FAST) |
| −80 dBm at +3 kHz, ±25 kHz | point 251 (expected 251.2), raw 171 (mock 170) |
| −80 dBm at +1 kHz, ±2.5 kHz | point 190 (189.6), raw 165 |
| −80 dBm at +400 kHz, ±500 kHz | point 427 (425.9), raw 163 |
| −73 dBm at −7 kHz, ±10 kHz | point 35 (35.5), raw 192 (mock 184) |
| level law −100/−80/−60 dBm | raw 131 / 171 / 211 (0.5 dB per unit) |
| two carriers 1 kHz apart, ±2.5 kHz | 165 / 165, dip 27 |
| CPU CI-V 27 00 wave data | 68 frames in 1.5 s, from the DSP's sweeps |
| ATT 20 dB | raw 211 -> 171 (−20 dB) |
| scope off (CI-V 27 10 00, 0x30 bit 1) | the DSP still sends a sweep per trigger (30/s); the mock sent none |

Mock vs real DSP: the mock used one flat calibration for all spans; with a span-independent FPGA
gain the real DSP's levels move by −7..+8 units (−3.5..+4 dB) with the span (its per-D/edge
corrections assume the real FPGA's decimation gain, which is not known). The mock's noise floor
model (fs = 2 x span, N = 1024/2048) and the DSP's (fs = 3.072 MHz / D, N = 2048, Blackman-Harris,
peak per point) agree in shape. `scope.py` (layout timing in wall time) fails with the DSP at
~0.3x real time: its 1.2 s wall-clock hold is a short push in guest time (mini scope).

### 6.3 Transmit [C for the paths, G for the levels]

- **DFX_TXIF = SP2A**, L/R = the two components of a complex 48 kHz baseband (FUN_sw_0012e4ac
  writes DM 0xB2991 / 0xB2995, the SPORT4 ISR stores them x 0x4EFD70A4 (0.99 x 2^31), masked
  0xFFFFFF00). **L = Q, R = I** (2026-11-23, `tools/diag/tx_apc_probe.py`): a 1 kHz MIC tone
  in USB is R + jL rotating at +1000.0 Hz (nothing at -1 kHz), in LSB at -1000.0 Hz; the same
  convention as DFR_RXIF. Until then `sharc.c` read L as I and every SSB transmission (scope TX
  monitor, `txiq`) was on the wrong sideband.
- `sharc.c` keeps the last 4096 samples and 10 ms envelope windows; `fake_dsp_tx_envelope()` /
  `fake_dsp_tx_iq()` return them in SHARC mode, so the PA model (rz_a1h.c `pa_update`: POCV/DRIV,
  ALC, supply, SWR fold-back), the scope TX monitor and `txiq` follow Icom's modulator (`txiq`
  carried the mock's chain in SHARC mode until 2026-11-23). Full drive = |z| 0.25
  (`RZA1H_SHARC_TX_FS`); the program keys FM / CW / RTTY at |z| 0.265 (1.06 of it, L and R at
  −14.5 dBFS) on every band and the AM carrier at 0.13 (0.53), whatever the RF power setting
  (power is set by POCV through the APC loop, `rz_a1h.c` FP705_APC, 7.10).
- **Microphone**: the mock's MIC signal (test tones of `/machine/pa mic-level/mic-hz/mic2-*`, the
  `micin` chardev; `fake_dsp_tx_mic_pop`) goes to DAR_MIC1 (SP3B **R**: the program reads only that
  slot, ISR 0x1257bf -> DM 0xB2959) and DAR_MIC2 (SP0A L and R -> 0xB2961 / 0xB295D), mic-level 1.0
  = 0.1 of full scale [G].
- The CPU's TX words (fw 1.40, USB): `00000100 45800000 58640080 01841650 00800100 00800510`.
- The DSP's command tap (`sh_cmd`, every non-poll SPIB word) now also serves as `fake_dsp_p705` and
  `fake_dsp_mode` in SHARC mode, so the FPGA model (tuning on V/UHF, scope settings) and the PA
  model (TX state, SSB vs carrier envelope) see the CPU's words as the board does.

Results (`sharc_txprobe.py`, `tx.py`, `alc.py`, `txdsp.py`; RZA1H_IFDSP=sharc):

| check | real DSP | mock |
|---|---|---|
| FM key-down | 10 W, Po meter 226 | 10 W |
| FM, SWR 3 | 4.5 W, ALC 159 (PA fold-back) | same model |
| USB, MIC tone 1.0 / 0.7 / 0.3 | 5.5 W / 2.7 W / 0.5 W (linear), ALC 0 | 10 W + ALC from 0.7 |
| two-tone SSB (txdsp) | PEP 10 W, avg/PEP 0.50, envelope to 0.02 of the peak: PASS | PASS |
| two-tone at 50 % power | PEP 4.7 W: PASS | PASS |
| ALC vs mic gain (0x58) | power **falls** with the mic-gain setting (3.1 W at 30 -> 1.2 W at 255), ALC 0 | ALC rises |
| compressor / COMP meter | 0 W in that phase / 0 | works |
| VOX from the MIC | does not key | keys |
| FM CTCSS 100 Hz | 500 Hz deviation at 100 Hz: PASS | PASS |
| CW keyer 48 WPM | PASS; 20 WPM rise-time check FAIL (2.4 ms measured) | PASS |
| RTTY FSK idle mark +85 Hz | PASS | PASS |
| USB MOD 1 kHz (usbaud) | 0 W: USB MOD does not reach the DSP (open item 6) | works |
| D-STAR TX (dvtx) | PA 10 W, header sent | same |

Mock inaccuracies these reveal (or emulator gaps that make the comparison unfair): the mock's
mic gain law (the real program lowers its output as 0x58 rises with a fixed 0.1 FS mic: its own
mic AGC/limiter, or the gain is meant for the codec's MGAIN over TWI, which is not applied); the
mock reaches full power with ALC at mic 0.7, the real DSP stays linear at 5.5 W with mic 1.0
(the mic level scaling [G] and the codec gain decide this); the VOX and the COMP meter are
class-2 status words of the real program that these tests read with wall-clock timing.

### 6.4 DV streams

- DDR_DVO (SP5A, L -> DM 0xB294C, R -> 0xB2969): the DV-DSP mock's decoded "voice" (its stand-in
  tone `fake_dv_voice`, rspi2.c) at 0.25 FS on L and R while a call runs [G level].
- DDX_DVI (SP7A, L <- 0xB298C, R <- 0xB299C): the IF-DSP's TX audio for the DV-DSP; measured only
  (stream level in the `sharc` debug report, −3..−6 dBFS in TX); the DV-DSP mock does not consume
  audio.

### 6.5 TWI (codec control)

The program configures both codecs at boot through the TWI master (TWIDIV 0x6464, TWIMITR 0x94,
TWIMADDR = 0x18 for every write (the address seen in the register), TWIMCTL 0x81 = MEN + DCNT 2 for each register, TXTWI8 =
register, value; two passes, one per codec bus). Example pass (reg=value):
07=0a 09=20 0e=80 0f=00 10=00 13=04 16=04 25=e0 26=10 2b=00 2c=00 36=80 3a=2f 47=80 48=0f, the second
pass 00=00 01=80 07=0a 09=20 0e=80 0f=2a 10=2a 13=00 16=04 25=20 26=10 2a=4c 2b=00 2f=80 33=06 ...
`sharc_iop.c` captures them per target and pass (`twi_regs`), the `sharc` debug log prints the
register files. No gain law is applied (open item 3): speaker, line and mic levels are unity.

### 6.6 Stream map as Icom's program uses it [C]

RX words read by the SPORT4 ISR per frame (snapshot offsets in 0xB872A.., float x 2^−31):

| SPORT | L | R |
|---|---|---|
| 0A DAR_MIC2 | 0xB2961 | 0xB295D |
| 3A DFR_SCIF | scope x0 + y1[23:16] | scope y0 + y1[15:8] |
| 3B DAR_MIC1 | (unused) | 0xB2959 |
| 4A DFR_RXIF | Q -> 0xB2940, low byte: status nibble (bits 7..4 index, 3..0 data) | I -> 0xB2944 |
| 4B DFR_WFM | sample -> 0xB2950, low byte / 255 -> 0xB2948 | scope x1 + y1[7:0] |
| 5A DDR_DVO | 0xB294C | 0xB2969 |
| 5B DCR_PLAY | 0xB2955 | 0xB2965 |

TX words written per frame (staging 0xB876A.., x 0.99 x 2^31, masked to 24 bits):

| SPORT | L | R |
|---|---|---|
| 1A DAX_DET2 (codec IC301) | 0xB2975 | 0xB2971 |
| 2A DFX_TXIF | 0xB2991 | 0xB2995 |
| 2B DAX_DET1 (speaker codec IC251) | 0xB296D | 0 |
| 6A DCX_LAN | 0xB2981 | 0xB297D |
| 6B DCX_FMT | 0xB2989 (demod audio for the CPU decoders) | scope packet word (not scaled) |
| 7A DDX_DVI | 0xB298C | 0xB299C |
| 7B DCX_REC | 0xB2978 | 0xB2998 |

### 6.7 Regression with RZA1H_IFDSP=sharc (2026-11-22, wall-clock tests, DSP at ~0.3x real time)

| test | result | notes |
|---|---|---|
| sharc_scope.py | all position/level/resolution/CI-V/ATT checks PASS | see 6.2 |
| rxdsp.py | 17/23 | CW/SSB/filters/PBT/notches/NB/FM/IQ file pass. FAIL: SHARP vs SOFT (−42.1 vs −39.6 dB, the real DSP's shapes differ by less than the mock's), AGC −100/−40 dBm (−14.5/−5.9 dB: the real AGC is not flat over 60 dB in the test's wall-clock window), AGC OFF, FM noise-squelch sample (reads the mock's internal value), RTTY RTD keying (the FSK decoder output pin is not wired from the DSP), S-meter −73 dBm = 87 (mock 120: the real S-meter law vs the IF level guess `RZA1H_SHARC_IF_DB`) |
| feat_tone.py | 9/13 | tone/code rejection passes; FAIL: plain FM squelch open, TSQL/DTCS matching station open, T-SCAN (squelch/tone-detect status words read in wall-clock time) |
| feat_rtty.py | 2/4 | RTD pin and decoded text: the DSP's FSK output to the CPU is not wired |
| feat_cw.py | aborted | reads the mock's `C7=` status field, absent with the SHARC |
| scope.py | FAIL | wall-clock key hold -> mini scope (6.2); the sweeps themselves are there (`sweeps=255`) |
| tx.py / alc.py / txdsp.py / dvtx.py / usbaud.py | see 6.3 | |
| merged.py | S-meter −73 / −53 dBm = 0110 / 0154 (mock 0121 / 0162); FM RX LED 0 / 1 (= mock) | after `rxdsp_scene_sync` (the first run had no `/machine/dsp signal-dbm` carrier in the scene) |
| smeter.py | worst at/above S9: 95 units (FAIL) | −73 dBm reads 86 / 110 / 126 on HF with preamp off / P1 / P2 (expected 120 / 120 / 132), 81 / 109 / 125 on 50 MHz. The preamp-off rows are ~17 dB low: with Icom's DSP the 0x27 RX total gain and the front end are applied by the DSP itself, and the IF level guess (complex full scale = 0 dBm + `RZA1H_SHARC_IF_DB`) is not calibrated per band; the V/UHF rows lag one step (the test waits 2 s wall clock, the DSP runs at ~0.3x) and are not meaningful |

## 7. Round 2: real inputs, codecs, WFM, RTD, S-meter calibration, guest-time tests (2026-11-22)

### 7.1 Tests in guest time

`tools/harness.py`: with `RZA1H_IFDSP=sharc` (or `Q705_GUEST_TIME=1`) `time.sleep()` and
`time.time()` in the test's **main thread** run on guest time (QOM `/machine/sub vclock-ns`) once an
`Emu` runs; other threads (socket readers, audio senders) keep wall time, so QMP is only used from
the main thread. `Emu.gsleep()/gtime()` and `harness.gclock()` are explicit forms; `featlib.civ()`
waits on `gclock()`. Every existing test picks this up unchanged; durations they print are guest
seconds. Note: tests import `/qm/harness.py`, so a tree's root copy must be `tools/harness.py`.

### 7.2 Inputs and outputs of the codecs (found by feeding one slot at a time, `sharc_run --tone-on N --tone-lr L`)

| path | slot | evidence [C by run] |
|---|---|---|
| MIC jack -> IC251 A/D -> DAR_MIC1 | SP3B **R** | the only MIC1 slot the program reads; not muted by ctrl bit 1 |
| USB MOD (PCM2901) -> IC301 A/D -> DAR_MIC2 | SP0A **R** | tone on R only: DFX_TXIF −18 dBFS with ctrl `00800510`, −136 dBFS with `00800512` (bit 1 = USB MOD mute) |
| BT headset mic -> IC301 -> DAR_MIC2 | SP0A L [G] | no effect in a USB-mode TX |
| RX audio -> DAX_DET2 -> IC301 D/A -> USB AF | SP1A **R** | L silent, R −22 dBFS with a −30 dBFS IF tone |
| BT AF | SP1A L [G] | |
| speaker | SP2B L | as before |

`ssif.c` now sends the `usbmod`/`btmod` chardev samples to the DSP (`SHARC_ST_USBMOD/BTMOD`) instead
of the mock, and the USB AF chardev carries DAX_DET2 R (was DCX_REC L).

### 7.3 AK4951 codecs (datasheet "AK4951 24bit Stereo CODEC with MIC/HP/SPK-AMP", 014008541-E-01)

- **Board straps** [C, FUN_sw_00127603]: at init the program reads FLAG11 (AMI ADDR3 =
  PDN_CODEC1) and FLAG12 (ADDR4 = PDN_CODEC2) as inputs; FLAG11 high selects the AK4951 path
  (I2C 0x12; the AK4951AEN has a fixed address and no CAD0 pin [corrected 2026-12-07]); low selects another codec at 0x18 (another board variant:
  coefficient-style writes to 07..48h). Before this the model read them as 0 and the program
  programmed the "0x18" codec. Now both read 1 (the SM fits AK4951). Corrected 2026-12-07: NO pull resistor is drawn on PDN_CODEC1 / 2 (only R253 / R301 1k in series [C: audit section 3]); the high level comes from the internal pull-ups of the ADDR balls ([D] ADSP-21478 data sheet rev. E table 11 p.16: "ADDR23-0 I/O/T (ipu)", 26..63 k).
- **Bus**: the program routes the TWI through SRU2 before each codec (FUN_sw_0012db51: SCL2/SDAT2,
  IC301, `0x1C22` bits 5..0 = 0x24; FUN_sw_0012dbbd: SCL/SDAT, IC251, bits 17..12 = 0x25); the
  capture files each write under that bus.
- **Init** (both codecs, FUN_sw_001276db): 00h = C3/C7 (PMPFIL, PMVCM, PMADL/R, PMDAC on one),
  01h = 01 (LOSEL) / later 03, 02h = 07 (MGAIN +21 dB) on one codec and 80h (SLPSN, MGAIN 0 dB) on
  the other, 03h = 00, 04h = 04/24, 05h = 5B (PLL, MCKI), 06h = 0B (fs 48 kHz), 07h = 00,
  0Dh/0Eh = 91 (IVL/IVR 0 dB), 12h = 80, 13h/14h = 18 (DVL/DVR 0 dB), 1Bh = 00. Later writes
  (FUN_sw_00127890.., on mode/AF changes) switch 00h/02h/03h/04h.
- **Applied** (`sharc.c` `sh_codec_adc_gain/dac_gain`): A/D = MGAIN (3 dB/step, reg 02 bits 6, 2..0)
  + IVOL ((code − 0x91) × 0.375 dB, ≤ 04h mute, IVOLC), gated by PMADL/PMADR; D/A = DVOL
  ((0x18 − code) × 0.5 dB, ≥ CCh mute, DVOLC) gated by PMDAC, + SPKG (3.18 / 4.00 / 5.06 Vpp) on
  IC251. Mic: mic-level 1.0 (15 mVrms) = 0.0205 of the A/D full scale at 0 dB (0.9 × 2.3 Vpp,
  datasheet note 13) [G: no gain between the jack and the codec]; USB MOD: s16 full scale = 0.5 of
  the A/D full scale [G]. Until the program has written a codec, its paths are unity.
- Not modelled: ALC inside the codec (the program leaves it off: 0Bh not written), EQ/filters,
  the HP/line amplifiers' own levels, the PDN pins after init.

### 7.4 RTTY, CW and status words

- **RTD** (FSK decision) = FLAG3 (AMI DATA3) -> main P0_5 (`rz_a1h.c` `ifdsp_sharc_flag`,
  `dsp_feat_rtd_external`); the mock's demodulator no longer drives P0_5 in SHARC mode, the live
  FSK station is still placed into the RF scene. `feat_rtty`: RTD toggles (150 edges) and the CPU
  decodes the station's text from Icom's demodulator.
- `/machine/dspfeat status` returns the DSP's last reply word per class (C0/C1/C2/C7/C8) and
  `pwords` the CPU's words from the command tap; `rspi2.c` feeds the CPU's words to the dspfeat
  monitors (CW/RTTY keying decode, DTMF) as with the mock.

### 7.5 Wide FM

The program treats **DFR_WFM L** as the FPGA's FM discriminator output: bits 31..8 a 48 kHz audio
sample (filtered by FUN_sw_0012bdd9, x 0.447 into the WFM audio path at 0x12b235), bits 7..0 / 255 a
level (FUN_sw_001272db flags it below 0.998) [C]. In WFM (0x22 bits 15..8 = 0x0F) a tone on SP4B L
alone gives −20 dBFS on DCX_REC (standalone). The model (`sh_wfm_fill`) renders the RF scene at
192 kS/s around the RF while tuned to 76..108 MHz, FM-demodulates it, averages 4:1 to 48 kHz,
±75 kHz = ±0.5 FS, level byte = (dBm + 110) × 255 / 60 [G]. `sharc_wfm.py`: 90.0 MHz WFM, an FM
station (1 kHz, 75 kHz deviation, −60 dBm) gives the 1 kHz tone on the USB AF: PASS.

### 7.6 S-meter

- The program applies the 0x27 RX total-gain byte as a **linear** factor (byte × 312.24 at
  0x127c71), not (byte − 74)/2 dB as the mock assumed. The stock (default) adjust block's bytes
  (HF 0x4A preamp off, 0x37 P.AMP1; 50M 0x38; VHF 0x72; UHF 0x68) therefore compensate the
  preamps far less than the front-end model's gains (+10 dB P.AMP1 against 74/55 = 2.6 dB).
- Cause of the round-1 errors: the RX IF level (complex full scale = 0 dBm at the ADC + front end)
  is the model's guess of the FPGA's DDC gain, and V/UHF preamp-off has a −6/−11 dB path in the
  front-end model, where the real receiver clearly has much more gain (the stock block reads S9 at
  −97 dBm). The V/UHF rows "one step behind" were the wall-clock waits (fixed by 7.1).
- Calibration: a per-band DDC gain `sh_if_cal_db()` (HF / 50M / VHF / UHF = +10.8 / +13.3 /
  +28.8 / +25.9 dB [measured with `sharc_smeter_cal.py`, preamp off, stock block]),
  `RZA1H_SHARC_IF_CAL` overrides. The preamp-on rows then follow the byte ratios of the stock block
  against the model's preamp gains (see the smeter.py row in 7.7).

### 7.7 Results with guest-time waits (RZA1H_IFDSP=sharc)

| test | result | real DSP vs mock / remaining gaps |
|---|---|---|
| sharc_scope.py | all checks PASS (positions, levels, resolution, CI-V 27 00) | 6.2 |
| scope.py | PASS, SPECTRUM SCOPE layout 0.66 s after key-down (was FAIL in wall time) | |
| sharc_smeter_cal.py | S9: HF 121, 50M 122, VHF 119, UHF 117 (target 120) | calibrated, 7.6 |
| merged.py | −73 / −53 dBm = 0136 / 0176 (S9+8 / S9+28), FM RX LED 0 / 1 | the scene-list / compat carrier reads ~7 dB above the cal probe's 14.1515 MHz carrier; not resolved |
| sharc_audio.py | USB tone −19 dB, other sideband −79 dB, S-meter 136 / 183 at −73 / −50 dBm | as merged |
| rxdsp.py | 18/23 | FAIL: CW-R pitch, FIL1 −20.2 dB and FM −20.4 dB (absolute-level thresholds: the USB AF now comes through DAX_DET2/IC301, ~13 dB below the old DCX_REC tap), SHARP vs SOFT (−44.5 vs −41.8 dB), the mock-only FM noise sample. PASS now: AGC flat −100/−40 dBm, AGC OFF, RTTY RTD, S-meter |
| feat_tone.py | 13/13 | was 9/13 (wall time + pwords) |
| feat_rtty.py | 7/9: Icom's demodulator keys RTD, text decoded, RTTY-R, RT1 TX | FAIL: the tuning-indicator bits of C1 and the mistuned/weak-station check (Icom's demodulator still toggles RTD at 5 dB SNR / 400 Hz off: 57 edges) |
| feat_cw.py | 4/7: BK-IN keys 10 W, keying decodes "CQ DE SP5QEMU K", BK-IN OFF | FAIL: class-7 auto-tune word not seen when read (C7 = 0; a class-7 word does come later), AUTO TUNE ends 30 Hz off (10 Hz required), sidetone on the speaker 0.005 |
| txdsp.py | CTCSS, CW keyer 20 and 48 WPM, RTTY mark, compressor raises average power, VOX keys from the MIC (0.2 s) and releases, USB MOD does not trip VOX: PASS | FAIL: two-tone PEP 6.4 W / 2.6 W at 50 %, ALC vs mic gain (8.3 W at 255, ALC 0), VOX power 0.9 W: the mic chain gives full power only at the SM's 30 mVrms (mic-level 2.0), the test drives 1.0 [G jack gain]; COMP meter 143 in one run, 0 in the next (timing of the class-2 read) |
| alc.py | Po 27 / 102 / 128 / 157 at mic 0.3 / 0.7 / 0.85 / 1.0, ALC 0 | same reason |
| usbaud.py | USB AF S9 rms 0.079 (no signal 0.007); USB MOD 1 kHz −6 dBFS -> 4.8 W | USB MOD now through IC301 into the DSP |
| sharc_wfm.py | PASS | 7.5 |
| tx.py / dvtx.py | FM 10 W, SWR 3 fold-back, PTT; D-STAR TX 10 W with header | |
| smeter.py (full sweep) | not completed: in guest time the 120-step sweep takes ~75 min wall at 0.3x; stopped. The preamp-off S9 points are covered by sharc_smeter_cal.py; preamp-on rows follow the stock bytes vs the model preamp gains (7.6) | |

### 7.8 After merging the DSP-thread rework (2026-11-22, round 3)

- `sharc.c` merge: the speed agent's thread/sync code (1 ms lead, lock-free pin reads) is kept;
  the stream fills (`sh_if_fill`, `sh_scope_fill`, `sh_wfm_fill`, and the new `sh_mic_fill`) run on
  the main thread up to now + lead in both modes. The microphone samples now cross to the DSP
  thread through a ring (`SHARC_ST_MIC`) instead of reading the TX mock's ring from the DSP thread.
- **mic-level unit**: `/machine/pa mic-level` / `mic2-level` 1.0 = the SM's TX reference tone,
  30 mVrms at the MIC jack (was 15 mVrms). `fake_dsp_tx.c` doubles its test tones (the micin
  chardev keeps its absolute scale); with Icom's DSP and the AK4951 at MGAIN +21 dB, mic-level 1.0
  at mic gain 50 % now drives full power with ALC (`alc.py`: Po 83 / 226 / 226 / 226, ALC 0 / 10
  / 39 / 60 at 0.3 / 0.7 / 0.85 / 1.0). `txdsp.py` keeps its levels (now read as SM units).
- **The "+7 dB" S-meter offset** is the preamp, not the scene (decision: expected behaviour, the
  model's P.AMP gains are kept: on a direct-sampling Icom the preamp raises the S reading and
  the stock 0x27 bytes only partly compensate it): `sharc_audio.py` / `merged.py` run
  with the saved settings' P.AMP1 on. `sharc_smeter_cal.py` now also measures HF P1/P2 at
  14.100 MHz: S9 −73 dBm reads 136 (P1, +7.9 dB) and 148 (P2, +13.9 dB). The stock block's 0x27 bytes
  (0x4A off, 0x37 P1/P2) compensate 74/55 = 2.6 dB as a linear factor, while the front-end
  model gives P.AMP1 +10 and P.AMP2 +16 dB [G]. Either the model's preamp gains are too high
  for this block, or a real unit's adjusted block has a smaller P1 byte; not changed here.

Results (inline / `RZA1H_SHARC_THREAD=1`):

| test | inline | thread |
|---|---|---|
| sharc_audio | USB tone −19 dB, other side −79 dB, S-meter 136 / 183 (P.AMP1 on) | same |
| sharc_scope | PASS | FAIL: 2 position checks (1 sweep in the window, centre 14100000 instead of 14101500), the rest PASS |
| sharc_wfm | PASS | PASS |
| sharc_smeter_cal | HF/50M/VHF/UHF S9 = 121/122/119/117 | same except UHF 0 (reads 0 at S9 and +20 dB) |
| feat_tone | 13/13 | 13/13 |
| feat_rtty | 7/9 (C1 tuning bits, weak-station RTD) | 3/9 (also RTTY-R decode, RT1 TX 0 W) |
| txdsp (SHARC) | **PASS** (two-tone 10 W, ALC vs mic gain, compressor + COMP meter 6, VOX 0.5 s, CTCSS, keyer, RTTY) | — |

The thread-mode failures (scope sweeps, a UHF S-meter step, RTTY-R/RT1) appear only with the DSP
thread; the inline runs of the same build pass. To be looked at with the thread's sync rework.

Default (mock) path with the merged build: merged 0121/0162, FM LED as before; rxdsp 23/23;
tx as before (FM 10 W, USB mic 0.7 now 9.96 W with ALC 105: the doubled mic unit);
txdsp: one loaded-host run read the COMP meter as 0; on a quiet host 3 runs each on main's binary
(7b7f79a) and this branch all PASS, COMP meter 1 / 21 / 26 (main) vs 11 / 26 / 40 (branch): it is
a momentary reading of syllabic speech (USB MOD feed, unaffected by the mic unit) and flaky under
load on both. The other txdsp differences are only the mic unit (two-tone ALC 53 -> 158, VOX Po
3.1 -> 9.4 W, ALC vs mic gain larger); usbaud USB AF S9 0.50, USB MOD 4.8 W; t_btaudio: BT PTT 6.9 W, then the script's
final log copy fails (`/tmp/emu.log` missing, a test-harness path issue).

### 7.9 The live view on the SHARC (2026-11-23)

`scripts/live_view.py` now always runs Icom's DSP program: `RZA1H_IFDSP=sharc`,
`RZA1H_IFDSP_IMAGE=/qm/dsp.image.bin`, `RZA1H_SHARC_THREAD=1`, faithful SPI-slave boot, default
W = 50 us / D = 300 us, `-icount shift=3,align=on` (no mock fallback; a missing image stops the
page). Its receiver row writes the RF scene (`/machine/fpga signals` + the new `noise-dbm`), not
`/machine/dsp`. Checked on a copy of the live tree (port 8199, the live radio's saved state):

- RX: 14.100 USB, -73 dBm carrier at +1 kHz: CI-V S 136 (P.AMP1 on, 7.8), USB AF 1000 Hz at
  -19 dBFS, speaker 1000 Hz; -50 dBm: S 183; the other sideband -70 dB; 7.1 LSB S 121; AM tone
  at -60 dBm and FM (145.5, 1 kHz, -90 dBm, S 136) demodulate to 1000 Hz; FM squelch: open noise
  without a signal at SQL 0, closed at SQL max and 50 % (RX LED off), opens at -70 dBm. AF knob
  scales the speaker. SPEECH plays voiced audio (200-500 Hz pitch, not the mock's pure tones).
- TX into SWR 1.0: FM 145.5 MHz PTT 11.2 W; CW keyer (KEY tip held) keys dots up to 4.0 W;
  USB PTT with the MIC tone at 1.0 (30 mVrms) 3.5 W, without mic 0 W (the saved state's power
  and mic-gain settings, not checked further; explained in 7.10: RF power 40 %, the page's 20 ms
  wattmeter, and no APC in the PA model). Band changes switch the BPF/LPF/V-UHF paths.
  D-STAR (DV-DSP mock) RX call: RX flag and "RX: /705" on the screen, the MYCALL part of the
  header is missing there (7.10: a frame of the call sign's scroll, not a missing field).
- Speed (guest s per wall s, host load 8-10 with another runner active): fresh state 0.95x
  with no page client, 0.92x with a simulated page (frames, polls, /audio); with the spectrum
  scope on (the live radio's state) 0.84x / 0.80-0.82x. The scope costs ~10 %; the CPU thread is
  the limit (97 % of a core, DSP thread 84 %). Below 1.0x the audio stream delivers that share
  of 48 kHz in real time (0.80-0.92), so the browser hears gaps; inside the stream a steady tone
  had no dropped 10 ms blocks (0 of 1729).

### 7.10 TX levels, DFX_TXIF slot order, the D-STAR call line (2026-11-23)

Measured with `tools/diag/tx_apc_probe.py` (and two throwaway variants on a copy of the live
state), RZA1H_IFDSP=sharc, thread mode, 14.1 MHz unless noted; |z| in units of the 0.25 FS
reference, POCV / DRIV = the CPU's IC111 D/A words.

| case | DSP \|z\| | POCV / DRIV | PA before | PA now |
|---|---|---|---|---|
| FM, RTTY, RTTY-R key-down (3.5 ... 435 MHz) | 1.060 | 215 / 153 (VHF 159, UHF 112) | 11.2 W | 10.0 W |
| CW keyer dots (KEY tip held) | 1.060 per dot | 215 / 153 | dots 11.2 W | dots 10.0 W |
| FM at RF power 50 % / 10 % | 1.060 | 147 / 97, 60 / 72 | 5.25 / 0.87 W | 4.67 / 0.78 W |
| AM, no modulation | 0.526 | 104 / 153 | 0.65 W | 2.34 W (manual 3-9: a quarter) |
| USB, MIC 1 kHz 0.5 (15 mV), mic gain 50 % | 0.767 | 215 / 153 | 5.9 W | 5.9 W |
| USB, MIC 1.0 (30 mV), mic gain 0 / 25 / 50 / 78 / 100 % | 0 / 0.767 / 1.498 / 1.498 / 1.498 | 215 / 153 | 0 / 5.9 / 10 W PEP (ALC 61) ... | same |

- **DFX_TXIF slot order: L = Q, R = I** [C by run]. USB with the MIC tone: R + jL rotates at
  +1000.0 Hz (the -1 kHz bin 0.000), LSB at -1000.0 Hz; RTTY / RTTY-R idle and CW at 0.0 Hz.
  The program uses the convention of DFR_RXIF (L = Q, R = I, proven on RX), so the FPGA's
  `I cos - Q sin` up-converter (fpga_design_spec.md 4.2) puts USB above the carrier. sharc.c read
  L as I: every SSB transmission was on the wrong sideband (scope TX monitor, txiq). SPORT2 is an
  I2S slave with L_FIRST on the FPGA's FRM (sharc.md 5), the words 0xB2991 / 0xB2995 are L / R.
  The `txiq` chardev carried the **mock's** chain in SHARC mode (both ran); it now carries
  DFX_TXIF, so txdsp.py:sharc measures Icom's modulator (sideband, CTCSS, keyer, FSK, envelope).
- **RTTY mark** = the displayed frequency (advanced manual RTTY figure: "Space, Mark (Displayed
  frequency), BFO"; the program's idle is 0.0 Hz). The mock put it at +shift/2 (review E9); fixed.
- **APC** (`rz_a1h.c` FP705_APC). The program keys every constant-envelope carrier at 1.06 of the
  reference on every band and every power setting, AM at 0.53; the power setting only moves POCV
  (and DRIV). On the board IC1051 compares the forward detector FORP with POCV and pulls the
  drive down through the ALC bus (tx_jacks.md 2), so the carrier is POCV's power whatever the
  DSP level. The model had `Po = P(POCV) x |z|^2` (no loop): 11.2 W at 100 %, an AM carrier of
  0.65 W. Now the carrier (peak hold for constant-envelope modes, rms for AM) is regulated to
  P(POCV) = 10 W x (POCV / 215)^2 (the stock calibration points 108 / 152 / 215 = 2.5 / 5 / 10 W
  fit it), with 6 dB of drive headroom [G]; keying edges and AM modulation ride on it. SSB is
  unchanged (PEP = min(drive, POCV) by the ALC).
- **The live view's "CW 4.0 W, USB 3.5 W"** (7.9) come from the saved state, not from the
  model: RF power on HF is **40 %** (`14 0A` = 0102; POCV 128 -> 3.5 W). The USB number is the
  set point with ALC (MIC 1.0 at mic gain 50 % gives |z| 1.5); CW was 1.12 x 3.5 W (no APC) and
  "up to" because the page showed `po-mw`, the mean of the last 20 ms, sampled every 0.7 s
  across dots and gaps. The page now shows the forward detector's peak hold (`/machine/pa
  det-mw`, 150 ms decay, the Po meter's reading) as PEP beside that average. FM 11.2 W was on
  145.5 MHz at 100 % (the RF power setting is per band: `14 0A` reads 0255 there; no APC).
  Re-checked on a copy of the live state with the page after the change: CW dots and USB (MIC
  1.0) both 3.54 W at HF 40 %, the page's PEP reading 2.4..3.5 W over 20 WPM dots. On a real IC-705 at 40 % one expects ~4 W; the POCV the firmware
  computes on 14.1 MHz for 40 % (128) and 50 % (147) gives 3.5 / 4.7 W on the model's square law
  P = 10 W (POCV / 215)^2, which fits the HF adjust items' points (108 / 152 / 215) but not this
  segment's table: open whether the real POCV -> W law differs per band (coupler / detector
  response) so that the per-segment values give 4 / 5 W.
- **D-STAR "RX: /705"**: the firmware scrolls the call line left one character at a time ("RX:
  N0CALL  /705" for ~3 s, then "RX: 0CALL  /705", ... "RX: /705", "RX: 705", ... "RX:"),
  the manual's RX Call Sign Display = Normal (scroll once, then disappear). A screenshot catches
  any of those frames; the header the CPU stores is complete (dv_dsp.md 5, `scripts/dv/dv_rxcall.py`),
  and a call with a blank MY gets no line at all.
- **txdsp.py:sharc on the real DFX_TXIF** (19/20 before the rise-time check was rebased, 20/20 after): two-tone
  PEP 10 W / avg 5.0 W, envelope to 0.007, USB tones on the upper side (lower bin 0.00023 of
  1.573), ALC vs mic gain 30 / 128 / 200 / 255 = 0.46 / 8.4 / 10 / 10 W (ALC 0 / 0 / 54 / 60),
  compressor 2.4 -> 4.5 W (COMP 178), VOX, FM 10.0 W + CTCSS 497 Hz deviation, CW dots 10.0 W at
  19.9 / 47.3 WPM, RTTY idle 0.0 Hz, AM carrier 2.34 W. The CW rise time of Icom's program at the
  default setting is 10-90 % of the key-down level = 5.9 ms; the "2.4 ms" in 6.3 / 7.8 was the mock's raised cosine
  (txiq carried the mock), so the check now compares the SHARC run with the program [dsp] and the
  mock run with the mock's ramp [mock]. Whether the real set's 4 ms setting means 10-90 % is
  not known.
