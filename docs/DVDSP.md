# DV-DSP (IC602, TMS320C5517) as a coprocessor - phase 1

Owner decision 2026-12-19: use the otherwise idle DV-DSP for our own code. Phase 1 = our own program on it, a working link to
the main CPU, and the means to measure its supply current (held in reset / idle / asleep / busy). **Nothing of this has run on
a radio yet**; everything below was run in the emulator (C55x core + C5517 peripheral model, the Unicorn rig of the product
firmware) and in the FPGA simulator. ICOM's DV program (IC553 region 0) is never run: see section 3.

"SM pNN" = PDF page of `IC-705_SM.pdf` (read with `tools/smview.sh`); [D] = TI document (`sprs727` data manual, `spruh16` TRM,
`sprabp1` boot loader note); [RE] = a register value read from ICOM's program (data, no code); [G] = guess.

## 1. Hardware facts

| What | Fact | Source |
|---|---|---|
| Core supply | DV1R3V from IC601 XC6221B132GR (1.3 V LDO) fed by 1R8V; **CE (pin 3) is tied to VIN (pin 4)**: the LDO is always on while 1R8V is | SM p84 (crop 150 370 230 260) |
| DSP_LDO_EN | high (D12 on the 3R3V side): the internal DSP LDO is off, CVDD comes from DV1R3V | SM p84, [D] sprs727 D12 |
| Power switch | **none of its own.** 1R8V (IC501) and 3R3V hang on PWRS (P7_15) with the FPGA and the IF-DSP (docs/DSP_FPGA_BOOT.md 4). DSP_PD does NOT switch power | SM p80, p83, p84 |
| DSP_PD (P7_14) | goes to INT0 (C6) and, through R625 22R (net DSP_PDP), to GP16 (N9). A plain interrupt / input: our program uses it as wake-up (INT0 falling edge) and link abort (GP16 level) | SM p84 (top-row crop 420 120 280 200), p85 |
| Reset | DRESDD (P4_8) -> R632 22R -> RESET (D6); R631 47k pull-up: CPU pin as input = running, driven low = reset | SM p84 |
| Clock | CLKIN (A8) = MCLK from the FPGA (12.288 MHz, our design `mclk_gen.v`); CLK_SEL (C7) high through CP614 (0R), the USB oscillator unused (USB_MXI to VSS, USB_MXO open) -> no clock without a configured FPGA | SM p84, fpga/SPEC.md 4.1 |
| Boot-mode straps | EM_A20 R641 100k to GND = 0; EM_A19 (G4) R639 100k to DVDDEMIF = 1; EM_A18 (G2) R638 to GND = 0; EM_A17 (F2) R637 100k to 3R3V = 1; EM_A16 (E2) R635 to 3R3V = 1; EM_A15 (N1) R629 100k to GND = 0. **BootMode[5:0] = 010110**: [5:4] = 01 = CLKIN 12.00 / 12.288 MHz, [3:0] = 0110 = **SPI 16/24-bit address boot, SPI_CLK < 10 MHz**, on SPI_CS0 | SM p84 (crops 420 630 280 150, 605 690 45 60, 690 500 140 60), [D] sprs727 Table 6-33 |
| Boot SPI | the C5517 is the SPI **master** on SPI_CLK (N3) = RBT_CK_DV, SPI_CS0 (P4) = RBT_CS_DV, SPI_TX (N6) = RBT_DO_DV, SPI_RX (P6) = RBT_DI_DV (R622..R627 10R); these nets go to the FPGA only (balls B12 / A12 / B13 / A13). IC553 is reachable only through the FPGA | SM p84, p83, fpga/SPEC.md 1 |
| Link to the main CPU | McSPI slave on serial port 1 (EBSR SP1MODE 01): McSPI_CS0 (L14) = DSP_STB, McSPI_CLK (M13) = DSP_CK, McSPI_SIMO (M14) = DSP_SO, McSPI_SOMI (M12) = DSP_SI (R628 22R array). CPU side RSPI0, P2_12..15 alternative 2 | SM p84, p85 |
| Handshake lines | GP15 (P9) -> R621 22R -> DSP_REQ -> P3_8; GP17 (P10) -> R620 -> DSP_DEMP -> P3_7; 100k pull-downs at the CPU side | SM p84, p85 |
| Link rate | McSPI slave: 22 MHz max at CVDD 1.3 V (14 MHz at 1.05 V) [D sprs727 Table 5-39]. RSPI0 bit rate = 64 MHz / (2 (SPBR + 1) 2^BRDV): ICOM's set-up (SPBR 3, SPCMD0 0xE78C, BRDV 3) is **1 Mbit/s**; ours 8 Mbit/s (SPBR 3, BRDV 0) = the default and the maximum: radio run 4 clean at 1 / 4 / 8, CRC errors at 16 (SPBR 1); 10.67 (SPBR 2) is selectable as a bounded test | [D], [RE] FUN_20200368 |
| CPU speed | **175 MHz max at CVDD 1.3 V** (200 MHz needs 1.4 V); DV1R3V is 1.3 V. We run ICOM's own setting since 1.2: 122.8 MHz = 12.288 / 3 x 59.96 / 2 (PICR 2, PMR 3AF6, VCO 245.6 MHz in 125..625, PLLIN 4.096 MHz in 1.7..6.79) [RE + D]; option 98.304 MHz (PMR 2F00). 1.0 / 1.1 ran 196.608 MHz: out of spec (radio run 2 hung) | [D] sprs727 1 / 5.2, spruh16 1.4.4 |
| SHARC link | I2S0 (serial port 0): MMC0_D0 / I2S0_DX = DDR_DVO, MMC0_D1 / I2S0_RX = DDX_DVI (to / from the IF-DSP), MMC0_CLK = BCLK, MMC0_CMD = FRM from the FPGA. Phase 1 leaves serial port 0 as GPIO inputs (EBSR SP0MODE 10): nothing driven | SM p84, p81 |
| Not connected | USB, I2S2 / UART (test pads CP601..CP606 only), EMIF | SM p84 |

