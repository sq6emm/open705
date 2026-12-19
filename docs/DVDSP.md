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
| Link rate | McSPI slave: 22 MHz max at CVDD 1.3 V (14 MHz at 1.05 V) [D sprs727 Table 5-39]. RSPI0 bit rate = 64 MHz / (2 (SPBR + 1) 2^BRDV): ICOM's set-up (SPBR 3, SPCMD0 0xE78C, BRDV 3) is **1 Mbit/s**; ours 8 Mbit/s by default, 16 Mbit/s allowed (SPBR 1) | [D], [RE] FUN_20200368 |
| CPU speed | 75..200 MHz; we run 196.608 MHz = 12.288 MHz / 2 x 64 / 2 (PICR RD 1, PMR 3F00, VCO 393.2 MHz inside 125..625 MHz) or 98.304 MHz | [D] sprs727 p1, spruh16 1.4.4 |
| SHARC link | I2S0 (serial port 0): MMC0_D0 / I2S0_DX = DDR_DVO, MMC0_D1 / I2S0_RX = DDX_DVI (to / from the IF-DSP), MMC0_CLK = BCLK, MMC0_CMD = FRM from the FPGA. Phase 1 leaves serial port 0 as GPIO inputs (EBSR SP0MODE 10): nothing driven | SM p84, p81 |
| Not connected | USB, I2S2 / UART (test pads CP601..CP606 only), EMIF | SM p84 |

## 2. Power states and what to expect

| State | How | Expected current (CVDD from DV1R3V; [G], no TI figure in sprs727 5.3.1: it points to SPRABV3, not available) |
|---|---|---|
| held in reset | default: DRESDD driven low (power-on, every receiver start, `dvdsp off`) | core leakage + the PLL bypassed at 12.288 MHz: a few mA |
| idle (command loop) | `dvdsp on`: the program polls the link at 196.608 MHz | the CPU runs flat out: tens of mA at 1.3 V |
| asleep | `dvdsp sleep`: IDLE with CPU / DPORT / XPORT / IPORT / MPORT / HWA idle, every peripheral clock gated, until INT0 | below "idle"; the PLL keeps running (wake-up without the 4 ms lock time) |
| busy | `dvdsp busy <ms>`: single-cycle MAC loop (RPT) | above "idle" (MAC unit active) |

The model shows the sleep is real (99.8 % idle cycles while asleep). The numbers on the radio are measured by the
coordinator (section 7).

## 3. Boot path (and why)

Constraint: ICOM's DV program sits in IC553 region 0 and must never run; IC553 must not be written. The straps fix the boot
mode to "SPI master reads a serial flash on SPI_CS0", and those nets end at the FPGA, which is our own design. So:

**The FPGA answers the boot ROM like a serial flash, from a RAM that the main CPU fills** (`fpga/rtl/dvboot.v`, image
**OWN21D** = OWN18T + this buffer, TX build):

- CPU words on RSPI3 (our own opcodes, strict commit like A7 / A8 / AA): `AB 0f aa aa` (f bit 0 = serve, bit 1 = clear the
  counters, aaaa = write address), `AC d0 d1 d2` (three bytes, address + 3; ignored while serving). 4 KiB, 4 M9K.
- C5517 side: READ 03 (+24-bit address), FAST READ 0B, RDSR 05; beyond the buffer reads 00; clocked by RBT_CK_DV itself (no
  synchroniser in a ~54 ns half period), MISO changes only after falling edges; SPI mode 0 and 3.
- **Route 3 (stock boot select `02 00 00 30`) no longer connects IC553 to the C5517** (boot_ctrl.v): in OWN21D the C5517
  can only ever see the FPGA's buffer. Route 3 also serves the buffer (stock-compatible), the firmware does not use it.
- Debug words 56..58 of the A9 read-out: bytes written + 16-bit sum, serving / last command / bytes fetched, last READ address.

