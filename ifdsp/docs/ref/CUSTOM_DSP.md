# Custom firmware for the IC-705 IF-DSP (ADSP-21478) on the emulator

How to write your own program for the IF-DSP IC202 (Analog Devices ADSP-21478 SHARC), build it
without ADI's tools, run it next to the stock main firmware on the emulated board and debug it.
The main CPU side is docs/CUSTOM_FIRMWARE.md. Starting points: the examples in
`tools/sharc/examples/` (`dsp_min.asm`, `dsp_radio.asm`) and their test
`tools/tests/sharc_custom_dsp.py`. Last updated 2026-11-23.

Sources: ADI *ADSP-214xx SHARC Processor Hardware Reference* rev 1.1 [HWR], *SHARC Processor
Programming Reference* rev 2.4 [PGR], the ADSP-21477/78/79 data sheet rev E [DS], the IC-705
service manual p.81 [SM], the AK4951 data sheet [AK]; the research notes
docs/research/sharc.md (board wiring, Icom's program), sharc_core.md (the model, sync),
sharc_chip_status.md (what the model covers), dsp_mock.md (the CPU's link protocol).

## 1. Quick start

On the build host, in a copy of the work tree (`/qm` inside the containers):

```sh
# assemble the examples: sasm.py -> .ldr boot streams (+ 2 MiB IC553 images)
docker run --rm --network none --user $(id -u):$(id -g) -v <emulator-tree>:/qm -w /qm \
    rza1h-dev:latest sh tools/sharc/examples/build.sh
#   -> tools/sharc/examples/build/dsp_min.ldr, dsp_radio.ldr, *_ic553.bin
# the regression test: both examples with the stock main firmware, audio, debugger
docker run --rm --network none -v <emulator-tree>:/qm -w /tmp --tmpfs /tmp rza1h-dev:latest \
    python3 -I /qm/tools/tests/sharc_custom_dsp.py
```

On the live page (http://<emulator-host>:8099): **Firmware** panel, IF-DSP row, **Upload...** the
`.ldr`. The radio is power-cycled with it (the main CPU stays stock unless you change it too);
**Revert to stock** brings Icom's DSP program back. The **IF-DSP debugger** panel below it
halts, steps and inspects the DSP (section 8).

To run an image by hand: `RZA1H_IFDSP=sharc RZA1H_SHARC_THREAD=1
RZA1H_IFDSP_IMAGE=build/dsp_radio_ic553.bin qemu-system-arm -M rz-a1h ...` (the command line of
docs/CUSTOM_FIRMWARE.md section 1 with the stock flash image).

There is no C compiler for the 2147x outside ADI's CrossCore Embedded Studio (sharc.md 7), so the
programs here are assembly for `tools/sharc/sasm.py` (section 7). A CCES-built `.ldr` (SPI
slave boot, little-endian words) is accepted by the same Firmware panel slot.

## 2. The chip as wired on the IC-705

| Item | On the board | For your program |
|---|---|---|
| Clock | CLKIN = MCLK 12.288 MHz from the FPGA; CLK_CFG = 10 (x16 at reset) | set `PMCTL = 0x14` (PLLM 20, PLLD /2): CCLK 245.76 MHz, as Icom; until then the core runs at 196.6 MHz |
| Boot | BOOT_CFG2-0 = 000: SPI slave | the main CPU streams IC553 region 1 into the SPI slave (section 4) |
| Reset | RESET = DRESD (CPU P7_5) | the CPU holds the DSP in reset until it loads it; it may reset it again (power off, firmware update) |
| AMI pins | FLAG0-15 (SYSCTL = 0x600000, EPDATA = 011) | FLAG0 PSVS (input), FLAG1 HSK1, FLAG2 HSK0, FLAG3 RTD, FLAG4 TXFS, FLAG5 RXTHRUS, FLAG6 SCS_DAC, FLAG7 SCS_ADC, FLAG8 RBT_CS_IF, FLAG9 SCS_ATT, FLAG10 RXATTS, FLAG11 PDN_CODEC1, FLAG12 PDN_CODEC2, FLAG13 AFOS [G], FLAG14 DACTLS. The FLAGS register holds the value of FLAGn in bit 2n and its output enable in bit 2n+1 |
| FLAG0-3 balls, IRQ0-2, timer pin, watchdog pins, RTC crystal, DAI P15-P18, DPI P09, external memory | not connected | IRQ2-0 / TMREXP have no board signal; no external memory |
| DAI | SPORT data, BCLK (DAI_P04), FRM (DAI_P14) | table 2.1 |
| DPI | P01-P04 SPI (IC553 via the FPGA), P05-P08 SPIB (the CPU link), P10/P11 TWI to IC301, P12 PSVS, P13/P14 TWI to IC251 | Icom's SRU2 values in `ic705_dsp.inc` |

### 2.1 Serial streams (DAI, SM p.81, sharc.md 5)

All SPORTs are clock and frame slaves of the FPGA: BCLK on DAI_P04 (64 fs = 3.072 MHz), FRM on
DAI_P14 (48 kHz). Route every SPORT's clock to DAI_PB04 (SRU group A code 3) and frame sync to
DAI_PB14 (group C code 0xD): `SRU_CLK0 = 0x06318C63`, `SRU_FS0 = 0x1AD6B5AD`. I2S, 32-bit slots,
two words (L, R) per frame. The board model follows the routing: a SPORT reaches a board net
through the DAI pin your SRU setting connects it to, so any SPORT may serve any net.

| DAI pin | Net | Direction | Content (as Icom's program uses it, sharc_core.md 6.6) | Icom's SPORT |
|---|---|---|---|---|
| P01 | DFR_RXIF | FPGA -> DSP | receive IF: complex baseband centred on the FPGA's tuning word (the dial on HF), L = Q, R = I, 24 bits left-justified, full scale = 0 dBm at the ADC + per-band DDC gain (HF 10.8 dB) | 4A |
| P07 | DFR_SCIF | FPGA -> DSP | band-scope IF (sharc_scif.h framing) | 3A |
| P06 | DFR_WFM | FPGA -> DSP | L: WFM discriminator; R: scope IF third word | 4B |
| P08 | DDR_DVO | DV-DSP -> DSP | DV voice | 5A |
| P09 | DCR_PLAY | CPU SSIF0 -> DSP | recorder / voice playback audio | 5B |
| P11 | DAR_MIC2 | IC301 A/D | L: BT headset mic, R: USB MOD | 0A |
| P19 | DAR_MIC1 | IC251 A/D | R: the MIC jack | 3B |
| P13 | DAX_DET1 | DSP -> IC251 D/A | L: the speaker / phones (R unused) | 2B |
| P12 | DAX_DET2 | DSP -> IC301 D/A | L: BT AF, R: USB AF (PCM2901) | 1A |
| P03 | DFX_TXIF | DSP -> FPGA | transmit IF (complex baseband) | 2A |
| P05 | DCX_LAN | DSP -> CPU SSIF5 | LAN / remote audio | 6A |
| P10 | DCX_FMT | DSP -> CPU SSIF3 | L: demodulated audio for the CPU's decoders, R: scope packets | 6B |
| P02 | DCX_REC | DSP -> CPU SSIF0 | recorder / USB audio | 7B |
| P20 | DDX_DVI | DSP -> DV-DSP | DV voice | 7A |

A word written to a SPORT with nothing for the board to read is dropped; a receiver whose pin
carries no net reads 0. DAI P15-P18 are not connected.

### 2.2 Memory (DS table 4, PGR 7)

| Block | 48-bit (code) | Normal word (32-bit) | Short word (16-bit) | Long word |
|---|---|---|---|---|
| 0 | 0x8C000-0x91555 | 0x92000-0x99FFF | 0x124000-0x133FFF | 0x49000-0x4CFFF |
| 1 | 0xAC000-0xB1555 | 0xB2000-0xB9FFF | 0x164000-0x173FFF | 0x59000-0x5CFFF |
| 2 | 0xC0000-0xC2AAA | 0xC0000-0xC3FFF | 0x180000-0x187FFF | 0x60000-0x61FFF |
| 3 | 0xE0000-0xE2AAA | 0xE0000-0xE3FFF | 0x1C0000-0x1C7FFF | 0x70000-0x71FFF |

The columns of one block are the same RAM seen with different widths (a 48-bit word k of a block
is 16-bit columns 3k..3k+2, a normal word n columns 2n..2n+1). ROM and reserved space read 0 and
ignore writes (the 21478 has no usable ROM on this board). The interrupt vector table is at
0x8C000 (4 instructions per vector, section 6). VISA code (16/32/48-bit instructions) runs from the
short-word addresses; ISA (48-bit) code from the 48-bit ones. The IOP registers are at 0x0-0x3FFFF.
`sasm.py` writes ISA code; the examples put code at 0x8C100 and data in block 1 from 0xB2000.

## 3. Interrupts, clock, peripherals

- **Vector table** at 0x8C000, 4 instructions per interrupt n at 0x8C000 + 4n (PGR table B-2):
  0 EMUI, 1 RSTI (the reset entry 0x8C004), 2 IICDI, 3 SOVFI, 4 TMZHI (core timer, high
  priority), 5 SPERRI, 8-10 IRQ2-0, 11-29 P0I-P18I (peripherals through PICR), 30/31 CB7I/CB15I,
  32 TMZLI, 33-36 FIXI/FLTOI/FLTUI/FLTII, 38-41 SFT0-3. `sasm.py`: `.vector N, label`.
- **Masks**: n <= 16 in IRPTL/IMASK bit n; P6I-P13I (17-24) in LIRPTL bits 0-7, masks in LIRPTL
  bits 10-17; P14I-P16I (25-27) IRPTL bits 17-19; P17I/P18I (28/29) LIRPTL bits 8/9, masks 18/19;
  30-41 IRPTL/IMASK bits 20-31. `MODE1.IRPTEN` (bit 12) enables them all.
- **PICR reset defaults** (HWR table A-6): P0I DAIHI, P1I SPIHI, P2I GPTMR0, P3I SPORT1, P4I SPORT3,
  P5I SPORT5, P6I SPORT0, P7I SPORT2, P8I SPORT4, P9I EPDM0, P10I GPTMR1, P11I SPORT7, P12I DAILI,
  P13I EPDM1, P14I DPI, P15I MTM, P16I SPORT6, P17I (source 17), P18I SPIB. A core-driven SPORT
  raises its interrupt for "receive buffer not empty" / "transmit buffer has room"; with DMA at the
  end of a block. Interrupts other than IRQ0-2 and the core timer do not push ASTAT/MODE1.
- **Core timer**: TPERIOD/TCOUNT, MODE2.TIMEN (bit 5): TMZHI + TMZLI every TPERIOD cycles.
- **Clock**: CCLK 245.76 MHz after `PMCTL = 0x14`, PCLK = CCLK / 2. Model: cycle exact time base;
  the core runs in its own host thread on the live page, at about real time with Icom's program.
- What the model covers per block (SPORT modes, SPI, SPIB, TWI, timers, UART, FIR/IIR/FFT
  accelerators, MTM, watchdog, anomalies): docs/research/sharc_chip_status.md.
- **Silicon anomalies** (list NR004019I rev I, all revisions; sharc_chip_status.md 7): the model
  makes code that ignores these workarounds fail the same way every time, so a program that runs
  here does not depend on luck on the chip:
  - 15000002: no `RTI (DB)` / `JUMP (CI) (DB)` out of an IRQ0-2 / core timer ISR (the status
    stack is not popped);
  - 15000005: load LCNTR / CURLCNTR / LADDR through a data register (`R0 = DM(..); CURLCNTR = R0`)
    when DMA may use that block;
  - 15000010: no use of `Ia` as data in the instruction right after `Ia = MODIFY(Ib, Mc)` or
    `Ia = BITREV(Ib, data32)` (Ia != Ib);
  - 15000023 (VISA): no 40-bit (IMDW) or PX DM access, nor RFRAME with IMDW, in the first slot of
    `JUMP|CALL (Md, Ic) (DB)`;
  - 15000024 (VISA): after writing VISA code (or the two parcels after an instruction), two more
    writes to that block or two cycles away from it before executing it;
  - 15000029: UART stop bits 14 PCLK short with divisors >= 3.

## 4. Boot (BOOT_CFG 000, SPI slave)

What happens when the main CPU (stock fw) loads the DSP, sharc.md 3 and FUN_2011d3e0 [C]:

1. The CPU switches the FPGA to route 1 (control word `02 00 00 10` on RSPI3), starts a READ of
   IC553 at 0x040008 on RSPI4, releases DRESD and waits 500 ms, then clocks the flash; the FPGA
   passes the flash output to the SHARC's SPI slave pins, 32-bit words, LSB first (IC553 holds
   every word bit-reversed for that).
2. The SHARC boot ROM receives the first 384 words (256 instructions: the boot kernel) by DMA into
   0x8C000, waits in IDLE for the SPI interrupt, takes it at the kernel's P1I vector (an `RTI`
   there) and continues at 0x8C004.
3. The kernel reads the rest: blocks of `TAG, COUNT, ADDRESS` + payload (tags: 0 FINAL_INIT,
   1 ZERO_LDATA, 2 ZERO_L48, 3 INIT_L16, 4 INIT_L32, 5 INIT_L48). It paces the CPU with HSK0
   (FLAG2): low = busy, the CPU stops clocking. FINAL_INIT carries the application's vector table
   (384 words for 0x8C000), loaded last over the kernel itself, then the kernel jumps to 0x8C004.
4. The CPU keeps clocking the flash until HSK1 (FLAG1, CPU P7_7) goes low, then switches the FPGA
   to route 2 (the DSP's SPI master reaches IC553: Icom's program reads its region 2 "DSP Data"
   there) and waits for HSK1 high. Both waits time out after about 2 s; the boot goes on anyway.

**Our kernel** (`tools/sharc/examples/boot_kernel.asm`, not ADI's): receives each header and
payload by SPI receive DMA (words that arrive meanwhile wait in the DMA FIFO), INIT_L48 / INIT_L16
through the normal-word alias of the destination (so 48-bit blocks start at an even address), zero
fills with HSK0 low. Its FINAL_INIT routine lives at 0x8C0F0-0x8C0FF and `mkldr.py` copies the same
words into the application's table, so the DMA rewrites the running code with itself.
Reserved for the kernel: PM 0x8C0F0-0x8C0FF and DM 0xE3FF8-0xE3FFF (the header buffer; a
program's initialised data may not load there, the program may use it after boot).

**IC553** (IS25LP016D, 2 MiB): region 1 at 0x40000 = 8-byte ASCII version tag + the stream,
stored bit-reversed big-endian (`r1ldr.py`); region 2 at 0x80000 = Icom's "DSP Data" (compressed
tables only Icom's program reads). `scripts/fwimg.py` (the Firmware panel) puts an uploaded
`.ldr` into region 1 of the stock image and keeps the stock tag and region 2.

**The .ldr**: little-endian u32 words, as the SHARC receives them: 384 kernel words (256 x 48-bit
as one little-endian bit stream), the blocks, FINAL_INIT + 384 words. `tools/sharc/mkldr.py`
builds it from a `sasm.py` program (section 7); `fwimg.ldr_parse` checks it.

The emulator also has an HLE boot (`RZA1H_SHARC_BOOT=hle`: the stream parsed on the host, start
at 0x8C005). `mkldr.py` puts `NOP; JUMP entry` at 0x8C004/0x8C005 so a program starts the same
both ways.

## 5. What the stock main firmware needs from the DSP

Found by running `dsp_min.asm` against fw 1.40 (tools/tests/sharc_custom_dsp.py) and from
dsp_mock.md 2 / sharc.md 4 [C]:

1. **Boot handshake**: HSK1 low after the program starts (the CPU stops streaming), high again
   later (the examples: after 0.1 s). Without it the CPU waits 2 s per step and then goes on.
2. **The link** (RSPI3 <-> SPIB slave, DPI P05-P08; the CPU is master, 2 Mbit/s, one 32-bit word
   per chip-select frame, MSB first):
   - **commands**: the CPU writes a command word only while HSK0 (FLAG2, CPU P7_6) is low. The
     opcode is bits 31..24 (sharc.md 4 lists the ones Icom's program handles; dsp_mock.md 4 the
     known meanings: 0x01 bit 11 squelch open, 0x13 dial in 100 Hz units, 0x22 bits 23..16 the
     demodulator: 00 USB, 01 LSB, 02 CW, 03 CW-R, 0A AM, 0C FM, 10 DV; 0x23 RF gain, 0x27 RX total
     gain, 0x43 CW pitch, 0x44 beep, 0x50 byte 0 = AF level 0..255, 0xE0 identity query).
   - **reads**: the CPU sends `0x80000000`; the DSP loads its reply into the SPI transmit buffer
     and raises HSK0; the CPU clocks it out with a `0xFFFFFFFF` frame; the DSP drops HSK0. A reply
     the DSP queues by itself (the identity answer) may raise HSK0 without a request; the CPU then
     reads it directly.
   - **reply classes** (bits 31..28): 1 = status: S-meter in bits 25..16 (253 = S9; 3.55 steps/dB
     below S9, 5.08 above), bits 27..26 = 2 marks a noise-sample word for the FM squelch (byte 0
     noise: 81 no signal .. 0 quieted, byte 1 a sequence advanced 500 times a second); 2, 7, 8 =
     other status / calibration words; F = identity.
3. **Version replies**: the CPU queries `0xE0000000 | record << 1 | half` (record 0 DSP Program,
   1 FPGA, 2 DSP Data) and expects a class-F word in its third frame after the query or later
   (it drops its first two reads). The word: 3 ASCII characters in bytes 2..0, the value of the
   4th character in bits 27..24. The even halves are checked (3.06 / 3.00 / 3.00 for fw 1.40); the
   odd halves are only shown on SET > Others > Information > Version (the examples answer
   "0.01" for the DSP Program, so the screen shows that custom DSP firmware runs).
4. Nothing else is needed for the main screen: dsp_min sends no audio and no S-meter. With the
   examples CI-V (frequency, mode, AF level, S-meter read) and power off worked as with Icom's
   program; other functions that need DSP answers (TX, the band scope, DV, decoders, adjust
   mode) were not tried and need more of the protocol (sharc.md 4, dsp_mock.md).

With the DSP halted (section 8) the CPU's reads get no new words; fw 1.40 keeps running.

## 6. The codecs (AK4951, I2C address 0x12)

| Codec | TWI pins (SRU2) | A/D | D/A |
|---|---|---|---|
| IC251 | SCL/SDAT = DPI_P13/P14 (`SRU2_PBEN2 = 0x925000`) | MIC jack (DAR_MIC1 R) | speaker / phones (DAX_DET1 L) |
| IC301 | SCL2/SDAT2 = DPI_P10/P11 | USB MOD R, BT mic L (DAR_MIC2) | USB AF R, BT AF L (DAX_DET2) |

TWI master: `TWIDIV = 0x6464`, `TWIMITR = 0x94`, `TWIMADDR = 0x12`, two bytes (register, value)
in TXTWI8, `TWIMCTL = 0x81`, wait for MCOM in TWIIRPTL. Icom's settings for IC251 (the examples
write the same): 00h = C7 (power: PMDAC, PMADL/R, PMVCM, PMPFIL), 01h = 03, 02h = 87, 04h = E4,
05h = 5B (PLL from MCKI), 06h = 0B (48 kHz), 0Dh/0Eh = 91 (input volume 0 dB), 12h = 80, 13h/14h =
18 (output volume 0 dB). The model applies power, input / output volume, mic gain and the
speaker gain to the streams (sharc_core.md 7.3; an AK4951 model of its own is being written in
parallel); a codec the program never configures is unity. The codecs' PDN pins are FLAG11/12
(high = running).

## 7. Assembler, disassembler, build

`tools/sharc/sasm.py` is a small assembler for the 48-bit ISA (the 21478 runs ISA code; VISA
needs ADI's tools). One instruction per line (or per `;`), comments `#` or `//`, labels `name:`.
The full list is in its docstring; in short:

| Form | Example |
|---|---|
| register load / move | `R0 = 0x14`, `F1 = 0.25`, `I4 = R9`, `FLAGS = R0`, `LCNTR = R5, DO end UNTIL LCE` |
| memory | `R0 = DM(0x800)`, `DM(TXSP2B) = R0`, `F4 = DM(I1, M1)`, `F11 = DM(COSTAB, I4)`, `DM(0, I2) = F5`, `DM(I0, M6) = 0`, `R0 = DM(I1, M1) (LW)` |
| compute | `R2 = R4 AND R1`, `F3 = F1 * F12`, `F0 = FLOAT R0 BY R8`, `R0 = FIX F0 BY R8`, `F6 = RECIPS F5`, `F0 = CLIP F0 BY F4`, `R9 = LSHIFT R10 BY -24`, `COMP(F1, F2)` |
| parallel | `F8 = F0 * F4, F12 = F8 + F12` (multifunction), `F1 = F2 + F3, DM(I0, M1) = F4` (compute + move), `F8 = F0 * F4, F12 = F8 + F12, F0 = DM(I0, M0), F4 = PM(I8, M8)` (type 1) |
| flow | `IF EQ JUMP x`, `CALL x (DB)`, `IF LT RTS`, `RTI`, `IDLE`, `DO end UNTIL LCE`, `BIT SET MODE1 0x1000`, `MODIFY(I2, 2)` |
| directives | `.org`, `.entry`, `.equ`, `.data ADDR` + `.word` / `.float` / `.zero N`, `.vector N, label`, `.include "file"`, `.op` (raw word), `.visa ADDR` (the following instructions are VISA code at short-word ADDR, each in its 48-bit form; not types 6 / 10 / 16) |

Pitfall: `Fn` and `Rn` are the same register (`F11 = DM(..)` overwrites R11).

- `tools/sharc/mkldr.py prog.asm -o prog.ldr [--image dsp.image.bin prog_ic553.bin]` builds the
  boot stream (section 4) and checks it with `fwimg.ldr_parse`; `--image` also writes the whole
  IC553 image (for `RZA1H_IFDSP_IMAGE`).
- `tools/sharc/examples/build.sh` builds both examples (in the rza1h-dev container).
- `tools/sharc/sdis.py` disassembles ISA and VISA (`sdis.py prog.sht`, or `dis(op, length, pc)`
  from Python; the debugger panel uses it). It decodes all 23 568 instructions of Icom's program
  and `tools/sharc/sdis_check.py` checks that every word `sasm.py` writes (hwtest programs and
  examples) disassembles to text that assembles back to the same word.
- `tools/sharc/sharc_run` (standalone model, `sharc_hw.py --build` compiles it): `--image X
  --rom-boot --stop-pc 0x8C100` runs the boot through the kernel; `--image X --cpu` boots HLE and
  runs a model of the CPU's link; `--tone HZ:DB` feeds a complex tone into DFR_RXIF; `--txdump
  NET:FILE` records a board net (NET = Icom slot sp*2+ch, e.g. 5 = DAX_DET1);
  `tools/sharc/examples/demod_check.py` uses these to check the demodulators in seconds.

## 8. Debugger

GDB has no SHARC target, so the DSP has its own debugger in the emulator (sharc.c, QOM
`/machine/dspdbg`) and a panel on the live page (**IF-DSP debugger**, below the Firmware panel;
it polls only while open).

**Page**: Halt / Continue / Step / Step N; "halt at DSP reset" (kept across restarts: the core
stops at its first instruction whenever the CPU releases the DSP reset, so a new image can be
debugged from the start); breakpoints on a PC (type an address, or click a disassembly line);
watchpoints on a data address and length, read / write / both; the disassembly around the PC or
any address (VISA resynchronised backwards from the PC); registers R0-15 and S0-15 (PEy; hex or
float), I/M/L/B 0-15, PC, PC stack, loop stack, LCNTR/CURLCNTR, ASTATX/Y, STKYX/Y, MODE1/2, MMASK,
IRPTL/IMASK/IMASKP/LIRPTL, FLAGS, USTAT1-4, PX, MR registers, timer, SYSCTL; click a value to
change it; memory view (32 / 16 / 48-bit, hex or float), click a word to change it. Numbers typed
into the panel are hex (a trailing `d` or a minus sign = decimal; `1.5f` = a float for R/S).

**QMP** (what the page uses):

```
qom-set /machine/dspdbg cmd "<command>"     then  qom-get /machine/dspdbg reply   -> JSON
qom-get /machine/dspdbg status | regs                                              -> JSON
commands: halt | cont | step [N] | bp add ADDR | bp del ADDR | bp clear
          wp add ADDR [LEN] [r|w|rw] | wp del ADDR | wp clear | halt-on-reset 0|1
          mem ADDR N [w16|w32|w48] | wmem ADDR V [V ...] [w16|w32|w48] | setreg NAME V
          code ADDR N            (N instructions: [pc, length, 48-bit MSB-aligned opcode])
status: state (running / halted / stepping / reset / fault), reason (halt / breakpoint /
        watchpoint / step / reset), pc, hit_pc, hit_addr, hit_rw, cycles, insns, idle, bp, wp,
        halted_for_ns, halt_on_reset
```

`RZA1H_SHARC_DBG_HALT_RESET=1` sets halt-on-reset at start. Example (tools/tests/sharc_dbg.py):
`bp add 0x8C120`, `cont`, poll `status` until `halted`, `regs`, `step 3`, `cont`.

**Semantics**:
- Halt stops the core only (an emulator halt on the chip [G]): the DSP clock keeps counting, the
  IOP, DMA and SPORT frames run on, interrupts latch in IRPTL and are taken after `cont`; the core
  timer stops. Core-driven SPORTs underrun (the speaker gets the last words again), chained DMA
  keeps cycling its buffers, the CPU's link gets no new replies. QEMU and the main CPU go on.
- Step N runs N instructions (an interrupt taken on the way is entered: the step stops inside the
  handler). A step that starts in IDLE completes when the next interrupt wakes the core.
- A breakpoint hits before the instruction at its PC executes; after `cont` from a breakpoint the
  same PC does not hit again until an instruction has run. A watchpoint hits on the instruction
  that accesses the address (its effective addresses are computed from the registers before it
  runs, the condition included); the DSP stops after that instruction, `hit_pc` / `hit_addr` /
  `hit_rw` name the access. A normal-word watch also catches the short / long-word aliases of
  the same RAM; DMA accesses are not seen; IOP registers can be watched (core accesses).
- `mem` on IOP registers shows the stored value (a core read could change state: RX buffers,
  read-to-clear latches); `wmem` there is a real register write. `wmem` into code is seen at once
  (the decoded instructions are invalidated).

**Cost**: with nothing set the DSP thread tests one flag per slice (where a slice already ends)
and runs `sharc_core_run` unchanged; determinism and speed are unchanged (section 10). With
breakpoints, watchpoints or a step pending it runs `sharc_core_run_dbg`, one instruction at a time
through the reference step (same results, slower). Measured with Icom's program
(tools/diag/dsp_dbg_speed.py, unpaced, 2026-11-23): detached 1.16x real time, a breakpoint set
0.48x, a watchpoint set 0.25x (every instruction's addresses are computed), detached again
1.15x (Icom's program executes 163 M instructions per second). dsp_radio executes 15.8 M per
second, so the radio stays above real time with breakpoints or watchpoints (1.5-1.7x). Reading the status or registers while the DSP runs takes the core between two slices.

## 9. The examples

| File | What it does |
|---|---|
| `boot_kernel.asm` | the SPI-slave boot kernel (section 4) |
| `ic705_dsp.inc` | board set-up as Icom's program leaves it (PMCTL, SYSCTL, FLAGS, SRU, SRU2, IC251 over TWI), the CPU link (SPIB receive by chained DMA into a 64-word ring, the request / reply / identity state machine, HSK0, the HSK1 boot handshake) |
| `dsp_min.asm` | board + link only, the core timer every 10 us, IDLE in between: the stock main firmware boots to the main screen and shows DSP Program 0.01 on the Version screen; no audio |
| `dsp_radio.asm` | a small receiver: DFR_RXIF (SPORT4 A) -> demodulator by the CPU's mode word -> AGC -> AF level and squelch from the CPU -> speaker (SPORT2 B, IC251); S-meter and FM noise words in the status reply |
| `gen_tables.py` | the 8th-order Butterworth 1.5 kHz low pass (4 biquads) and the NCO cosine table |
| `build.sh`, `demod_check.py` | build; standalone demodulator check |

dsp_radio's demodulators, all in float on PEx, one interrupt per 48 kHz frame:
- USB / LSB: Weaver: shift the baseband by -/+1500 Hz (NCO from a 256-entry cosine table), low
  pass 1.5 kHz (both channels), shift back and take the real part: audio 0-3 kHz, the other
  sideband down by the low pass (about 35 dB for a 1 kHz tone, more above);
- CW / CW-R: no first shift, low pass, then the carrier moved to +/-600 Hz (the beat note; the CPU
  tunes the DDC to the carrier frequency in CW);
- AM: |z| of the low-passed baseband (RSQRTS seed + two Newton steps), the DC (carrier) removed;
- FM / DV: (x' x conjugate) phase discriminator on the whole band (RECIPS + Newton);
- other modes: the I channel as it comes (pass-through);
- AGC: envelope with fast attack / 0.4 s decay, gain = 0.25 / envelope; then AF level squared and
  the squelch gate; S-meter every 10 ms from the averaged IF power (log2 from LOGB + MANT).

On the live page: Firmware panel, IF-DSP Upload `dsp_radio.ldr`; switch the radio on (stock main
firmware); the "Station at the antenna" row: e.g. USB station or carrier 1 kHz above the dial at
S9 is a 1 kHz tone in the page's audio; switch the radio to AM / FM / CW with a matching station.
The S-meter moves with the station level. `dsp_min.ldr` boots the same radio without audio.

Measured (tools/tests/sharc_custom_dsp.py, stock fw 1.40, 14.100 MHz, speaker stream): USB
carrier +1000 / +1700 Hz -> 1000 / 1700 Hz tone, LSB -1200 Hz -> 1200 Hz, CW at the dial -> 600
Hz, AM and FM with a 1 kHz tone -> 1000 Hz, each a clean tone at -24 dBFS (AF 150); CI-V S-meter
44 without signal, 166 at -50 dBm.

## 10. Tests and limits

| Test | Suite | Checks |
|---|---|---|
| `tools/tests/sharc_custom_dsp.py` | sharc | both examples with stock fw 1.40 in thread mode: main screen, version slab, link frames, every demodulator on the speaker stream, S-meter, debugger breakpoint / disassembly / step on the program's own code |
| `tools/tests/sharc_dbg.py` | sharc | the debugger on Icom's program: halt (time goes on, no instruction runs), registers, memory and register write, step, breakpoint, write and read watchpoints, `sdis` over the whole program |
| `tools/tests/sharc_dsp_tools.py` | sharcbm | without QEMU: build, sasm/sdis round trip, ROM boot through the kernel (no word lost), demodulators |

Regression of the debugger hooks (2026-11-23): `run_all.py --suite sharc,sharcbm` 17/17
(determinism:sharc and :thread included); speed with the debugger detached, `tools/sharc/rt_ab.sh`
(RX, scope, 8 screendumps/s, 60 virtual s), main 4a97754 against this branch, 4 interleaved
pairs at host load 11.0-12.3: real time main 0.985 / 0.963 / 1.005 / 0.983x (mean 0.984), branch
0.957 / 0.996 / 0.991 / 0.983x (mean 0.982); DSP run cpu 82.2 / 84.8 / 81.1 / 82.1 % against
85.2 / 82.7 / 83.5 / 83.7 %: within the per-pair spread.

Limits:
- No C compiler: assembly, ISA only (VISA and C need ADI's CrossCore tools; their `.ldr` output
  for SPI-slave boot loads the same way).
- The codec model applies gains only; an AK4951 model is in progress (section 6).
- Watchpoints do not see DMA; the halted DSP's DMA keeps running (as on the chip [G]).
- The FPGA's RX IF level (the DDC gain per band) is the emulator's calibration (sharc.c
  `sh_if_cal_db`); a program that needs absolute levels should calibrate like Icom's (opcode 0x27).
- `sasm.py` does not cover every ISA form (no conditional memory moves outside type 3, no
  bit-reverse / circular set-up helpers); `.op` takes a raw word for the rest.