## 2. Power states and what to expect

| State | How | Expected current (CVDD from DV1R3V; [G], no TI figure in sprs727 5.3.1: it points to SPRABV3, not available) |
|---|---|---|
| held in reset | default: DRESDD driven low (power-on, every receiver start, `dvdsp off`) | core leakage + the PLL bypassed at 12.288 MHz: a few mA |
| idle (command loop) | `dvdsp on`: the program polls the link at 122.8 MHz | the CPU runs flat out: tens of mA at 1.3 V |
| asleep | `dvdsp sleep`: IDLE with CPU / DPORT / XPORT / IPORT / MPORT / HWA idle, every peripheral clock gated, until INT0 | below "idle"; the PLL keeps running (wake-up without the 4 ms lock time) |
| busy | `dvdsp busy <ms>`: single-cycle MAC loop (RPT) | above "idle" (MAC unit active) |

The model shows the sleep is real (99.8 % idle cycles while asleep). The numbers on the radio are measured by the
coordinator (section 7).

## 3. Boot path (and why)

Constraint: ICOM's DV program sits in IC553 region 0 and must never run; IC553 must not be written. The straps fix the boot
mode to "SPI master reads a serial flash on SPI_CS0", and those nets end at the FPGA, which is our own design. So:

**The FPGA answers the boot ROM like a serial flash, from a RAM that the main CPU fills** (`fpga/rtl/dvboot.v`, image
**OWN21E** = OWN18T + this buffer, TX build; OWN21D in 20261219v02):

- CPU words on RSPI3 (our own opcodes, strict commit like A7 / A8 / AA; **`AD` / `AE` since OWN22A** (fw 20261219v07: AB / AC are the wide IQ words of OWN20W), AB / AC in OWN21D / OWN21E): `AD 0f 00 00` (f bit 0 = serve, bit 1 = clear the
  counters), `AE 0a aa dd` (one byte dd at address aaa; ignored while serving). 4 KiB, 4 M9K. OWN21D's `AC d0 d1 d2` at an
  auto-incremented address was not idempotent: `ifd_put` sends a word a second time when HSK0 rises under it (the panorama
  frames run all the time), and one repeated word shifted the rest of the image.
- C5517 side: READ 03 (+24-bit address), FAST READ 0B, RDSR 05; beyond the buffer reads 00; clocked by RBT_CK_DV itself (no
  synchroniser in a ~54 ns half period), MISO changes only after falling edges; SPI mode 0 and 3.
