# IF-DSP IC202 (ADSP-21478 SHARC): open tooling, the decoded program, and what an emulator needs

Date 2026-11-22. Input: `dsp.image.bin` of fw E1.40 (region 1 "DSP Program 3.06"; the same image in
E132..E140/J140). Tools: `tools/sharc/` (this work), MAME's SHARC disassembler, the open Ghidra
module [aleph-void/ghidra-sharc](https://github.com/aleph-void/ghidra-sharc), SM p.81 (IF-DSP
sheet), the CPU firmware decompilation (`re/fwmap/decomp`).
Tags: [C] proven (code, data, schematic), [G] inference.

## 1. Summary

1. **Region 1 is decoded** [C]. It is a standard ADSP-2147x SPI boot stream, the elfloader output:
   - the 256-instruction boot kernel;
   - 230 tag/count/address blocks;
   - FINAL_INIT.

   Every 32-bit word is stored **bit-reversed**: the SHARC samples the SPI-slave boot stream
   LSB first, and Icom stores the bits in wire order. That is why the earlier analysis found no
   float literal in any byte order. After the fix, 1.0f, 2π, 0.7071 and friends are everywhere. The
   parse ends exactly at the last used byte (0x633E4).
2. **The whole program disassembles cleanly.** About 94 % of it is VISA (16/32/48-bit) code in
   short-word space. The open Ghidra module covers ISA + VISA and loads `.ldr` streams directly.
   Result: 54,493 code parcels in 613 functions, with no undecodable gaps. MAME's disassembler
   only knows the 2106x 48-bit ISA, so it serves as an oracle for the kernel/IVT alone.
3. **The boot path is resolved** [C]:
   - The SHARC is strapped for **SPI slave boot**.
   - The main CPU opens a READ at flash 0x040008 on RSPI4, releases the DSP reset and clocks the
     flash.
   - The FPGA passes the data to the SHARC's SPI slave pins (`RBT_*_IF`).
   - **Region 2 is read at run time by the SHARC itself**, as SPI master on the same pins, with
     normal `03 + 24-bit address` reads.
4. **The CPU command link is SPIB (slave), routed through the DPI** [C]. The RSPI3 opcode
   dispatcher (`opcode = word >> 24`, a 256-entry jump table at DM 0xB2AFA) is found. Its opcode
   set matches `dsp_mock.md`.
5. The full **pin/peripheral map** is derived (§5): 8 SPORTs, SPI master, SPIB slave, TWI, FIR
   accelerator, SRU/SRU2 and FLAGS. It is the requirements list for the SHARC model.
6. **Recommendations** (§8):
   - **(A)**, running Icom's IF-DSP code, is feasible. The risks are the size of the
     peripheral model and real-time speed, not the format.
   - **(B)**, our own SHARC firmware without CCES, is possible only for small programs: no open C
     compiler targets the 214xx.

## 2. Region 1 format [C]

`tools/sharc/r1ldr.py` implements this format.

| Image offset | Content |
|---|---|
| 0x40000..0x40007 | Icom ASCII version tag `30601120`. Not part of the stream; the CPU starts its read at 0x040008. |
| 0x40008.. | Boot stream of 32-bit words: `word = reverse_bits32(big-endian u32)`. |

The stream, in order:

- **Words 0..383: boot kernel.** 256 × 48-bit words for PM 0x8C000..0x8C0FF.
  - Packing is little-endian: W0 = w0 | (w1 & 0xFFFF) << 32, W1 = w1 >> 16 | w2 << 16.
  - 0x8C000 = 0x0000000000A5; code starts at 0x8C005.
  - This is ADI's stock kernel. It reads each block header into DM 0x92003..5 and switches on the
    tag: tag 1 at 0x8C03D zero-fills the block with a counted hardware loop, and so on.