The firmware (`rtcore/dvdsp.c`, `dvdsp on`): checks that the receiver runs (MCLK and the buffer live in the FPGA) and that the
running FPGA is this release's (OWN21D), checks the built-in program (CRC-32 / length / 09AA), writes it with `AB 02 0000`, 901
`AC` words and `AB 01 0000` through the receive link's HSK0 flow control (`rx_fpga_word`, guard `rx_allowed`: AB / AC only;
our IF-DSP drops both opcodes), releases DRESDD, waits for RDY (DSP_DEMP), switches serving off (`AB 00 0000`), sends HELLO.
The program checks its own code (16-bit word sum = 0) before it raises RDY; a damaged image gives REQ high + RDY low.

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
`build/dvdsp/dvapp.bin` (2702 bytes, CRC-32 ce916a97), `dvsim` (runner), listing; `--install` copies the image to
`main/firmware/images/O705DV10.BIN`; the build then checks that copy is byte-identical (reproducible).

## 4a. Program and link protocol

Frames both ways: `A5 type seq lenlo lenhi payload crclo crchi`, CRC-16/CCITT-FALSE (poly 1021, init FFFF) over type..payload,
payload <= 4096. The reply has the request's seq and type | 80.

| Type | Request payload | Reply |
|---|---|---|
| 01 HELLO | - | 81: version text (24, "open705-dv 1.0 20261219"), max payload u16, clock mode u16, timer u32, frames u32, CRC errors u16, other errors u16 |
| 02 ECHO | n bytes | 82: the same n bytes |
| 03 BUSY | n u16, k u16 | 83: timer before / after (u32, SYSCLK / 2 ticks), MAC result u32 (n x RPT k: MAC) |
| 04 TIME | - | 84: timer u32, clock mode u16 |
| 05 SLEEP | - | 85, then IDLE until INT0 |
| 06 CLOCK | mode u16 (1 = 98.304, 2 = 196.608 MHz) | 86: mode |
| - | bad CRC / length / type / mode | 7F: code (1 CRC, 2 length, 3 type, 4 mode), type, lenlo, lenhi |

Handshake: RDY (GP17 on DSP_DEMP) high = the DSP waits in its command loop: the CPU clocks the whole request in one SSL
assertion. REQ (GP15 on DSP_REQ) high = the reply waits: the CPU clocks 5 header bytes, then len + 2 (FF out). The DSP feeds
the McSPI transmit register byte by byte (polling, ~0.15 us per byte at 196 MHz against 0.5 us per byte at 16 Mbit/s).
DSP_PD high (20 us) = abort: the DSP drops a half frame and returns to the command loop; the same pulse wakes it from SLEEP.
McSPI set-up = ICOM's [RE]: slave, CH0CONF U 01 / L 03C3 (8-bit words, POL = PHA = 1, CS active low, receive line 0, no
transmit on line 0); RSPI0 = stock SPCMD0 with BRDV 0 (mode 0 master into a mode 3 slave, as stock).

## 5. Main-CPU side (`main/firmware/rtcore/dvdsp.c`)

Console `dvdsp on [Mbit/s] | off | status | ping | bench [bytes] [n] | busy <ms> | sleep | wake | clock 98|196 | rate N`.
`busy` returns at once; `dvdsp_poll()` in the main loop collects the reply. `dvdsp_poll()` also notices a receiver restart
(the idle set drives DRESDD low): state back to off. TX_BUILD=0 images (FPGA OWN18) refuse `dvdsp on`.

## 6. Results in simulation

C55x model alone (`emu/dvdsp/test_dvdsp_sim.py`, 11 cases PASS): boot through the ROM model in 200 ms + 4.9 ms (self-check
0.8 ms + PLL lock 4 ms) to RDY; echo of 0..4096 random bytes intact at 8 and 16 Mbit/s; one 4096-byte echo round trip
10.5 ms at 8 Mbit/s (389 kB/s each way), 5.9 ms at 16 Mbit/s (693 kB/s each way), 7.2 ms at 98 MHz core / 16 Mbit/s; BUSY
300 000 MACs in 302 736 cycles, result exact; sleep 99.8 % idle cycles; error frames, abort, self-check, empty buffer = no boot.