- **Route 3 (stock boot select `02 00 00 30`) no longer connects IC553 to the C5517** (boot_ctrl.v): the C5517 can only ever
  see the FPGA's buffer. Route 3 also serves the buffer (stock-compatible), the firmware does not use it.
- Debug words of the A9 read-out (OWN21E): 50 bytes sent to the C5517, 51 sum of the written addresses, 52 / 53 / 54 command +
  address of the last / second / first SPI frame with >= 32 clocks, 55 RBT_CS_DV falls / frames >= 8 clocks, 56 bytes written
  + their sum, 57 serving / last command / bytes sent, 58 last READ address, 59 RBT_CK_DV rising edges; word 14 = MCLK edges.

The firmware (`rtcore/dvdsp.c`, `dvdsp on`): checks that the receiver runs (MCLK and the buffer live in the FPGA) and that the
running FPGA is this release's (OWN21E), checks the built-in program (CRC-32 / length / 09AA), writes it with `AD 02 0000`
and one `AE` word per byte, each sent exactly once (`rx_fpga_word` -> `ifd_put_once`, HSK0 flow control, guard `rx_allowed`:
AD / AE only; our IF-DSP drops both opcodes), **reads the FPGA's count, byte sum and address sum back (A9 read-out,
`mb_dbg_read`) and releases nothing unless they match the image**, then `AD 01 0000`, releases DRESDD, waits for RDY
(DSP_DEMP), switches serving off (`AD 00 0000`), sends HELLO.

Start signature of the program (1.2) on DSP_REQ, watched by the firmware from the reset release on (every change with its
time) and, when RDY does not come within 1.5 s, decoded over 100 ms more:
- HIGH right after entry (first instructions) - LOW during the 4 ms PLL lock wait (bypass, 12.288 MHz) - HIGH again right after
  the switch to the PLL, held ~1 ms - LOW with RDY high in the command loop. On success the console prints the changes
  (e.g. `H@201ms L@202ms H@206ms`).
- Stuck: never high = never started; high, never low = stuck before the lock wait; high then low for good = died at the switch to
  the PLL; high, low, high for good = alive at the PLL clock, stuck after it (timer / McSPI).
- Blink codes (N pulses of 1000 cycles, a gap of 20 000 cycles, for ever, RDY low): 1 code self-check failed, 2 the peripheral
  reset PRCR did not end (20 000 polls), 3 the McSPI soft reset did not end (20 000 polls of SYSSTATUS.RESETDONE).
GP15 has its internal pull-down at reset and R675 100k to GND (SM p84): a high REQ is always driven by the C5517. On a failure
the console prints the FPGA words as well; `dvdsp diag` prints them on demand, twice 100 ms apart (MCLK, RBT_CK_DV counting?).

### 3.1 Boot ROM facts, re-checked 2026-12-19 after the first radio run

| Fact | Source | Our image / FPGA |
|---|---|---|
| Boot mode 0110: SPI 16- or 24-bit address boot on SPI_CS0, SPI_CLK < 10 MHz; the ROM tries 16-bit EEPROM addressing, then 24-bit flash | [D] sprs727 Table 6-33, sprabp1 2.2.3 / 2.2.4, sprabl7 2.2 (order 16-bit, then 24-bit) | dvboot answers like a 24-bit flash, as IC553 does for ICOM's boot: the 16-bit attempt reads FF + data from a shifted address and fails, then 24-bit |
| Waveform: opcode 03, 3 address bytes, data from the falling edge after clock 31, MSB first, SCK idles low (mode 0), no extra clocks | [D] sprabl7 Figure 1 | as modelled (tb_dvboot: mode 0 and 3) |
| Image: 09AA, 32-bit entry (byte address), register-configuration count, (address, value) pairs (FFFF = delay), sections (count, 32-bit word address, data padded to a multiple of 4 words incl. count + address), 0 | [D] sprabp1 Table 3 | as built |
| **Register-configuration count: valid 1 .. 65535** | [D] sprabp1 Table 3 | **1.0 had 0** - if the ROM loops do-while it takes 65536 pairs, i.e. our code bytes as I/O register writes (GPIO / EBSR / PLL) and then finds no sections: no program, random pin states (REQ high is possible). ICOM's IC553 table has 9 entries (EBSR, CCR2, PCR, PMR, PICR, PODCR, delay C000, CCR2) [RE: its first 48 bytes]. **1.1 has one entry: delay 0x0010** |
| Clock: CLK_SEL = 1, CLKIN 12.288 MHz; the ROM runs the PLL x 3 while it tries SPI; > 200 ms from reset to the program | [D] sprabp1 2.1, Figure 1 | MCLK = FPGA PLL output, runs whenever the FPGA is configured (the receiver works = MCLK runs); `dvdsp diag` shows its edges per 100 ms |
| Reset: RESETN low >= a few CLKIN cycles; MCLK present before the release | [D] sprs727 5.7.3, sprabp1 Figure 1 | DRESDD is low from the FPGA configuration on (idle set), MCLK runs from the configuration: seconds before the release |
| GP pins: the ROM needs none in SPI mode; GP15 / GP17 have internal pull-downs at reset | [D] sprs727 4.x pin table | - |