- **Blocks:** `TAG, COUNT, ADDRESS` (u32 each), then the payload:

  | Tag | Name | Payload | 3.06 use |
  |---|---|---|---|
  | 0 | FINAL_INIT | 384 u32 = 256 × 48-bit for 0x8C000 (the IVT). Header `COUNT`/`ADDRESS` hold the instruction the kernel finally writes to IVT+0x30: `ADDRESS<<16 \| COUNT>>16` = 0x172000000000 `PUSH STS`. | last block, at 0x62DD8 |
  | 1 | ZERO_LDATA | none; COUNT × 32-bit zeros, normal-word address | 113 blocks (.bss) |
  | 2 | ZERO_L48 | none; 48-bit zeros | 0x8C105 × 0x17 |
  | 3 | INIT_L16 | ceil(COUNT/2) u32, low half first; short-word address | 19 blocks = **VISA code**, sw 0x124354..0x1315D3 |
  | 4 | INIT_L32 | COUNT u32 | 95 blocks, data in block 1 (0xB2000..0xB9D3D) |
  | 5 | INIT_L48 | 3 × ceil(COUNT/2) u32: 48-bit LE packing, padded to an even count | 0x8C100 × 5 (heap table, "seg_heap"); 0x90747 × 7 (ISA code at sw 0x1315D5) |

- **Address cross-check.** 48-bit address A in blocks 0-3 aliases short-word
  `3·A − (A & 0xE0000)`, so 0x8C000 ↔ sw 0x124000. The IVT, the heap table and the VISA code are
  therefore contiguous in block 0:
  - IVT 0x8C000-0x8C0FF = sw 0x124000-0x1242FF;
  - heap table up to 0x8C11B = sw 0x124353;
  - code from sw 0x124354;
  - the last code word, 0x90747, = sw 0x1315D5.

Memory map in use:

| Space | Range | Content |
|---|---|---|
| Block 0 | 0x8C000.. (48-bit) / sw 0x124000-0x1315EA | IVT, heap table, code |
| Block 1 | 0xB2000-0xB9D3D (normal word) | initialised data + .bss |
| Block 2 | 0xC0000-0xC1B3F | .bss (`ZERO_LDATA` 0x1B40 words) |
| Block 3 | B7 = 0xE2000, I7 = 0xE3FFE, L7 = 0x1FFF | stack, set by the C start-up at sw 0x130D1C |

- **C start-up.** 0x8C005 jumps to 0x8C0AC. The loader's RSTI word at 0x8C004 is a single
  multifunction instruction that clears R0, writes R9 to the address in I4 and R11 to the program-memory
  address in I12 (corrected 2026-11-23: the earlier reading as a PX store came from a disassembly with
  the 48-bit parcels in the wrong order). The kernel runs it inside a two-instruction arithmetic loop
  ending at 0x8C004 (terminated on EQ) with I4 = SYSCTL, R9 = the saved SYSCTL, I12 = 0x8C004,
  R11 = 0xB16B0000 and SYSCTL.IMDW0 set: it restores SYSCTL and overwrites itself with a PX store to
  PM(0, I8) (a 40-bit store); the loop's extra pass (arithmetic loop
  pipeline) runs that, which writes PX = PUSH STS into the SPI vector at 0x8C030. That code calls
  sw 0x130D1C:
  - flush cache;
  - clear IRPTL/IMASKP/LRPTL;
  - set the stack;
  - `MODE1 |= 0x1011800`, `MMASK = 0xE0B003`, `IMASK |= 0x100000`;
  - process the CCES `meminit` table at PM 0x8C106.

  It then jumps to main at sw 0x12FDE3.
- **Interrupts.** Most vectors are CCES dispatcher stubs: they push the status, push R2 and load
  the address of their 6-word record (records from 0xB2026, filled at run time), then branch to the
  common dispatcher at 0x8C0B7. CB7I (stack overflow, 0x8C078) jumps to an endless-loop trap at
  sw 0x13153D.
- **Releases.** The same parser works for every region-1 version. 3.00 → 3.06 differ only in this
  content.

## 3. Boot path and region 2 [C]

### Hardware (SM p.81)