Firmware in the emulator (`emu/fw/test_fw_dvdsp.py`, suite `fw-dvdsp`, 11 cases PASS): `dvdsp on` 0.50 s (901 RSPI3
words + boot), reset release -> RDY 205 ms, HELLO round trip 287 us; echo throughput with the firmware's polled 8-byte
RSPI0 FIFO: 122 / 161 / 193 kB/s each way at 4 / 8 / 16 Mbit/s (4096-byte echo 25 ms at 8 Mbit/s; 1000 x 1000-byte echoes
without one bad byte); `busy 40` = 7 920 000 MACs in 7 921 224 DSP cycles, collected by the main loop; asleep 99.95 % idle
cycles; a flipped bit is caught by the CRC, the abort pulse recovers the link; a receiver restart and `off` return the C5517
to reset. Firmware CPU overhead per byte, not the DSP, limits the rate (phase 2: DMA on both sides).

FPGA budget (Quartus 25.1 Lite, TX image): OWN21D 23 027 LE (94 %), 36 / 66 M9K, against the HEAD baseline rebuilt
bit-identical to OWN18T: 22 602 LE (92 %), 32 M9K -> **+425 LE, +4 M9K**; timing met (clk64 setup slack 1.52 ns, rbt_ck_dv
13.8 ns at 20 MHz).

FPGA (`fpga/sim/test_dvboot.py`, 17 checks PASS; the whole `sim/run_all.sh` PASS incl. test_link with the new version word):
the real image read back byte for byte in SPI mode 0 and 3 at 9.2 MHz, FAST READ at 20 MHz, writes locked while serving,
split words rejected, IC553 nets never driven in route 3.

## 7. Radio test plan (for the coordinator, with the owner present; NOT executed)

Needs: firmware 20261219v02 (TX build, embeds OWN21D + O705DV10) installed; a bench supply with mA resolution on the DC input
(the radio's own readings are too coarse: `charger` iin_ma has a 50 mA step, Id is the PA drain current).

1. Start the radio, receiver running. `ver`, `dvdsp status` -> "off (C5517 held in reset)", "DRESDD driven low".
   Optional with the diag image: `fpga dbg` words 1 = 46441508 (OWN21D), 56..58 = 0.
2. Read the supply current, receiver idle, speaker muted: **I_reset** (average 10 s).
3. `dvdsp on` -> "up: 'open705-dv 1.0 20261219', boot ~205 ms ... 901 FPGA words, link 8 Mbit/s". If "no RDY": with
   DSP_REQ 1 = self-check failed (buffer content wrong: compare FPGA debug word 56 = 0a8f1f63 = 2703 bytes written, sum 1f63);
   DSP_REQ 0 = no boot (MCLK? the ROM's SPI mode / timing against dvboot.v): stop, report.
4. `dvdsp ping` (expect < 1 ms), `dvdsp bench 4096 20` -> 0 bad. Then `dvdsp rate 16`, `dvdsp bench 4096 20`; if bad
   echoes appear, `dvdsp rate 4` / `rate 1` (stock rate) to find the limit. Note the kB/s.
5. **I_idle**: current with the program in its command loop (196.608 MHz polling), 10 s.
6. `dvdsp sleep` -> **I_sleep**, 10 s; `dvdsp wake` -> "awake"; `dvdsp ping`.
7. `dvdsp busy 15000` -> during the 15 s **I_busy**; then `dvdsp status`: "busy 1 done: ~2.95e9 cycles ... ~15000 ms" (the
   cycle count is the DSP's timer 1, the ms the CPU's clock: their ratio checks the PLL = 196.6 MHz).
8. `dvdsp clock 98`, repeat 5 and 7 (I_idle98, I_busy98), `dvdsp clock 196`.
9. `dvdsp off` -> current back to I_reset. Receiver audio / S-meter unaffected throughout (listen, `status`).
10. `rx restart` with the DSP up -> `dvdsp status` = off. Power cycle -> off.
Expected order: I_reset < I_sleep < I_idle < I_busy; differences of a few to some tens of mA at 1.8 V, i.e. small at 13.8 V
(LDO from 1R8V, 1R8V from a switcher): measure each state twice, alternating, to beat drift.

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