Rejected: (a) writing IC553 (forbidden in this phase, and region 0 is ICOM's); (b) the CPU's RSPI4 as an SPI slave on the RBT
wires with IC553 put into deep power-down - the flash shares those wires, a flash that did not sleep would drive SO against
the CPU and serve ICOM's code; (c) another boot mode: the straps are resistors only, nothing can change them.

## 4. Toolchain

TI's C5500 code generation tools were approved for download, but the download was refused (the TI server answered 403 to a
plain request; the retry was blocked by this session's permission check), so per the brief: **our own assembler**. The program
`dsp-dv/dvapp.py` is written with a small instruction subset on top of the project's table-driven C55x assembler
(`dsp-dv/tools/c55x/c55asm.py`, rows of TI SWPU067 Table 6-1). Safety nets: every row used is one that ICOM's TI-compiled DV
program uses (so the C55x model has executed that encoding on real compiler output; `dsp-dv/tools/lstcheck.py` fails the
build otherwise), and the build disassembles the image with the model's own decoder and checks every instruction against
the intended row (`build/dvdsp/dvapp.lst`). The c55asm bug found on the way (a field letter that also occurs in `SHIFTW` is
counted twice: `SFTL ACx, #SHIFTW, ACy`) is worked around in `dvapp.py` and caught by that check.

Sources copied from the emulator repository (705-qemu `qemu-machine/src/c55x_*`, `tools/c55x/c55asm.py`,
`c55x_opcodes.txt`), unmodified, hashes in `dsp-dv/PROVENANCE.sha256`. Build (Docker, gcc:13): `dsp-dv/build.sh` ->
`build/dvdsp/dvapp.bin` (1.3: 2874 bytes, CRC-32 b9f8ed31; 1.2 2874 / df91b282, 1.1 2714 / 69f11d93, 1.0 2702 / ce916a97), `dvsim` (runner), listing; `--install` copies the image to
`main/firmware/images/O705DV13.BIN`; the build then checks that copy is byte-identical (reproducible).

## 4a. Program and link protocol

Frames both ways: `A5 type seq lenlo lenhi payload crclo crchi`, CRC-16/CCITT-FALSE (poly 1021, init FFFF) over type..payload,
payload <= 4096. The reply has the request's seq and type | 80. **Since program 1.3 a reply starts `A5 5A`**, and the CPU scans for it
after at most 6 stale bytes: the C5517's McSPI slave shifts out what its shift register took at the end of the PREVIOUS word, so the
first byte of every reply is old (radio run 3 read `00 a5 81 03 28`; the C55x model sent TX at the exchange itself - dvsim now
models the one-word pipeline on MISO, `DVSIM_NOLATENCY=1` turns it off; test `latency`). The CPU keeps SSL asserted (SSLKP) for
the whole reply.

| Type | Request payload | Reply |
|---|---|---|
| 01 HELLO | - | 81: version text (24, "open705-dv 1.0 20261219"), max payload u16, clock mode u16, timer u32, frames u32, CRC errors u16, other errors u16 |
| 02 ECHO | n bytes | 82: the same n bytes |
| 03 BUSY | n u16, k u16 | 83: timer before / after (u32, SYSCLK / 2 ticks), MAC result u32 (n x RPT k: MAC) |
| 04 TIME | - | 84: timer u32, clock mode u16 |
| 05 SLEEP | - | 85, then IDLE until INT0 |
| 06 CLOCK | mode u16 (1 = 98.304, 2 = 122.8 MHz) | 86: mode |
| - | bad CRC / length / type / mode | 7F: code (1 CRC, 2 length, 3 type, 4 mode), type, lenlo, lenhi |

Handshake: RDY (GP17 on DSP_DEMP) high = the DSP waits in its command loop: the CPU clocks the whole request in one SSL
assertion. REQ (GP15 on DSP_REQ) high = the reply waits: the CPU clocks 5 header bytes, then len + 2 (FF out). The DSP feeds
the McSPI transmit register byte by byte (polling, ~0.15 us per byte at 122.8 MHz against 0.5 us per byte at 16 Mbit/s).
DSP_PD high (20 us) = abort: the DSP drops a half frame and returns to the command loop; the same pulse wakes it from SLEEP.
McSPI set-up = ICOM's [RE]: slave, CH0CONF U 01 / L 03C3 (8-bit words, POL = PHA = 1, CS active low, receive line 0, no
transmit on line 0); RSPI0 = stock SPCMD0 with BRDV 0 (mode 0 master into a mode 3 slave, as stock).