- IC202 is an **ADSP-21478BBCZ**, the 196-ball package with AMI pins.
- Straps:
  - `BOOT_CFG0` = 0 (R213 47k to GND), `BOOT_CFG1` = 0 (R205), `BOOT_CFG2` = 0 (R232): **SPI slave
    boot**.
  - `CLK_CFG1` = 1 (R208 47k to 3.3 V), `CLK_CFG0` = 0 (R214 47k to GND, ball D4) [C: SM p.81 crop 100 230 180 130; was [G], (corrected 2026-12-07, ifdsp/SCHEMATIC_AUDIT.md + CONVERTERS.md)].
  - `CLKIN` = `MCLK` from the FPGA.
- `RESET` (B5) = `DRESD` (CPU P7_5).
- `RBT_DO_IF`/`RBT_DI_IF`/`RBT_CK_IF`/`RBT_CS_IF` go to DPI_P01/P02/P03/P04, the primary SPI
  MOSI/MISO/SCK/SPIDS. `RBT_CS_IF` is also on AMI `ADDR0`
  (balls K2 and B1 on one net [C: SM p.81 crops 370 640 110 130 and 365 252 140 100]; `RBT_DO_IF` and `RBT_CK_IF`
  also go to sheet 3/8, the hidden ADC / DAC blocks [C: p.81 crop 790 676 310 70] (corrected 2026-12-07, ifdsp/SCHEMATIC_AUDIT.md + CONVERTERS.md)).

### CPU side (`FUN_2011d3e0`, after `FUN_2011d1d4` configured the FPGA)

1. `FUN_20119520(1,0)` sends the FPGA a control frame `02 00 00 10` on **RSPI3** (8-bit,
   0xE800E000). The FPGA sits on `DSPCK/DSPCS/DSPR`.
2. `FUN_2011cf84(1, 0x40008)` writes `03 04 00 08` (flash READ at the boot stream) on RSPI4.
3. The CPU sets P7_5 (`DRESD`, reset released) and waits 500 ms. It then runs RSPI4 with DMA
   (interrupts 0x11B/0x209) and writes 0xFFFFFFFF to SPDR, so the flash is clocked.
4. It waits for `HSK1` (P7_7 = SHARC AMI DATA1) low.
5. It then calls `FUN_2011d128` (RSPI4 pins back to GPIO), `FUN_20119520(2,1)` (FPGA control), and
   waits for `HSK1` high.

The FPGA must route flash SO and clock to the SHARC SPI slave pins. The SHARC boot ROM reads
32-bit words LSB first, which is the reason for the bit-reversed storage.

### Region 2 ("DSP Data")

After boot the program reconfigures the primary SPI as **master** on the same DPI pins (SRU2 in
`FUN_sw_0012d897`):
- PB01 = SPI_MOSI_O (enable HIGH), PB02 → SPI_MISO_I, PB03 = SPI_CLK_O (enable SPICLK_PBEN_O), PB04 = code 39 =
  FLAG8_O (enable HIGH) [D: HWR tables A-113 / A-114]: the flash select is FLAG8, driven from both balls
  (HWR p.24-31). (The port symbol of RBT_DI_IF on SM p.81 is drawn as a DSP output, p.83 draws it towards the
  DSP: a drawing inconsistency, the direction here is from the code (corrected 2026-12-07, ifdsp/SCHEMATIC_AUDIT.md + CONVERTERS.md).)

It reads the flash with:
- `SPICTL` 0x1306 / 0x41306 / 0x1205: 32-bit, MSB first, master, DMA;
- `SPIBAUD` 10;
- a TX DMA of one command word `0x03000000 + address` (`FUN_sw_0012cbff`), then an RX DMA.

Chip select goes through `SPIFLG` 0xF01 / FLAGS bit 16.

The address comes from the region-2 index: `bswap32(entry) + 0x80008` (`FUN_sw_0012cad4`). The
index is little-endian u32 (offset, length) pairs after the 8-byte tag, and the data is not
bit-reversed. The blocks themselves are compressed (entropy 7.1); the decompressor is SHARC code
reached from `FUN_sw_0012ca9c` and was not analysed.