## 5. Main-CPU side (`main/firmware/rtcore/dvdsp.c`)

Console `dvdsp on [Mbit/s] | off | status | ping | bench [bytes] [n] | busy <ms> | sleep | wake | clock 98|122 | rate N`.
`busy` returns at once; `dvdsp_poll()` in the main loop collects the reply. `dvdsp_poll()` also notices a receiver restart
(the idle set drives DRESDD low): state back to off. TX_BUILD=0 images (FPGA OWN18) refuse `dvdsp on`.

## 6. Results in simulation

C55x model alone (`emu/dvdsp/test_dvdsp_sim.py`, 11 cases PASS): boot through the ROM model in 200 ms + 4.9 ms (self-check
0.8 ms + PLL lock 4 ms) to RDY; echo of 0..4096 random bytes intact at 8 and 16 Mbit/s; one 4096-byte echo round trip
10.5 ms at 8 Mbit/s (389 kB/s each way), 5.9 ms at 16 Mbit/s (693 kB/s each way), 7.2 ms at 98 MHz core / 16 Mbit/s; BUSY
300 000 MACs in 302 736 cycles, result exact; sleep 99.8 % idle cycles; error frames, abort, self-check, empty buffer = no boot.

Firmware in the emulator (`emu/fw/test_fw_dvdsp.py`, suite `fw-dvdsp`, 14 cases PASS; 20261219v02 figures, v04: `dvdsp on` 1.10 s with 2714 single-byte words + the FPGA check): `dvdsp on` 0.50 s (901 RSPI3
words + boot), reset release -> RDY 205 ms, HELLO round trip 287 us; echo throughput with the firmware's polled 8-byte
RSPI0 FIFO: 122 / 161 / 193 kB/s each way at 4 / 8 / 16 Mbit/s (4096-byte echo 25 ms at 8 Mbit/s; 1000 x 1000-byte echoes
without one bad byte); `busy 40` = 7 920 000 MACs in 7 921 224 DSP cycles, collected by the main loop; asleep 99.95 % idle
cycles; a flipped bit is caught by the CRC, the abort pulse recovers the link; a receiver restart and `off` return the C5517
to reset. Firmware CPU overhead per byte, not the DSP, limits the rate (phase 2: DMA on both sides).

FPGA budget (Quartus 25.1 Lite, TX image): OWN21E 23 209 LE (94 %), 36 / 66 M9K (OWN21D 23 027), against the HEAD baseline rebuilt
bit-identical to OWN18T: 22 602 LE (92 %), 32 M9K -> **+607 LE, +4 M9K** (OWN21D: +425); timing met (OWN21E clk64 setup slack 1.92 ns, hold 0.23 ns; rbt_ck_dv
13.8 ns at 20 MHz).

FPGA (`fpga/sim/test_dvboot.py`, 17 checks PASS; the whole `sim/run_all.sh` PASS incl. test_link with the new version word):
the real image read back byte for byte in SPI mode 0 and 3 at 9.2 MHz, FAST READ at 20 MHz, writes locked while serving,
split words rejected, IC553 nets never driven in route 3.