### What the emulator must do

1. **Boot (HLE, `RZA1H_SHARC_BOOT=hle`).** Load the parsed blocks (`r1ldr.py --outdir`) into SHARC memory,
   put the FINAL_INIT word at 0x8C030, and start at 0x8C005 (not at 0x8C004: see the C start-up
   note above).
   - Drive `HSK1` low → high as the CPU expects. `fake_dsp`'s FP705_IFDSP timing already does
     this.
   - Faithful boot (the default since 2026-11-23, see `sharc_core.md` "Faithful boot"): no 21478
     boot ROM is available, so the ROM's set-up is modelled and the kernel and the rest come
     through the SPI-slave RX + DMA from the CPU's RSPI4 read of IC553.
2. **Flash bridge (FPGA mock).** After FPGA control (2,1), act as an SPI NOR (`03 aa aa aa` then
   data) on the SHARC SPI master pins, backed by the 2 MiB `dsp.image.bin`.

## 4. CPU command link [C]

| CPU net | SHARC pin | SRU2 function |
|---|---|---|
| `DSPCK` | DPI_P05 | SPIB_CLK_I |
| `DSPCS` | DPI_P06 | SPIB_DS_I |
| `DSPR` (CPU MOSI) | DPI_P08 | SPIB_MOSI_I |
| `DSPX` (CPU MISO) | DPI_P07 | code 28 = SPIB_MISO_O, PBEN high |

- **SPIB setup:** `SPICTLB` 0x40202 / 0x80206 (slave, MSB first, DMA). The DMA chains through
  `CPSPIB` 0x386E5 / 0x386E9 (TCBs at 0xB86E5 / 0xB86E9), with `CSPIB` 0x28.
- **Handshake outputs** (FLAGS-driven AMI pins): `HSK0` = DATA2 (A13), `HSK1` = DATA1 (A12),
  `RTD` = DATA3 (A11).
- **Dispatcher** at sw 0x125C41: loads the handler address from the table at DM 0xB2AFA indexed by
  the opcode (word bits 31..24), then an indirect call.
  - The default handler is 0x125C3B.
  - Opcodes with handlers: 00 01 02 10 11 12 13 20 21 22 23 24 25 27 30 31 40 41 42 43 44 45 46
    47 48 50 51 52 57 58 59 61 62 6B 70 71 80 E0.
  - Examples: 0x20 IF passband → 0x126474, 0x23 AGC/RF gain → 0x126C8A, 0x27 RX total gain →
    0x125BB1, 0x6B calibration → 0x1270A6, 0xE0 identity → 0x1259FD.
- **Reply builder** `FUN_sw_00125c85`: compares the current status words (0xB2C2B..) with the last
  sent ones (0xB2AE1..) and queues only those that changed, up to 10, into 0xB2C9C. This is the
  mirror of the CPU's "send only changed words" design.

**Open questions** (not answered in this pass; the handlers above are where to look): the VSC
"voice present" report, the 1750 Hz word, the S-meter law and the AGC constants. With the
handlers known, each is now a normal static-RE job: follow a handler to the state it writes, then
find the DSP loop that reads it.

## 5. Peripheral requirements for the SHARC model [C unless marked]

From `tools/sharc/iop_scan.py` (every direct IOP access) and `tools/sharc/sru_trace.py` (replays
the SRU read-modify-writes), checked against the p.81 nets.

### Clocking and system

- **PLL/clock:** `PMCTL` (0x2000) values 0x8014 / 0x8100 with a DIVEN sequence, and `PMCTL1`.
  - Decoded (FUN_sw_001274fe, HWR table A-3): the final setting is PLLM = 20, PLLD = 00 (/2), INDIV = 0, so VCO = 2 x 20 x CLKIN and CCLK = 20 x CLKIN = 245.76 MHz with CLKIN = MCLK = 12.288 MHz [C]. MCLK = 256 fs follows from the AK4951 EXT-slave setting (`fpga_design_spec.md` 4.1); 32.256 MHz would give 645 MHz.
  - `SYSCTL` (0x30024): bit 20 cleared, bits 21-22 set (pin muxing).
- **FLAGS / AMI GPIO.**
  - The program reads FLAGS bits 22/24 as straps, then makes FLAG0 an input and FLAG1..14 outputs.
  - The nets are on AMI pins:
    - ADDR0 `RBT_CS_IF`, ADDR1 `SCS_ATT`, ADDR2 `RXATTS`, ADDR3 `PDN_CODEC1`, ADDR4 `PDN_CODEC2`,
      ADDR6 `DACTLS`;
    - DATA0 `PSVS`, DATA1 `HSK1`, DATA2 `HSK0`, DATA3 `RTD`, DATA4 `TXFS`, DATA5 `RXTHRUS`,
      DATA6 `SCS_DAC`, DATA7 `SCS_ADC`.
  - `AFOS` = ball E3 (ADDR5 = FLAG13), R204 4.7k to GND, direct to IC273 TPA0211 pin 2 SHUTDOWN [C: SM p.81
    crops 120 350 200 135 and 850 345 260 115]; low = amplifier shut down [D: TPA0211 SLOS275E p.3 pin table,
    9.4.1] (corrected 2026-12-07, ifdsp/SCHEMATIC_AUDIT.md + CONVERTERS.md).
  - HSK0 / HSK1 pull-ups R331 / R332 220k, RTD R209 100k [C: p.81 crops 960 470 150 110, 390 190 130 110]; the
    dedicated FLAG0..3 balls are not connected [C: p.81 crop 120 350 200 135 for FLAG2 E14].
  - The FLAGn ↔ pin map needs the 2147x HRM pin-multiplexing table. The SCS_* lines suggest the
    DSP also controls the ADC, DAC and attenuator over the SPI master [G]. Settled (corrected 2026-12-07, ifdsp/SCHEMATIC_AUDIT.md + CONVERTERS.md): [I] the
    transfers are in CONVERTERS.md section 2; `SCS_ADC` goes to the FPGA sheet, not to sheet 3/8 [C: p.81 crop
    790 676 310 70]; TXFS / RXTHRUS / RXATTS go to the RF switches IC441 / IC442 NJG1650HB6 [C: SM p.82 crop
    60 640 300 110 and the audit's 70 545 320 190].

### DAI (SRU, `FUN_sw_0012d949`)

- Every SPORT CLK = DAI_P04 (`BCLK`) and FS = DAI_P14 (`FRM`), both from the FPGA. All SPORTs are
  clock/frame slaves.
- `SPCTLx` = 0x4189F0 (receive) / 0x24189F0 (transmit): 32-bit slots. `SPMCTLx` is written
  (multichannel/TDM).
- Chained DMA on every channel: `CSPxy` = 8, `CPSPxy` → TCBs 0xB86F5..0xB8729.

| SPORT | Direction | DAI pin | Net |
|---|---|---|---|
| 0A | RX | P11 | `DAR_MIC2` (AK4951 IC301 SDTO) |
| 1A | TX | P12 | `DAX_DET2` (IC301 SDTI) |
| 2A | TX | P03 | `DFX_TXIF` (TX IF to the FPGA) |
| 2B | TX | P13 | `DAX_DET1` (AK4951 IC251 → AF amp, speaker) |
| 3A | RX | P07 | `DFR_SCIF` (scope IF) |
| 3B | RX | P19 | `DAR_MIC1` |
| 4A | RX | P01 | `DFR_RXIF` (RX IF) |
| 4B | RX | P06 | `DFR_WFM` |
| 5A | RX | P08 | `DDR_DVO` (DV-DSP voice) |
| 5B | RX | P09 | `DCR_PLAY` (CPU → DSP audio) |
| 6A | TX | P05 | `DCX_LAN` (CPU SSIF) |
| 6B | TX | P10 | `DCX_FMT` (scope data to the CPU) |
| 7A | TX | P20 | `DDX_DVI` (to the DV-DSP) |
| 7B | TX | P02 | `DCX_REC` (CPU SSIF0 RX) |

Group codes used to decode this: clock/FS/data input code n < 20 = DAI_P(n+1). Pin codes: SPORTn
DA = 20+2n, DB = 21+2n for n ≤ 3, and 44/45/46/47 = SPORT6A/6B/7A/7B. The last four follow from
the nets on the schematic.

### DPI (SRU2)

- Primary SPI master on P01-P04 (flash via the FPGA). SPIB slave on P05-P08 (CPU).
- TWI master, switched at run time between two buses:
  - `SCL2/SDAT2` = P10/P11, codec IC301 (`FUN_sw_0012db51`);
  - `SCL/SDAT` = P13/P14, codec IC251 (`FUN_sw_0012dbbd`).

  Target 0x12 (AK4951AEN: the address is fixed, the drawn part has no CAD0 pin [C: SM p.81, audit section 3;
  D: ak4951.md 1] (corrected 2026-12-07, ifdsp/SCHEMATIC_AUDIT.md + CONVERTERS.md); both codecs) and 0x18 (a codec of another board variant, sharc_core.md; nothing with
  that address is drawn on either bus). Registers: `TWIDIV` 0x6464,
  `TWIMITR` 0x94, `TWIMCTL`, `TWIFIFOCTL`, `TWIIMASK` 0x50.
- `PSVS` = DPI_P12 → SRU2_INPUT4 (a FLAG/MISC input). DPI interrupts via `DPI_IRPTL`/`_RE`.

### Accelerators, interrupts, unused blocks

- **FIR accelerator:** `FIRCTL1` 0x101/0x103 with TCB chains via `CPFIR` (0x32690, 0x32768,
  0x32776). It must be modelled: the filters run on it. IIR, FFT and the other accelerators are
  not touched.
- **Interrupts:**
  - `IMASK` bits 17 (P6I) and 20 (P9I) are set explicitly. Others are enabled through the CCES
    dispatcher.
  - The peripheral → Px mapping needs the PICR reset defaults; the program does not write PICR.
  - The core needs `IRPTL`/`LIRPTL`/`IMASKP` nesting and the circular-buffer (CB7I) stack trap.
- **Not used:** UART, PCG, the general-purpose timers, IIR/FFT accelerators, external memory (AMI
  or SDRAM as a bus). This holds as far as direct accesses show; the scan does not follow
  pointers into the IOP space.

### Core features the code uses

- ISA 48-bit in the IVT/kernel and VISA everywhere else.
- `DO ... UNTIL` hardware loops, delayed branches (`(DB)`), `CJUMP`/`RFRAME` (the CCES calling
  convention).
- PX/`PM` 48-bit moves, circular buffers (L/B registers), `MODE1` bit-reverse and SIMD bits
  (`MODE1 |= 0x200000` around block moves).
- Float multifunction compute, `FIX`/`FLOAT`, and the `MRF`/`MRB` fixed-point accumulators.

## 6. Tools (committed under `tools/sharc/`)

| Tool | What it does | Tested |
|---|---|---|
| `r1ldr.py` | Region-1 parser. `--list`, `--words out.ldr` (the boot stream as LE u32, i.e. a standard `.ldr`), `--outdir` (one file per block + `manifest.json`). | 3.06: 232 blocks, ends at 0x633E4 |
| `mame_dasm/` | MAME's `sharc_dasm.cpp` (BSD-3-Clause, Ville Linde, unchanged) with a tiny `emu.h` shim and the `sharcdis` driver. Input is 48-bit words, 6 bytes big-endian. Build: `g++ -O2 -std=c++17 -o sharcdis sharcdis.cpp sharc_dasm.cpp` (`gcc:13` container). | kernel + IVT disassemble correctly; 2106x ISA only |
| `ghidra/SweepCode.java`, `DumpListing.java`, `ProbeAt.java` | Headless Ghidra scripts. Sweep finds code reached only through function pointers: auto-analysis covered 58 %, the sweep 100 %. | 613 functions, 54,493 parcels |
| `run_ghidra.sh` | The whole Ghidra run in `eclipse-temurin:25-jdk`, with Ghidra 12.2 + ghidra-sharc 1.0.0 (sha256 in the script). | reproduced end to end |
| `iop_scan.py` | Lists IOP registers touched (direct `DM(addr)`, I-register setups, immediate values). Needs ADI's `def2146x/2147x.h`; it is ADI-copyrighted and not committed. | output above |
| `sru_trace.py` | Replays the SRU/SRU2 read-modify-writes of chosen functions and prints the field values. | DAI/DPI tables above |

No Icom bytes are committed. All outputs are regenerated from the user's own `dsp.image.bin`.

## 7. Open tooling survey

| Item | Finding |
|---|---|
| **MAME SHARC** ([src/devices/cpu/sharc](https://github.com/mamedev/mame/tree/master/src/devices/cpu/sharc), BSD-3-Clause, Ville Linde) | ADSP-2106x core: interpreter + DRC, SIMD, DAGs, loops, DMA for the 2106x IOP (`sharcdma.hxx`), and the disassembler. **Missing for the 21478:** VISA decode (16/32-bit parcels, short-word PC), the 2136x/214xx additions (e.g. the bit FIFO and the newer instruction types; check against the Programming Reference), the whole 2147x IOP (SPORT 8×, SPI/SPIB, SRU/SRU2, DPI/DAI, TWI, FIR/IIR/FFT accelerators, PICR) and the 2147x memory map with its four-way aliasing. It is a good base for the execution core. |
| **ghidra-sharc** ([aleph-void/ghidra-sharc](https://github.com/aleph-void/ghidra-sharc), Apache-2.0, fork of [roblg/ghidra-sharc](https://github.com/roblg/ghidra-sharc)) | **A SLEIGH spec already exists** (task item 4 is done). ADSP-2146x/7x/8x ISA + VISA, p-code semantics including SIMD, LDR + DXE loaders, delay-slot/loop analyzers, release zips for Ghidra 12.1.3/12.1.4/12.2. Its `tools/sharc_isa.py` and `sharc214xx.sinc` are the best machine-readable VISA reference for the QEMU core, and its p-code can serve as a test oracle. |
| **g21k** ([sergev/g21k](https://github.com/sergev/g21k)) | ADI's old GCC 2.3.3 port + binutils (asm21k, ld21k, ldr) for the 2106x, COFF output. Fetched; not built: path (B) was deprioritised mid-task. It emits 48-bit ISA, which the 21478 still executes in ISA mode. Missing: 2147x startup/CRT, IOP headers, an LDR in the 2147x format (trivial; `r1ldr.py` shows the format), and VISA. |
| **G21 / a21k** (Kvaleberg, [chiark mirror](http://www.chiark.greenend.org.uk/~theom/electronics/sharc/) of markettos.org.uk) | GPL GCC-based 21k compiler/assembler/linker from ~2000 (`a21k-binutils-v2.9-alpha`, `a21k-sharcasm`). kvaleberg.com does not resolve. Same era and limits as g21k. |
| LLVM / modern GCC / binutils | No SHARC backend exists (llvm-dev requests in 2009/2013 went unanswered). |
| Simulators | Only MAME (2106x) and Ghidra p-code emulation (214xx). [js216/selache](https://github.com/js216/selache) has a SHARC dump tool (`seldump`), which ghidra-sharc uses for cross-checks. |
| **CCES licensing** | 90-day evaluation (one per machine). Node-locked licence AD-CCES-NODE-1 is about $1,460 (Digi-Key), with 1 year of updates. Linux hosts (Ubuntu 20.04/22.04) are supported, but the **Linux command-line SHARC tools cover only the 2156x/SC5xx, not the 2147x**, so a 2147x build is effectively Windows-only. Board-locked free licences come only with newer EZ-KITs (21569, SC5xx), not the 21479 EZ-Board. VisualDSP++ 5.1.2 (90-day test drive) is still on download.analog.com and should cover the 2147x [G]. |
| Docs | [ADSP-214xx HRM rev 1.1](https://www-cce.cldnet.analog.com/media/en/dsp-documentation/processor-manuals/ADSP-214xx_hwr_rev1.1.pdf) (booting, SRU, PICR, pin mux); [Programming Reference rev 2.4](https://wcm-cce.cldnet.analog.com/media/en/dsp-documentation/processor-manuals/ADSP-2136x_2137x_214xx_pgr_rev2.4.pdf) (ISA/VISA); [datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/adsp-21477_21478_21479.pdf); [EE-345 SHARC boot](https://www-cce.cldnet.analog.com/media/en/technical-documentation/application-notes/EE345rev1.pdf). analog.com blocks scripted downloads (HTTP/2 resets and timeouts); fetch these in a browser. |

## 8. Effort and recommendation

### (A) Run Icom's IF-DSP program in QEMU

**Feasible.** The format and boot path are solved, the program is fully readable, and the
peripheral set is bounded (§5).

Estimates are in person-weeks for one experienced engineer [G]:

| Part | Weeks | Notes |
|---|---|---|
| Core: 2106x semantics from MAME + VISA decode + 2147x memory map / aliasing + 214xx additions | 3-5 | MAME semantics; VISA tables from ghidra-sharc |
| Boot HLE + flash bridge in the FPGA mock | 0.5 | |
| SPIB slave + SPI master with DMA chains | 1-1.5 | |
| SPORT ×8 with chained DMA and TDM, slaved to BCLK/FRM | 1.5-2 | |
| SRU/SRU2 | 0.5 | Can be a static map of §5 |
| FLAGS / pin mux | 0.5 | |
| FIR accelerator | 1-2 | Needs the HRM |
| TWI + two AK4951 register models | 0.5-1 | |
| Interrupt controller (PICR, DPI) | 0.5-1 | |
| Wiring to the existing CPU-side models (RSPI3, SSIF0/3/5, `fake_fpga` streams) | 1-2 | |

**Total: about 10-16 person-weeks** to a program that boots, answers the identity command and
produces audio.

The main risk is **speed**:
- The real chip runs at about 245 MHz [G] with 2-way SIMD float.
- An interpreter in QEMU will run at a fraction of that, so expect slower than real time.
- Real-time audio would need a translating core, like MAME's DRC (another 3-6 weeks), or running
  the DSP time-sliced with the audio clock scaled.

The second risk is the input signals: `DFR_RXIF`/`DFR_SCIF`/`DFR_WFM` are FPGA DDC outputs whose
exact sample format has to be synthesised by the FPGA mock. The SPORT setup (32-bit slots, common
`BCLK`/`FRM`, TDM) tells us the framing but not the scaling.

### (B) Our own SHARC firmware without CCES

**Possible for small, ISA-only programs. Impractical for a full IF-DSP.**

- Usable tools: g21k/G21 (GCC 2.3.3, 2106x ISA). The 21478 runs ISA code, so with hand-written
  2147x start-up and IOP headers, and an LDR writer (`r1ldr.py` documents the exact format,
  including the bit-reversed storage the boot path needs), a test program can be built.
- Cost:
  - A tiny verified test program is about 1-2 weeks.
  - A real DSP application in GCC 2.3.3 C, with no VISA and no optimised libraries, is a
    multi-month effort, and it replaces all of Icom's IF-DSP functions.
- CCES (about $1.5k, Windows) remains the practical route if (B) is ever wanted.
- The emulator from (A) would be the safe test bench for any such image, so (B) should wait for
  (A).

**Recommendation:**
1. Do (A).
2. Base the core on MAME's semantics, with VISA decode from ghidra-sharc's tables.
3. HLE the boot.
4. Model the peripherals of §5 in the order SPIB (identity reply) → SPI flash bridge → SPORTs →
   TWI/codecs → FIR.
5. Use the Ghidra listing (`run_ghidra.sh`) to answer the open behaviour questions (VSC, 1750 Hz,
   S-meter, AGC) as they come up.