## 7. Radio test plan (for the coordinator, with the owner present; NOT executed by this work)

### 7.0 Radio run 1 (2026-12-19, fw 20261219v02, OWN21D) and what changed for 20261219v04 (OWN21E)

Result: OWN21D loaded, receiver normal; `dvdsp on` -> "no RDY within 1.5 s ... (DSP_REQ 1)", afterwards REQ 0 with the reset held.
REQ 1 cannot come from the pull-downs (GP15 internal pull-down + R675): the C5517 drove GP15. Two defects found in the image /
the load path that each explain it, both fixed in 20261219v04: (1) the boot table's register-configuration count was 0
(valid range 1 .. 65535: section 3.1); (2) OWN21D's auto-incrementing AC word was not idempotent and `ifd_put` resends a word
when HSK0 rises under it (panorama frames), shifting the image. v04 verifies the buffer in the FPGA before it releases the
reset, prints the C5517's start signature and the FPGA's SPI words on every failure, and has `dvdsp diag`.

### 7.1 Steps for 20261219v04 (OWN21E + O705DV11)

1. Install `OPEN705_20261219v04.FWM`; receiver running. `ver`; `dvdsp status` -> "off (C5517 held in reset)".
   The RX start log line must read "open705 FPGA OWN21E 390107 bytes crc32 743e58e1".
2. `dvdsp diag` -> VERSION 46441608, "in 100 ms: MCLK +1228800" (+-1 %), RBT_CK_DV rises 0 (nothing booted yet).
3. `dvdsp on`. Expected: "up: 'open705-dv 1.1 20261219', boot ~205 ms ... 2714 FPGA words (verified in the FPGA), link 8 Mbit/s".
   Otherwise send the whole output; it says which case it is:
   - "FAILED (C5517 kept in reset): FPGA buffer check ..." -> the RSPI3 words did not arrive as sent (nothing was run);
   - "REQ and RDY low: never started" + FPGA words: RBT_CK_DV rises 0 = the C5517 never clocked its SPI (no boot ROM run:
     clock / reset / straps); rises > 0 with frame headers = it read: compare first / second / last header (expect
     03000000 for the 24-bit read; a 16-bit probe shows 03 0000 xx) and "bytes sent" (expect >= 2714 + the probe);
   - "REQ toggles: self-check FAILED" = it read and ran our program, but the code in RAM differs (boot table parsing);
   - "REQ steady high" = our program started and hangs in its set-up (PLL / McSPI).
   Then `dvdsp diag` once more and send it.
4. If up: `dvdsp ping`, `dvdsp bench 4096 20`, `dvdsp rate 16`, `dvdsp bench 4096 20`, `dvdsp rate 8`.
5. Power (bench supply with mA resolution): I_reset (before step 3 or after `dvdsp off`), I_idle (up), `dvdsp sleep` -> I_sleep,
   `dvdsp wake`, `dvdsp busy 15000` -> I_busy during the 15 s, then `dvdsp status` ("busy 1 done: ~2.95e9 cycles ... ~15000
   ms": timer 1 against the CPU clock checks the PLL at 196.6 MHz). Optionally `dvdsp clock 98` and again idle / busy.
6. `dvdsp off` -> current back to I_reset; receiver audio / S-meter unaffected throughout. `rx restart` with the DSP up ->
   `dvdsp status` = off.
Expected order: I_reset < I_sleep < I_idle < I_busy; differences of a few to some tens of mA at 1.8 V, i.e. small at 13.8 V
(LDO from 1R8V, 1R8V from a switcher): measure each state twice, alternating, to beat drift.

### 7.2 Radio run 2 (fw 20261219v04, OWN21E, program 1.1) and what changed for 20261219v06 (program 1.2)

Result: buffer verified (2714 bytes, sums right); the C5517's boot ROM read the WHOLE table: 349 CS falls, 345 frames, 3060
bytes sent, first and second header `03000000`, last `03000a98` = the closing zero word at 2712 of the 2714-byte image (the ROM
reads in short READ frames, ~9 bytes each, 24-bit addresses from the start - no 16-bit probe frame was seen). Then REQ high,
steady, no RDY. Reading: the ROM found 09AA, parsed to the end and jumped; program 1.1 drives REQ high as its first I/O write
and only toggles it on a self-check failure, and GP15 is a GPIO input with its pull-down after reset - so it is our program,
past its self-check, stuck somewhere in its set-up (1.1 kept REQ high through all of it). Candidates, all addressed in 1.2:
- **the clock: 1.1 switched to 196.608 MHz; a 1.3 V core is specified for 175 MHz** (sprs727 1 / 5.2; 200 MHz needs CVDD 1.4 V)
  - and the measured MCLK +1.3 % made it 199 MHz. 1.2 uses ICOM's own, silicon-proven values (PICR 2, PMR 3AF6: 122.8 MHz,
  VCO 245.6 MHz) in ICOM's order (PLLBYP cleared, PLLRST alone, PMR / PICR / PODCR, PCR 0, ~50 000 cycles, SYSCLKSEL) [RE];
- a clock-stop request left by the ROM (it idles every peripheral before the jump): the McSPI soft reset would never end. 1.2
  clears CLKSTOP1 / CLKSTOP2 after PCGCR1 / PCGCR2, as ICOM's program does [RE 017f11..017f21];
- unbounded waits (PRCR, McSPI RESETDONE): now bounded, with blink codes 2 / 3.
The C5517 tolerates the +1.3 % on CLKIN (122.8 -> 124.4 MHz, VCO 248.8 MHz: in range); the ROM only times its 200 ms with it.

### 7.3 Steps for 20261219v06 (OWN21E unchanged + O705DV12)

1. Install `OPEN705_20261219v06.FWM`, receiver running; `dvdsp status` -> off; `dvdsp diag` -> VERSION 46441608, RBT_CK_DV
   rises 0 (or the count of run 2 after a warm restart - the FPGA keeps counting until it is reconfigured).
2. `dvdsp on`. Expected: "up: 'open705-dv 1.2 20261219' ... (verified in the FPGA)" and a line "REQ start signature:
   H@~200ms L@+1ms H@+4ms" (entered, lock wait, alive at 122.8 MHz). Otherwise the answer names the stage:
   "never started" / "stuck before the PLL lock wait" / "died at the switch to the PLL" / "alive at the PLL clock, stuck after
   it" / "blink code N" - send the whole output and a `dvdsp diag`.
3. If up: `dvdsp ping`, `dvdsp bench 4096 20`, `dvdsp rate 16`, `dvdsp bench 4096 20`, `dvdsp rate 8`.
4. `dvdsp busy 15000` -> `dvdsp status`: about 1.84e9 cycles in about 15000 ms (= 122.8 MHz; the DSP's timer 1 against the
   CPU clock); `dvdsp clock 98`, `dvdsp ping`, `dvdsp clock 122`.
5. Power as in 7.1 step 5 (I_reset, I_idle, I_sleep, I_busy), then `dvdsp off`, `rx restart` with the DSP up -> off.

### 7.4 Radio run 3 (fw 20261219v06, program 1.2) and what changed for 20261219v08 (program 1.3)

Result: the program booted and reached its command loop (RDY; boot 211 ms), but every HELLO failed with "bad reply header 00 a5
81 03 28": the reply one byte late (the McSPI slave latency, 4a). Fixed on both sides: the DSP sends `A5 5A` before the header,
the CPU skips stale bytes until `A5 5A` (at most 6) within one SSL assertion; dvsim reproduces the latency, and the old reader
fails there exactly as on the radio. The console printed nothing for `dvdsp on`: for the seconds of the load and boot the
console's USB / WLAN link was not served. Now `dvdsp on` serves it (`dvdsp_pump`), writes every line of its answer into the RAM
log (`log`), and `dvdsp last` prints the last answer again.

### 7.5 Steps for 20261219v08 (OWN21E unchanged + O705DV13)

1. Install `OPEN705_20261219v08.FWM`, receiver running; `dvdsp status` -> off.
2. `dvdsp on`. Expected: "up: 'open705-dv 1.3 20261219' ... (verified in the FPGA)" and "REQ start signature: H@.. L@.. H@..".
   If the capture shows nothing: `dvdsp last` (and `log`). Send the whole output.
3. `dvdsp ping` (expect < 1 ms), `dvdsp status` (frames counting, CRC / link errors 0), `dvdsp bench 4096 20`, `dvdsp rate 16`,
   `dvdsp bench 4096 20`, `dvdsp rate 8`.
4. `dvdsp busy 15000` -> `dvdsp status`: about 1.84e9 cycles in about 15000 ms (122.8 MHz). `dvdsp clock 98`, `dvdsp ping`,
   `dvdsp clock 122`.
5. Power: I_reset (before `on` / after `off`), I_idle (up), `dvdsp sleep` -> I_sleep, `dvdsp wake`, I_busy during `dvdsp busy 15000`.
6. `dvdsp off`; `dvdsp on` again, then `rx restart` -> `dvdsp status` = off.

### 7.6 Radio run 4 (fw 20261219v08, OWN21E, program 1.3): success, and the follow-up

- `dvdsp last`: "up 'open705-dv 1.3 20261219', boot 212 ms, image 2874 bytes crc32 b9f8ed31 verified in the FPGA", REQ start
  signature H@206ms L@207ms H@211ms (entered, 4 ms lock wait, alive at 122.8 MHz).
- `dvdsp ping` 140 us (emulator: 287 us at the old clock).
- `dvdsp bench`, 0 bad at 64 / 256 / 1024 / 4096 bytes: 8 Mbit/s 168..191 kB/s each way (384 kB/s on the wire both ways),
  4 Mbit/s 113..128 kB/s, 1 Mbit/s 38..43 kB/s - close to the emulator's 161 kB/s at 8 Mbit/s (the CPU's polled FIFO limits).
- The first series (4096 x 20 at 8, then `rate 16` + bench) gave 18 CRC errors / 20 link errors, most likely all at 16 Mbit/s.
  Consequence (fw 20261219v10): 8 Mbit/s is the maximum; `rate 16` is gone, `rate 10` (SPBR 2 = 10.67 Mbit/s, the only step
  between 8 and 16) exists for a bounded test (`dvdsp rate 10`, `dvdsp bench 4096 50`, read the CRC / retry counters in
  `dvdsp status`). A reply or request damaged on the wire is now retried up to 2 times after the abort pulse (not SLEEP);
  `dvdsp status` shows retries and the stale bytes before the last reply's sync (1 expected).
- The `dvdsp on` answer still did not reach the capture directly; `dvdsp last` and `log` carry it.
- Not yet done (with the owner): `dvdsp busy 15000` / `clock 98` checks and the supply currents I_reset / I_idle / I_sleep /
  I_busy (7.1 step 5). Phase 1 is otherwise complete; phase 2 (section 8) waits for the owner's decision.

## 8. Phase 2+ (plan)

- Load programs larger than the 4 KiB buffer: a LOAD / EXEC command over the link (the boot image stays the loader);
  then DMA-driven McSPI for full 16 Mbit/s both ways.
- Offload candidates in this order: DVB-S Viterbi (k = 7, r = 1/2) + RS(204,188) for the DATV work; FT8 / JS8 LDPC
  (174, 91) belief propagation; multi-channel CW (Goertzel bank / FFT with the C5517's FFT accelerator HWAFFT); FFT for the
  scope from IQ.
- I2S0 to the SHARC (DDX_DVI / DDR_DVO) for sample streams without the main CPU (EBSR SP0MODE 01, as ICOM's program).
- Toolchain: if TI's CGT becomes available (manual download by the owner into /data/claude/open705-ti/), C for the
  algorithms; the own-assembler path stays for the boot / link layer.

## 9. Open risks

- Silicon timing of the boot ROM's SPI (exact clock, mode, number of reads, 16- vs 24-bit probing): modelled after a real
  serial flash (which works for ICOM's boot); the boot ROM model in the simulator reads once with 24-bit addressing.
- The C55x model and our assembler share one opcode table; mitigated by using only rows ICOM's compiled program uses and by
  the decoder cross-check, not eliminated.
- RDY / REQ polling latency and McSPI behaviour at 16 Mbit/s on hardware (mode 0 master / mode 3 slave as stock, but stock
  ran at 1 Mbit/s).
- IDLE behaviour with INTM: our sleep enables INT0 with INTM = 0 and an ISR (RETI), so it does not depend on the "wake with
  INTM = 1" rule the model assumes.
- OWN21D shares the device with OWN19T (RDS) / OWN20W (wide IQ, 97 % of the LEs): the buffer costs 4 M9K and little logic,
  but a merged image must be refitted.
